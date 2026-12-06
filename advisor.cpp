// advisor.cpp
// Process "advisor": learning, predictions and nurse messages (LOW priority 10).
//
// This is the "smart" part, and on purpose it is the LEAST trusted part:
//   - it runs at the lowest priority, so it can never delay control or safety
//   - it only READS the incubator state and prints advice; it cannot touch the heater
//   - if it crashes, nothing safety-related changes
// That is "mixed criticality": smart features and life-critical features live in
// separate QNX processes with separate priorities.
//
// Every 100 ms it:
//   - learns this incubator's heating/cooling behaviour (predictor.h)
//   - predicts if the baby will get too cold (early warning, battery countdown)
//   - turns alarms into clear English + Amharic instructions (messages.h)

#include <cerrno>
#include <cstdio>
#include <cstdlib>

#include <sys/dispatch.h>
#include <sys/neutrino.h>
#include <unistd.h>

#include "messages.h"
#include "predictor.h"
#include "protocol.h"
#include "qnx_util.h"
#include "safety.h"
#include "scenario.h"
#include "telemetry.h"

namespace {

constexpr double kColdAirC = 35.3;   // air below this -> baby's skin below ~35.5 C

// The latest nurse message and the latest event, also sent to the dashboard.
NurseMessage g_msg{"", ""};
constexpr int kEventRing = 6;
char         g_events[kEventRing][120] = {};
int          g_event_id = 0;   // id of the newest event

void say(double t, const NurseMessage& m) {
    std::printf("[NURSE]   %5.1fs EN: %s\n", t, m.en);
    std::printf("[NURSE]          AM: %s\n", m.am);
    g_msg = m;
}

// Ask the hardware to play a voice message (real ESP32 only; harmless in simulation).
void voice(int hw, Notice n) {
    HwRequest req{};
    req.type  = MSG_SET_NOTICE;
    req.alarm = static_cast<int32_t>(n);
    MsgSend(hw, &req, sizeof(req), nullptr, 0);
}

void event(const char* text) {
    ++g_event_id;
    std::snprintf(g_events[g_event_id % kEventRing], sizeof(g_events[0]), "%s", text);
}

// Last few events as JSON: [[id,"text"],...] (the dashboard skips ids it has seen).
void events_json(char* out, size_t n) {
    size_t used = 0;
    used += std::snprintf(out + used, n - used, "[");
    int first = g_event_id - kEventRing + 1;
    if (first < 1) first = 1;
    for (int id = first; id <= g_event_id && used < n; ++id) {
        used += std::snprintf(out + used, n - used, "%s[%d,\"%s\"]",
                              id == first ? "" : ",", id, g_events[id % kEventRing]);
    }
    if (used < n) std::snprintf(out + used, n - used, "]");
}

} // namespace

