#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <PubSubClient.h>
#include <SPI.h>
#include <MFRC522.h>
#include <DHT.h>
#include <ESP32Servo.h>
#include <ArduinoJson.h>
#include <time.h>
#include "secrets.h"

// ---------- pins ----------
#define SS_PIN      5
#define RST_PIN     22
#define SERVO_PIN   13
#define ENT_BUZZER  2
#define TRIG_PIN    27
#define ECHO_PIN    36
#define LDR_PIN     34
#define LAMP_PIN    25
#define DHT_PIN     4
#define WINDOW_PIN  16          // INPUT_PULLUP: HIGH = open
#define FAN_PIN     32
#define MQ2_PIN     35
#define VALVE_PIN   14
#define KIT_BUZZER  26
#define LED_R       15
#define LED_G       33
#define LED_B       17
#define STANDALONE_DEMO 1       // 0 once the platform decides

#define FAN_ON_LEVEL       HIGH // swap if a relay is active-low
#define FAN_OFF_LEVEL      LOW
#define VALVE_OPEN_LEVEL   HIGH
#define VALVE_CLOSED_LEVEL LOW

// ---------- system state (the platform's job in the real system) ----------
String sysMode = "presence";                   // "presence" or "absence"
bool arming = false, s6Alarm = false, lockout = false;
unsigned long armEnd = 0;
const unsigned long EXIT_DELAY_MS = 30000;     // cahier value
bool armed() { return sysMode == "absence" && !arming; }
bool comfortActive() { return sysMode == "presence" || arming; }   // comfort rules stay on during the exit delay

void s6Trigger(const char* what, const char* room);
void setBuzzer(const char* m, const char* cmdId);
void handleLine(const String& s);

// ---------- MQTT ----------
WiFiClientSecure tlsClient;
PubSubClient mqtt(tlsClient);
unsigned long lastMqttTry = 0;
const char* CLIENT_ID = "esp32-smarthome-01";
String willTopic = String(MQTT_PREFIX) + "/home/system/esp32/status";

bool mqttRoomEnabled(const char* room) {
  return true;                                 // all rooms (was: bathroom only for the first test)
}
void mqttPublish(const char* room, const String& topic, const String& payload, bool retained) {
  if (!mqttRoomEnabled(room) || !mqtt.connected()) return;
  mqtt.publish((String(MQTT_PREFIX) + "/" + topic).c_str(), payload.c_str(), retained);
}

// ---------- common ----------
String isoNow() {
  time_t n = time(nullptr); struct tm t; gmtime_r(&n, &t);
  char b[25]; strftime(b, 25, "%Y-%m-%dT%H:%M:%SZ", &t); return String(b);
}
void emit(const char* room, const char* dev, const char* ch, JsonDocument& values, const char* cmdId = nullptr) {
  JsonDocument d;
  d["id"] = String(room) + "-" + dev + "-01";
  if (cmdId && cmdId[0]) d["cmd_id"] = cmdId;
  d["ts"] = isoNow();
  d["values"] = values;
  String out; serializeJson(d, out);
  String topic = String("home/") + room + "/" + dev + "/" + ch;
  Serial.println(topic + " " + out);
  mqttPublish(room, topic, out, strcmp(ch, "state") == 0);   // state is retained
}
void emitBool(const char* room, const char* dev, const char* ch, const char* key, bool val, const char* cmdId = nullptr) {
  JsonDocument v; v[key] = val; emit(room, dev, ch, v, cmdId);
}
void emitStr(const char* room, const char* dev, const char* ch, const char* key, const char* val, const char* cmdId = nullptr) {
  JsonDocument v; v[key] = val; emit(room, dev, ch, v, cmdId);
}
int localCmd = 0;
String line;

// ================= BATHROOM (S1) =================
const float EMPTY_CM = 100, PRESENCE_RATIO = 0.6;
const int DARK_ON = 2500, DARK_OFF = 1500;
const bool DARK_IS_HIGH = true;
const unsigned long OFF_DELAY_MS = 30000;      // cahier value (Wokwi clock may run slower)
bool lampOn = false, present = false, dark = false;
unsigned long lastSeen = 0, bathSample = 0, bathTele = 0;
float lastDist = 0; int rawLight = 0;

