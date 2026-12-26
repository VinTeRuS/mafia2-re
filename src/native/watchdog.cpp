// Hang diagnostics: when the main loop stops presenting frames for a while, every guest thread is interrupted with a
// signal and logs its native backtrace. The recompiled functions keep their f_<guest address> names in the dynamic
// symbol table, so the log shows where in the engine each thread is (loop, wait, ...). Setting watchdog=0 disables
// it; watchdog_seconds sets the delay (default 10). Shorter freezes (0.4 s+) log the game thread alone, a few times.
#include <dlfcn.h>
#include <pthread.h>
#include <signal.h>
#include <dirent.h>
#include <unistd.h>
#include <unwind.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "guest.h"

namespace native {

namespace {

void LogWaits() {
    std::string waits = DescribeWaits();
    for (size_t a = 0, b; a < waits.size(); a = b + 1) {
        b = waits.find('\n', a);
        if (b == std::string::npos) b = waits.size();
        if (b > a) Log("%s", waits.substr(a, b - a).c_str());
    }
}


// DXVK's own threads (dxvk-cs, dxvk-submit, dxvk-queue...): #49 #123 freeze with the game thread spinning in DXVK's
// wait for a buffer's last GPU use; where these threads wait shows whether the submission or the GPU is stuck.
void DumpDxvkThreads() {
    DIR* d = opendir("/proc/self/task");
    if (!d) return;
    std::vector<int> tids;
    while (dirent* e = readdir(d)) {
        int tid = atoi(e->d_name);
        if (tid <= 0) continue;
        char path[64], comm[32] = {};
        snprintf(path, sizeof path, "/proc/self/task/%d/comm", tid);
        if (FILE* f = fopen(path, "r")) {
            if (!fgets(comm, sizeof comm, f)) comm[0] = 0;
            fclose(f);
        }
        if (strncmp(comm, "dxvk", 4) == 0) tids.push_back(tid);
    }
    closedir(d);
    // Only /proc is read: a signal could turn an EINTR inside a driver wait into a Vulkan error.
    auto read = [](int tid, const char* file, char* buf, size_t n) {
        char path[64];
        snprintf(path, sizeof path, "/proc/self/task/%d/%s", tid, file);
        buf[0] = 0;
        if (FILE* f = fopen(path, "r")) {
            size_t got = fread(buf, 1, n - 1, f);
            buf[got] = 0;
            fclose(f);
        }
        buf[strcspn(buf, "\n")] = 0;
    };
    for (int tid : tids) {
        char comm[32], stat[512], wchan[64], sc[128];
        read(tid, "comm", comm, sizeof comm);
        read(tid, "stat", stat, sizeof stat);
        read(tid, "wchan", wchan, sizeof wchan);
        read(tid, "syscall", sc, sizeof sc);
        char state = '?';
        unsigned long long ut = 0, st = 0;
        if (const char* p = strrchr(stat, ')'); p && p[1] == ' ') {
            state = p[2];
            sscanf(p + 4, "%*d %*d %*d %*d %*d %*u %*u %*u %*u %*u %llu %llu", &ut, &st);
        }
        Log("watchdog: dxvk thread %d %s state %c utime %llu stime %llu ticks, wchan %s, syscall %s", tid, comm, state,
            ut, st, wchan, sc);
    }
}

struct Registered {
    pthread_t handle;
    int tid;
};
std::mutex g_mutex;
std::vector<Registered> g_threads;
std::atomic<uint64_t>* g_frames = nullptr;
std::atomic<int> g_tick_tid{0};  // the thread running the game's main loop (Hook_GameTick)

struct Trace {
    void* pcs[24];
    int n;
};

_Unwind_Reason_Code Collect(struct _Unwind_Context* ctx, void* arg) {
    auto* t = static_cast<Trace*>(arg);
    uintptr_t pc = _Unwind_GetIP(ctx);
    if (pc && t->n < 24) t->pcs[t->n++] = reinterpret_cast<void*>(pc);
    return t->n < 24 ? _URC_NO_REASON : _URC_END_OF_STACK;
}

void OnSignal(int) {
    Trace t{};
    _Unwind_Backtrace(Collect, &t);
    char line[2048];
    int len = snprintf(line, sizeof(line), "watchdog: thread %d:", int(gettid()));
    for (int i = 2; i < t.n && len < int(sizeof(line)) - 64; ++i) {  // skip the handler and the signal trampoline
        Dl_info info;
        if (dladdr(t.pcs[i], &info) && info.dli_sname) {
            len += snprintf(line + len, sizeof(line) - size_t(len), " %s+%#lx", info.dli_sname,
                            static_cast<unsigned long>(reinterpret_cast<uintptr_t>(t.pcs[i]) -
                                                       reinterpret_cast<uintptr_t>(info.dli_saddr)));
        } else {
            len += snprintf(line + len, sizeof(line) - size_t(len), " %p", t.pcs[i]);
        }
    }
    Log("%s", line);
}

// The game thread's scheduler state: R running, S/D waiting; its CPU time and run-queue wait (ns) so far.
void TaskState(int tid, char* state, uint64_t* cpu, uint64_t* runq) {
    char path[64];
    *state = '?';
    *cpu = *runq = 0;
    snprintf(path, sizeof path, "/proc/self/task/%d/stat", tid);
    if (FILE* f = fopen(path, "r")) {
        char buf[512] = {};
        size_t n = fread(buf, 1, sizeof buf - 1, f);
        buf[n] = 0;
        fclose(f);
        if (const char* p = strrchr(buf, ')'); p && p[1] == ' ') *state = p[2];
    }
    snprintf(path, sizeof path, "/proc/self/task/%d/schedstat", tid);
    if (FILE* f = fopen(path, "r")) {
        unsigned long long a = 0, b = 0;
        if (fscanf(f, "%llu %llu", &a, &b) == 2) *cpu = a, *runq = b;
        fclose(f);
    }
}

// DXVK's log (DXVK_LOG_PATH, named after the process) mentions a lost device.
bool DeviceLostInDxvkLog() {
    const char* dir = getenv("DXVK_LOG_PATH");
    for (const char* name : {"app_process64_d3d9.log", "mafia2-native_d3d9.log"}) {
        std::string path = std::string(dir ? dir : ".") + "/" + name;
        FILE* f = fopen(path.c_str(), "r");
        if (!f) continue;
        char line[512];
        bool lost = false;
        while (!lost && fgets(line, sizeof line, f)) lost = strstr(line, "VK_ERROR_DEVICE_LOST") != nullptr;
        fclose(f);
        if (lost) return true;
    }
    return false;
}

void Run(int seconds) {
    uint64_t last = g_frames->load();
    int still = 0;  // 100 ms steps without a new frame
    bool reported = false;
    int stalls = 0;  // short freezes reported this run (#42 #49 #54: 0.5-2 s with the game thread silent)
    char st0 = 0;
    uint64_t cpu0 = 0, runq0 = 0;
    std::vector<std::pair<int, uint64_t>> others0;  // every guest thread's CPU time at 0.4 s
    for (;;) {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        uint64_t now = g_frames->load();
        if (now != last) {
            last = now;
            still = 0;
            reported = false;
            continue;
        }
        ++still;
        // Short freeze: where the game thread is at 0.4 s and 1 s, and whether it computes, waits or is not scheduled.
        int tid = g_tick_tid.load(std::memory_order_relaxed);
        if (tid && now > 300 && stalls < 30 && (still == 4 || still == 10)) {
            char st;
            uint64_t cpu, runq;
            TaskState(tid, &st, &cpu, &runq);
            std::vector<Registered> threads;
            {
                std::lock_guard<std::mutex> lock(g_mutex);
                threads = g_threads;
            }
            if (still == 4) {
                ++stalls;
                st0 = st, cpu0 = cpu, runq0 = runq;
                others0.clear();
                for (const Registered& r : threads) {
                    char ost;
                    uint64_t oc, orq;
                    TaskState(r.tid, &ost, &oc, &orq);
                    others0.push_back({r.tid, oc});
                }
            } else {
                // The thread the game waits for (PhysX's simulation thread in a 2.7 s freeze on a Pixel 6): the guest
                // thread that ran most since 0.4 s, with its stack.
                int busiest = 0;
                uint64_t most = 0;
                for (const auto& [otid, oc0] : others0) {
                    if (otid == tid) continue;
                    char ost;
                    uint64_t oc, orq;
                    TaskState(otid, &ost, &oc, &orq);
                    if (oc > oc0 && oc - oc0 > most) most = oc - oc0, busiest = otid;
                }
                // the game's render thread (it calls Present): what the game thread waits for is often its progress
                if (int rt = int(g_render_tid.load(std::memory_order_relaxed)); rt && rt != tid && rt != busiest) {
                    char rst;
                    uint64_t rc, rrq;
                    TaskState(rt, &rst, &rc, &rrq);
                    Log("stall watch: render thread %d state %c", rt, rst);
                    static int waits_logged = 0;  // what the blocked threads wait on (is the render thread's event set?)
                    if (waits_logged++ < 20) LogWaits();
                    if (waits_logged <= 3) DumpDxvkThreads();
                    tgkill(getpid(), rt, SIGUSR2);
                    std::this_thread::sleep_for(std::chrono::milliseconds(20));
                }
                if (busiest) {
                    char bst;
                    uint64_t bc, brq;
                    TaskState(busiest, &bst, &bc, &brq);
                    Log("stall watch: busiest other guest thread %d state %c, cpu %llu ms since 0.4 s", busiest, bst,
                        (unsigned long long)(most / 1000000));
                    tgkill(getpid(), busiest, SIGUSR2);
                    std::this_thread::sleep_for(std::chrono::milliseconds(20));
                } else {
                    Log("stall watch: no other guest thread ran since 0.4 s");
                }
            }
            Log("stall watch: no frame for %d ms (frame %llu), game thread %d state %c%s, since 0.4 s: cpu %llu ms, "
                "run queue %llu ms", still * 100, (unsigned long long)now, tid, st, still == 4 ? "" : " (now)",
                (unsigned long long)((cpu - cpu0) / 1000000), (unsigned long long)((runq - runq0) / 1000000));
            tgkill(getpid(), tid, SIGUSR2);
        }
        if (still < seconds * 10 || reported) continue;
        reported = true;
        Log("watchdog: no frame for %d s (frame %llu), guest thread backtraces:", seconds, (unsigned long long)now);
        std::vector<Registered> threads;
        {
            std::lock_guard<std::mutex> lock(g_mutex);
            threads = g_threads;
        }
        for (const Registered& r : threads) {
            tgkill(getpid(), r.tid, SIGUSR2);  // by tid: a thread that has exited is just skipped (ESRCH)
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
        }
        // The GPU driver crashed (DXVK logs VK_ERROR_DEVICE_LOST; #70: Turnip on an Adreno 642L in one scene): the game
        // would wait for the GPU forever. Say so and end instead.
        if (DeviceLostInDxvkLog()) {
            StartupFailure("The GPU driver crashed in this scene (VK_ERROR_DEVICE_LOST), so the game cannot go on.\n\n"
                           "On Adreno: add turnip_debug = sysmem to mafia2re.ini (Android/data/com.mafia2re.game/files/), "
                           "or load another driver in the gear menu → System → GPU driver. Your progress is in the last save.");
        }
        // which object each blocked thread waits on (an event nobody sets, a semaphore at 0, a mutex's owner): #74
        LogWaits();
        DumpDxvkThreads();
    }
}

}  // namespace

void SetGameTickThread() {
    if (!g_tick_tid.load(std::memory_order_relaxed)) g_tick_tid.store(int(gettid()), std::memory_order_relaxed);
}

void RegisterGuestThread() {
    std::lock_guard<std::mutex> lock(g_mutex);
    g_threads.push_back({pthread_self(), int(gettid())});
}

void StartWatchdog(std::atomic<uint64_t>* frames) {
    if (!SettingInt("watchdog", 1)) return;
    g_frames = frames;
    struct sigaction sa {};
    sa.sa_handler = OnSignal;
    sa.sa_flags = SA_RESTART;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGUSR2, &sa, nullptr);
    int seconds = SettingInt("watchdog_seconds", 10);
    std::thread([seconds] { Run(seconds); }).detach();
}

}  // namespace native