int run_advisor(Fault /*fault*/, double start_s) {
    set_realtime_priority(kPrioAdvisor, "ADVISOR");

    int hw = -1;
    for (int i = 0; i < 50 && hw == -1; ++i) {
        hw = name_open(kHwName, 0);
        if (hw == -1) usleep(100 * 1000);
    }
    if (hw == -1) {
        std::printf("[ADVISOR] could not connect to %s\n", kHwName);
        return EXIT_FAILURE;
    }
    int chid = ChannelCreate(0);
    timer_t timer;
    int timer_coid;
    if (chid == -1 || !start_periodic_pulse(chid, PULSE_TICK, kPrioAdvisor, kPeriodNs, &timer, &timer_coid)) {
        std::perror("[ADVISOR] timer setup");
        return EXIT_FAILURE;
    }
    std::printf("[ADVISOR] learning + nurse messages running at low priority\n");

    Telemetry tele;
    tele.open_default();
    int  last_port = 0, last_air_mode = 0;
    bool kangaroo_event = false;

    HeatLearner learner;
    // We learn from 5-second windows of incubator time. In simulation one 100 ms
    // cycle IS 5 s; on real hardware we average 50 cycles, which also smooths out
    // the sensors' 0.125 C steps.
    constexpr double kLearnDt = 5.0;
    bool   have_window = false;
    double win_start_sim = 0.0, win_start_air = 0.0, win_heat_sum = 0.0;
    int    win_n = 0;
    int    last_alarm = -1;
    int    last_mains = 1;
    bool   early_active = false, kangaroo_sent = false, learned_reported = false;
    long   tick = 0;

    for (;;) {
        _pulse pulse;
        if (MsgReceivePulse(chid, &pulse, sizeof(pulse), nullptr) == -1) {
            if (errno == EINTR) continue;
            break;
        }
        if (pulse.code != PULSE_TICK) continue;
        ++tick;
        double t = now_s() - start_s;

        HwRequest req{};
        req.type = MSG_READ_STATE;
        HwState st{};
        if (MsgSend(hw, &req, sizeof(req), &st, sizeof(st)) == -1) break;

        // ---- learn from 5-second windows ----
        learner.room_c = st.room_c;
        if (!st.sensors_ok) {
            have_window = false;                       // never learn from stale data
        } else if (!have_window) {
            have_window = true;
            win_start_sim = st.sim_time_s; win_start_air = st.air_c;
            win_heat_sum = 0.0; win_n = 0;
        } else {
            win_heat_sum += st.heater_actual;
            ++win_n;
            double span = st.sim_time_s - win_start_sim;
            if (span >= kLearnDt - 1e-6) {
                if (span < 1.5 * kLearnDt && win_n > 0)   // skip gaps
                    learner.observe(win_start_air, win_heat_sum / win_n, st.air_c);
                win_start_sim = st.sim_time_s; win_start_air = st.air_c;
                win_heat_sum = 0.0; win_n = 0;
            }
        }

        if (learner.ready() && !learned_reported && t > 5.0) {
            learned_reported = true;
            std::printf("[ADVISOR] %5.1fs learned this incubator: with the heater off it would lose "
                        "63%% of its warmth in %.0f min\n",
                        t, learner.cooling_time_constant_s(kLearnDt) / 60.0);
            event("Advisor learned this incubator's heat loss");
        }

        // ---- alarm -> nurse message ----
        if (st.alarm != last_alarm) {
            Alarm a = static_cast<Alarm>(st.alarm);
            say(t, message_for(a));
            switch (a) {
                case Alarm::ControllerFault:     event("Controller crashed: safety cut heater power"); break;
                case Alarm::ControllerRecovered: event("Controller restarted and verified: heater back on"); break;
                case Alarm::OverTempTrip:        event("OVERHEATING: heater cut off (latched)"); break;
                case Alarm::HighTemp:            event("High temperature warning"); break;
                case Alarm::SensorFault:         event("Sensor data lost: safety cut heater power"); break;
                case Alarm::LowTemp:             event("Low temperature warning"); break;
                case Alarm::None:
                    if (last_alarm == static_cast<int>(Alarm::WarmingUp)) event("Warm-up complete: baby at target");
                    break;
                default: break;
            }
            last_alarm = st.alarm;
        }
        if (st.port_open != last_port) {
            event(st.port_open ? "Nurse opened the hand port" : "Hand port closed");
            last_port = st.port_open;
        }
        if (st.air_mode != last_air_mode) {
            event(st.air_mode ? "Skin probe detached: switched to safe air mode"
                              : "Skin probe re-attached: back to skin mode");
            last_air_mode = st.air_mode;
        }

        // ---- power cut / restored ----
        if (st.mains_on != last_mains) {
            Notice n = st.mains_on ? Notice::MainsRestored : Notice::MainsLost;
            say(t, message_for(n));
            voice(hw, n);
            event(st.mains_on ? "Mains power restored" : "POWER CUT: running on battery");
            if (st.mains_on) kangaroo_sent = false;   // a later power cut can warn again
            last_mains = st.mains_on;
        }

        // ---- predictions ----
        bool warm = static_cast<Alarm>(st.alarm) != Alarm::WarmingUp;
        double assume_heater = st.mains_on ? 1.0 : st.battery_heater_limit; // best case
        double energy        = st.mains_on ? 1e9 : st.battery_wh;
        Prediction p = predict(learner, st.air_c, assume_heater, energy, st.heater_max_w,
                               kColdAirC, kLearnDt, 3 * 3600);

        if (st.mains_on) {
            bool risk = warm && p.valid && st.air_c > kColdAirC &&
                        p.minutes_to_cold >= 0 && p.minutes_to_cold < 30;
            if (risk && !early_active) {
                early_active = true;
                std::printf("[ADVISOR] %5.1fs prediction: even at full heat the baby gets too cold in ~%.0f min\n",
                            t, p.minutes_to_cold);
                say(t, message_for(Notice::EarlyWarningCold));
                voice(hw, Notice::EarlyWarningCold);
                event("Early warning: even full heat can't keep up");
            } else if (!risk && early_active && (!p.valid || p.minutes_to_cold < 0)) {
                early_active = false;
            }
        } else if (p.valid && tick % Timeline::kTicksPerSecond == 0) {
            if (p.minutes_to_cold >= 0) {
                std::printf("[ADVISOR] %5.1fs battery %3.0f%% | heating left %4.1f min | baby too cold in %4.1f min\n",
                            t, st.battery_pct, p.battery_minutes < 0 ? 0.0 : p.battery_minutes, p.minutes_to_cold);
            } else {
                std::printf("[ADVISOR] %5.1fs battery %3.0f%% | heating left %4.1f min | baby safe for 3+ hours\n",
                            t, st.battery_pct, p.battery_minutes < 0 ? 0.0 : p.battery_minutes);
            }
            if (!kangaroo_sent && p.minutes_to_cold >= 0 && p.minutes_to_cold < 10) {
                kangaroo_sent = true;
                say(t, message_for(Notice::KangarooCare));
                voice(hw, Notice::KangarooCare);
                if (!kangaroo_event) { kangaroo_event = true; event("Kangaroo care advised to the nurse"); }
            }
        }

        // ---- live data to the dashboard ----
        double tau_min = learner.ready()
                         ? learner.cooling_time_constant_s(kLearnDt) / 60.0 : -1.0;
        char evs[900];
        events_json(evs, sizeof(evs));
        char json[2400];
        int n = std::snprintf(json, sizeof(json),
            "{\"t\":%.2f,\"sim\":%.0f,\"air\":%.3f,\"skin\":%.3f,\"heater\":%.3f,"
            "\"power\":%d,\"air_mode\":%d,\"alarm\":%d,\"alarm_text\":\"%s\",\"mains\":%d,"
            "\"battery\":%.1f,\"port\":%d,\"stuck\":%d,\"to_cold\":%.1f,\"heat_left\":%.1f,"
            "\"tau_min\":%.1f,\"early\":%d,\"msg_en\":\"%s\",\"msg_am\":\"%s\","
            "\"real\":%d,\"sensors_ok\":%d,\"offset\":%.1f,\"events\":%s}",
            t, st.sim_time_s, st.air_c, st.probe_c, st.heater_actual,
            st.power_allowed, st.air_mode, st.alarm, to_string(static_cast<Alarm>(st.alarm)), st.mains_on,
            st.battery_pct, st.port_open, st.heater_stuck,
            p.valid ? p.minutes_to_cold : -1.0, p.valid ? p.battery_minutes : -1.0,
            tau_min, early_active ? 1 : 0, g_msg.en, g_msg.am,
            st.real_hw, st.sensors_ok, st.temp_offset_c, evs);
        if (n > 0 && n < static_cast<int>(sizeof(json))) tele.send(json, static_cast<size_t>(n));
    }

    timer_delete(timer);
    ConnectDetach(timer_coid);
    ChannelDestroy(chid);
    name_close(hw);
    return EXIT_SUCCESS;
}
