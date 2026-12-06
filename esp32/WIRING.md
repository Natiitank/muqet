# Muqet hardware day guide

The ESP32 is only the incubator's **hands**: it reads sensors and switches the heater.
All the thinking (control, safety, learning, nurse messages) stays in the 4 QNX processes.

```
 DS18B20 x2 ─┐                                  ┌─ QNX VM (VirtualBox)
 button ─────┤                                  │   hw ← safety ← ctrl
 mains wire ─┤   USB cable      dashboard.py    │   advisor → dashboard
             ESP32 ───────────► (bridge) ──UDP──┤
 MOSFET ◄────┤   serial 115200  on Windows      │
 OLED/LEDs ◄─┤                                  └─
 buzzer/voice┘
```

## 1. Pin table

| Part | Part pin | ESP32 pin | Notes |
|---|---|---|---|
| **DS18B20 probe A and B** (both the same) | red (VCC) | **3V3** | |
| | black (GND) | **GND** | |
| | yellow (data) | **GPIO 4** | both yellow wires on the same breadboard row |
| 4.7 kΩ resistor | between the data row and 3V3 | | **required**, without it you read -127 / -999 |
| **MOSFET module** | TRIG / PWM / IN | **GPIO 25** | |
| | GND (signal side) | **GND** | |
| | DC+ / VIN+ | +5 V from the phone charger | see section 2 |
| | DC- / VIN- | GND from the phone charger | |
| | OUT+ / OUT- | USB female screw adapter: + and - | the heating film plugs into this USB socket |
| **Active buzzer** | + (long leg) | **GPIO 26** | |
| | - | GND | |
| **Green LED** | long leg → 1 kΩ → | **GPIO 27** | short leg to GND |
| **Red LED** | long leg → 1 kΩ → | **GPIO 14** | short leg to GND |
| **Nurse button** | one side | **GPIO 33** | other side to GND (no resistor needed) |
| **"Mains" wire** | jumper wire | **GPIO 32** | other end in **3V3** = mains ON. Pull it out = POWER CUT |
| **OLED SSD1306** | VCC | 3V3 | |
| | GND | GND | |
| | SCL | **GPIO 22** | |
| | SDA | **GPIO 21** | |
| **DFPlayer Mini** | VCC | **5V / VIN** pin of the ESP32 | needs 5 V, not 3.3 V |
| | GND | GND | |
| | RX | **1 kΩ → GPIO 17** | the resistor protects it |
| | TX | **GPIO 16** | |
| | SPK_1 and SPK_2 | the 2 speaker wires | NOT to GND |

All GNDs must be connected together (ESP32 GND, charger GND, MOSFET signal GND).

## 2. Heater power: important

The heating film needs more current than a laptop USB port should give.
So it gets its own power from the **phone charger**:

- Take any old USB cable you don't need, cut off the small end, strip the wires.
  **Red = +5 V, black = GND** (ignore green/white).
  Use a multimeter if you have one, or ask before guessing.
- Red → MOSFET **DC+**, black → MOSFET **DC-**.
- MOSFET **OUT+ / OUT-** → the USB female screw-terminal adapter (+ / -).
- Plug the heating film into that USB socket. Plug the charger into the wall.

The ESP32 itself is powered by the USB data cable from the laptop.

Safety:
- Tape the film to the inside wall or floor of the box, **not** under paper or cloth.
- Don't leave it running unattended. The QNX safety monitor and the ESP32 both turn the
  heater off on faults, but it's still a heater.

## 3. Install the software (laptop, once)

1. **Driver**: plug in the ESP32. If Windows Device Manager shows no new COM port, install the
   driver for your board's chip: CP2102 → "CP210x Universal Windows Driver" (Silicon Labs),
   CH340 → "CH341SER" (WCH).
2. **Arduino IDE 2** → File → Preferences → *Additional boards manager URLs*:
   `https://espressif.github.io/arduino-esp32/package_esp32_index.json`
3. Tools → Board → Boards Manager → install **esp32 by Espressif Systems**.
4. Tools → Manage Libraries → install:
   **OneWire**, **DallasTemperature**, **Adafruit SSD1306** (say yes to Adafruit GFX),
   **DFRobotDFPlayerMini**.
