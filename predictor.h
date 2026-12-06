// predictor.h
// The incubator "learns itself" and predicts the future.
//
// 1. LEARNING (recursive least squares, a classic online machine-learning method)
//    Every cycle we observe: temperature now, heater level, temperature next.
//    We fit the simple physics model
//        dT = a * heater + b * (T - T_room)
//    a = how strongly the heater warms THIS incubator
//    b = how fast THIS incubator loses heat (negative)
//    Every incubator is different (thin walls, cold ward, worn seals), so instead
//    of trusting factory numbers we learn them live. A "forgetting factor" lets
//    the model adapt within seconds when something changes (e.g. port left open).
//
// 2. PREDICTION
//    Using the learned a and b we fast-forward the incubator in our head to answer:
//      - "will the baby get too cold soon at the current heater level?" (early warning)
//      - on battery: "how many minutes until the baby gets too cold?" (countdown)
//
// Plain C++, no QNX code.

#pragma once
#include <cmath>

struct HeatLearner {
    double room_c = 22.0;
    double lambda = 0.95;     // forgetting factor: lower = adapts faster

    // parameters [a, b] and their 2x2 covariance P
    double a = 0.10, b = -0.003;
    double P[2][2] = {{100.0, 0.0}, {0.0, 100.0}};
    int    samples = 0;

    // Feed one observation: temperature before, heater used, temperature after.
    void observe(double t_before, double heater, double t_after) {
        double x0 = heater;
        double x1 = t_before - room_c;
        double y  = t_after - t_before;

        // P * x
        double px0 = P[0][0] * x0 + P[0][1] * x1;
        double px1 = P[1][0] * x0 + P[1][1] * x1;
        double denom = lambda + x0 * px0 + x1 * px1;
        if (denom < 1e-9) return;

        double k0 = px0 / denom, k1 = px1 / denom;   // gain
        double err = y - (a * x0 + b * x1);          // prediction error
        a += k0 * err;
        b += k1 * err;

        // P = (P - k x^T P) / lambda
        double xP0 = x0 * P[0][0] + x1 * P[1][0];
        double xP1 = x0 * P[0][1] + x1 * P[1][1];
        double n00 = (P[0][0] - k0 * xP0) / lambda;
        double n01 = (P[0][1] - k0 * xP1) / lambda;
        double n10 = (P[1][0] - k1 * xP0) / lambda;
        double n11 = (P[1][1] - k1 * xP1) / lambda;
        P[0][0] = n00; P[0][1] = n01; P[1][0] = n10; P[1][1] = n11;
        ++samples;
    }

    bool ready() const { return samples >= 20 && a > 0.0 && b < 0.0; }

    // Heat loss in "watts per degree" terms is easier to explain: b * C / dt.
    // We report the time constant instead: how many seconds to lose ~63% of the
    // temperature difference with the heater off.
    double cooling_time_constant_s(double dt_s) const {
        if (b >= 0.0) return 1e9;
        return -dt_s / b;
    }
};

struct Prediction {
    bool   valid;
    double minutes_to_cold;   // < 0 means "not within the horizon"
    double battery_minutes;   // on battery: minutes of heating left
};

// Fast-forward the learned model.
//   t_now_c      current air temperature
//   heater       heater level to assume (0..1) while energy lasts
//   battery_wh   remaining battery energy (use a huge number if on mains)
//   heater_max_w heater power at 100%
//   cold_c       "too cold" threshold
inline Prediction predict(const HeatLearner& m, double t_now_c, double heater,
                          double battery_wh, double heater_max_w, double cold_c,
                          double dt_s, double horizon_s) {
    Prediction p{m.ready(), -1.0, -1.0};
    if (!p.valid) return p;

    double t = t_now_c;
    double energy = battery_wh;
    double watts = heater * heater_max_w;
    if (watts > 0.0) p.battery_minutes = energy / watts * 60.0;

    for (double s = 0.0; s < horizon_s; s += dt_s) {
        double u = (energy > 0.0) ? heater : 0.0;
        energy -= u * heater_max_w * dt_s / 3600.0;
        t += m.a * u + m.b * (t - m.room_c);
        if (t < cold_c) {
            p.minutes_to_cold = s / 60.0;
            break;
        }
    }
    return p;
}