void setLamp(bool on, const char* cmdId) {
  lampOn = on; digitalWrite(LAMP_PIN, on);
  emitBool("bathroom", "lamp", "state", "on", on, cmdId);
}
float readDistanceCm() {
  digitalWrite(TRIG_PIN, LOW);  delayMicroseconds(2);
  digitalWrite(TRIG_PIN, HIGH); delayMicroseconds(10);
  digitalWrite(TRIG_PIN, LOW);
  long us = pulseIn(ECHO_PIN, HIGH, 30000);
  return us * 0.0343 / 2;                      // 0 = invalid reading
}
void bathTick(unsigned long now) {
  if (now - bathSample >= 200) {
    bathSample = now;
    float d = readDistanceCm();
    if (d > 0) {
      lastDist = d;
      bool p = d < PRESENCE_RATIO * EMPTY_CM;
      if (p && !present && armed()) s6Trigger("presence detected", "bathroom");
      present = p;
      if (present) lastSeen = now;
    }
    if (!lampOn) {                             // light read only with the lamp off
      rawLight = analogRead(LDR_PIN);
      int darkness = DARK_IS_HIGH ? rawLight : 4095 - rawLight;
      if (darkness > DARK_ON) dark = true;
      else if (darkness < DARK_OFF) dark = false;
    }
#if STANDALONE_DEMO
    if (comfortActive()) {                     // comfort rule only when someone is home
      char id[12];
      if (present && dark && !lampOn) { snprintf(id, 12, "local-%d", ++localCmd); setLamp(true, id); }
      if (lampOn && !present && now - lastSeen > OFF_DELAY_MS) { snprintf(id, 12, "local-%d", ++localCmd); setLamp(false, id); }
    }
#endif
  }
  if (now - bathTele >= 2000) {
    bathTele = now;
    JsonDocument p; p["present"] = present; p["distance_cm"] = (int)lastDist;
    emit("bathroom", "presence", "telemetry", p);
    if (!lampOn) { JsonDocument l; l["lux_raw"] = rawLight; l["dark"] = dark; emit("bathroom", "light", "telemetry", l); }
  }
}

// ================= BEDROOM (S2) =================
float TEMP_HIGH = 28.0, TEMP_LOW = 26.0;
DHT dht(DHT_PIN, DHT22);
bool fanOn = false, windowOpen = false, paused = false, overrideOn = false, overrideOff = false, winRaw = false;
float lastTemp = NAN;
unsigned long lastDht = 0, winChangeT = 0;

void fanEvent(const char* type, const char* reason) {
  JsonDocument e; e["type"] = type; e["reason"] = reason; emit("bedroom", "fan", "event", e);
}
void setFan(bool on, const char* cmdId) {
  fanOn = on; digitalWrite(FAN_PIN, on ? FAN_ON_LEVEL : FAN_OFF_LEVEL);
  emitBool("bedroom", "fan", "state", "on", on, cmdId);
}
void bedAbsence() {                            // called when the system becomes ARMED
  overrideOn = overrideOff = false; paused = false;
  if (fanOn) { setFan(false, nullptr); fanEvent("ac_stopped", "absence_mode"); }
}
void onWindowChange(bool open) {
  windowOpen = open;
  emitBool("bedroom", "window", "state", "open", open);
  emitStr("bedroom", "window", "event", "type", open ? "window_opened" : "window_closed");
  if (open && armed()) s6Trigger("window opened", "bedroom");
#if STANDALONE_DEMO
  if (open && fanOn) { paused = true; overrideOn = false; setFan(false, nullptr); fanEvent("ac_paused", "window_open"); }
  else if (!open && paused) {
    paused = false;
    if (comfortActive() && !isnan(lastTemp) && lastTemp > TEMP_LOW) { setFan(true, nullptr); fanEvent("ac_resumed", "window_closed"); }
  }
#endif
}
void bedTick(unsigned long now) {
  bool raw = digitalRead(WINDOW_PIN) == HIGH;  // 50 ms debounce
  if (raw != winRaw) { winRaw = raw; winChangeT = now; }
  if (winRaw != windowOpen && now - winChangeT >= 50) onWindowChange(winRaw);

  if (now - lastDht >= 2000) {
    lastDht = now;
    float t = dht.readTemperature(), h = dht.readHumidity();
    if (isnan(t) || isnan(h)) { Serial.println("DHT invalid reading ignored"); return; }
    lastTemp = t;
    JsonDocument v; v["temperature_c"] = round(t * 10) / 10.0; v["humidity_pct"] = round(h * 10) / 10.0;
    emit("bedroom", "climate", "telemetry", v);
#if STANDALONE_DEMO
    if (comfortActive()) {
      if (overrideOff && t <= TEMP_LOW) { overrideOff = false; Serial.println("automatic rule re-armed"); }
      if (!overrideOn && !overrideOff) {
        if (!windowOpen && !fanOn && t >= TEMP_HIGH) setFan(true, nullptr);
        else if (fanOn && t <= TEMP_LOW) { paused = false; setFan(false, nullptr); }
      }
    }
#endif
  }
}

