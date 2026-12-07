// guardian.cpp  -  a fail-safe actuator guard on QNX OS 8.0
//
// One program, three roles (chosen by argv[1]):
//   guardian  : owns the "heater relay". Highest priority. Trusts nobody.
//   worker    : the controller. Sends heater commands + a heartbeat every 100 ms.
//   (no args) : supervisor. Starts the guardian and the worker, restarts the
//               worker whenever it dies.
//
// Try:   ./guardian            (worker crashes after 5 s)
//        ./guardian hang       (worker freezes after 5 s)

#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>

#include <pthread.h>
#include <sched.h>
#include <spawn.h>
#include <unistd.h>
#include <sys/dispatch.h>
#include <sys/iomsg.h>
#include <sys/neutrino.h>
#include <sys/siginfo.h>
#include <sys/wait.h>

extern char** environ;

// ------------------------------------------------------------------ shared
constexpr const char* kGuardianName = "demo_guardian";  // name_attach() name
constexpr int  kPrioGuardian   = 25;                     // SCHED_FIFO priorities
constexpr int  kPrioWorker     = 20;
constexpr long kPeriodNs       = 100 * 1000 * 1000;      // 100 ms
constexpr int  PULSE_TICK      = _PULSE_CODE_MINAVAIL;   // our own pulse codes
constexpr int  PULSE_HEARTBEAT = _PULSE_CODE_MINAVAIL + 1;
constexpr uint16_t MSG_SET_HEATER = _IO_MAX + 1;         // our own message type

struct HeaterRequest {   // worker -> guardian
    uint16_t type;       // MSG_SET_HEATER
    uint16_t pad;
    int32_t  percent;    // 0..100
};

struct HeaterReply {     // guardian -> worker
    int32_t applied;     // what the relay really got (0 if the guardian said no)
};

static double now_s() {
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec * 1e-9;
}

static void set_priority(int prio) {
    sched_param sp{};
    sp.sched_priority = prio;
    pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp);
}

// Ask the kernel to send us a pulse every period_ns: a drift-free 100 ms loop.
static bool start_ticker(int chid, int prio) {
    int coid = ConnectAttach(0, 0, chid, _NTO_SIDE_CHANNEL, 0);
    if (coid == -1) return false;
    sigevent ev;
    SIGEV_PULSE_INIT(&ev, coid, prio, PULSE_TICK, 0);
    timer_t timer;
    if (timer_create(CLOCK_MONOTONIC, &ev, &timer) == -1) return false;
    itimerspec its{};
    its.it_value.tv_nsec = kPeriodNs;
    its.it_interval.tv_nsec = kPeriodNs;
    return timer_settime(timer, 0, &its, nullptr) == 0;
}

// ------------------------------------------------------------------ guardian
static int run_guardian() {
    set_priority(kPrioGuardian);
    name_attach_t* att = name_attach(nullptr, kGuardianName, 0);
    if (!att) { perror("name_attach"); return 1; }
    if (!start_ticker(att->chid, kPrioGuardian)) { perror("timer"); return 1; }

    union {
        struct _pulse pulse;
        uint16_t type;
        HeaterRequest req;
    } msg;

    int    worker_scoid = -1;     // which connection the current worker uses
    pid_t  worker_pid   = -1;
    int    beats        = 0;      // heartbeats since that worker connected
    double last_beat    = 0.0;
    bool   allowed      = false;  // may the heater be on?
    int    relay        = 0;      // the "hardware" output, in percent
    const double t0 = now_s();

    printf("[GUARD]  running at priority %d, heater relay OFF\n", kPrioGuardian);

    for (;;) {
        int rcvid = MsgReceive(att->chid, &msg, sizeof(msg), nullptr);
        if (rcvid == -1) { if (errno == EINTR) continue; break; }
        double t = now_s() - t0;

        if (rcvid > 0) {                                      // ---- a message
            if (msg.type == _IO_CONNECT) {                    // name_open() handshake
                MsgReply(rcvid, EOK, nullptr, 0);
            } else if (msg.type == MSG_SET_HEATER) {
                HeaterReply rep{};
                rep.applied = allowed ? msg.req.percent : 0;  // the guardian has the last word
                relay = rep.applied;
                MsgReply(rcvid, EOK, &rep, sizeof(rep));
            } else {
                MsgError(rcvid, ENOSYS);
            }
            continue;
        }

        switch (msg.pulse.code) {                             // ---- a pulse
        case PULSE_HEARTBEAT:
            if (msg.pulse.scoid != worker_scoid) {            // a new worker
                worker_scoid = msg.pulse.scoid;
                beats = 0;
            }
            worker_pid = msg.pulse.value.sival_int;           // the worker sends its pid
            last_beat = now_s();
            if (++beats == 10 && !allowed) {
                allowed = true;
                printf("[GUARD]  %5.1fs worker pid %d verified (10 beats): heater ALLOWED\n", t, worker_pid);
            }
            break;

        case _PULSE_CODE_DISCONNECT:                          // the kernel: a client died
            ConnectDetach(msg.pulse.scoid);
            if (msg.pulse.scoid == worker_scoid) {
                printf("[GUARD]  %5.1fs kernel: worker is GONE -> heater relay OFF (was %d%%)\n", t, relay);
                worker_scoid = -1;
                allowed = false;
                relay = 0;
            }
            break;

        case PULSE_TICK:                                      // every 100 ms
            if (allowed && now_s() - last_beat > 0.5) {       // alive but silent: frozen
                printf("[GUARD]  %5.1fs no heartbeat for 500 ms -> heater relay OFF (was %d%%), killing pid %d\n",
                       t, relay, worker_pid);
                allowed = false;
                relay = 0;
                kill(worker_pid, SIGKILL);                    // let the supervisor restart it
            }
            break;
        }
    }
    return 0;
}

