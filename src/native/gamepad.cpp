// XInput 1.3 for the native host on SDL game controllers (any pad SDL knows: Xbox, PlayStation, Android
// Bluetooth pads). Pads are given XInput slots 0..3 in the order they are first seen.
#include <set>
#include <SDL2/SDL.h>

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <atomic>
#include <mutex>
#include <string>

#include <chrono>
#include "guest.h"

namespace native {
std::atomic<int> g_fl_pad[8];  // frame_log (d3d9.cpp): lx ly rx ry lt rt buttons, [7] XInputGetState calls this frame

namespace {

constexpr uint32_t kNotConnected = 1167;  // ERROR_DEVICE_NOT_CONNECTED

std::mutex g_mutex;
SDL_GameController* g_pads[4] = {};
uint32_t g_packet = 0;

// autoplay's virtual pad in slot 0 (`pad lt 255`, `pad ry -8000`...): pad input on the PC test rig (#34 #52)
bool g_fake_on = false;
uint16_t g_fake_buttons = 0;
uint8_t g_fake_lt = 0, g_fake_rt = 0;
int16_t g_fake_axes[4] = {};  // lx ly rx ry, XInput signs (up is positive)
bool Fake(uint32_t index) { return g_fake_on && index == 0; }

// The touch screen as a whole pad (TouchControls, "Сенсор как геймпад"): slot 0 while the game controls are shown and
// no real pad is there. Stick, camera, buttons and triggers all arrive as pad state, so the game stays in pad mode and
// a small tilt walks (#64 #83 #97 #69).
std::atomic<bool> g_touch_held{false};
// The game's camera turns slowly from a pad even at full stick (#64: several swipes to turn around): with touch as a
// gamepad the game's own SetSensitivityMultiplier (m2_script.cpp) gets 3x the panel's camera speed.
std::atomic<float> g_touch_cam_mult{3.0f};
std::atomic<int> g_touch_axes[4] = {};  // lx ly rx ry, XInput signs
std::atomic<int> g_touch_lt{0}, g_touch_rt{0}, g_touch_buttons{0};
bool TouchStick(uint32_t index) { return index == 0 && g_touch_held.load(std::memory_order_relaxed); }

// frame_log (d3d9.cpp): the last XINPUT_STATE handed to the game, read back from guest memory
void NoteState(uint32_t s) {
    g_fl_pad[0] = int16_t(R16(s + 8)); g_fl_pad[1] = int16_t(R16(s + 10));
    g_fl_pad[2] = int16_t(R16(s + 12)); g_fl_pad[3] = int16_t(R16(s + 14));
    g_fl_pad[4] = R8(s + 6); g_fl_pad[5] = R8(s + 7); g_fl_pad[6] = R16(s + 4);
}
// XINPUT_STATE at guest address s
void WriteState(uint32_t s, uint16_t buttons, uint8_t lt, uint8_t rt, const int16_t axes[4]) {
    W32(s, ++g_packet);
    W16(s + 4, buttons);
    W8(s + 6, lt);
    W8(s + 7, rt);
    for (int i = 0; i < 4; ++i) W16(s + 8 + 2 * i, uint16_t(axes[i]));
}

// A joystick SDL has no mapping for (#57 #68 #73 #77: "Twin USB Gamepad" and other generic USB/Bluetooth pads): a
// mapping is made from what it has. Pads that send BUTTON_1..12 (SDL buttons 20..31, the Java side lets them through)
// get the classic DirectInput order (1 Y, 2 B, 3 A, 4 X, 5/6 L2/R2, 7/8 L1/R1, 9 back, 10 start, 11/12 sticks); the
// others Android's standard layout. Sticks are axes 0-3, triggers 4-5 when there, the d-pad the first hat.
bool AddFallbackMapping(int j) {
    const char* name = SDL_JoystickNameForIndex(j);
    if (!name || strstr(name, "Accelerometer")) return false;
    SDL_Joystick* js = SDL_JoystickOpen(j);
    if (!js) return false;
    const int buttons = SDL_JoystickNumButtons(js), axes = SDL_JoystickNumAxes(js), hats = SDL_JoystickNumHats(js);
    SDL_JoystickClose(js);
    if (axes < 2 || buttons < 4) return false;
    char guid[64];
    SDL_JoystickGetGUIDString(SDL_JoystickGetDeviceGUID(j), guid, sizeof guid);
    std::string m = std::string(guid) + "," + name + ",";
    // pad_mapping in mafia2re.ini: the SDL mapping after "guid,name," for pads the guess below gets wrong (#82)
    const std::string own = Setting("pad_mapping", "");
    if (!own.empty()) {
        m += own;
        const int r = SDL_GameControllerAddMapping(m.c_str());
        Log("xinput: joystick \"%s\" given pad_mapping (%d): %s", name, r, m.c_str());
        return r >= 0 && SDL_IsGameController(j);
    }
    if (buttons > 24) {  // BUTTON_n keys
        m += "y:b20,b:b21,a:b22,x:b23,lefttrigger:b24,righttrigger:b25,leftshoulder:b26,rightshoulder:b27,back:b28,"
             "start:b29,leftstick:b30,rightstick:b31,";
    } else {
        m += "a:b0,b:b1,x:b2,y:b3,back:b4,guide:b5,start:b6,leftstick:b7,rightstick:b8,leftshoulder:b9,"
             "rightshoulder:b10,";
        if (axes >= 6) m += "lefttrigger:a4,righttrigger:a5,";
    }
    m += hats ? "dpup:h0.1,dpright:h0.2,dpdown:h0.4,dpleft:h0.8," : "dpup:b11,dpdown:b12,dpleft:b13,dpright:b14,";
    m += "leftx:a0,lefty:a1,";
    if (axes >= 4) m += "rightx:a2,righty:a3,";
    m += "platform:Android";
    const int r = SDL_GameControllerAddMapping(m.c_str());
    Log("xinput: joystick \"%s\" (%d buttons, %d axes, %d hats) given a mapping (%d): %s", name, buttons, axes, hats, r,
        m.c_str());
    return r >= 0 && SDL_IsGameController(j);
}

// Fills free slots with controllers that are not assigned yet and drops detached ones.
SDL_GameController* Pad(uint32_t index) {
    if (index >= 4) return nullptr;
    for (auto*& p : g_pads) {
        if (p && !SDL_GameControllerGetAttached(p)) {
            SDL_GameControllerClose(p);
            p = nullptr;
        }
    }
    if (!g_pads[index]) {
        for (int j = 0; j < SDL_NumJoysticks(); ++j) {
            if (!SDL_IsGameController(j)) {  // seen once per device: why a pad does not work (issue #21)
                static std::set<SDL_JoystickID> told;
                if (told.insert(SDL_JoystickGetDeviceInstanceID(j)).second) {
                    char guid[64];
                    SDL_JoystickGetGUIDString(SDL_JoystickGetDeviceGUID(j), guid, sizeof guid);
                    Log("xinput: joystick \"%s\" (%s) is not a game controller for SDL", SDL_JoystickNameForIndex(j), guid);
                    AddFallbackMapping(j);
                }
                if (!SDL_IsGameController(j)) continue;
            }
            SDL_JoystickID id = SDL_JoystickGetDeviceInstanceID(j);
            bool used = false;
            for (auto* p : g_pads) {
                if (p && SDL_JoystickInstanceID(SDL_GameControllerGetJoystick(p)) == id) used = true;
            }
            if (used) continue;
            // Xiaomi/Poco fingerprint readers ("uinput-goodix", "uinput-fpc") come as a pad with one button and no
            // sticks; taking slot 0 they left the real pad in slot 1, which the game never reads (#93 #95).
            if (char* mapping = SDL_GameControllerMappingForDeviceIndex(j)) {
                const bool sticks = strstr(mapping, "leftx:") != nullptr;
                if (!sticks) {
                    static std::set<SDL_JoystickID> skipped_log;
                    if (skipped_log.insert(id).second) Log("xinput: \"%s\" has no sticks, not used as a pad", SDL_JoystickNameForIndex(j));
                    SDL_free(mapping);
                    continue;
                }
                SDL_free(mapping);
            }
            g_pads[index] = SDL_GameControllerOpen(j);
            if (g_pads[index]) {  // the mapping shows which Android axes SDL reads as each stick and trigger (#34)
                char* m = SDL_GameControllerMapping(g_pads[index]);
                Log("xinput: pad %u = %s (%s)", index, SDL_GameControllerName(g_pads[index]), m ? m : "no mapping");
                SDL_free(m);
            }
            break;
        }
    }
    return g_pads[index];
}

int16_t Axis(SDL_GameController* p, SDL_GameControllerAxis a, bool invert) {
    int v = SDL_GameControllerGetAxis(p, a);
    if (invert) v = -v - 1;  // SDL: down is positive; XInput: up is positive
    return int16_t(v);
}

void x_XInputGetState(Ctx* c) {
    // XINPUT_STATE: dwPacketNumber, XINPUT_GAMEPAD {wButtons, bLeftTrigger, bRightTrigger, sThumbLX, sThumbLY,
    // sThumbRX, sThumbRY}
    std::lock_guard<std::mutex> lock(g_mutex);
    ++g_fl_pad[7];
    if (Fake(Arg(c, 0))) {
        WriteState(Arg(c, 1), g_fake_buttons, g_fake_lt, g_fake_rt, g_fake_axes);
        NoteState(Arg(c, 1));
        Return(c, 0, 2);
        return;
    }
    SDL_GameController* p = Pad(Arg(c, 0));
    if (!p && TouchStick(Arg(c, 0))) {
        int16_t axes[4];
        for (int i = 0; i < 4; ++i) axes[i] = int16_t(g_touch_axes[i].load(std::memory_order_relaxed));
        WriteState(Arg(c, 1), uint16_t(g_touch_buttons.load(std::memory_order_relaxed)),
                   uint8_t(g_touch_lt.load(std::memory_order_relaxed)), uint8_t(g_touch_rt.load(std::memory_order_relaxed)),
                   axes);
        NoteState(Arg(c, 1));
        Return(c, 0, 2);
        return;
    }
    if (!p) {
        Return(c, kNotConnected, 2);
        return;
    }
    static const struct {
        SDL_GameControllerButton b;
        uint16_t x;
    } kButtons[] = {
        {SDL_CONTROLLER_BUTTON_DPAD_UP, 0x0001}, {SDL_CONTROLLER_BUTTON_DPAD_DOWN, 0x0002},
        {SDL_CONTROLLER_BUTTON_DPAD_LEFT, 0x0004}, {SDL_CONTROLLER_BUTTON_DPAD_RIGHT, 0x0008},
        {SDL_CONTROLLER_BUTTON_START, 0x0010}, {SDL_CONTROLLER_BUTTON_BACK, 0x0020},
        {SDL_CONTROLLER_BUTTON_LEFTSTICK, 0x0040}, {SDL_CONTROLLER_BUTTON_RIGHTSTICK, 0x0080},
        {SDL_CONTROLLER_BUTTON_LEFTSHOULDER, 0x0100}, {SDL_CONTROLLER_BUTTON_RIGHTSHOULDER, 0x0200},
        {SDL_CONTROLLER_BUTTON_A, 0x1000}, {SDL_CONTROLLER_BUTTON_B, 0x2000},
        {SDL_CONTROLLER_BUTTON_X, 0x4000}, {SDL_CONTROLLER_BUTTON_Y, 0x8000},
    };
    uint16_t buttons = 0;
    for (const auto& b : kButtons) {
        if (SDL_GameControllerGetButton(p, b.b)) buttons |= b.x;
    }
    uint32_t s = Arg(c, 1);
    W32(s, ++g_packet);
    W16(s + 4, buttons);
    W16(s + 8, uint16_t(Axis(p, SDL_CONTROLLER_AXIS_LEFTX, false)));
    W16(s + 10, uint16_t(Axis(p, SDL_CONTROLLER_AXIS_LEFTY, true)));
    // Several reads within one frame (back to back) get the same triggers and right stick, and move the median's
    // history once: otherwise the game's input, aiming and camera code can see different stick values in one frame.
    static uint8_t cached_t[4][2] = {};
    static uint16_t cached_s[4][2] = {};
    static std::chrono::steady_clock::time_point cached_at[4];
    const uint32_t slot = Arg(c, 0) & 3;
    const auto tnow = std::chrono::steady_clock::now();
    const bool repeat = tnow - cached_at[slot] < std::chrono::milliseconds(3);
    if (repeat) {
        W8(s + 6, cached_t[slot][0]), W8(s + 7, cached_t[slot][1]);
        W16(s + 12, cached_s[slot][0]), W16(s + 14, cached_s[slot][1]);
    } else {
    cached_at[slot] = tnow;
    // Triggers: XInput's own threshold (30 of 255) and the median of the last three reads, like the right stick below.
    // A trigger that read a stray value for a read or two (#82: "LT flips 0/255 by itself") is the suspected cause
    // of the one-frame view jumps with pads (#105 #106 videos): aiming starts for a frame, the view moves one aim step.
    {
        static uint8_t thist[4][2][2] = {};
        const uint32_t pad = Arg(c, 0) & 3;
        const SDL_GameControllerAxis axes[2] = {SDL_CONTROLLER_AXIS_TRIGGERLEFT, SDL_CONTROLLER_AXIS_TRIGGERRIGHT};
        for (int t = 0; t < 2; ++t) {
            uint8_t z = uint8_t(SDL_GameControllerGetAxis(p, axes[t]) >> 7);
            if (z <= 30) z = 0;
            uint8_t x = thist[pad][t][0], y = thist[pad][t][1];
            thist[pad][t][0] = y;
            thist[pad][t][1] = z;
            W8(s + 6 + t, std::max(std::min(x, y), std::min(std::max(x, y), z)));
            cached_t[slot][t] = R8(s + 6 + t);
        }
    }
    // Right stick: the median of the last three reads per pad. Logs of #34 (Retroid Pocket 5, Razer Kishi V2) showed
    // the Y axis spanning -32768..32766 within a second while aiming; a one-read spike is dropped, a real move passes
    // a read (~33 ms) later.
    {
        static int16_t hist[4][2][2] = {};
        const uint32_t pad = Arg(c, 0) & 3;
        int16_t now[2] = {Axis(p, SDL_CONTROLLER_AXIS_RIGHTX, false), Axis(p, SDL_CONTROLLER_AXIS_RIGHTY, true)};
        for (int a = 0; a < 2; ++a) {
            int16_t x = hist[pad][a][0], y = hist[pad][a][1], z = now[a];
            int16_t med = std::max(std::min(x, y), std::min(std::max(x, y), z));
            hist[pad][a][0] = y;
            hist[pad][a][1] = z;
            W16(s + 12 + 2 * a, uint16_t(med));
            cached_s[slot][a] = uint16_t(med);
        }
    }
    }
    // input_log = 1: the range of the triggers and the right stick each second (camera jumps while aiming, #34 #52)
    static const bool log = SettingInt("input_log", 0) != 0;
    if (log && Arg(c, 0) == 0) {  // slot 0 only: a second pad's values in between would look like jumps
        static int lo[4] = {255, 255, 32767, 32767}, hi[4] = {0, 0, -32768, -32768};
        static uint32_t since = 0;
        int v[4] = {R8(s + 6), R8(s + 7), int16_t(R16(s + 12)), int16_t(R16(s + 14))};
        for (int i = 0; i < 4; ++i) lo[i] = std::min(lo[i], v[i]), hi[i] = std::max(hi[i], v[i]);
        // jumps between two reads (~33 ms): a thumb cannot cross the whole range that fast, a flaky axis can
        static int prev_rx = 0, prev_ry = 0, max_step = 0, jumps = 0;
        int step = std::max(std::abs(v[2] - prev_rx), std::abs(v[3] - prev_ry));
        max_step = std::max(max_step, step);
        if (step > 40000) ++jumps;
        prev_rx = v[2], prev_ry = v[3];
        // The joystick's own axes and buttons behind the mapping: which axis a generic pad's right stick really is (#82)
        static int rlo[8] = {32767, 32767, 32767, 32767, 32767, 32767, 32767, 32767}, rhi[8] = {-32768, -32768, -32768, -32768, -32768, -32768, -32768, -32768};
        static uint32_t rbuttons = 0;
        SDL_Joystick* js = SDL_GameControllerGetJoystick(p);
        const int naxes = std::min(8, SDL_JoystickNumAxes(js));
        for (int i = 0; i < naxes; ++i) {
            int a = SDL_JoystickGetAxis(js, i);
            rlo[i] = std::min(rlo[i], a), rhi[i] = std::max(rhi[i], a);
        }
        for (int i = 0; i < std::min(32, SDL_JoystickNumButtons(js)); ++i)
            if (SDL_JoystickGetButton(js, i)) rbuttons |= 1u << i;
        uint32_t now = SDL_GetTicks();
        if (now - since >= 1000) {
            bool raw_moved = false;  // any raw axis off centre: the mapped values miss axes the mapping does not use (#82)
            for (int i = 0; i < naxes; ++i) raw_moved |= rlo[i] < -3000 || rhi[i] > 3000;
            if (raw_moved || hi[0] || hi[1] || lo[2] < -3000 || hi[2] > 3000 || lo[3] < -3000 || hi[3] > 3000) {
                Log("input: pad in 1 s: LT %d..%d RT %d..%d RX %d..%d RY %d..%d, right stick max step %d, %d jumps over 40000",
                    lo[0], hi[0], lo[1], hi[1], lo[2], hi[2], lo[3], hi[3], max_step, jumps);
                std::string raw;
                for (int i = 0; i < naxes; ++i) raw += " a" + std::to_string(i) + " " + std::to_string(rlo[i]) + ".." + std::to_string(rhi[i]);
                Log("input: raw axes%s, buttons pressed %08x", raw.c_str(), rbuttons);
            }
            for (int i = 0; i < 8; ++i) rlo[i] = 32767, rhi[i] = -32768;
            rbuttons = 0;
            max_step = jumps = 0;
            for (int i = 0; i < 4; ++i) lo[i] = i < 2 ? 255 : 32767, hi[i] = i < 2 ? 0 : -32768;
            since = now;
        }
    }
    NoteState(Arg(c, 1));
        Return(c, 0, 2);
}

void x_XInputSetState(Ctx* c) {
    // XINPUT_VIBRATION: wLeftMotorSpeed, wRightMotorSpeed
    std::lock_guard<std::mutex> lock(g_mutex);
    if (Fake(Arg(c, 0))) {
        Return(c, 0, 2);
        return;
    }
    SDL_GameController* p = Pad(Arg(c, 0));
    if (!p) {
        Return(c, kNotConnected, 2);
        return;
    }
    SDL_GameControllerRumble(p, R16(Arg(c, 1)), R16(Arg(c, 1) + 2), 1000);
    Return(c, 0, 2);
}

void x_XInputGetCapabilities(Ctx* c) {
    // XINPUT_CAPABILITIES: Type, SubType, Flags, XINPUT_GAMEPAD Gamepad, XINPUT_VIBRATION Vibration
    std::lock_guard<std::mutex> lock(g_mutex);
    if (!Fake(Arg(c, 0)) && !Pad(Arg(c, 0)) && !TouchStick(Arg(c, 0))) {
        Return(c, kNotConnected, 3);
        return;
    }
    uint32_t caps = Arg(c, 2);
    memset(Ptr<void>(caps), 0, 20);
    W8(caps, 1);      // XINPUT_DEVTYPE_GAMEPAD
    W8(caps + 1, 1);  // XINPUT_DEVSUBTYPE_GAMEPAD
    W16(caps + 4, 0xf3ff);
    W8(caps + 6, 0xff);
    W8(caps + 7, 0xff);
    for (uint32_t i = 0; i < 4; ++i) W16(caps + 8 + 2 * i, 0xffc0);
    W16(caps + 16, 0xffff);
    W16(caps + 18, 0xffff);
    Return(c, 0, 3);
}

// XInput 1.3 is imported by ordinal: #2 XInputGetState, #3 XInputSetState, #4 XInputGetCapabilities.
const ImportDef kXInput[] = {
    {"xinput1_3.dll", "#2", x_XInputGetState},         {"xinput1_3.dll", "#3", x_XInputSetState},
    {"xinput1_3.dll", "#4", x_XInputGetCapabilities},  {"xinput1_3.dll", "XInputGetState", x_XInputGetState},
    {"xinput1_3.dll", "XInputSetState", x_XInputSetState},
    {"xinput1_3.dll", "XInputGetCapabilities", x_XInputGetCapabilities},
};
ImportRegistrar g_xinput(kXInput);

}  // namespace
float TouchCamMultiplier() {  // m2_script.cpp: the camera multiplier while touch is the gamepad, else 1
    return g_touch_held.load(std::memory_order_relaxed) ? g_touch_cam_mult.load(std::memory_order_relaxed) : 1.0f;
}

// autoplay: `pad <field> <value>`; field = on, lt, rt, lx, ly, rx, ry, buttons (XINPUT bits).
void FakePad(const std::string& field, int v) {
    std::lock_guard<std::mutex> lock(g_mutex);
    g_fake_on = true;
    if (field == "off") g_fake_on = false;
    else if (field == "lt") g_fake_lt = uint8_t(v);
    else if (field == "rt") g_fake_rt = uint8_t(v);
    else if (field == "buttons") g_fake_buttons = uint16_t(v);
    else if (field == "lx") g_fake_axes[0] = int16_t(v);
    else if (field == "ly") g_fake_axes[1] = int16_t(v);
    else if (field == "rx") g_fake_axes[2] = int16_t(v);
    else if (field == "ry") g_fake_axes[3] = int16_t(v);
    Log("autoplay: pad %s %d", field.c_str(), v);
}


// The touch pad: sticks -1..1 (up is positive), triggers 0..1, buttons XINPUT bits. Called by the Java side (below) and
// by autoplay's `touchpad`, so the PC test drives the very code the phone does.
void TouchPad(bool on, float lx, float ly, float rx, float ry, float lt, float rt, int buttons) {
    auto axis = [](float v) { return int(std::max(-1.0f, std::min(1.0f, v)) * 32767.0f); };
    auto trig = [](float v) { return int(std::max(0.0f, std::min(1.0f, v)) * 255.0f); };
    g_touch_axes[0].store(axis(lx), std::memory_order_relaxed);
    g_touch_axes[1].store(axis(ly), std::memory_order_relaxed);
    g_touch_axes[2].store(axis(rx), std::memory_order_relaxed);
    g_touch_axes[3].store(axis(ry), std::memory_order_relaxed);
    g_touch_lt.store(trig(lt), std::memory_order_relaxed);
    g_touch_rt.store(trig(rt), std::memory_order_relaxed);
    g_touch_buttons.store(buttons, std::memory_order_relaxed);
    g_touch_held.store(on, std::memory_order_relaxed);
}

}  // namespace native

#ifdef __ANDROID__
#include <jni.h>
extern "C" JNIEXPORT void JNICALL Java_com_mafia2re_game_TouchControls_nativeSetCamSpeed(JNIEnv*, jclass, jfloat gain) {
    native::g_touch_cam_mult.store(3.0f * gain, std::memory_order_relaxed);
}
extern "C" JNIEXPORT void JNICALL Java_com_mafia2re_game_TouchControls_nativeSetPad(
    JNIEnv*, jclass, jboolean on, jfloat lx, jfloat ly, jfloat rx, jfloat ry, jfloat lt, jfloat rt, jint buttons) {
    native::TouchPad(on != 0, lx, ly, rx, ry, lt, rt, buttons);
}
#endif