// ================= ENTRANCE (S3, S4) =================
const char* DEMO_VALID_UIDS[] = {"11223344", "55667788", "AABBCCDD"};  // DEMO ONLY: the real list is on the server
bool isDemoValid(const String& uid) { for (const char* v : DEMO_VALID_UIDS) if (uid == v) return true; return false; }
const unsigned long DOOR_OPEN_MS = 10000, SAME_CARD_MS = 2000, LOCKOUT_MS = 30000, INVALID_WINDOW_MS = 600000UL;
const int DOOR_CLOSED_DEG = 0, DOOR_OPEN_DEG = 90, MAX_INVALID = 5;
MFRC522 rfid(SS_PIN, RST_PIN);
Servo door;
bool doorOpen = false;
unsigned long closeAt = 0, lastUidT = 0, lockoutEnd = 0, invT[MAX_INVALID];
int invN = 0;
String lastUid;

struct Step { int freq; int ms; };
const Step P_BEEP[]  = {{1500, 150}};
const Step P_ERROR[] = {{400, 150}, {0, 100}, {400, 150}};
const Step P_LONG[]  = {{1000, 1000}};
const Step P_ALARM[] = {{2000, 300}, {0, 200}};
const Step* pat = nullptr;
int patLen = 0, patIdx = 0;
bool patLoop = false;
unsigned long patT = 0;

void stepPlay() { if (pat[patIdx].freq) tone(ENT_BUZZER, pat[patIdx].freq); else noTone(ENT_BUZZER); patT = millis(); }
void startPattern(const String& m) {
  noTone(ENT_BUZZER); pat = nullptr;
  if      (m == "beep")  { pat = P_BEEP;  patLen = 1; patLoop = false; }
  else if (m == "error") { pat = P_ERROR; patLen = 3; patLoop = false; }
  else if (m == "long")  { pat = P_LONG;  patLen = 1; patLoop = false; }
  else if (m == "alarm") { pat = P_ALARM; patLen = 2; patLoop = true;  }
  if (pat) { patIdx = 0; stepPlay(); }
}
void setBuzzer(const char* m, const char* cmdId) {
  startPattern(m);
  emitStr("entrance", "buzzer", "state", "mode", m, cmdId);
}
void buzzerTick() {
  if (!pat || millis() - patT < (unsigned long)pat[patIdx].ms) return;
  if (++patIdx >= patLen) {
    if (patLoop) patIdx = 0;
    else {
      noTone(ENT_BUZZER); pat = nullptr;
      if (lockout || s6Alarm) { setBuzzer("alarm", nullptr); return; }   // resume the alarm
      emitStr("entrance", "buzzer", "state", "mode", "off");
      return;
    }
  }
  stepPlay();
}
void setDoor(bool open, const char* cmdId) {
  doorOpen = open; door.write(open ? DOOR_OPEN_DEG : DOOR_CLOSED_DEG);
  if (open) closeAt = millis() + DOOR_OPEN_MS;
  JsonDocument v; v["open"] = open; v["lockout"] = lockout;
  emit("entrance", "door", "state", v, cmdId);
}
bool noteInvalid(unsigned long now) {
  if (invN == MAX_INVALID) { for (int i = 1; i < MAX_INVALID; i++) invT[i - 1] = invT[i]; invN--; }
  invT[invN++] = now;
  return invN == MAX_INVALID && (now - invT[0]) <= INVALID_WINDOW_MS;
}
void startLockout() {
  lockout = true; lockoutEnd = millis() + LOCKOUT_MS; invN = 0;
  setDoor(false, nullptr);
  JsonDocument e; e["type"] = "lockout_started"; e["duration_s"] = (int)(LOCKOUT_MS / 1000);
  emit("entrance", "door", "event", e);
  setBuzzer("alarm", nullptr);
}
void endLockout(const char* reason, const char* cmdId) {
  lockout = false; invN = 0;
  setBuzzer(s6Alarm ? "alarm" : "off", nullptr);
  emitStr("entrance", "door", "event", "type", "lockout_ended");
  JsonDocument v; v["open"] = doorOpen; v["lockout"] = false; v["reason"] = reason;
  emit("entrance", "door", "state", v, cmdId);
}

