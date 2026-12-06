// muqet_io.ino
// ESP32 firmware for the Muqet incubator: the "hands", not the "brain".
//
// The ESP32 makes NO decisions about the baby. It only:
//   - reads the two DS18B20 temperature probes (skin + air)
//   - reads the "mains power" sense wire and the nurse button
//   - drives the heater (MOSFET, PWM) at the level QNX asks for
//   - shows status on the OLED, LEDs and buzzer, and plays voice alarms
// All control and safety decisions happen in the QNX processes.
//
// Extra safety layer (hardware watchdog):
//   If no heater command arrives from QNX for 1.5 s (laptop asleep, cable pulled,
//   QNX stopped), the ESP32 switches the heater OFF by itself and shows "NO LINK".
//
// Serial protocol (USB, 115200 baud, one line per message):
//   ESP32 -> laptop:
//     D,<seq>,<skin_c>,<air_c>,<mains>,<short_presses>,<long_presses>,<heater_permille>,<link_ok>
//       temperatures: -999 if a probe is missing
//   laptop -> ESP32:
//     H,<0..1000>   heater level in permille (must repeat at least every 1.5 s)
//     A,<code>      current alarm code from the QNX safety monitor
//     N,<code>      one-off notice from the QNX advisor (voice message)
//
// Libraries (Arduino IDE -> Tools -> Manage Libraries):
//   OneWire, DallasTemperature, Adafruit SSD1306, Adafruit GFX Library, DFRobotDFPlayerMini
// Board: "ESP32 Dev Module" (esp32 by Espressif Systems)

#include <Arduino.h>
#include <Wire.h>
#include <OneWire.h>
#include <DallasTemperature.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>
#include <DFRobotDFPlayerMini.h>

// ---------------- pins (see WIRING.md) ----------------
const int PIN_ONEWIRE   = 4;   // both DS18B20 data wires (+ 4.7k pull-up to 3.3V)
const int PIN_HEATER    = 25;  // MOSFET module signal (PWM)
const int PIN_BUZZER    = 26;  // active buzzer (+)
const int PIN_LED_GREEN = 27;
const int PIN_LED_RED   = 14;
const int PIN_BUTTON    = 33;  // nurse button to GND (internal pull-up)
const int PIN_MAINS     = 32;  // "mains power" sense wire: 3.3V = mains on, pulled out = power cut
const int PIN_DF_RX     = 16;  // ESP32 RX2 <- DFPlayer TX
const int PIN_DF_TX     = 17;  // ESP32 TX2 -> 1k resistor -> DFPlayer RX
// OLED uses the default I2C pins: SDA 21, SCL 22

// Which probe is which. Hold one probe in your hand: the one that rises is that index.
// If skin/air are swapped on the dashboard, change these two numbers.
const int SKIN_PROBE_INDEX = 0;
const int AIR_PROBE_INDEX  = 1;

// ---------------- settings ----------------
const uint32_t REPORT_MS       = 250;   // how often we send sensor data
const uint32_t LINK_TIMEOUT_MS = 1500;  // no heater command for this long -> heater OFF
const uint32_t LONG_PRESS_MS   = 2000;
const int      PWM_FREQ        = 1000;  // Hz
const int      PWM_BITS        = 10;    // 0..1023

// Alarm codes (must match safety.h in the QNX project)
enum AlarmCode {
  ALARM_NONE = 0, ALARM_WARMING = 1, ALARM_HIGH = 2, ALARM_LOW = 3, ALARM_PROBE = 4,
  ALARM_CTRL_FAULT = 5, ALARM_CTRL_OK = 6, ALARM_OVERTEMP = 7, ALARM_SENSOR = 8
};
// Notice codes (must match messages.h): 100 mains lost, 101 restored, 102 kangaroo, 103 early warning

// Voice tracks on the DFPlayer microSD card: folder "mp3" with files 0001.mp3, 0002.mp3, ...
// (playMp3Folder plays by FILE NAME; plain play() would use copy order, which is a classic trap)
//   1 probe detached   2 controller fault   3 controller recovered   4 high temp
//   5 low temp         6 overheating        7 power cut              8 kangaroo care
//   9 early warning   10 power restored
int trackForAlarm(int a) {
  switch (a) {
    case ALARM_PROBE: return 1;  case ALARM_CTRL_FAULT: return 2; case ALARM_CTRL_OK: return 3;
    case ALARM_HIGH:  return 4;  case ALARM_LOW: return 5;        case ALARM_OVERTEMP: return 6;
    default: return 0;
  }
}
int trackForNotice(int n) {
  switch (n) { case 100: return 7; case 101: return 10; case 102: return 8; case 103: return 9; default: return 0; }
}

