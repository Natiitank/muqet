// controller_logic.h
// The temperature controller's decision making (runs inside the ctrl process).
//
// Two control loops ("cascade control"), like real servo-controlled incubators:
//   OUTER loop (slow): looks at the baby's SKIN and decides what the AIR
//                      temperature should be (allowed range 35.5 .. 37.3 C).
//   INNER loop (fast): drives the heater to reach that AIR temperature.
// Why two loops? Skin reacts slowly. Driving the heater straight from skin makes
// the air overshoot and the temperature swing. The inner air loop keeps it calm.
//
// AIR MODE (fallback): if the safety monitor says the skin probe can't be trusted,
// skip the outer loop and hold the air at a fixed 36.3 C.
//
// Plain C++, no QNX code.

#pragma once
#include "pid.h"

struct ControllerLogic {
    double skin_setpoint_c   = 36.5;
    double air_default_c     = 36.3;  // air target in air mode / starting point
    double air_target_min_c  = 35.5;
    double air_target_max_c  = 37.3;  // never ask for hotter air than this

    // outer skin loop: degrees of air per degree of skin error
    double outer_kp = 1.0;
    double outer_ki = 0.002;
    double outer_integral = 0.0;

    PidController inner;              // air loop (gains from pid.h)
    bool   last_air_mode = false;
    double last_air_target = 36.3;

    double update(double probe_c, double air_c, bool air_mode, double dt_s) {
        if (air_mode != last_air_mode) {
            outer_integral = 0.0;
            last_air_mode  = air_mode;
        }

        double air_target = air_default_c;
        if (!air_mode) {
            double err = skin_setpoint_c - probe_c;
            double candidate_integral = outer_integral + err * dt_s;
            air_target = air_default_c + outer_kp * err + outer_ki * candidate_integral;
            if (air_target > air_target_max_c)      air_target = air_target_max_c;
            else if (air_target < air_target_min_c) air_target = air_target_min_c;
            else outer_integral = candidate_integral;   // anti-windup
        }
        last_air_target = air_target;
        return inner.update(air_target, air_c, dt_s);
    }
};
