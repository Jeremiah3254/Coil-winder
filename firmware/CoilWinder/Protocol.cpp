// Protocol.cpp — USB serial, one JSON object per line. Commands are listed in the README.
#include "Protocol.h"
#include <Arduino.h>
#include <ArduinoJson.h>
#include <math.h>
#include <string.h>
#include "Machine.h"
#include "config.h"

// ---- Module tunables ----
constexpr size_t PROTO_LINE_MAX = 256;

namespace {
// Received bytes, filled by drainRxFromIsr(). 256 entries so the uint8_t indexes wrap by themselves.
volatile uint8_t g_rxRing[256];
volatile uint8_t g_rxHead = 0, g_rxTail = 0;

Machine* g_m = nullptr;
char g_line[PROTO_LINE_MAX];
size_t g_len = 0;
bool g_overflow = false;
uint32_t g_lastTelMs = 0;
MachineState g_lastState = MachineState::Idle;
FaultCode g_lastFault = FaultCode::None;
bool g_sentState = false;

float r3(float v) { return roundf(v * 1000.0f) / 1000.0f; }
void send(JsonDocument& d) { serializeJson(d, Serial); Serial.println(); }

void ack(const char* cmd, bool ok, const char* msg) {
  JsonDocument d;
  d["type"] = "ack"; d["cmd"] = cmd; d["ok"] = ok; d["msg"] = msg;
  send(d);
}

void putRecipe(JsonDocument& d, const Recipe& r) {
  d["turns"] = r.turns; d["pitch"] = r3(r.pitchMm); d["width"] = r3(r.widthMm);
  d["offset"] = r3(r.offsetMm); d["rpm"] = r3(r.rpm); d["ramp"] = r3(r.rampRpmS); d["ccw"] = r.ccw;
}

// The working recipe, which profile it came from, and the machine's limits (so the app can set its ranges).
void sendRecipe() {
  char name[PROFILE_NAME_LEN + 1];
  g_m->profileName(g_m->activeProfile(), name, sizeof name);
  JsonDocument d;
  d["type"] = "recipe";
  putRecipe(d, g_m->recipe());
  d["slot"] = g_m->activeProfile(); d["name"] = name; d["changed"] = g_m->recipeChanged();
  d["fw"] = FW_VERSION;
  const RecipeLimits L = g_m->limits();
  d["max_travel"] = r3(L.maxTravelMm); d["min_offset"] = MIN_FIRST_TURN_OFFSET_MM;
  d["rpm_min"] = r3(L.rpmMin); d["rpm_max"] = r3(L.rpmMax);
  d["ramp_min"] = SPINDLE_RAMP_MIN; d["ramp_max"] = SPINDLE_RAMP_MAX;
  d["setup_done"] = g_m->setup().done;
  send(d);
}

void sendSetup() {
  const MachineSetup& s = g_m->setup();
  JsonDocument d;
  d["type"] = "setup";
  d["spindle_usteps"] = s.spindleMicrosteps; d["steps_mm"] = r3(s.guideStepsPerMm); d["travel"] = r3(s.travelMm);
  d["max_rpm"] = r3(s.maxRpm); d["stop_btn"] = s.stopButton;
  d["manual_btn"] = s.manualButton; d["spindle_rev"] = s.spindleReverse; d["guide_rev"] = s.guideReverse;
  d["knob_rev"] = s.knobReverse; d["done"] = s.done;
  d["rpm_cap"] = r3(g_m->limits().rpmMax); d["homed"] = g_m->homed(); d["x"] = r3(g_m->traverseMm());
  send(d);
}

// Live state of the Stop and Manual buttons.
void sendInputs() {
  g_m->muteButtons();  // while the app's input test runs, Stop/Manual only show there
  JsonDocument d;
  d["type"] = "inputs";
  d["stop"] = g_m->stopPressed(); d["manual"] = g_m->manualPressed();
  send(d);
}

template <typename T>
bool takeField(JsonDocument& d, const char* key, T& out) {
  JsonVariant v = d[key];
  if (v.isNull()) return false;
  out = v.as<T>();
  return true;
}

// Copies any setup fields present in the command into a copy of the setup and applies it.
bool applySetupFields(JsonDocument& d) {
  MachineSetup s = g_m->setup();
  bool any = false;
  any |= takeField(d, "spindle_usteps", s.spindleMicrosteps);
  any |= takeField(d, "steps_mm", s.guideStepsPerMm);
  any |= takeField(d, "travel", s.travelMm);
  any |= takeField(d, "max_rpm", s.maxRpm);
  any |= takeField(d, "stop_btn", s.stopButton);
  any |= takeField(d, "manual_btn", s.manualButton);
  any |= takeField(d, "spindle_rev", s.spindleReverse);
  any |= takeField(d, "guide_rev", s.guideReverse);
  any |= takeField(d, "knob_rev", s.knobReverse);
  return !any || g_m->applySetup(s);
}

// Names of every slot ("" = empty) and which one is active.
void sendProfiles() {
  char name[PROFILE_NAME_LEN + 1];
  JsonDocument d;
  d["type"] = "profiles"; d["active"] = g_m->activeProfile(); d["changed"] = g_m->recipeChanged();
  JsonArray names = d["names"].to<JsonArray>();
  for (uint8_t i = 0; i < PROFILE_SLOTS; i++) {
    g_m->profileName(i, name, sizeof name);
    names.add(name);
  }
  send(d);
}

// One saved profile's values, without loading it (used by the app's backup).
bool sendProfile(uint8_t slot) {
  Recipe r;
  if (!g_m->profileRecipe(slot, r)) return false;
  char name[PROFILE_NAME_LEN + 1];
  g_m->profileName(slot, name, sizeof name);
  JsonDocument d;
  d["type"] = "profile"; d["slot"] = slot; d["name"] = name;
  putRecipe(d, r);
  send(d);
  return true;
}

void sendTelemetry() {
  JsonDocument d;
  d["type"] = "tel"; d["ms"] = millis();
  d["state"] = Machine::stateName(g_m->state()); d["fault"] = Machine::faultName(g_m->fault());
  d["turns"] = r3(g_m->turnsDone()); d["target"] = g_m->recipe().turns;
  d["layer"] = g_m->layerNumber(); d["layers"] = g_m->layerTotal();
  d["x"] = r3(g_m->traverseMm()); d["rpm"] = r3(g_m->rpm()); d["homed"] = g_m->homed();
  send(d);
}

void sendStateIfChanged() {
  const MachineState s = g_m->state();
  const FaultCode f = g_m->fault();
  if (g_sentState && s == g_lastState && f == g_lastFault) return;
  g_sentState = true; g_lastState = s; g_lastFault = f;
  JsonDocument d;
  d["type"] = "state"; d["state"] = Machine::stateName(s); d["fault"] = Machine::faultName(f); d["msg"] = g_m->message();
  send(d);
}

void sendSummaryIfReady() {
  RunSummary s;
  if (!g_m->takeSummary(s)) return;
  JsonDocument d;
  d["type"] = "done"; d["completed"] = s.completed; d["target"] = s.targetTurns;
  d["turns"] = r3(s.turnsWound); d["layers"] = s.layers; d["dur_ms"] = s.durationMs;
  send(d);
}

template <typename T>
void readField(JsonDocument& d, const char* key, T& out) {
  JsonVariant v = d[key];
  if (!v.isNull()) out = v.as<T>();
}

// Copies any recipe fields present in the command into the working recipe.
bool applyRecipe(JsonDocument& d) {
  if (!g_m->recipeEditable()) return false;
  Recipe& r = g_m->recipe();
  readField(d, "turns", r.turns); readField(d, "pitch", r.pitchMm); readField(d, "width", r.widthMm);
  readField(d, "offset", r.offsetMm); readField(d, "rpm", r.rpm); readField(d, "ramp", r.rampRpmS);
  readField(d, "ccw", r.ccw);
  return true;
}

void handleLine(char* line) {
  JsonDocument d;
  if (deserializeJson(d, line)) { ack("?", false, "bad JSON"); return; }
  const char* cmd = d["cmd"] | "";
  const uint8_t slot = d["slot"] | g_m->activeProfile();
  bool ok;
  if (!strcmp(cmd, "ping")) ok = true;
  else if (!strcmp(cmd, "get")) { sendRecipe(); ok = true; }
  else if (!strcmp(cmd, "set")) { ok = applyRecipe(d); if (ok) sendRecipe(); }
  else if (!strcmp(cmd, "start")) ok = applyRecipe(d) && g_m->start();
  else if (!strcmp(cmd, "home")) ok = g_m->home();
  else if (!strcmp(cmd, "pause")) ok = g_m->pause();
  else if (!strcmp(cmd, "resume")) ok = g_m->resume();
  else if (!strcmp(cmd, "stop")) ok = g_m->stop();
  else if (!strcmp(cmd, "reset")) ok = g_m->reset();
  else if (!strcmp(cmd, "jog")) ok = g_m->jogTraverse(d["mm"] | 0.0f);
  else if (!strcmp(cmd, "profiles")) { sendProfiles(); ok = true; }
  else if (!strcmp(cmd, "profile")) ok = sendProfile(slot);
  else if (!strcmp(cmd, "load")) { ok = g_m->loadProfile(slot); if (ok) { sendRecipe(); sendProfiles(); } }
  else if (!strcmp(cmd, "save")) { ok = g_m->saveProfile(slot, d["name"] | ""); if (ok) { sendRecipe(); sendProfiles(); } }
  else if (!strcmp(cmd, "erase")) { ok = g_m->eraseProfile(slot); if (ok) { sendRecipe(); sendProfiles(); } }
  else if (!strcmp(cmd, "setup")) { ok = applySetupFields(d); sendSetup(); sendRecipe(); }
  else if (!strcmp(cmd, "setup_done")) { ok = g_m->markSetupDone(); sendSetup(); sendRecipe(); }
  else if (!strcmp(cmd, "inputs")) { sendInputs(); ok = true; }
  else if (!strcmp(cmd, "test_spin")) ok = g_m->testSpin(d["turns"] | SETUP_TEST_TURNS);
  else if (!strcmp(cmd, "test_move")) ok = g_m->testMove(d["mm"] | SETUP_TEST_MOVE_MM);
  else if (!strcmp(cmd, "calibrate")) {
    ok = g_m->calibrateGuide(d["commanded"] | SETUP_TEST_MOVE_MM, d["measured"] | 0.0f);
    sendSetup();
  }
  else if (!strcmp(cmd, "set_end")) { ok = g_m->setTravelEnd(); sendSetup(); sendRecipe(); }
  else { ack(cmd, false, "unknown command"); return; }
  ack(cmd, ok, g_m->message());
}
}  // namespace

