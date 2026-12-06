// safety_monitor.cpp
// Process "safety": the independent safety monitor
// (server "incubator_safety", highest priority 25).
//
// It does NOT trust the controller. Every 100 ms it:
//   - reads BOTH sensors itself from the hardware (MsgSend to "incubator_hw")
//   - checks the controller's heartbeat pulses
//   - runs the safety rules (safety.h)
//   - tells the hardware: heater power allowed?, air mode?, which alarm (MSG_SET_SAFETY)
//
// How it notices a broken controller:
//   CRASH  -> the QNX kernel sends us a _PULSE_CODE_DISCONNECT pulse the moment the
//             dead process's connection is torn down. Detected in milliseconds.
//   FREEZE -> no heartbeat for 500 ms. We then KILL the frozen process (we know its
//             pid from the heartbeat), so the supervisor can restart a fresh one.
// After a restart, the heater stays off until the new controller has sent
// 10 heartbeats in a row (1 s) and the temperature is safe.

#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstdlib>

#include <sys/dispatch.h>
#include <sys/neutrino.h>
#include <sys/iomsg.h>

#include "protocol.h"
#include "qnx_util.h"
#include "safety.h"
#include "scenario.h"

namespace {

union SafetyRecvBuf {
    struct _pulse pulse;
    uint16_t      type;
    char          raw[256];
};

constexpr double kHeartbeatTimeoutS = 0.5;
constexpr double kStartupGraceS     = 3.0;
constexpr int    kBeatsToVerify     = 10;

} // namespace

