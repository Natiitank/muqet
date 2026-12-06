// scenario.h
// The scripted demo, shared by all processes.
//
// Real time: 100 ms per cycle. Simulated physics: 5 s per cycle (50x faster),
// so 1 real second = 50 simulated seconds.
//
// Default "full" demo (about 1 minute):
//    0 s  baby placed in a partly-warm incubator, warm-up to 36.5 C (skin)
//    8 s  nurse opens the hand port for 4 s   -> early warning
//   16 s  skin probe falls off the baby       -> detected, air mode
//   22 s  nurse re-attaches the probe         -> back to skin mode
//   28 s  controller software CRASHES         -> heater cut, auto-restart, verified
//   38 s  MAINS POWER CUT                     -> battery mode, countdown, kangaroo care
//
// Other fault choices replace the 28 s crash:
//   hang  -> controller freezes (still running) -> heartbeat timeout, killed, restarted
//   stuck -> heater relay welded ON             -> overheating, latched shutdown
//   real  -> no script at all: real ESP32 sensors + heater, runs until Ctrl+C

#pragma once
#include <cstring>

enum class Fault {
    None,            // used for a restarted controller: no more scripted faults
    ControllerCrash,
    ControllerHang,
    HeaterStuck,
    RealHardware     // no scripted events: real ESP32 sensors and heater
};

struct Timeline {
    static constexpr double kSimSecondsPerTick = 5.0;
    static constexpr int    kTicksPerSecond    = 10;

    static constexpr double kPortOpenAt     = 8.0;
    static constexpr double kPortCloseAt    = 12.0;
    static constexpr double kProbeOffAt     = 16.0;
    static constexpr double kProbeOnAt      = 22.0;
    static constexpr double kFaultAt        = 28.0;
    static constexpr double kMainsLostAt    = 38.0;
    static constexpr int    kRunSeconds     = 64;
};

inline Fault parse_fault(const char* s) {
    if (s && std::strcmp(s, "hang") == 0)  return Fault::ControllerHang;
    if (s && std::strcmp(s, "stuck") == 0) return Fault::HeaterStuck;
    if (s && std::strcmp(s, "none") == 0)  return Fault::None;
    if (s && std::strcmp(s, "real") == 0)  return Fault::RealHardware;
    return Fault::ControllerCrash;
}

inline const char* fault_arg(Fault f) {
    switch (f) {
        case Fault::ControllerHang: return "hang";
        case Fault::HeaterStuck:    return "stuck";
        case Fault::None:           return "none";
        case Fault::RealHardware:   return "real";
        default:                    return "crash";
    }
}

inline const char* fault_description(Fault f) {
    switch (f) {
        case Fault::ControllerHang: return "controller freezes";
        case Fault::HeaterStuck:    return "heater relay fails stuck ON";
        case Fault::None:           return "nothing fails";
        case Fault::RealHardware:   return "real hardware";
        default:                    return "controller crashes";
    }
}
