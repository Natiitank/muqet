// pid.h
// A small PID controller (we mostly use the P and I parts).
//
// The idea in one line: look at the error (setpoint - measured temperature)
// and decide how hard to drive the heater.
//   P (proportional): bigger error now  -> more heater now
//   I (integral):     error that lasts  -> slowly add more heater
//                     (this removes the small steady offset P alone leaves)
//   D (derivative):   temperature changing fast -> ease off (not needed here)
//
// "Anti-windup": if the heater is already at 0% or 100%, we stop adding to the
// integral. Otherwise the integral keeps growing while the heater can't do any
// more, and the temperature overshoots badly later.
//
// Plain C++, no QNX code.

#pragma once

struct PidController {
    double kp = 0.5;   // heater fraction per degree C of error
    double ki = 0.01;  // heater fraction per (degree C * second)
    double kd = 0.0;

    double out_min = 0.0;  // heater fully off
    double out_max = 1.0;  // heater fully on

    double integral   = 0.0;
    double prev_error = 0.0;
    bool   first_run  = true;

    // Returns the heater command (0.0 .. 1.0).
    double update(double setpoint, double measured, double dt_s) {
        double error = setpoint - measured;

        double derivative = 0.0;
        if (!first_run && dt_s > 0.0) {
            derivative = (error - prev_error) / dt_s;
        }
        first_run  = false;
        prev_error = error;

        // Try adding this step's error to the integral...
        double new_integral = integral + error * dt_s;
        double output = kp * error + ki * new_integral + kd * derivative;

        // ...but only keep it if the output isn't saturated (anti-windup).
        if (output > out_max) {
            output = out_max;
        } else if (output < out_min) {
            output = out_min;
        } else {
            integral = new_integral;
        }
        return output;
    }
};