int run_safety(Fault /*fault*/, double start_s) {
    set_realtime_priority(kPrioSafety, "SAFETY");

    name_attach_t* attach = name_attach(nullptr, kSafetyName, 0);
    if (attach == nullptr) {
        std::perror("[SAFETY] name_attach");
        return EXIT_FAILURE;
    }
    int hw = -1;
    for (int i = 0; i < 50 && hw == -1; ++i) {
        hw = name_open(kHwName, 0);
        if (hw == -1) usleep(100 * 1000);
    }
    if (hw == -1) {
        std::printf("[SAFETY]  could not connect to %s\n", kHwName);
        return EXIT_FAILURE;
    }
    timer_t timer;
    int timer_coid;
    if (!start_periodic_pulse(attach->chid, PULSE_TICK, kPrioSafety, kPeriodNs, &timer, &timer_coid)) {
        return EXIT_FAILURE;
    }

    std::printf("[SAFETY]  monitor running at top priority (server \"%s\")\n", kSafetyName);

    SafetyMonitor monitor;
    Alarm  prev_alarm     = Alarm::WarmingUp;
    bool   prev_air_mode  = false;
    bool   seen_heartbeat = false;
    bool   ctrl_connected = false;
    double last_heartbeat = now_s();
    int    ctrl_scoid     = -1;
    int    ctrl_pid       = -1;
    int    beats_since_connect = 0;
    bool   kill_sent      = false;
    int    seen_nurse_resets = -1;   // physical nurse button (real hardware)
    const double monitor_start = now_s();

    for (;;) {
        SafetyRecvBuf msg;
        int rcvid = MsgReceive(attach->chid, &msg, sizeof(msg), nullptr);
        if (rcvid == -1) {
            if (errno == EINTR) continue;
            std::perror("[SAFETY] MsgReceive");
            break;
        }

        if (rcvid != 0) { // ---- messages ----
            if (msg.type == _IO_CONNECT) {
                MsgReply(rcvid, EOK, nullptr, 0);
            } else if (msg.type == MSG_NURSE_RESET) {
                monitor.nurse_reset();
                std::printf("[SAFETY]  nurse reset received\n");
                MsgReply(rcvid, EOK, nullptr, 0);
            } else {
                MsgError(rcvid, ENOSYS);
            }
            continue;
        }

        double t = now_s() - start_s;

        switch (msg.pulse.code) {
            case PULSE_HEARTBEAT:
                if (!ctrl_connected || msg.pulse.scoid != ctrl_scoid) {
                    // a (new) controller just started talking to us
                    ctrl_connected = true;
                    ctrl_scoid = msg.pulse.scoid;
                    beats_since_connect = 0;
                    kill_sent = false;
                }
                seen_heartbeat = true;
                last_heartbeat = now_s();
                ctrl_pid = msg.pulse.value.sival_int;
                ++beats_since_connect;
                continue;

            case _PULSE_CODE_DISCONNECT:
                ConnectDetach(msg.pulse.scoid);
                if (ctrl_connected && msg.pulse.scoid == ctrl_scoid) {
                    ctrl_connected = false;
                    std::printf("[SAFETY]  %5.1fs kernel says: controller process is GONE (disconnect pulse)\n", t);
                }
                break; // fall through to evaluate immediately

            case PULSE_TICK:
                break;

            default:
                continue;
        }

        // ---- is the controller healthy? ----
        bool alive;
        if (!seen_heartbeat) {
            alive = (now_s() - monitor_start) < kStartupGraceS;
        } else {
            alive = ctrl_connected && (now_s() - last_heartbeat) < kHeartbeatTimeoutS;
        }
        // Frozen but still running: kill it so the supervisor can restart it.
        if (seen_heartbeat && ctrl_connected && !alive && !kill_sent && ctrl_pid > 0) {
            std::printf("[SAFETY]  %5.1fs no heartbeat for %.0f ms: killing frozen controller (pid %d)\n",
                        t, kHeartbeatTimeoutS * 1000.0, ctrl_pid);
            kill(ctrl_pid, SIGKILL);
            kill_sent = true;
        }
        bool verified = alive && beats_since_connect >= kBeatsToVerify;

        // ---- read the sensors ourselves ----
        HwRequest req{};
        req.type = MSG_READ_STATE;
        HwState st{};
        if (MsgSend(hw, &req, sizeof(req), &st, sizeof(st)) == -1) {
            std::perror("[SAFETY] read state");
            continue;
        }

        // physical nurse RESET button (counted by the hw process)
        if (seen_nurse_resets >= 0 && st.nurse_resets > seen_nurse_resets) {
            monitor.nurse_reset();
            std::printf("[SAFETY]  %5.1fs nurse reset button pressed\n", t);
        }
        seen_nurse_resets = st.nurse_resets;

        SafetyOutputs out = monitor.check(SafetyInputs{st.air_c, st.probe_c, alive, verified,
                                                       st.sensors_ok != 0});

        // ---- tell the hardware ----
        req = HwRequest{};
        req.type          = MSG_SET_SAFETY;
        req.power_allowed = out.heater_allowed ? 1 : 0;
        req.air_mode      = out.air_mode ? 1 : 0;
        req.alarm         = static_cast<int32_t>(out.alarm);
        MsgSend(hw, &req, sizeof(req), nullptr, 0);

        if (out.alarm != prev_alarm) {
            if (out.alarm == Alarm::SensorFault) {
                std::printf("[SAFETY]  %5.1fs >>> HEATER POWER CUT: no trustworthy sensor data\n", t);
            } else if (out.alarm == Alarm::ControllerFault || out.alarm == Alarm::OverTempTrip) {
                std::printf("[SAFETY]  %5.1fs >>> HEATER POWER CUT: %s\n", t, monitor.trip_reason);
            } else if (out.alarm == Alarm::ControllerRecovered) {
                std::printf("[SAFETY]  %5.1fs new controller verified (%d healthy heartbeats): heater power restored\n",
                            t, beats_since_connect);
            }
            prev_alarm = out.alarm;
        }
        if (out.air_mode != prev_air_mode) {
            std::printf("[SAFETY]  %5.1fs %s\n", t, out.air_mode
                        ? "skin probe reads far colder than the air: probe DETACHED, forcing air mode"
                        : "skin probe readings plausible again: back to skin mode");
            prev_air_mode = out.air_mode;
        }
    }

    timer_delete(timer);
    ConnectDetach(timer_coid);
    name_close(hw);
    name_detach(attach, 0);
    return EXIT_SUCCESS;
}
