// qnx_util.h
// Small helpers so the three processes don't repeat the same QNX setup code.

#pragma once
#include <cstdio>
#include <cstring>
#include <ctime>

#include <pthread.h>
#include <sched.h>
#include <unistd.h>
#include <sys/neutrino.h>
#include <sys/siginfo.h>

// Seconds on a clock that never jumps (shared by all processes on this machine).
inline double now_s() {
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<double>(ts.tv_sec) + static_cast<double>(ts.tv_nsec) * 1e-9;
}

// Run the calling thread at a fixed real-time priority (FIFO scheduling).
inline void set_realtime_priority(int prio, const char* who) {
    sched_param sp;
    std::memset(&sp, 0, sizeof(sp));
    sp.sched_priority = prio;
    int rc = pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp);
    if (rc != 0) {
        std::printf("[%s] warning: could not set priority %d (%s)\n", who, prio, std::strerror(rc));
    }
}

// Make the kernel send a pulse with `code` to channel `chid` every `period_ns`.
// Returns false on error. The caller keeps timer/coid to clean up later.
inline bool start_periodic_pulse(int chid, int code, int prio, long period_ns,
                                 timer_t* out_timer, int* out_coid) {
    int coid = ConnectAttach(0, 0, chid, _NTO_SIDE_CHANNEL, 0);
    if (coid == -1) { std::perror("ConnectAttach"); return false; }

    sigevent ev;
    SIGEV_PULSE_INIT(&ev, coid, prio, code, 0);

    timer_t t;
    if (timer_create(CLOCK_MONOTONIC, &ev, &t) == -1) {
        std::perror("timer_create");
        ConnectDetach(coid);
        return false;
    }
    itimerspec its;
    std::memset(&its, 0, sizeof(its));
    its.it_value.tv_nsec    = period_ns;
    its.it_interval.tv_nsec = period_ns;
    if (timer_settime(t, 0, &its, nullptr) == -1) {
        std::perror("timer_settime");
        timer_delete(t);
        ConnectDetach(coid);
        return false;
    }
    *out_timer = t;
    *out_coid  = coid;
    return true;
}
