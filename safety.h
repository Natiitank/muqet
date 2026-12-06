// safety.h
// Independent safety logic for the incubator (runs inside the safety process).
//
// It never trusts the controller. Each cycle it looks at BOTH sensors and the
// controller's health and decides:
//   - is heater power allowed?
//   - should the controller fall back to AIR mode (skin probe not trusted)?
//   - which alarm should the nurse see?
//
// Two kinds of trip (this distinction matters in real medical devices):
//   SOFTWARE fault  (controller crashed / froze): heater off, then AUTOMATICALLY
//                    restored once a restarted controller proves it is healthy
//                    and the temperature is safe. Software can be fixed by restart.
//   HAZARD trip     (dangerously hot): heater off and LATCHED. Only a nurse
//                    reset turns it back on, because something physical is wrong.
//
// Plain C++, no QNX code.

#pragma once

enum class Alarm : int {
    None = 0,
    WarmingUp,
    HighTemp,
    LowTemp,
    ProbeDetached,
    ControllerFault,     // heater off, waiting for controller restart
    ControllerRecovered, // shown briefly after a successful restart
    OverTempTrip,        // latched
    SensorFault          // real hardware: sensors silent or missing -> heater off
};

inline const char* to_string(Alarm a) {
    switch (a) {
        case Alarm::None:                return "NORMAL";
        case Alarm::WarmingUp:           return "WARMING UP";
        case Alarm::HighTemp:            return "ALARM: HIGH TEMP";
        case Alarm::LowTemp:             return "ALARM: LOW TEMP";
        case Alarm::ProbeDetached:       return "ALARM: SKIN PROBE DETACHED (air mode)";
        case Alarm::ControllerFault:     return "CONTROLLER FAULT: heater off, restarting";
        case Alarm::ControllerRecovered: return "CONTROLLER RECOVERED";
        case Alarm::OverTempTrip:        return "SAFE SHUTDOWN: overheating, call nurse";
        case Alarm::SensorFault:         return "SENSOR FAULT: heater off, check sensor cable";
    }
    return "?";
}

struct SafetyInputs {
    double air_c;
    double probe_c;
    bool   controller_alive;     // heartbeat OK and process present
    bool   controller_verified;  // new controller has been healthy long enough
    bool   sensors_ok = true;    // false: no fresh readings from the hardware
};

struct SafetyOutputs {
    bool  heater_allowed;
    bool  air_mode;   // tell the controller to ignore the skin probe
    Alarm alarm;
};

struct SafetyMonitor {
    double warm_zone_c       = 36.0;
    double high_warning_c    = 37.5; // skin
    double critical_air_c    = 38.5; // air: latched trip
    double low_warning_c     = 35.5; // skin
    double probe_gap_c       = 1.5;  // probe colder than air by this much -> detached
    int    probe_ticks_needed = 2;   // must be seen twice in a row (avoid false alarms)

    bool  warmed_up       = false;
    bool  hazard_latched  = false;
    bool  software_fault  = false;
    bool  probe_fault     = false;
    int   probe_bad_count = 0;
    int   probe_good_count = 0;
    int   recovered_ticks = 0; // show "recovered" message for a moment
    const char* trip_reason = "";

    SafetyOutputs check(const SafetyInputs& in) {
        SafetyOutputs out{true, false, Alarm::None};

        // ---- 0. No trustworthy sensor data: never heat blind (recovers by itself) ----
        if (!in.sensors_ok) {
            out.heater_allowed = false;
            out.air_mode = probe_fault;
            out.alarm = hazard_latched ? Alarm::OverTempTrip : Alarm::SensorFault;
            return out;
        }

        // ---- 1. Latched hazard: only a nurse can clear it ----
        if (!hazard_latched && in.air_c > critical_air_c) {
            hazard_latched = true;
            trip_reason = "air temperature above 38.5 C";
        }
        if (hazard_latched) {
            out.heater_allowed = false;
            out.air_mode = probe_fault;
            out.alarm = Alarm::OverTempTrip;
            return out;
        }

        // ---- 2. Software fault: recoverable ----
        if (!in.controller_alive && !software_fault) {
            software_fault = true;
            trip_reason = "controller stopped";
        }
        if (software_fault && in.controller_alive && in.controller_verified &&
            in.air_c < high_warning_c) {
            software_fault = false;
            recovered_ticks = 30; // ~3 s of "recovered" status
        }
        if (software_fault) {
            out.heater_allowed = false;
            out.air_mode = probe_fault;
            out.alarm = Alarm::ControllerFault;
            return out;
        }

        // ---- 3. Skin probe plausibility ----
        // A baby's skin is never much colder than the warm air around it.
        // If the probe reads far below the air, it has fallen off.
        if (warmed_up && in.probe_c < in.air_c - probe_gap_c) {
            probe_good_count = 0;
            if (++probe_bad_count >= probe_ticks_needed) probe_fault = true;
        } else {
            probe_bad_count = 0;
            if (probe_fault && ++probe_good_count >= 10) probe_fault = false; // re-attached ~1 s
        }
        out.air_mode = probe_fault;

        // The temperature we judge the baby by: skin if trusted, else air.
        double baby_c = probe_fault ? in.air_c : in.probe_c;
        if (!warmed_up && baby_c >= warm_zone_c) warmed_up = true;

        if (probe_fault)                                 out.alarm = Alarm::ProbeDetached;
        else if (baby_c > high_warning_c)                out.alarm = Alarm::HighTemp;
        else if (warmed_up && baby_c < low_warning_c && probe_bad_count == 0)
                                                         out.alarm = Alarm::LowTemp; // not while the probe looks suspicious
        else if (!warmed_up)                             out.alarm = Alarm::WarmingUp;
        else if (recovered_ticks > 0)                    out.alarm = Alarm::ControllerRecovered;
        else                                             out.alarm = Alarm::None;

        if (recovered_ticks > 0) --recovered_ticks;
        return out;
    }

    // A nurse pressed the reset button.
    void nurse_reset() {
        hazard_latched = false;
        trip_reason = "";
    }
};
