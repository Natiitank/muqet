// controller.cpp
// Process "ctrl": the temperature controller (priority 20).
//
// Every 100 ms (QNX timer pulse):
//   1. read skin probe + air temperature from the hardware   (MsgSend)
//   2. decide the heater level (cascade control, controller_logic.h)
//   3. send it to the hardware                                (MsgSend)
//   4. heartbeat pulse to the safety monitor, carrying our pid (MsgSendPulse)
//
// For the demo it can fail on purpose at Timeline::kFaultAt:
//   crash -> the process dies (abort)
//   hang  -> the process stays alive but freezes (no more heartbeats)
// When the supervisor restarts it, it is started with fault "none".

#include <cerrno>
#include <cstdio>
#include <cstdlib>

#include <sys/dispatch.h>
#include <sys/neutrino.h>
#include <unistd.h>

#include "controller_logic.h"
#include "protocol.h"
#include "qnx_util.h"
#include "scenario.h"

namespace {

int open_server(const char* name) {
    for (int i = 0; i < 50; ++i) {
        int coid = name_open(name, 0);
        if (coid != -1) return coid;
        usleep(100 * 1000);
    }
    return -1;
}

} // namespace

int run_controller(Fault fault, double start_s) {
    set_realtime_priority(kPrioCtrl, "CTRL");

    int hw     = open_server(kHwName);
    int safety = open_server(kSafetyName);
    if (hw == -1 || safety == -1) {
        std::printf("[CTRL]    could not connect to %s\n", hw == -1 ? kHwName : kSafetyName);
        return EXIT_FAILURE;
    }

    int chid = ChannelCreate(0);
    timer_t timer;
    int timer_coid;
    if (chid == -1 || !start_periodic_pulse(chid, PULSE_TICK, kPrioCtrl, kPeriodNs, &timer, &timer_coid)) {
        std::perror("[CTRL] timer setup");
        return EXIT_FAILURE;
    }

    std::printf("[CTRL]    controller running (pid %d), skin target 36.5 C\n", getpid());

    ControllerLogic logic;
    bool can_fail = (fault == Fault::ControllerCrash || fault == Fault::ControllerHang);  // scripted demo only
    bool last_air_mode = false;
    int  seen_crash_requests = -1;  // real hardware: long-press of the button = demo bug

    for (;;) {
        _pulse pulse;
        if (MsgReceivePulse(chid, &pulse, sizeof(pulse), nullptr) == -1) {
            if (errno == EINTR) continue;
            std::perror("[CTRL] MsgReceivePulse");
            break;
        }
        if (pulse.code != PULSE_TICK) continue;

        double t = now_s() - start_s;
        if (can_fail && t >= Timeline::kFaultAt) {
            if (fault == Fault::ControllerCrash) {
                std::printf("[CTRL]    %5.1fs !!! software bug: controller process crashes\n", t);
                std::fflush(stdout);
                std::abort();
            }
            std::printf("[CTRL]    %5.1fs !!! software bug: controller freezes (process still alive)\n", t);
            std::fflush(stdout);
            for (;;) pause();
        }

        HwRequest req{};
        req.type = MSG_READ_STATE;
        HwState st{};
        if (MsgSend(hw, &req, sizeof(req), &st, sizeof(st)) == -1) {
            std::perror("[CTRL] read state");
            break;
        }

        // Demo on real hardware: holding the button "injects a software bug".
        // Only requests made AFTER this controller started count, so a fresh
        // controller started by the supervisor does not crash again.
        if (seen_crash_requests < 0) seen_crash_requests = st.crash_requests;
        if (st.crash_requests > seen_crash_requests) {
            std::printf("[CTRL]    %5.1fs !!! software bug (button demo): controller process crashes\n", t);
            std::fflush(stdout);
            std::abort();
        }

        bool air_mode = st.air_mode != 0;
        if (air_mode != last_air_mode) {
            std::printf("[CTRL]    %5.1fs switching to %s control\n", t,
                        air_mode ? "AIR (skin probe not trusted)" : "SKIN");
            last_air_mode = air_mode;
        }

        double dt = st.dt_s > 0.0 ? st.dt_s : Timeline::kSimSecondsPerTick;
        double cmd = logic.update(st.probe_c, st.air_c, air_mode, dt);

        req = HwRequest{};
        req.type  = MSG_SET_HEATER;
        req.value = cmd;
        if (MsgSend(hw, &req, sizeof(req), nullptr, 0) == -1) {
            std::perror("[CTRL] set heater");
            break;
        }

        MsgSendPulse(safety, kPrioCtrl, PULSE_HEARTBEAT, getpid());
    }

    timer_delete(timer);
    ConnectDetach(timer_coid);
    ChannelDestroy(chid);
    name_close(hw);
    name_close(safety);
    return EXIT_SUCCESS;
}