// ================= S6: absence mode (demo stand-in for the platform) =================
void s6Trigger(const char* what, const char* room) {
  if (s6Alarm) return;
  s6Alarm = true;
  Serial.println(String("[demo platform] ALERT S6: ") + what + " in " + room);
  setBuzzer("alarm", nullptr);
}
void disarm(const char* reason) {
  bool was = (sysMode == "absence");
  sysMode = "presence"; arming = false;
  bool hadAlarm = s6Alarm; s6Alarm = false;
  if (was) Serial.println(String("[demo platform] mode -> presence (") + reason + ")");
  if (hadAlarm && !lockout) setBuzzer("off", nullptr);
}
void setMode(const String& m) {
  if (m == sysMode) return;                    // CHANGED: retained mode comes back on every reconnect, don't restart the exit delay or silence the alarm
  if (m == "absence") {
    sysMode = "absence"; arming = true; s6Alarm = false; armEnd = millis() + EXIT_DELAY_MS;
    Serial.println("[demo platform] mode -> absence, exit delay 30 s");
  } else if (m == "presence") disarm("dashboard");
  else Serial.println("ERROR unknown mode");
}

// ================= KITCHEN (S5) =================
int GAS_ATTENTION = 3740, GAS_CRITICAL = 3890;   // measured in Wokwi (raw ADC)
const int HYST = 15, N = 5;
int gbuf[N], gidx = 0, lastRaw = 0;
bool valveOpen = false, kitAlarmOn = false, kitPhase = false;
String led = "green";
unsigned long gasSample = 0, gasTele = 0, kitAlarmT = 0;

