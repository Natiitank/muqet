# Muqet · ሙቀት

**A fail-safe neonatal incubator brain on QNX OS 8.0.**
*Muqet* (ሙቀት) means "warmth" in Amharic.

> Research and education prototype. Not a medical device. Never use it with a real baby.

## The problem

Premature babies can't keep themselves warm. Hypothermia is a leading cause of newborn death in
low-resource hospitals, and those hospitals often run incubators that are donated, old or improvised.
Typical failures there:

- a **skin probe falls off** the baby, so the heater thinks the baby is cold and overheats it
- the **control software freezes or crashes** while the heater is on
- a **power cut** hits, and nobody knows how long the baby stays warm
- an alarm beeps, but the nurse (often looking after many babies) **doesn't know what it means**

## What Muqet does

| Situation | What Muqet does |
|---|---|
| Normal | Keeps the baby's **skin** at 36.5 °C (cascade control: skin → air → heater) |
| Skin probe falls off | Notices the probe reads far colder than the air, switches to safe **air mode**, tells the nurse |
| Controller crashes or freezes | An independent **safety process** cuts heater power within about 0.2 s. A supervisor restarts the controller, and power only comes back after the new one proves healthy |
| Overheating | Heater **latched off** until a nurse resets it |
| Sensor data lost | Heater off (QNX safety) **and** an ESP32 watchdog independently turns the heater off |
| Power cut | Battery mode, a **countdown** to "too cold", and a **kangaroo-care** alert in time |
| Heat leaking (port left open) | Self-learned model gives an **early warning** before the baby gets cold |
| Any alarm | A clear instruction in **English and Amharic**: on screen, by voice, fully offline |

## Why QNX

The point of Muqet is that **one failure must never take the baby's safety with it**. QNX gives us that
directly:

- **Separate processes, separate protected memory.** Control, safety, hardware and the "smart" advisor
  are 4 processes. A crash in one cannot corrupt another.
- **Message passing** (`name_attach`, `MsgSend`/`MsgReceive`/`MsgReply`) between processes, with
  **priority inheritance**, so the top-priority safety monitor is never stuck behind lower-priority work.
- **Kernel crash detection.** When the controller dies, the kernel sends the safety monitor a
  `_PULSE_CODE_DISCONNECT` pulse. No polling or guessing.
- **Pulses + timers** (`timer_create` with `SIGEV_PULSE_INIT`) for a deterministic 100 ms cycle, and
  heartbeat pulses carrying the controller's pid, so a *frozen* controller is killed and restarted.
- **`SCHED_FIFO` priorities** for mixed criticality: safety 25 > hardware 22 > control 20 > advisor 10.
  The learning and messages can never delay the life-critical parts.
- **`posix_spawn` supervisor** that restarts a crashed controller.

## Architecture

```mermaid
flowchart LR
    subgraph QNX["QNX OS 8.0 (4 isolated processes + supervisor)"]
        SUP["supervisor<br/>posix_spawn, restarts ctrl"]
        SAF["safety · prio 25<br/>independent guardian"]
        HW["hw · prio 22<br/>sensors, heater, relay"]
        CTRL["ctrl · prio 20<br/>cascade PID"]
        ADV["advisor · prio 10<br/>learning, predictions,<br/>EN + AM messages"]
        CTRL -- "MsgSend: read state / set heater" --> HW
        SAF -- "MsgSend: read sensors / allow power" --> HW
        CTRL -. "heartbeat pulse (pid)" .-> SAF
        ADV -- "MsgSend: read state / voice notice" --> HW
        SUP -. spawns .-> SAF & HW & CTRL & ADV
    end
    HW <-- "UDP" --> BR["dashboard.py<br/>USB-serial bridge"]
    BR <-- "USB serial" --> ESP["ESP32<br/>probes, heater MOSFET,<br/>OLED, buzzer, voice,<br/>watchdog"]
    ADV -- "UDP JSON telemetry" --> DASH["live dashboard<br/>(browser)"]
```

Three independent safety layers: **controller** → **QNX safety monitor** (separate process,
highest priority) → **ESP32 watchdog** (separate chip).

## The smart part: it learns its own incubator

Every incubator is different (thin walls, a cold ward, worn seals). The advisor fits the physics
model `dT = a·heater + b·(T − T_room)` live with **recursive least squares** (forgetting factor
0.95), then fast-forwards it to predict:

- *"Even at full heat, the baby will be too cold in ~N minutes"* (early warning)
- on battery: *"heating left: X min, baby too cold in Y min"*, and when Y < 10 min, **start kangaroo care**
  (skin-to-skin on the mother's chest, the WHO-recommended fallback)

It runs at the lowest priority and **cannot touch the heater**. Smart features stay outside the
safety-critical path.

## Run it

### Simulation (no hardware needed)

1. Install **QNX SDP 8.0** and the **QNX Toolkit for VS Code**, and create a VirtualBox QNX target (`mkqnximage`).
2. Open this folder in VS Code → *Run as QNX Application*.
3. On Windows: `python dashboard/dashboard.py` → opens http://localhost:8000
4. On the target: `/tmp/incubator` (or `crash`, `hang`, `stuck`)

The scripted demo plays about 1 minute (1 real second = 50 simulated seconds): warm-up, hand port opened,
skin probe falls off, controller fault, power cut.

### Real hardware (ESP32)

See [`esp32/WIRING.md`](esp32/WIRING.md) for parts, the pin table, setup and the test checklist. Then:

```
pip install pyserial
python dashboard/dashboard.py        # finds the ESP32 on USB automatically
/tmp/incubator real                  # on the QNX target
```

Parts (about US$40): ESP32 DevKit, 2× DS18B20 waterproof probes, MOSFET switch module, 5 V USB heating
film, SSD1306 OLED, DFPlayer Mini + speaker, button, LEDs, buzzer.

## Files

| File | What it is |
|---|---|
| `incubator.cpp` | entry point + supervisor (spawns and restarts processes) |
| `hw_sim.cpp` | **hw** process: simulated plant or real ESP32 (`esp32_link.h`) |
| `safety_monitor.cpp`, `safety.h` | **safety** process and its rules |
| `controller.cpp`, `controller_logic.h`, `pid.h` | **ctrl** process: cascade PID |
| `advisor.cpp`, `predictor.h`, `messages.h`, `telemetry.h` | **advisor**: learning, predictions, EN/AM messages, telemetry |
| `protocol.h`, `qnx_util.h`, `scenario.h`, `thermal_model.h` | shared messages, QNX helpers, demo timeline, plant physics |
| `dashboard/` | live web dashboard + ESP32 bridge (Python standard library + pyserial) |
| `esp32/` | ESP32 firmware and the hardware guide |

## License

MIT, see [LICENSE](LICENSE).
