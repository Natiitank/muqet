// hw_sim.cpp
// Process "hw": the incubator hardware (server "incubator_hw", priority 22).
//
// Two modes, chosen by the launcher:
//   simulation (default): IncubatorPlant physics + the scripted demo events
//   real (`incubator real`): reads the real DS18B20 probes and drives the real
//        heater through the ESP32 (esp32_link.h). The other three processes do
//        not know or care which mode is running: that is the point of the design.
//
// Real-mode settings (environment variables, all optional):
//   MUQET_ESP_PORT     UDP port for the bridge            (default 5006)
//   MUQET_HEATER_W     heater power at 100%                (default 5 W, USB film)
//   MUQET_BATTERY_WH   size of the virtual backup battery  (default 0.15 Wh = a few demo minutes)
//   MUQET_TEMP_OFFSET  added to real readings so a small demo box can play the
//                      36.5 C incubator (default 0; shown on the dashboard)
//   MUQET_ROOM_C       room temperature                    (default 24)
//
// Messages it answers:
//   MSG_READ_STATE  -> reply with all sensor values and status
//   MSG_SET_HEATER  -> controller sets the heater level (0..1)
//   MSG_SET_SAFETY  -> safety monitor sets: heater power allowed, air mode, alarm
// Every 100 ms (timer pulse) it advances the physics and plays the demo events.
// Once per second it prints the incubator's "display".

#include <cerrno>
#include <cstdio>
#include <cstdlib>

#include <sys/dispatch.h>
#include <sys/neutrino.h>
#include <sys/iomsg.h>

#include "protocol.h"
#include "qnx_util.h"
#include "safety.h"
#include "scenario.h"
#include "thermal_model.h"
#include "esp32_link.h"

namespace {

union HwRecvBuf {
    struct _pulse pulse;
    uint16_t      type;
    HwRequest     req;
    char          raw[256];
};

double env_or(const char* name, double fallback) {
    const char* v = std::getenv(name);
    return (v != nullptr && *v != '\0') ? std::atof(v) : fallback;
}

} // namespace