int smoothed() { long s = 0; for (int i = 0; i < N; i++) s += gbuf[i]; return s / N; }
void ledHW(const String& c) {
  digitalWrite(LED_R, c == "red" || c == "orange");
  digitalWrite(LED_G, c == "green" || c == "orange");
  digitalWrite(LED_B, LOW);
}
void setLed(const String& c) {
  if (c == led) return;
  led = c; ledHW(led); emitStr("kitchen", "led", "state", "color", led.c_str());
}
void setValve(bool open, const char* cmdId) {
  valveOpen = open; digitalWrite(VALVE_PIN, open ? VALVE_OPEN_LEVEL : VALVE_CLOSED_LEVEL);
  emitBool("kitchen", "valve", "state", "open", open, cmdId);
}
void silenceKitAlarm() { kitAlarmOn = false; kitPhase = false; noTone(KIT_BUZZER); }
void updateLed(int avg) {
  String t = led;
  if (avg >= GAS_CRITICAL) t = "red";
  else if (led == "red" && avg >= GAS_CRITICAL - HYST) t = "red";
  else if (avg >= GAS_ATTENTION) t = "orange";
  else if (avg < GAS_ATTENTION - HYST) t = "green";
  else if (led == "red") t = "orange";
  setLed(t);
}
void kitTick(unsigned long now) {
  if (now - gasSample >= 500) {
    gasSample = now;
    lastRaw = analogRead(MQ2_PIN);
    gbuf[gidx] = lastRaw; gidx = (gidx + 1) % N;
    int avg = smoothed();
    updateLed(avg);
    if (kitAlarmOn && avg < GAS_ATTENTION - HYST) { silenceKitAlarm(); Serial.println("alarm stopped: air back to normal (valve still closed)"); }
    if (avg >= GAS_CRITICAL && valveOpen) {      // LOCAL decision, no network needed
      setValve(false, nullptr);
      JsonDocument ev; ev["type"] = "gas_critical"; ev["smoothed"] = avg; emit("kitchen", "gas", "event", ev);
#if STANDALONE_DEMO
      kitAlarmOn = true;
#endif
    }
  }
  if (now - gasTele >= 2000) {
    gasTele = now;
    JsonDocument v; v["raw"] = lastRaw; v["smoothed"] = smoothed(); emit("kitchen", "gas", "telemetry", v);
  }
  if (kitAlarmOn && now - kitAlarmT >= 300) {
    kitAlarmT = now; kitPhase = !kitPhase;
    if (kitPhase) tone(KIT_BUZZER, 2000); else noTone(KIT_BUZZER);
  }
}

// ================= serial commands (stand-in for the dashboard) =================
void handleLine(const String& s) {              // "<device> <json>"
  int sp = s.indexOf(' ');
  if (sp < 0) { Serial.println("ERROR format: <device> <json>"); return; }
  String dev = s.substring(0, sp);
  JsonDocument d;
  if (deserializeJson(d, s.substring(sp + 1))) { Serial.println("ERROR invalid JSON rejected: " + s); return; }
  const char* cid = d["cmd_id"] | "";
  JsonVariant v = d["values"];
  if (dev == "lamp" && v["on"].is<bool>()) setLamp(v["on"], cid);
  else if (dev == "fan" && v["on"].is<bool>()) {
    bool on = v["on"]; paused = false; overrideOn = on; overrideOff = !on; setFan(on, cid);
  }
  else if (dev == "door" && v["reset_lockout"].is<bool>()) { if (lockout) endLockout("owner_reset", cid); else Serial.println("no lockout active"); }
  else if (dev == "door" && v["open"].is<bool>()) {
    bool want = v["open"];
    if (want && lockout) { Serial.println("ERROR door locked out"); return; }
    setDoor(want, cid);
  }
  else if (dev == "buzzer" && v["mode"].is<const char*>()) {
    setBuzzer(v["mode"], cid);
    if (String((const char*)v["mode"]) == "off") s6Alarm = false;   // owner silences the S6 alarm
  }
  else if (dev == "kbuzzer") { silenceKitAlarm(); Serial.println("kitchen buzzer off"); }
  else if (dev == "valve" && v["open"].is<bool>()) {
    bool want = v["open"];
    if (want && smoothed() >= GAS_ATTENTION) { Serial.println("ERROR reset refused: air not safe"); return; }
    setValve(want, cid);
    if (want) silenceKitAlarm();
  }
  else if (dev == "mode" && v["mode"].is<const char*>()) setMode(String((const char*)v["mode"]));
  else if (dev == "settings") {
    if (v["gas_attention"].is<int>()) GAS_ATTENTION = v["gas_attention"];
    if (v["gas_critical"].is<int>())  GAS_CRITICAL  = v["gas_critical"];
    if (v["temp_high"].is<float>())   TEMP_HIGH = v["temp_high"];
    if (v["temp_low"].is<float>())    TEMP_LOW  = v["temp_low"];
    Serial.printf("settings: gas %d/%d temp %.1f/%.1f\n", GAS_ATTENTION, GAS_CRITICAL, TEMP_HIGH, TEMP_LOW);
  }
  else Serial.println("ERROR unknown command ignored");
}

