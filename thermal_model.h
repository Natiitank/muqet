// thermal_model.h
// Simulated neonatal incubator + baby (used until the real ESP32 hardware is connected).
//
// What it models:
//   - AIR temperature inside the incubator (heater warms it, walls leak heat)
//   - the baby's SKIN temperature, which slowly follows the air temperature
//     (a baby makes a little heat of its own, so skin sits ~0.2 C above air)
//   - the SKIN PROBE: normally reads the skin; if it falls off the baby it
//     quickly drifts toward room temperature (a classic incubator hazard)
//   - the hand PORT: when a nurse opens it, heat leaks out much faster
//   - MAINS power and a BATTERY: on battery the heater is limited to save energy
//
// Physics for the air (first-order model):
//   C * dT/dt = heater_watts - k * (T_air - T_room)
//
// Plain C++, no QNX code, so it can be tested anywhere.

#pragma once

struct IncubatorPlant {
    // ---- physical parameters ----
    double room_temp_c       = 22.0;
    double heat_capacity_j_c = 12000.0;
    double loss_closed_w_c   = 6.0;
    double loss_open_w_c     = 22.0;
    double heater_max_w      = 200.0;
    double skin_tau_s        = 120.0; // how slowly skin follows the air
    double skin_offset_c     = 0.2;   // baby's own heat
    double probe_off_tau_s   = 30.0;  // detached probe cools toward room temp
    double battery_capacity_wh   = 20.0;
    double battery_heater_limit  = 0.50; // max heater fraction on battery (energy saving)

    // ---- state ----
    double air_c         = 34.0;  // baby just transferred, incubator partly warm
    double skin_c        = 34.0;
    double probe_c       = 34.0;  // what the skin probe reports
    bool   port_open     = false;
    bool   probe_attached = true;
    bool   mains_on      = true;
    double battery_wh    = 20.0;
    double heater_actual = 0.0;   // what the heater really did last step (0..1)

    // Advance by dt seconds. heater_request: 0..1 after the safety relay.
    void step(double heater_request, double dt_s) {
        double u = heater_request;
        if (u < 0.0) u = 0.0;
        if (u > 1.0) u = 1.0;

        // Battery limits
        if (!mains_on) {
            if (battery_wh <= 0.0) {
                u = 0.0;
            } else if (u > battery_heater_limit) {
                u = battery_heater_limit;
            }
            battery_wh -= u * heater_max_w * dt_s / 3600.0;
            if (battery_wh < 0.0) battery_wh = 0.0;
        }
        heater_actual = u;

        // Air
        double k = port_open ? loss_open_w_c : loss_closed_w_c;
        air_c += (u * heater_max_w - k * (air_c - room_temp_c)) / heat_capacity_j_c * dt_s;

        // Skin follows air (+ the baby's own heat)
        skin_c += ((air_c + skin_offset_c) - skin_c) * (dt_s / skin_tau_s);

        // Probe
        if (probe_attached) {
            probe_c = skin_c;
        } else {
            probe_c += (room_temp_c - probe_c) * (dt_s / probe_off_tau_s);
        }
    }

    double battery_percent() const { return 100.0 * battery_wh / battery_capacity_wh; }
};