OneWire oneWire(PIN_ONEWIRE);
DallasTemperature probes(&oneWire);
DeviceAddress probeAddr[2];
int probeCount = 0;

Adafruit_SSD1306 oled(128, 64, &Wire, -1);
bool oledOk = false;

HardwareSerial dfSerial(2);
DFRobotDFPlayerMini df;
bool dfOk = false;

float skinC = -999, airC = -999;
int   heaterPermille = 0;          // what QNX asked for
int   heaterApplied  = 0;          // what we actually apply (0 if link lost)
int   alarmCode = ALARM_WARMING;
uint32_t lastHeaterCmdMs = 0;
bool  linkOk = false;
uint32_t seq = 0;
uint32_t shortPresses = 0, longPresses = 0;
char  lineBuf[64];
size_t lineLen = 0;

// ---------------- heater PWM (works with ESP32 Arduino core 2.x and 3.x) ----------------
void heaterBegin() {
#if defined(ESP_ARDUINO_VERSION_MAJOR) && ESP_ARDUINO_VERSION_MAJOR >= 3
  ledcAttach(PIN_HEATER, PWM_FREQ, PWM_BITS);
#else
  ledcSetup(0, PWM_FREQ, PWM_BITS);
  ledcAttachPin(PIN_HEATER, 0);
#endif
}
void heaterWrite(int permille) {
  int duty = (int)((long)permille * 1023 / 1000);
#if defined(ESP_ARDUINO_VERSION_MAJOR) && ESP_ARDUINO_VERSION_MAJOR >= 3
  ledcWrite(PIN_HEATER, duty);
#else
  ledcWrite(0, duty);
#endif
}

// ---------------- setup ----------------
void setup() {
  Serial.begin(115200);
  pinMode(PIN_BUZZER, OUTPUT);
  pinMode(PIN_LED_GREEN, OUTPUT);
  pinMode(PIN_LED_RED, OUTPUT);
  pinMode(PIN_BUTTON, INPUT_PULLUP);
  pinMode(PIN_MAINS, INPUT_PULLDOWN);
  heaterBegin();
  heaterWrite(0);                       // heater OFF until QNX says otherwise

  probes.begin();
  probes.setWaitForConversion(false);   // don't block while the probes measure
  probeCount = probes.getDeviceCount();
  for (int i = 0; i < probeCount && i < 2; i++) {
    probes.getAddress(probeAddr[i], i);
    probes.setResolution(probeAddr[i], 11);   // 0.125 C, ~375 ms per reading
  }
  probes.requestTemperatures();

  oledOk = oled.begin(SSD1306_SWITCHCAPVCC, 0x3C);
  if (oledOk) {
    oled.clearDisplay();
    oled.setTextColor(SSD1306_WHITE);
    oled.setTextSize(2);
    oled.setCursor(0, 0);
    oled.println("MUQET");
    oled.setTextSize(1);
    oled.println("incubator I/O");
    oled.println("waiting for QNX...");
    oled.display();
  }

  dfSerial.begin(9600, SERIAL_8N1, PIN_DF_RX, PIN_DF_TX);
  dfOk = df.begin(dfSerial, true, false);
  if (dfOk) df.volume(25);              // 0..30

  Serial.printf("# muqet_io ready: %d probe(s), oled=%d, voice=%d\n", probeCount, oledOk, dfOk);
}

// ---------------- incoming commands ----------------
void handleLine(const char* s) {
  if (s[0] == 'H' && s[1] == ',') {
    int v = atoi(s + 2);
    heaterPermille = constrain(v, 0, 1000);
    lastHeaterCmdMs = millis();
  } else if (s[0] == 'A' && s[1] == ',') {
    int a = atoi(s + 2);
    if (a != alarmCode) {
      alarmCode = a;
      int track = trackForAlarm(a);
      if (dfOk && track > 0) df.playMp3Folder(track);
    }
  } else if (s[0] == 'N' && s[1] == ',') {
    int track = trackForNotice(atoi(s + 2));
    if (dfOk && track > 0) df.playMp3Folder(track);
  }
}

void readSerial() {
  while (Serial.available()) {
    char c = (char)Serial.read();
    if (c == '\n' || c == '\r') {
      if (lineLen > 0) { lineBuf[lineLen] = 0; handleLine(lineBuf); lineLen = 0; }
    } else if (lineLen < sizeof(lineBuf) - 1) {
      lineBuf[lineLen++] = c;
    }
  }
}