// ================= MQTT callbacks and reconnection =================
void onMqttMessage(char* topic, byte* payload, unsigned int len) {
  String t(topic), body;
  for (unsigned int i = 0; i < len; i++) body += (char)payload[i];
  String sys = String(MQTT_PREFIX) + "/home/system/";                   // CHANGED: retained mode and settings (cahier 6.2, 6.5)
  if (t == sys + "mode")     { Serial.println("MQTT mode " + body);     handleLine("mode " + body);     return; }
  if (t == sys + "settings") { Serial.println("MQTT settings " + body); handleLine("settings " + body); return; }
  String rest = t.substring(String(MQTT_PREFIX).length() + 6);   // after "<prefix>/home/"
  int s1 = rest.indexOf('/'), s2 = rest.indexOf('/', s1 + 1);
  if (s1 < 0 || s2 < 0) return;
  String room = rest.substring(0, s1), dev = rest.substring(s1 + 1, s2), ch = rest.substring(s2 + 1);
  if (ch != "cmd" || !mqttRoomEnabled(room.c_str())) return;
  Serial.println("MQTT cmd " + room + "/" + dev + " " + body);
  handleLine(dev + " " + body);                 // same path as the serial commands
}

void publishAllStates() {                       // retained states, republished on every (re)connection
  emitBool("bathroom", "lamp", "state", "on", lampOn);
  emitBool("bedroom", "fan", "state", "on", fanOn);
  emitBool("bedroom", "window", "state", "open", windowOpen);
  { JsonDocument v; v["open"] = doorOpen; v["lockout"] = lockout; emit("entrance", "door", "state", v); }
  emitStr("entrance", "buzzer", "state", "mode", (lockout || s6Alarm) ? "alarm" : "off");
  emitBool("kitchen", "valve", "state", "open", valveOpen);
  emitStr("kitchen", "led", "state", "color", led.c_str());
}

void mqttTick(unsigned long now) {
  static bool wasConnected = false;
  if (mqtt.connected()) { wasConnected = true; mqtt.loop(); return; }
  if (wasConnected) { wasConnected = false; Serial.printf("MQTT lost, state=%d\n", mqtt.state()); }
  if (WiFi.status() != WL_CONNECTED || now - lastMqttTry < 2000) return;
  lastMqttTry = now;
  Serial.println("MQTT connecting...");
  // CHANGED: status messages follow the cahier format (id, ts, values); the offline one has no ts (fixed at connect time)
  if (mqtt.connect(CLIENT_ID, MQTT_USER, MQTT_PASS, willTopic.c_str(), 1, true,
                   "{\"id\":\"system-esp32-01\",\"values\":{\"online\":false}}")) {
    Serial.println("MQTT connected");
    String on = "{\"id\":\"system-esp32-01\",\"ts\":\"" + isoNow() + "\",\"values\":{\"online\":true}}";
    mqtt.publish(willTopic.c_str(), on.c_str(), true);
    Serial.println(willTopic + " " + on);
    mqtt.subscribe((String(MQTT_PREFIX) + "/home/+/+/cmd").c_str(), 1);
    mqtt.subscribe((String(MQTT_PREFIX) + "/home/system/mode").c_str(), 1);      // CHANGED
    mqtt.subscribe((String(MQTT_PREFIX) + "/home/system/settings").c_str(), 1);  // CHANGED
    publishAllStates();
  } else {
    char err[100];
    tlsClient.lastError(err, 100);
    Serial.printf("MQTT failed, rc=%d | WiFi=%d | time=%ld | tls=%s\n",
                  mqtt.state(), WiFi.status(), (long)time(nullptr), err);
  }
}

