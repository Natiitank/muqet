// incubator.cpp
// Entry point. One program file, several roles:
//
//   incubator                         -> supervisor + full demo (controller crash)
//   incubator crash|hang|stuck [sec]  -> supervisor with a chosen fault
//   incubator real [sec]              -> REAL ESP32 hardware, no script (default: runs until Ctrl+C)
//   incubator hw|safety|ctrl|advisor <fault> <start>  -> one role (started by the supervisor)
//
// The supervisor starts FOUR SEPARATE QNX PROCESSES from this same file:
//   hw      (prio 22) incubator hardware (simulated now, ESP32 later)
//   safety  (prio 25) independent safety monitor
//   ctrl    (prio 20) temperature controller
//   advisor (prio 10) learning + nurse messages
// Separate processes = separate protected memory. If the controller crashes,
// QNX's microkernel keeps everything else running, and the supervisor starts a
// fresh controller. Safety only gives heater power back once the new one is healthy.

#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include <spawn.h>
#include <sys/dispatch.h>
#include <sys/wait.h>
#include <unistd.h>

#include "protocol.h"
#include "qnx_util.h"
#include "scenario.h"

extern char** environ;

int run_hw(Fault fault, double start_s);
int run_safety(Fault fault, double start_s);
int run_controller(Fault fault, double start_s);
int run_advisor(Fault fault, double start_s);

namespace {

volatile sig_atomic_t g_stop = 0;
void on_stop_signal(int) { g_stop = 1; }

pid_t spawn_role(const char* self, const char* role, Fault fault, double start_s) {
    char start_buf[64];
    std::snprintf(start_buf, sizeof(start_buf), "%.6f", start_s);
    char* const args[] = {
        const_cast<char*>(self), const_cast<char*>(role),
        const_cast<char*>(fault_arg(fault)), start_buf, nullptr
    };
    pid_t pid = -1;
    int rc = (std::strchr(self, '/') != nullptr)
                 ? posix_spawn(&pid, self, nullptr, nullptr, args, environ)
                 : posix_spawnp(&pid, self, nullptr, nullptr, args, environ);
    if (rc != 0) {
        std::printf("[SUPERV]  could not start %s: %s\n", role, std::strerror(rc));
        return -1;
    }
    return pid;
}

bool wait_for_server(const char* name) {
    for (int i = 0; i < 50; ++i) {
        int coid = name_open(name, 0);
        if (coid != -1) { name_close(coid); return true; }
        usleep(100 * 1000);
    }
    return false;
}

const char* describe_status(int status, char* buf, size_t n) {
    if (WIFSIGNALED(status)) {
        int sig = WTERMSIG(status);
        std::snprintf(buf, n, "killed by signal %d%s", sig,
                      sig == SIGABRT ? " (SIGABRT: crashed)" :
                      sig == SIGKILL ? " (SIGKILL: stopped by safety monitor)" : "");
    } else if (WIFEXITED(status)) {
        std::snprintf(buf, n, "exited with code %d", WEXITSTATUS(status));
    } else {
        std::snprintf(buf, n, "stopped");
    }
    return buf;
}

int run_supervisor(const char* self, Fault fault, int run_seconds) {
    std::printf("=== Fail-safe neonatal incubator on QNX: 4 isolated processes ===\n");
    if (fault == Fault::RealHardware) {
        std::printf("skin target 36.5 C | 100 ms cycles | REAL ESP32 hardware, real time\n");
        std::printf("button: short press = nurse reset, hold 2 s = inject a controller bug | mains wire = power cut\n\n");
    } else {
        std::printf("skin target 36.5 C | 100 ms cycles | 1 real second = 50 simulated seconds\n");
        std::printf("demo: port open %.0fs, skin probe off %.0f-%.0fs, at %.0fs the %s, power cut %.0fs\n\n",
                    Timeline::kPortOpenAt, Timeline::kProbeOffAt, Timeline::kProbeOnAt,
                    Timeline::kFaultAt, fault_description(fault), Timeline::kMainsLostAt);
    }

    double start_s = now_s();

    pid_t hw = spawn_role(self, "hw", fault, start_s);
    if (hw == -1 || !wait_for_server(kHwName)) return EXIT_FAILURE;
    pid_t safety = spawn_role(self, "safety", fault, start_s);
    if (safety == -1 || !wait_for_server(kSafetyName)) return EXIT_FAILURE;
    pid_t advisor = spawn_role(self, "advisor", fault, start_s);
    pid_t ctrl = spawn_role(self, "ctrl", fault, start_s);
    if (ctrl == -1) return EXIT_FAILURE;

    std::printf("[SUPERV]  started hw %d, safety %d, advisor %d, ctrl %d\n", hw, safety, advisor, ctrl);

    struct Child { const char* role; pid_t pid; bool alive; };
    Child kids[] = { {"hw", hw, true}, {"safety", safety, true},
                     {"advisor", advisor, advisor != -1}, {"ctrl", ctrl, true} };
    int restarts = 0;

    // Ctrl+C / stop button: shut all four processes down cleanly
    std::signal(SIGINT, on_stop_signal);
    std::signal(SIGTERM, on_stop_signal);

    while (!g_stop && now_s() - start_s < run_seconds) {
        for (Child& k : kids) {
            if (!k.alive) continue;
            int status = 0;
            if (waitpid(k.pid, &status, WNOHANG) != k.pid) continue;

            char why[96];
            double t = now_s() - start_s;
            std::printf("[SUPERV]  %5.1fs %s process (pid %d) %s\n", t, k.role, k.pid,
                        describe_status(status, why, sizeof(why)));
            k.alive = false;

            if (std::strcmp(k.role, "ctrl") == 0) {
                pid_t fresh = spawn_role(self, "ctrl", Fault::None, start_s);
                if (fresh != -1) {
                    ++restarts;
                    std::printf("[SUPERV]  %5.1fs restarted controller as pid %d (restart #%d)\n",
                                now_s() - start_s, fresh, restarts);
                    k.pid = fresh;
                    k.alive = true;
                }
            }
        }
        usleep(20 * 1000);
    }

    std::printf("\n[SUPERV]  finished after %.0f s (%d controller restart%s), stopping processes\n",
                now_s() - start_s, restarts, restarts == 1 ? "" : "s");
    for (Child& k : kids) if (k.alive) kill(k.pid, SIGTERM);
    for (Child& k : kids) if (k.alive) { int st; waitpid(k.pid, &st, 0); }
    return EXIT_SUCCESS;
}

} // namespace

int main(int argc, char* argv[]) {
    std::setvbuf(stdout, nullptr, _IOLBF, 0);

    if (argc >= 4) {
        const char* role = argv[1];
        Fault  fault   = parse_fault(argv[2]);
        double start_s = std::atof(argv[3]);
        if (std::strcmp(role, "hw") == 0)      return run_hw(fault, start_s);
        if (std::strcmp(role, "safety") == 0)  return run_safety(fault, start_s);
        if (std::strcmp(role, "ctrl") == 0)    return run_controller(fault, start_s);
        if (std::strcmp(role, "advisor") == 0) return run_advisor(fault, start_s);
    }

    Fault fault = parse_fault(argc > 1 ? argv[1] : nullptr);
    if (fault == Fault::None) fault = Fault::ControllerCrash;
    int seconds = (fault == Fault::RealHardware) ? 24 * 3600 : Timeline::kRunSeconds;
    if (argc > 2) {
        int s = std::atoi(argv[2]);
        if (s > 0) seconds = s;
    }
    return run_supervisor(argv[0], fault, seconds);
}
