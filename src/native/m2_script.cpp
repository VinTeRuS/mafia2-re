// Host-side Lua: runs a chunk inside the game's own Lua state. The chunk runs from the main thread's game tick, where no
// Lua is on the stack; the state comes from the first lua_pcall. A chunk arrives as the file
// lua_cmd.lua in the working folder and its result (or error) goes to lua_out.txt. Base for the multiplayer layer.
#include <sys/stat.h>
#include <strings.h>
#include <dirent.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <string>
#include <vector>

#include "guest.h"

namespace native {
extern std::atomic<uint64_t> g_frames;
float TouchCamMultiplier();  // gamepad.cpp
namespace {
// Lua 5.1 in mafia2.exe (found through the base library's luaL_Reg table; see docs/multiplayer.md)
constexpr uint32_t kGetTop = 0x5d2800, kSetTop = 0x5d2820, kToLString = 0x5d3060, kLoadBuffer = 0x5d5bd0, kPCall = 0x5d3f80;
constexpr uint32_t kBufSize = 1 << 16;

thread_local bool t_inside = false;
uint64_t g_next_check = 0;
uint32_t g_L = 0;

bool LuaStateUsable(uint32_t L);

uint32_t Eval(Ctx* c, uint32_t L, const std::string& src, std::string& out) {
    // The single door into the game's Lua: a state whose memory was freed would fault in lua_settop (#76).
    if (!LuaStateUsable(L)) {
        static int logged = 0;
        if (logged++ < 5) Log("lua: state %08x is not usable (memory gone), call skipped", L);
        g_L = 0;
        out = "(state gone)";
        return 2;
    }
    static uint32_t buf = HeapAlloc(kBufSize);
    if (src.size() >= kBufSize - 16) return 1;
    memcpy(G(buf), src.data(), src.size());
    memcpy(G(buf + kBufSize - 16), "=host", 6);
    uint32_t top = GuestCallFrom(c, kGetTop, {L});
    uint32_t status = GuestCallFrom(c, kLoadBuffer, {L, buf, uint32_t(src.size()), buf + kBufSize - 16, 0});
    if (status == 0) status = GuestCallFrom(c, kPCall, {L, 0, 1, 0});
    uint32_t s = GuestCallFrom(c, kToLString, {L, 0xffffffffu, 0});
    out = s ? Str(s) : "(no string result)";
    GuestCallFrom(c, kSetTop, {L, top});
    return status;
}

// Player state for the touch controls: "<bits>|<what GetOwner returned>". Bit 1: a player exists, bit 2: the player
// sits in a vehicle (GetOwner returns something other than the player).
const char kStateInstall[] = R"(function __m2re_state()
  local p = game and game.game and game.game:GetActivePlayer()
  if not p then return "0" end
  local ok, o = pcall(p.GetOwner, p)
  if ok and o ~= nil and o ~= p then return "3" end
  return "1"
end
return "ok")";
// Every 15 frames only this is compiled: the state function above is installed once per Lua state, and returns a
// one-character code (no tostring garbage for the game's collector).
const char kStateChunk[] = "return __m2re_state()";

// Logged once per run when the player first exists: which methods the wrappers have, to check the state chunk.
const char kProbeChunk[] = R"(local p = game.game:GetActivePlayer()
local out = {}
local function names(t)
  local m, mt, n = {}, getmetatable(t), 0
  while mt and n < 5 do
    local idx = rawget(mt, "__index")
    if type(idx) == "table" then for k in pairs(idx) do m[#m + 1] = tostring(k) end end
    mt = type(idx) == "table" and getmetatable(idx) or nil
    n = n + 1
  end
  table.sort(m)
  return table.concat(m, ",")
end
local g = {}
for k in pairs(game) do g[#g + 1] = tostring(k) end
out[#out + 1] = "game: " .. table.concat(g, ",")
out[#out + 1] = "player: " .. names(p)
return table.concat(out, "\n"))";

std::atomic<int> g_state{0};  // bits for nativeGameState: 1 player, 2 in a vehicle, 8 the state chunk works
std::string g_last_state;
bool g_probed = false;

// Runs the state chunk on L; publishes the result only when `publish` (L is the state that has the player).
int UpdateState(Ctx* c, uint32_t L, bool publish = true) {
    std::string out;
    static uint32_t s_installed = 0;
    if (s_installed != L) {
        if (Eval(c, L, kStateInstall, out) != 0) return 0;
        s_installed = L;
    }
    uint32_t status = Eval(c, L, kStateChunk, out);
    if (status != 0) s_installed = 0;  // globals reset with the state: install again next time
    int bits = 0;
    if (status == 0) bits = 8 | ((out.size() && out[0] == '1') ? 1 : 0) | ((out.size() && out[0] == '3') ? 3 : 0);
    if (!publish) return bits;
    g_state.store(bits, std::memory_order_relaxed);
    if (out != g_last_state) {
        Log("player state: status %u: %.200s", status, out.c_str());
        g_last_state = out;
    }
    if ((bits & 1) && !g_probed) {
        g_probed = true;
        Eval(c, L, kProbeChunk, out);
        for (size_t i = 0; i < out.size(); i += 900) Log("lua probe: %s", out.substr(i, 900).c_str());
    }
    return bits;
}

void RunChunk(Ctx* c, uint32_t L, const std::string& src) {
    std::string out;
    uint32_t status = Eval(c, L, src, out);
    for (size_t i = 0; i == 0 || i < out.size(); i += 900) Log("lua: status %u: %s", status, out.substr(i, 900).c_str());
    if (FILE* f = fopen("lua_out.txt", "w")) {
        fprintf(f, "%u\n%s\n", status, out.c_str());
        fclose(f);
    }
}
}  // namespace
}  // namespace native

using namespace native;

// lua_pcall(L, ...): remembers the Lua state the game tick's thread used last. The first state the game calls into
// is not always the one that lives on (running a chunk on it crashed in luaL_loadbuffer with a dead global state),
// and other threads' states are not ours to touch.
thread_local bool t_tick_thread = false;
std::atomic<uint32_t> g_tick_L{0};
extern "C" void Hook_LuaPcall(Ctx* c) {
    if (t_tick_thread) g_tick_L.store(R32(c->esp + 4), std::memory_order_relaxed);
}

namespace {
bool StateLooksAlive(uint32_t L);
}
namespace native {
namespace {
// Like StateLooksAlive, plus: the memory L, its global state, call info and stack live in is still mapped.
bool LuaStateUsable(uint32_t L) {
    if (!L || (L & 3) || L >= 0xfff00000u || !GuestRangeCommitted(L, 48)) return false;
    if (!StateLooksAlive(L)) return false;
    uint32_t g = R32(L + 16), ci = R32(L + 20), last = R32(L + 28), stack = R32(L + 32);
    if (!GuestRangeCommitted(g, 128) || !GuestRangeCommitted(ci, 16)) return false;
    if (!stack || last < stack || last - stack > (1u << 24) || !GuestRangeCommitted(stack, last - stack + 24)) return false;
    uint32_t top = R32(L + 8), base = R32(L + 12);
    return top >= stack && top <= last + 24 && base >= stack && base <= top;
}
}  // namespace
}  // namespace native
namespace {
// A Lua 5.1 lua_State (32-bit): tt (byte 4) is LUA_TTHREAD, top +8, base +12, l_G +16.
bool StateLooksAlive(uint32_t L) {
    if (!L || (L & 3) || L >= 0xfff00000u) return false;
    if (R8(L + 4) != 8) return false;  // LUA_TTHREAD
    uint32_t top = R32(L + 8), base = R32(L + 12), g = R32(L + 16);
    return g && !(g & 3) && g < 0xfff00000u && top && base && top >= base;
}
// The main thread of L's global state: global_State.mainthread sits at +100 (float lua_Number, 8-byte TValue
// registry) or +112 (double); the right one points back to the same global state. 0 when neither does.
uint32_t MainThread(uint32_t L) {
    if (!LuaStateUsable(L)) return 0;
    uint32_t g = R32(L + 16);
    for (uint32_t off : {100u, 112u}) {
        uint32_t m = R32(g + off);
        if (LuaStateUsable(m) && R32(m + 16) == g) return m;
    }
    return 0;
}
}  // namespace

// Traffic density: the game's cap on moving ambient cars (0x1aa92ac, set by the city scripts through
// game.traffic:SetNumCars) and on parked ones (0x1aa92b0, SetNumStaticCars) are globals read by the spawner. Setting
// city_density (percent; default by game_detail: low 50, medium 75, high 100) scales them: whenever a script writes a
// new value (not the one written here last) it is taken as the original and scaled again.
static void ApplyCityDensity() {
#ifdef __ANDROID__
    const int detail = SettingInt("game_detail", 0);
#else
    const int detail = SettingInt("game_detail", -1);
#endif
    static const int kByDetail[3] = {50, 75, 100};
    static const int pct = SettingInt("city_density", detail >= 0 && detail <= 2 ? kByDetail[detail] : 100);
    if (pct >= 100) return;
    static uint32_t s_orig[2], s_set[2];
    for (int i = 0; i < 2; ++i) {
        const uint32_t a = 0x1aa92acu + 4 * i, v = R32(a);
        if (v == s_set[i]) continue;  // still our value (or 0 before the first script call)
        s_orig[i] = v;
        s_set[i] = v * uint32_t(pct < 0 ? 0 : pct) / 100;
        W32(a, s_set[i]);
        Log("city density %d%%: %s cars %u -> %u", pct, i ? "parked" : "moving", v, s_set[i]);
    }
}

// The main thread's game tick: no Lua on the stack here, so a chunk can run on the main state.
extern "C" void Hook_GameTick(Ctx* c) {
    if (!t_tick_thread) native::SetGameTickThread();  // watchdog.cpp: the thread a freeze is looked for on
    t_tick_thread = true;
    uint64_t frame = g_frames.load(std::memory_order_relaxed);
    if (frame < g_next_check || t_inside) return;
    g_next_check = frame + 15;
    ApplyCityDensity();
    // The game runs several Lua states from this thread in turn. Each main thread seen is a candidate once it has
    // existed ~10 s; the one whose chunk finds a player is used from then on, while it stays alive.
    struct Cand {
        uint32_t L;
        uint64_t since;
    };
    static Cand s_cands[8];
    static int s_ncand = 0, s_next_slot = 0;
    static uint32_t s_good = 0;
    // exchange: a state seen in an earlier tick is not trusted again unless the game runs it again
    uint32_t L = MainThread(g_tick_L.exchange(0, std::memory_order_relaxed));
    if (L) {
        bool known = false;
        for (int i = 0; i < s_ncand; ++i) known |= s_cands[i].L == L;
        if (!known) {
            int slot = s_ncand < 8 ? s_ncand++ : (s_next_slot++ & 7);
            s_cands[slot] = {L, frame};
            Log("lua: main state %08x (candidate %d)", L, slot);
        }
    }
    // After a state disappears the game is rebuilding its scripts (death or reload; with the Free Ride mod a call into
    // a candidate right then crashed inside the game's Lua, #112): leave Lua alone for ~10 s.
    static uint64_t s_quiet_until = 0;
    if (s_good && MainThread(s_good) != s_good) {
        Log("lua: state %08x gone", s_good);
        s_good = 0;
        s_quiet_until = frame + 300;
    }
    if (frame < s_quiet_until) {
        g_state.store(0, std::memory_order_relaxed);
        return;
    }
    // A state the game stopped running (a mission change) can still look alive: waiting for it kept the last player
    // state forever, the controls stayed in the car layout on foot (#60). Not run for ~4 s: find the new one.
    static uint64_t s_good_seen = 0;
    if (s_good && L == s_good) s_good_seen = frame;
    if (s_good && frame - s_good_seen > 120) {
        Log("lua: state %08x not run for %llu frames, looking for the new one", s_good,
            (unsigned long long)(frame - s_good_seen));
        s_good = 0;
    }
    static const bool s_touch_state = SettingInt("touch_state", 1) != 0;  // 0: the controls never ask the game
    if (s_touch_state && !s_good) {
        t_inside = true;
        for (int i = 0; i < s_ncand && !s_good; ++i) {
            const Cand& k = s_cands[i];
            // Only the state running on this thread now is surely alive: a freed one can still look alive (its memory
            // not reused yet), and calling Lua in it crashed on a mission change (#49).
            if (frame - k.since < 300 || k.L != L) continue;
            if (UpdateState(c, k.L, false) & 1) {
                s_good = k.L;
                s_good_seen = frame;
                Log("lua: player found in state %08x", s_good);
            }
        }
        t_inside = false;
    }
    if (!s_good) {
        g_state.store(0, std::memory_order_relaxed);
        return;
    }
    if (s_good != L) {  // not the state running now: try again next frame rather than call into one that may be gone
        g_next_check = frame + 1;
        return;
    }
    g_L = s_good;
    if (s_touch_state) {
        t_inside = true;
        UpdateState(c, g_L);
        t_inside = false;
    }
    // Script mods: every Mafia II/mods/scripts/*.lua, in name order, once per Lua state (a new state comes with each
    // mission load). Like ScriptHook's scripts on the PC, minus ScriptHook's own functions.
    // Touch as a gamepad: the camera's sensitivity multiplier (see g_touch_cam_mult), back to 1 when the mode is off;
    // set again for each new Lua state (mission load).
    {
        static float s_mult = 1.0f;
        static uint32_t s_mult_L = 0;
        const float want = native::TouchCamMultiplier();
        if (want != s_mult || s_mult_L != g_L) {
            char chunk[160];
            snprintf(chunk, sizeof chunk,
                     "local c = game.cameramanager:GetPlayerMainCamera(0) if c then c:SetSensitivityMultiplier(%.2f) end return 'ok'", want);
            std::string out;
            t_inside = true;
            if (Eval(c, g_L, chunk, out) == 0) {
                s_mult = want;
                s_mult_L = g_L;
                Log("camera: sensitivity multiplier %.2f", want);
            }
            t_inside = false;
        }
    }
    static uint32_t s_mods_L = 0;
    if (s_mods_L != g_L) {
        s_mods_L = g_L;
        const std::string dir = std::string(g_game_dir) + "/mods/scripts/";
        std::vector<std::string> names;
        if (DIR* d = opendir(dir.c_str())) {
            while (dirent* e = readdir(d)) {
                std::string n = e->d_name;
                if (n.size() > 4 && strcasecmp(n.c_str() + n.size() - 4, ".lua") == 0) names.push_back(n);
            }
            closedir(d);
        }
        std::sort(names.begin(), names.end());
        for (const std::string& n : names) {
            std::string src;
            if (FILE* m = fopen((dir + n).c_str(), "rb")) {
                char buf[4096];
                for (size_t k; (k = fread(buf, 1, sizeof buf, m)) > 0;) src.append(buf, k);
                fclose(m);
            }
            // shortcut: one chunk is at most kBufSize (64 KiB) of guest buffer; split bigger mods into several files
            if (src.size() >= kBufSize - 16) {
                Log("mods: %s is %zu bytes, over the %u KiB limit: split it into several .lua files", n.c_str(), src.size(), kBufSize >> 10);
                continue;
            }
            Log("mods: running %s (%zu bytes)", n.c_str(), src.size());
            t_inside = true;
            RunChunk(c, g_L, src);
            t_inside = false;
        }
    }
    FILE* f = fopen("lua_cmd.lua", "r");
    if (!f) return;
    std::string src;
    char tmp[4096];
    for (size_t n; (n = fread(tmp, 1, sizeof tmp, f)) > 0;) src.append(tmp, n);
    fclose(f);
    unlink("lua_cmd.lua");
    t_inside = true;
    RunChunk(c, g_L, src);
    t_inside = false;
}

namespace native {
extern std::atomic<int> g_movies_open, g_menu_videos_open;
int GameStateBits() {  // as nativeGameState: 1 player, 2 vehicle, 4 movie, 8 known; 16 a menu background plays
    return g_state.load(std::memory_order_relaxed) | (g_movies_open.load(std::memory_order_relaxed) > 0 ? 4 : 0) |
           (g_menu_videos_open.load(std::memory_order_relaxed) > 0 ? 16 : 0);
}
}

#ifdef __ANDROID__
#include <jni.h>
// Bits for TouchControls: 1 a player exists, 2 in a vehicle, 4 a movie plays, 8 the player state is known.
extern "C" JNIEXPORT jint JNICALL Java_com_mafia2re_game_TouchControls_nativeGameState(JNIEnv*, jclass) {
    return native::g_state.load(std::memory_order_relaxed) | (native::g_movies_open.load(std::memory_order_relaxed) > 0 ? 4 : 0);
}
#endif