void setup() {
  // FIRST: relays in a known, safe state (valve closed, fan off)
  pinMode(VALVE_PIN, OUTPUT); digitalWrite(VALVE_PIN, VALVE_CLOSED_LEVEL);
  pinMode(FAN_PIN, OUTPUT);   digitalWrite(FAN_PIN, FAN_OFF_LEVEL);
  pinMode(LAMP_PIN, OUTPUT);  digitalWrite(LAMP_PIN, LOW);
  pinMode(TRIG_PIN, OUTPUT);  pinMode(ECHO_PIN, INPUT);
  pinMode(WINDOW_PIN, INPUT_PULLUP);
  pinMode(ENT_BUZZER, OUTPUT); pinMode(KIT_BUZZER, OUTPUT);
  pinMode(LED_R, OUTPUT); pinMode(LED_G, OUTPUT); pinMode(LED_B, OUTPUT);
  Serial.begin(115200);
  ledHW(led);
  dht.begin();
  SPI.begin(); rfid.PCD_Init();
  door.attach(SERVO_PIN); door.write(DOOR_CLOSED_DEG);
  for (int i = 0; i < N; i++) { gbuf[i] = analogRead(MQ2_PIN); delay(20); }

  WiFi.begin(WIFI_SSID, WIFI_PASS, 6);
  for (int i = 0; i < 20 && WiFi.status() != WL_CONNECTED; i++) delay(500);
  configTime(0, 0, "pool.ntp.org");
  for (int i = 0; i < 20 && time(nullptr) < 1700000000; i++) delay(500);   // TLS needs the right time
  tlsClient.setCACert(EMQX_CA_CERT);
  mqtt.setServer(MQTT_HOST, MQTT_PORT);
  mqtt.setCallback(onMqttMessage);
  mqtt.setBufferSize(512);
  mqtt.setKeepAlive(30);
  mqtt.setSocketTimeout(3);

  windowOpen = winRaw = digitalRead(WINDOW_PIN) == HIGH;
  emitBool("bathroom", "lamp", "state", "on", false);
  emitBool("bedroom", "fan", "state", "on", false);
  emitBool("bedroom", "window", "state", "open", windowOpen);
  { JsonDocument v; v["open"] = false; v["lockout"] = false; emit("entrance", "door", "state", v); }
  emitStr("entrance", "buzzer", "state", "mode", "off");
  emitBool("kitchen", "valve", "state", "open", false);
  emitStr("kitchen", "led", "state", "color", led.c_str());
#if STANDALONE_DEMO
  if (smoothed() < GAS_ATTENTION) setValve(true, nullptr);   // demo: start with gas available
#endif
}

void loop() {
  unsigned long now = millis();

  while (Serial.available()) {
    char c = Serial.read();
    if (c == '\n') { line.trim(); if (line.length()) handleLine(line); line = ""; }
    else line += c;
  }

  mqttTick(now);

  buzzerTick();
  if (doorOpen && (long)(now - closeAt) >= 0) setDoor(false, nullptr);
  if (lockout && (long)(now - lockoutEnd) >= 0) endLockout("timeout", nullptr);
  if (arming && (long)(now - armEnd) >= 0) {
    arming = false;
    Serial.println("[demo platform] system ARMED");
    bedAbsence();                              // comfort rules stop now: fan off
    if (lampOn) setLamp(false, nullptr);
  }

  if (rfid.PICC_IsNewCardPresent() && rfid.PICC_ReadCardSerial()) {
    String uid;
    for (byte i = 0; i < rfid.uid.size; i++) { char b[3]; sprintf(b, "%02X", rfid.uid.uidByte[i]); uid += b; }
    rfid.PICC_HaltA();
    if (!(uid == lastUid && now - lastUidT < SAME_CARD_MS)) {
      lastUid = uid; lastUidT = now;
      emitStr("entrance", "rfid", "event", "uid", uid.c_str());
#if STANDALONE_DEMO
      char id[12]; snprintf(id, 12, "local-%d", ++localCmd);
      if (lockout) setBuzzer("long", id);                      // S4: any card gets a long beep
      else if (isDemoValid(uid)) {
        if (sysMode == "absence") disarm("valid card");        // S3 + S6: also disarms
        setDoor(true, id); setBuzzer("beep", id);
      } else {
        if (noteInvalid(now)) startLockout();
        else setBuzzer("error", id);
      }
#endif
    }
  }

  bathTick(now);
  bedTick(now);
  kitTick(now);
}