5. Open `esp32/muqet_io/muqet_io.ino`. Board: **ESP32 Dev Module**. Port: the new COM port.
   Click Upload. If it hangs on `Connecting....`, hold the **BOOT** button on the ESP32 until it starts.
6. Bridge: in a terminal, `pip install pyserial`.

## 4. Voice messages (microSD)

Format the card **FAT32**. Make a folder named **`mp3`** and put these files in it
(names must be exactly like this). Record yourself on your phone: English first, then Amharic.
Convert to mp3 (most phone recorders can export mp3, or use any free converter).

| File | Say |
|---|---|
| `0001.mp3` | Skin sensor came off the baby. Please re-attach it. |
| `0002.mp3` | Controller fault. Heater off for safety. Restarting. |
| `0003.mp3` | Controller restarted and checked. Heater back on. |
| `0004.mp3` | Temperature is high. |
| `0005.mp3` | Temperature is low. Please check the baby. |
| `0006.mp3` | Danger: too hot. Heater cut off. Check the baby now. |
| `0007.mp3` | Power cut. Running on battery. |
| `0008.mp3` | Battery low. Start kangaroo care: skin-to-skin on the mother's chest. |
| `0009.mp3` | Early warning: temperature falling. Close the port, check the baby. |
| `0010.mp3` | Power is back. |

(The full Amharic sentences are in `messages.h`.)

## 5. First test, step by step

1. **ESP32 alone**: upload, open Arduino *Serial Monitor* at 115200. You should see
   `# muqet_io ready: 2 probe(s), oled=1, voice=1` then lines like `D,12,24.500,24.375,1,0,0,0,0`.
   - `0 probe(s)` → check the 4.7 kΩ resistor and the yellow wires.
   - `oled=0` → swap SDA/SCL. `voice=0` → check DFPlayer RX/TX and the SD card.
   - The OLED says `NO QNX LINK: HEAT OFF`. Correct: no one is commanding the heater yet.
2. **Which probe is which**: hold one probe in your hand. Watch which number rises in the `D,` line
   (3rd value = skin, 4th = air). If the one in your hand is the 4th value, swap
   `SKIN_PROBE_INDEX` and `AIR_PROBE_INDEX` at the top of the .ino and upload again.
   Then: **skin probe** taped to the doll, **air probe** hanging in the middle of the box.
3. **Close the Serial Monitor** (only one program can use the COM port).
4. Run `python dashboard.py`. It should print `[bridge] ESP32 connected on COM5`.
5. In the QNX terminal start real mode:
   ```
   /tmp/incubator real
   ```
   You should see `[HW] ESP32 connected: real sensor data flowing`, and on the dashboard
   a green **ESP32 on COM5** pill and the clock saying **real**.

## 6. Demo offset (if the box can't reach 36.5 °C fast)

A 5 V film in a cardboard box warms slowly. For the video you can let the box play the
36.5 °C incubator at a lower real temperature:

```
MUQET_TEMP_OFFSET=8 /tmp/incubator real
```

Then a real 28.5 °C shows as 36.5 °C. The dashboard clock shows `demo offset +8.0°C`, so it's honest.
Say it in the video too. Tip: pre-warm the box for 10 minutes before recording.

Other settings: `MUQET_HEATER_W=5` (film power), `MUQET_BATTERY_WH=0.15` (virtual battery,
about 3–5 demo minutes), `MUQET_ROOM_C=24`.

## 7. What to show in the video (real hardware)

| You do | What should happen |
|---|---|
| Nothing (warm-up) | heater on, skin rises to target, then heater settles |
| Pull the skin probe off the doll | after a moment: **probe detached → air mode**, voice track 1 |
| Tape it back | back to skin mode |
| **Hold the button 2 s** | controller process crashes (on purpose), safety cuts the heater in under 0.2 s, supervisor restarts it, heater back on. Voice 2, then 3 |
| Pull the **mains wire** out of 3V3 | **power cut**: battery mode, heater limited, countdown, kangaroo care alert. Voice 7, then 8 |
| Put it back | power restored, voice 10 |
| **Unplug the ESP32 USB cable** | ESP32 itself turns the heater off within 1.5 s (no QNX commands), QNX shows **Sensor data lost**, heater cut |
| Short press the button | nurse reset (clears a latched overheat trip) |

Three independent safety layers you can point at: the **controller**, the **QNX safety
monitor** (separate process, highest priority), and the **ESP32 watchdog** (separate chip).