namespace Protocol {
void begin(Machine* machine) {
  g_m = machine;
  JsonDocument d;
  d["type"] = "hello"; d["fw"] = FW_VERSION;
  send(d);
  sendSetup();
  sendRecipe();
  sendProfiles();
}

void drainRxFromIsr() {
  while (Serial.available() > 0) {
    const uint8_t next = (uint8_t)(g_rxHead + 1);
    if (next == g_rxTail) break;  // ring full: leave the rest in Serial's own buffer
    g_rxRing[g_rxHead] = (uint8_t)Serial.read();
    g_rxHead = next;
  }
}

void update() {
  if (g_m == nullptr) return;
  while (g_rxTail != g_rxHead) {
    const char c = (char)g_rxRing[g_rxTail];
    g_rxTail = (uint8_t)(g_rxTail + 1);
    if (c == '\r') continue;
    if (c == '\n') {
      g_line[g_len] = '\0';
      if (!g_overflow && g_len > 0) handleLine(g_line);
      g_len = 0; g_overflow = false;
    } else if (g_len < PROTO_LINE_MAX - 1) {
      g_line[g_len++] = c;
    } else {
      g_overflow = true;
    }
  }
  sendStateIfChanged();
  sendSummaryIfReady();
  const uint32_t now = millis();
  if (now - g_lastTelMs >= TELEMETRY_PERIOD_MS) { g_lastTelMs = now; sendTelemetry(); }
}
}  // namespace Protocol
