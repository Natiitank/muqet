// protocol.h
// The "language" our processes use to talk to each other with QNX message passing.
//
// QNX basics used here:
//   - A server process registers a name with name_attach("incubator_hw").
//   - A client finds it with name_open("incubator_hw") and gets a connection id.
//   - MsgSend(coid, request, reply): the client sends a message and BLOCKS until
//     the server answers with MsgReply. The kernel temporarily boosts the server
//     to the client's priority (priority inheritance), so the high-priority safety
//     monitor is never stuck behind low-priority work.
//   - Pulses: tiny one-way messages (a code + an int) that never block the sender.
//     We use them for timer ticks and the controller's heartbeat.
//
// Processes:
//   hw      (prio 22) the incubator hardware (simulated now, ESP32 later)
//   safety  (prio 25) independent safety monitor
//   ctrl    (prio 20) temperature controller
//   advisor (prio 10) learning, predictions and nurse messages (non-critical)

#pragma once
#include <cstdint>
#include <sys/iomsg.h>        // _IO_MAX: message types up to this belong to QNX
#include <sys/neutrino.h>     // _PULSE_CODE_MINAVAIL

constexpr const char* kHwName     = "incubator_hw";
constexpr const char* kSafetyName = "incubator_safety";

enum : uint16_t {
    MSG_READ_STATE  = _IO_MAX + 1, // anyone: "what is the incubator doing?"
    MSG_SET_HEATER  = _IO_MAX + 2, // ctrl:   value = heater level 0..1
    MSG_SET_SAFETY  = _IO_MAX + 3, // safety: power allowed, air mode, alarm
    MSG_NURSE_RESET = _IO_MAX + 4, // to safety: nurse pressed reset
    MSG_SET_NOTICE  = _IO_MAX + 5  // advisor -> hw: alarm = Notice code (voice message on the ESP32)
};

struct HwRequest {
    uint16_t type;
    uint16_t subtype;
    int32_t  alarm;          // MSG_SET_SAFETY: Alarm code
    double   value;          // MSG_SET_HEATER: heater level
    int32_t  power_allowed;  // MSG_SET_SAFETY
    int32_t  air_mode;       // MSG_SET_SAFETY
};

// Everything the incubator "knows", sent back by MSG_READ_STATE.
struct HwState {
    double  sim_time_s;
    double  air_c;          // air sensor
    double  probe_c;        // skin probe sensor (may be wrong if it fell off!)
    double  heater_cmd;     // last controller request (0..1)
    double  heater_actual;  // what the heater really did (0..1)
    double  battery_wh;
    double  battery_pct;
    double  heater_max_w;
    double  battery_heater_limit;
    int32_t power_allowed;  // safety relay
    int32_t air_mode;       // safety says: don't trust the skin probe
    int32_t alarm;          // current Alarm code from safety
    int32_t mains_on;
    int32_t port_open;
    int32_t heater_stuck;
    // ---- added for real hardware (ESP32) ----
    double  dt_s;            // seconds of incubator time per cycle (sim 5.0, real 0.1)
    double  room_c;          // room temperature, in the same units as air_c
    double  temp_offset_c;   // demo display offset added to real sensor readings (0 in sim)
    int32_t real_hw;         // 1 = real ESP32 hardware, 0 = simulation
    int32_t sensors_ok;      // 0 = ESP32 silent or a probe missing
    int32_t nurse_resets;    // counts short presses of the nurse button
    int32_t crash_requests;  // counts long presses (demo: "inject a controller bug")
};

constexpr int PULSE_TICK      = _PULSE_CODE_MINAVAIL + 0; // periodic timer
constexpr int PULSE_HEARTBEAT = _PULSE_CODE_MINAVAIL + 1; // value = controller pid

constexpr int kPrioSafety  = 25;
constexpr int kPrioHw      = 22;
constexpr int kPrioCtrl    = 20;
constexpr int kPrioAdvisor = 10;

constexpr long kPeriodNs = 100L * 1000L * 1000L; // 100 ms