// ------------------------------------------------------------------ worker
static int run_worker(const char* fault) {
    set_priority(kPrioWorker);
    int coid = -1;
    for (int i = 0; i < 50 && coid == -1; ++i) {              // wait for the guardian
        coid = name_open(kGuardianName, 0);
        if (coid == -1) usleep(100 * 1000);
    }
    if (coid == -1) { perror("name_open"); return 1; }

    int chid = ChannelCreate(0);
    if (chid == -1 || !start_ticker(chid, kPrioWorker)) { perror("timer"); return 1; }

    printf("[WORKER] pid %d started (fault: %s)\n", getpid(), fault);
    const double t0 = now_s();
    for (int tick = 0;; ++tick) {
        struct _pulse p;
        if (MsgReceivePulse(chid, &p, sizeof(p), nullptr) == -1) continue;

        double t = now_s() - t0;
        if (t > 5.0 && strcmp(fault, "crash") == 0) {
            printf("[WORKER] simulated bug: crashing now\n");
            fflush(stdout);
            abort();
        }
        if (t > 5.0 && strcmp(fault, "hang") == 0) {
            printf("[WORKER] simulated bug: stuck in a loop\n");
            fflush(stdout);
            for (;;) pause();
        }

        HeaterRequest req{MSG_SET_HEATER, 0, 60};             // pretend control: 60 %
        HeaterReply rep{};
        MsgSend(coid, &req, sizeof(req), &rep, sizeof(rep));
        MsgSendPulse(coid, kPrioWorker, PULSE_HEARTBEAT, getpid());
        if (tick % 10 == 0) printf("[WORKER] %4.1fs heater asked 60%%, got %d%%\n", t, rep.applied);
    }
}

// ------------------------------------------------------------------ supervisor
static pid_t spawn_role(const char* self, const char* role, const char* fault) {
    char* argv[] = {const_cast<char*>(self), const_cast<char*>(role), const_cast<char*>(fault), nullptr};
    pid_t pid;
    if (posix_spawn(&pid, self, nullptr, nullptr, argv, environ) != 0) return -1;
    return pid;
}

int main(int argc, char** argv) {
    setvbuf(stdout, nullptr, _IOLBF, 0);
    if (argc >= 2 && strcmp(argv[1], "guardian") == 0) return run_guardian();
    if (argc >= 2 && strcmp(argv[1], "worker") == 0)   return run_worker(argc >= 3 ? argv[2] : "none");

    const char* fault = (argc >= 2) ? argv[1] : "crash";      // "crash", "hang" or "none"
    pid_t guardian = spawn_role(argv[0], "guardian", "none");
    usleep(300 * 1000);                                       // let it attach its name
    pid_t worker = spawn_role(argv[0], "worker", fault);
    printf("[SUPER]  guardian pid %d, worker pid %d\n", guardian, worker);

    const double t0 = now_s();
    while (now_s() - t0 < 15.0) {
        int status;
        if (waitpid(worker, &status, WNOHANG) == worker) {    // the worker died
            printf("[SUPER]  worker exited -> starting a fresh one\n");
            worker = spawn_role(argv[0], "worker", "none");   // the fresh copy has no bug
        }
        usleep(20 * 1000);
    }
    kill(worker, SIGTERM);
    kill(guardian, SIGTERM);
    printf("[SUPER]  demo finished\n");
    return 0;
}