// ---------------- button: short press = nurse reset, long press = demo crash ----------------
void readButton() {
  static bool wasDown = false;
  static uint32_t downAt = 0;
  bool down = digitalRead(PIN_BUTTON) == LOW;
  if (down && !wasDown) downAt = millis();
  if (!down && wasDown) {
    uint32_t held = millis() - downAt;
    if (held >= LONG_PRESS_MS) longPresses++;
    else if (held > 40) shortPresses++;          // ignore contact bounce
  }
  wasDown = down;
}

// ---------------- outputs ----------------
void updateBuzzerAndLeds() {
  uint32_t t = millis();
  bool danger = (alarmCode == ALARM_OVERTEMP || alarmCode == ALARM_CTRL_FAULT ||
                 alarmCode == ALARM_SENSOR || !linkOk);
  bool warn   = (alarmCode == ALARM_HIGH || alarmCode == ALARM_LOW || alarmCode == ALARM_PROBE);
  bool beep = false;
  if (danger)    beep = (t % 500) < 200;           // fast beeping
  else if (warn) beep = (t % 2000) < 150;          // short beep every 2 s
  digitalWrite(PIN_BUZZER, beep ? HIGH : LOW);
  digitalWrite(PIN_LED_RED,   (danger || warn) ? ((t % 600) < 300) : LOW);
  digitalWrite(PIN_LED_GREEN, (!danger && !warn) ? HIGH : LOW);
}

const char* alarmText(int a) {
  switch (a) {
    case ALARM_NONE: return "NORMAL";          case ALARM_WARMING: return "WARMING UP";
    case ALARM_HIGH: return "HIGH TEMP";       case ALARM_LOW: return "LOW TEMP";
    case ALARM_PROBE: return "PROBE OFF!";     case ALARM_CTRL_FAULT: return "CTRL FAULT";
    case ALARM_CTRL_OK: return "CTRL RESTARTED"; case ALARM_OVERTEMP: return "OVERHEAT! STOP";
    case ALARM_SENSOR: return "SENSOR FAULT";
    default: return "?";
  }
}

void updateOled(bool mains) {
  if (!oledOk) return;
  oled.clearDisplay();
  oled.setTextSize(1);
  oled.setCursor(0, 0);
  oled.print("MUQET ");
  oled.print(mains ? "mains" : "BATTERY");
  oled.setCursor(0, 12);
  oled.setTextSize(2);
  if (skinC > -100) { oled.print(skinC, 1); oled.print("C"); } else oled.print("--.-");
  oled.setTextSize(1);
  oled.setCursor(0, 32);
  oled.print("air ");
  if (airC > -100) oled.print(airC, 1); else oled.print("--");
  oled.print("  heat ");
  oled.print(heaterApplied / 10);
  oled.print("%");
  oled.setCursor(0, 46);
  oled.setTextSize(1);
  oled.print(linkOk ? alarmText(alarmCode) : "NO QNX LINK: HEAT OFF");
  oled.display();
}

// ---------------- main loop ----------------
void loop() {
  readSerial();
  readButton();

  // hardware watchdog: no command from QNX recently -> heater off
  linkOk = (lastHeaterCmdMs != 0) && (millis() - lastHeaterCmdMs < LINK_TIMEOUT_MS);
  heaterApplied = linkOk ? heaterPermille : 0;
  heaterWrite(heaterApplied);

  updateBuzzerAndLeds();

  static uint32_t lastReport = 0;
  if (millis() - lastReport >= REPORT_MS) {
    lastReport = millis();

    if (probes.isConversionComplete()) {
      if (probeCount > SKIN_PROBE_INDEX) skinC = probes.getTempC(probeAddr[SKIN_PROBE_INDEX]);
      if (probeCount > AIR_PROBE_INDEX)  airC  = probes.getTempC(probeAddr[AIR_PROBE_INDEX]);
      if (skinC == DEVICE_DISCONNECTED_C) skinC = -999;
      if (airC  == DEVICE_DISCONNECTED_C) airC  = -999;
      probes.requestTemperatures();
    }
    bool mains = digitalRead(PIN_MAINS) == HIGH;

    Serial.printf("D,%lu,%.3f,%.3f,%d,%lu,%lu,%d,%d\n",
                  (unsigned long)++seq, skinC, airC, mains ? 1 : 0,
                  (unsigned long)shortPresses, (unsigned long)longPresses,
                  heaterApplied, linkOk ? 1 : 0);

    static uint32_t lastOled = 0;
    if (millis() - lastOled > 300) { lastOled = millis(); updateOled(mains); }
  }
}