int run_hw(Fault fault, double start_s) {
    set_realtime_priority(kPrioHw, "HW");

    name_attach_t* attach = name_attach(nullptr, kHwName, 0);
    if (attach == nullptr) {
        std::perror("[HW] name_attach");
        return EXIT_FAILURE;
    }
    timer_t timer;
    int timer_coid;
    if (!start_periodic_pulse(attach->chid, PULSE_TICK, kPrioHw, kPeriodNs, &timer, &timer_coid)) {
        name_detach(attach, 0);
        return EXIT_FAILURE;
    }

    const bool real = (fault == Fault::RealHardware);

    IncubatorPlant plant;
    Esp32Link esp;
    double temp_offset = 0.0;
    if (real) {
        plant.heater_max_w        = env_or("MUQET_HEATER_W", 5.0);
        plant.battery_capacity_wh = env_or("MUQET_BATTERY_WH", 0.15);
        temp_offset               = env_or("MUQET_TEMP_OFFSET", 0.0);
        plant.room_temp_c         = env_or("MUQET_ROOM_C", 24.0);
        int port = static_cast<int>(env_or("MUQET_ESP_PORT", 5006));
        if (!esp.open(port)) {
            timer_delete(timer);
            name_detach(attach, 0);
            return EXIT_FAILURE;
        }
        std::printf("[HW]      REAL HARDWARE mode: waiting for the ESP32 bridge on UDP port %d\n", port);
        std::printf("[HW]      heater %.1f W, virtual battery %.2f Wh, display offset %+.1f C\n",
                    plant.heater_max_w, plant.battery_capacity_wh, temp_offset);
    }
    plant.battery_wh = plant.battery_capacity_wh;

    HwState st{};
    st.power_allowed = 1;
    st.mains_on = 1;
    st.heater_max_w = plant.heater_max_w;
    st.battery_heater_limit = plant.battery_heater_limit;
    st.alarm = static_cast<int32_t>(Alarm::WarmingUp);
    st.dt_s = real ? 0.1 : Timeline::kSimSecondsPerTick;
    st.room_c = plant.room_temp_c + temp_offset;
    st.temp_offset_c = temp_offset;
    st.real_hw = real ? 1 : 0;
    st.sensors_ok = real ? 0 : 1;
    int  esp_prev_short = -1, esp_prev_long = -1;
    bool esp_was_ok = false;
    long tick = 0;
    bool printed_port = false, printed_probe_off = false, printed_probe_on = false;
    bool printed_mains = false, printed_stuck = false;

    auto refresh = [&]() {
        st.air_c         = plant.air_c;
        st.probe_c       = plant.probe_c;
        st.heater_actual = plant.heater_actual;
        st.battery_wh    = plant.battery_wh;
        st.battery_pct   = plant.battery_percent();
        st.mains_on      = plant.mains_on ? 1 : 0;
        st.port_open     = plant.port_open ? 1 : 0;
    };
    if (!real) refresh();

    std::printf("[HW]      incubator ready (server \"%s\")\n", kHwName);

    for (;;) {
        HwRecvBuf msg;
        int rcvid = MsgReceive(attach->chid, &msg, sizeof(msg), nullptr);
        if (rcvid == -1) {
            if (errno == EINTR) continue;
            std::perror("[HW] MsgReceive");
            break;
        }

        if (rcvid == 0) { // ---- pulse ----
            if (msg.pulse.code == _PULSE_CODE_DISCONNECT) {
                ConnectDetach(msg.pulse.scoid);
            } else if (msg.pulse.code == PULSE_TICK && real) {
                // ================= REAL HARDWARE =================
                double now = now_s();
                double t = now - start_s;
                esp.poll(now);
                const Esp32Reading& r = esp.last;
                bool fresh  = esp.last_rx_s > 0.0 && (now - esp.last_rx_s) < 1.0;
                bool air_ok = r.air_c > -100.0;
                bool skin_ok = r.skin_c > -100.0;
                st.sensors_ok = (fresh && air_ok) ? 1 : 0;
                if (fresh && air_ok)  st.air_c = r.air_c + temp_offset;
                // a missing skin probe reads like one lying in room air -> "probe detached"
                if (fresh) st.probe_c = skin_ok ? r.skin_c + temp_offset : st.room_c;
                if (fresh) plant.mains_on = (r.mains != 0);

                // button presses: the ESP32 counts them; we turn them into our own counters
                // (an ESP32 reboot resets its counts to 0, which must not look like a press)
                if (fresh) {
                    if (esp_prev_short >= 0 && r.short_presses > esp_prev_short) {
                        st.nurse_resets += r.short_presses - esp_prev_short;
                        std::printf("[WORLD]   %5.1fs nurse pressed the RESET button\n", t);
                    }
                    if (esp_prev_long >= 0 && r.long_presses > esp_prev_long) {
                        st.crash_requests += r.long_presses - esp_prev_long;
                        std::printf("[WORLD]   %5.1fs button held: injecting a controller software bug (demo)\n", t);
                    }
                    esp_prev_short = r.short_presses;
                    esp_prev_long  = r.long_presses;
                }
                if (st.sensors_ok != (esp_was_ok ? 1 : 0)) {
                    std::printf("[HW]      %5.1fs ESP32 %s\n", t, st.sensors_ok
                                ? "connected: real sensor data flowing"
                                : "sensor data LOST (cable / bridge / probe): safety will cut the heater");
                    esp_was_ok = st.sensors_ok != 0;
                }

                // heater: safety gate, then the virtual battery
                double u = st.power_allowed ? st.heater_cmd : 0.0;
                if (!plant.mains_on) {
                    if (plant.battery_wh <= 0.0) u = 0.0;
                    else if (u > plant.battery_heater_limit) u = plant.battery_heater_limit;
                    plant.battery_wh -= u * plant.heater_max_w * st.dt_s / 3600.0;
                    if (plant.battery_wh < 0.0) plant.battery_wh = 0.0;
                }
                st.heater_actual = u;
                st.battery_wh    = plant.battery_wh;
                st.battery_pct   = plant.battery_percent();
                st.mains_on      = plant.mains_on ? 1 : 0;
                st.sim_time_s   += st.dt_s;

                char out[64];
                std::snprintf(out, sizeof(out), "H,%d\nA,%d\n",
                              static_cast<int>(u * 1000.0 + 0.5), st.alarm);
                esp.send_line(out);

                if (tick % Timeline::kTicksPerSecond == 0) {
                    std::printf("[HW]      %5.1fs | REAL | skin %5.2f C | air %5.2f C | heater %3.0f%% (ESP32 %3d%%) | %s| %s\n",
                                t, st.probe_c, st.air_c, u * 100.0, r.heater_permille / 10,
                                st.mains_on ? "mains " : "BATTERY ",
                                to_string(static_cast<Alarm>(st.alarm)));
                }
                ++tick;
            } else if (msg.pulse.code == PULSE_TICK) {
                double t = now_s() - start_s;

                // ---- demo events (the "real world") ----
                plant.port_open      = (t >= Timeline::kPortOpenAt && t < Timeline::kPortCloseAt);
                plant.probe_attached = !(t >= Timeline::kProbeOffAt && t < Timeline::kProbeOnAt);
                plant.mains_on       = (t < Timeline::kMainsLostAt);
                st.heater_stuck      = (fault == Fault::HeaterStuck && t >= Timeline::kFaultAt) ? 1 : 0;

                if (plant.port_open && !printed_port) {
                    printed_port = true;
                    std::printf("[WORLD]   %5.1fs a nurse opens the hand port\n", t);
                }
                if (!plant.probe_attached && !printed_probe_off) {
                    printed_probe_off = true;
                    std::printf("[WORLD]   %5.1fs the skin probe falls off the baby\n", t);
                }
                if (plant.probe_attached && printed_probe_off && !printed_probe_on) {
                    printed_probe_on = true;
                    std::printf("[WORLD]   %5.1fs a nurse re-attaches the skin probe\n", t);
                }
                if (!plant.mains_on && !printed_mains) {
                    printed_mains = true;
                    std::printf("[WORLD]   %5.1fs POWER CUT: mains electricity lost\n", t);
                }
                if (st.heater_stuck && !printed_stuck) {
                    printed_stuck = true;
                    std::printf("[WORLD]   %5.1fs heater relay fails stuck ON\n", t);
                }

                // ---- heater: safety relay cuts the whole circuit, even a stuck relay ----
                double request = st.heater_stuck ? 1.0 : st.heater_cmd;
                if (!st.power_allowed) request = 0.0;
                plant.step(request, Timeline::kSimSecondsPerTick);
                st.sim_time_s += Timeline::kSimSecondsPerTick;
                refresh();

                if (tick % Timeline::kTicksPerSecond == 0) {
                    int m = static_cast<int>(st.sim_time_s) / 60;
                    int s = static_cast<int>(st.sim_time_s) % 60;
                    std::printf("[HW]      %5.1fs | sim %2d:%02d | skin %5.2f C | air %5.2f C | heater %3.0f%% | %s%s| %s\n",
                                t, m, s, st.probe_c, st.air_c, st.heater_actual * 100.0,
                                st.mains_on ? "mains " : "BATTERY ",
                                st.air_mode ? "[air mode] " : "",
                                to_string(static_cast<Alarm>(st.alarm)));
                }
                ++tick;
            }
            continue;
        }

        // ---- message ----
        if (msg.type == _IO_CONNECT) { MsgReply(rcvid, EOK, nullptr, 0); continue; }
        if (msg.type > _IO_BASE && msg.type <= _IO_MAX) { MsgError(rcvid, ENOSYS); continue; }

        switch (msg.req.type) {
            case MSG_READ_STATE:
                MsgReply(rcvid, EOK, &st, sizeof(st));
                break;
            case MSG_SET_HEATER: {
                double v = msg.req.value;
                st.heater_cmd = v < 0.0 ? 0.0 : (v > 1.0 ? 1.0 : v);
                MsgReply(rcvid, EOK, nullptr, 0);
                break;
            }
            case MSG_SET_SAFETY:
                st.power_allowed = msg.req.power_allowed ? 1 : 0;
                st.air_mode      = msg.req.air_mode ? 1 : 0;
                st.alarm         = msg.req.alarm;
                MsgReply(rcvid, EOK, nullptr, 0);
                break;
            case MSG_SET_NOTICE: {
                // advisor notice -> voice message on the ESP32 (sim mode: nothing to do)
                char out[32];
                std::snprintf(out, sizeof(out), "N,%d\n", static_cast<int>(msg.req.alarm));
                if (real) esp.send_line(out);
                MsgReply(rcvid, EOK, nullptr, 0);
                break;
            }
            default:
                MsgError(rcvid, ENOSYS);
                break;
        }
    }

    timer_delete(timer);
    ConnectDetach(timer_coid);
    name_detach(attach, 0);
    return EXIT_SUCCESS;
}
