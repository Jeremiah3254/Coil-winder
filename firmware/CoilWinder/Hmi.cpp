// Hmi.cpp — LCD1602 (16 x 2 characters) + KY-040 knob menu.
// Status screen: click = menu (idle/ready/done), pause (winding), resume (paused);
// hold = stop (running) or clear a fault.
// Menu: turn to move, click to select or edit, hold to go back.
// Profile = pick a saved profile to load. Save profile = pick a slot to save the current settings in.
// Setup = the machine's own settings and the tests that find them (see the README's first-run section).
// LCD_USE_I2C in config.h picks a plain 16-pin module (LiquidCrystal) or an I2C backpack (LiquidCrystal_I2C).
#include "Hmi.h"
#include <Arduino.h>
#include <math.h>
#include <string.h>
#include "Machine.h"
#include "Protocol.h"
#include "config.h"
#if LCD_USE_I2C
#include <LiquidCrystal_I2C.h>
#include <Wire.h>
#else
#include <LiquidCrystal.h>
#endif

// ---- Module tunables ----
constexpr int32_t  STEP_TURNS          = 10;
constexpr int32_t  STEP_TURNS_FAST     = 100;   // when the knob is spun quickly
constexpr uint32_t FAST_KNOB_MS        = 120;   // detents closer together than this count as "spun quickly"
constexpr float    STEP_PITCH_MM       = 0.005f;
constexpr float    STEP_WIDTH_MM       = 0.5f;
constexpr float    STEP_OFFSET_MM      = 0.5f;
constexpr float    STEP_RPM            = 10.0f;
constexpr float    STEP_RAMP           = 5.0f;
constexpr float    STEP_JOG_MM         = 0.5f;
constexpr float    STEP_STEPS_PER_MM   = 0.5f;
constexpr float    STEP_STEPS_PER_MM_FAST = 10.0f;
constexpr float    STEP_TRAVEL_MM      = 1.0f;
constexpr float    STEP_TRAVEL_MM_FAST = 10.0f;
constexpr float    STEP_MEASURED_MM    = 0.1f;
constexpr float    STEP_MEASURED_MM_FAST = 1.0f;
constexpr uint32_t TOAST_MS            = 2500;  // how long a Setup action's result shows on line 2
constexpr uint8_t  MENU_ROWS           = LCD_ROWS;
constexpr uint32_t LCD_I2C_TIMEOUT_US  = 3000;  // a loose LCD wire can't freeze the machine
constexpr uint32_t MSG_SCROLL_MS       = 350;   // messages longer than 16 characters scroll one step this often
constexpr uint8_t  MSG_SCROLL_GAP      = 3;     // blank characters between the end of a scrolling message and its start

namespace {
#if LCD_USE_I2C
LiquidCrystal_I2C g_lcd(LCD_I2C_ADDR, LCD_COLS, LCD_ROWS);
#else
LiquidCrystal g_lcd(PIN_LCD_RS, PIN_LCD_E, PIN_LCD_D4, PIN_LCD_D5, PIN_LCD_D6, PIN_LCD_D7);
#endif
Machine* g_m = nullptr;

// ---------------- inputs, sampled by Timer2 at 1 kHz ----------------
volatile int16_t g_detents = 0;
volatile bool g_click = false, g_hold = false;
volatile bool g_knobReverse = false;
uint8_t g_encPrev = 0;
int8_t g_encAcc = 0;
bool g_btnRaw = false, g_btnStable = false, g_holdFired = false;
uint16_t g_btnChangeMs = 0, g_btnDownMs = 0, g_ms = 0;
const int8_t QDEC[16] = {0, -1, 1, 0, 1, 0, 0, -1, -1, 0, 0, 1, 0, 1, -1, 0};

enum class Screen : uint8_t { Status, Menu, Edit, Jog, Pick, Setup, SetupEdit, Inputs, Measure };
// Main menu. Turns..Ramp are values edited on the Edit screen; Direction toggles on click.
enum Item : uint8_t { I_HOME, I_START, I_PROFILE, I_TURNS, I_PITCH, I_WIDTH, I_OFFSET, I_RPM, I_RAMP, I_DIR,
                      I_JOG, I_SAVE, I_SETUP, I_BACK, I_COUNT };
const char* const LABELS[I_COUNT] = {HAS_HOME_SWITCH ? "Home axis" : "Set home here",
                                     "Start wind", "Profile", "Turns", "Wire mm", "Width mm", "Start mm",
                                     "RPM", "Ramp", "Direction", "Jog guide", "Save profile", "Setup", "Back"};
// Setup menu, in the order you go through it on a new machine.
enum SItem : uint8_t { S_INPUTS, S_STOPBTN, S_MANBTN, S_SPINSTEP, S_SPINTEST, S_SPINDIR, S_STEPSMM,
                       S_MOVETEST, S_GUIDEDIR, S_HOME, S_JOG, S_SETEND, S_TRAVEL, S_MAXRPM, S_KNOBDIR, S_DONE,
                       S_BACK, S_COUNT };
const char* const SLABELS[S_COUNT] = {"Test buttons", "Stop btn", "Manual btn", "Spin step",
                                      "Spin 10 turns", "Spin dir", "Steps/mm", "Move 20mm", "Guide dir",
                                      "Set home here", "Jog guide", "Set end here", "Travel", "Max RPM",
                                      "Knob dir", "Setup done", "Back"};
Screen g_screen = Screen::Status;
Screen g_jogReturn = Screen::Menu;
uint8_t g_cursor = 0, g_top = 0;
uint8_t g_sCursor = 0, g_sTop = 0;
uint32_t g_lastDrawMs = 0;
uint32_t g_lastEditMs = 0;
uint32_t g_toastUntilMs = 0;
bool g_dirty = true;
bool g_pickSave = false;  // Pick screen: false = load a profile, true = save the working settings
uint8_t g_pickSlot = 0;
MachineSetup g_draft{};   // Setup value being edited
float g_measured = SETUP_TEST_MOVE_MM;

// What is on the LCD now vs. what this refresh wants. Only changed characters are sent.
char g_shown[LCD_ROWS][LCD_COLS + 1];
char g_next[LCD_ROWS][LCD_COLS + 1];
}  // namespace

ISR(TIMER2_COMPA_vect) {
  g_ms++;
  const uint8_t cur = (uint8_t)((digitalRead(PIN_ENC_CLK) << 1) | digitalRead(PIN_ENC_DT));
  g_encAcc += QDEC[(g_encPrev << 2) | cur];
  g_encPrev = cur;
  if (cur == 0b11 || (ENC_TRANSITIONS_PER_DETENT == 2 && cur == 0b00)) {
    const int8_t th = ENC_TRANSITIONS_PER_DETENT / 2;
    if (g_encAcc >= th) g_detents = g_detents + (g_knobReverse ? -1 : 1);
    else if (g_encAcc <= -th) g_detents = g_detents + (g_knobReverse ? 1 : -1);
    g_encAcc = 0;
  }
  const bool pressed = digitalRead(PIN_ENC_SW) == LOW;
  if (pressed != g_btnRaw) { g_btnRaw = pressed; g_btnChangeMs = g_ms; }
  if (pressed != g_btnStable && (uint16_t)(g_ms - g_btnChangeMs) >= BUTTON_DEBOUNCE_MS) {
    g_btnStable = pressed;
    if (pressed) { g_btnDownMs = g_ms; g_holdFired = false; }
    else if (!g_holdFired) g_click = true;
  }
  if (g_btnStable && !g_holdFired && (uint16_t)(g_ms - g_btnDownMs) >= LONG_PRESS_MS) { g_holdFired = true; g_hold = true; }
  Protocol::drainRxFromIsr();  // USB bytes into the protocol's bigger buffer, even while loop() is busy
}

namespace {
float clampf(float v, float lo, float hi) {
  if (hi < lo) hi = lo;  // nothing fits: Start explains why ("Offset + width too long")
  return v < lo ? lo : (v > hi ? hi : v);
}
float snap(float v, float step) { return roundf(v / step) * step; }
bool isValue(uint8_t i) { return i >= I_TURNS && i <= I_RAMP; }
bool isSetupValue(uint8_t i) { return i == S_SPINSTEP || i == S_STEPSMM || i == S_TRAVEL || i == S_MAXRPM; }
void toast() { g_toastUntilMs = millis() + TOAST_MS; }

// ---------------- 16 x 2 text buffer ----------------
void clearNext() {
  for (uint8_t r = 0; r < LCD_ROWS; r++) {
    memset(g_next[r], ' ', LCD_COLS);
    g_next[r][LCD_COLS] = '\0';
  }
}

void put(uint8_t row, uint8_t col, const char* s) {
  while (*s && col < LCD_COLS) g_next[row][col++] = *s++;
}

void putRight(uint8_t row, const char* s) {
  const size_t n = strlen(s);
  put(row, n >= LCD_COLS ? 0 : (uint8_t)(LCD_COLS - n), s);
}

// Fits on the line: shown as is. Too long: scrolls right-to-left in a loop.
void putScrolling(uint8_t row, const char* s) {
  const size_t n = strlen(s);
  if (n <= LCD_COLS) {
    put(row, 0, s);
    return;
  }
  const size_t loop = n + MSG_SCROLL_GAP;
  const size_t start = (size_t)((millis() / MSG_SCROLL_MS) % loop);
  for (uint8_t c = 0; c < LCD_COLS; c++) {
    const size_t i = (start + c) % loop;
    g_next[row][c] = i < n ? s[i] : ' ';
  }
}

void flush() {
  for (uint8_t r = 0; r < LCD_ROWS; r++) {
    uint8_t first = LCD_COLS, last = 0;
    for (uint8_t c = 0; c < LCD_COLS; c++) {
      if (g_next[r][c] != g_shown[r][c]) {
        if (first == LCD_COLS) first = c;
        last = c;
      }
    }
    if (first == LCD_COLS) continue;
    g_lcd.setCursor(first, r);
    for (uint8_t c = first; c <= last; c++) g_lcd.write((uint8_t)g_next[r][c]);
    memcpy(g_shown[r], g_next[r], LCD_COLS + 1);
  }
}

// ---------------- menu values ----------------
void valueText(uint8_t i, char* buf, size_t n) {
  const Recipe& r = g_m->recipe();
  switch (i) {
    case I_PROFILE:  // active profile's name (drawList adds * when the settings differ from what is saved)
      g_m->profileName(g_m->activeProfile(), buf, n);
      if (buf[0] == '\0') strncpy(buf, "unsaved", n);
      break;
    case I_TURNS: snprintf(buf, n, "%ld", (long)r.turns); break;
    case I_PITCH: dtostrf(r.pitchMm, 1, 3, buf); break;
    case I_WIDTH: dtostrf(r.widthMm, 1, 1, buf); break;
    case I_OFFSET: dtostrf(r.offsetMm, 1, 1, buf); break;
    case I_RPM: dtostrf(r.rpm, 1, 0, buf); break;
    case I_RAMP: dtostrf(r.rampRpmS, 1, 0, buf); break;
    case I_DIR: strncpy(buf, r.ccw ? "CCW" : "CW", n); break;
    default: buf[0] = '\0';
  }
  buf[n - 1] = '\0';
}

void setupValueText(uint8_t i, const MachineSetup& s, char* buf, size_t n) {
  switch (i) {
    case S_STOPBTN: strncpy(buf, s.stopButton ? "yes" : "no", n); break;
    case S_MANBTN: strncpy(buf, s.manualButton ? "yes" : "no", n); break;
    case S_SPINSTEP:
      if (s.spindleMicrosteps == 1) strncpy(buf, "full", n);
      else snprintf(buf, n, "1/%u", (unsigned)s.spindleMicrosteps);
      break;
    case S_SPINDIR: strncpy(buf, s.spindleReverse ? "rev" : "norm", n); break;
    case S_STEPSMM: dtostrf(s.guideStepsPerMm, 1, 1, buf); break;
    case S_GUIDEDIR: strncpy(buf, s.guideReverse ? "rev" : "norm", n); break;
    case S_TRAVEL: snprintf(buf, n, "%ld", (long)lroundf(s.travelMm)); break;
    case S_MAXRPM: snprintf(buf, n, "%ld", (long)lroundf(s.maxRpm)); break;
    case S_KNOBDIR: strncpy(buf, s.knobReverse ? "rev" : "norm", n); break;
    case S_DONE: strncpy(buf, s.done ? "yes" : "no", n); break;
    default: buf[0] = '\0';
  }
  buf[n - 1] = '\0';
}

void adjust(uint8_t i, int16_t d, bool fast) {
  Recipe& r = g_m->recipe();
  const RecipeLimits L = g_m->limits();
  switch (i) {
    case I_TURNS: {
      const int32_t t = r.turns + (int32_t)d * (fast ? STEP_TURNS_FAST : STEP_TURNS);
      r.turns = t < 1 ? 1 : (t > WINDPLAN_MAX_TURNS ? WINDPLAN_MAX_TURNS : t);
      break;
    }
    case I_PITCH: r.pitchMm = clampf(snap(r.pitchMm + d * STEP_PITCH_MM, STEP_PITCH_MM), WINDPLAN_MIN_PITCH_MM, WINDPLAN_MAX_PITCH_MM); break;
    case I_WIDTH: r.widthMm = clampf(snap(r.widthMm + d * STEP_WIDTH_MM, STEP_WIDTH_MM), r.pitchMm, L.maxTravelMm - r.offsetMm); break;
    case I_OFFSET: r.offsetMm = clampf(snap(r.offsetMm + d * STEP_OFFSET_MM, STEP_OFFSET_MM), L.minOffsetMm, L.maxTravelMm - r.widthMm); break;
    case I_RPM: r.rpm = clampf(r.rpm + d * STEP_RPM, L.rpmMin, L.rpmMax); break;
    case I_RAMP: r.rampRpmS = clampf(snap(r.rampRpmS + d * STEP_RAMP, STEP_RAMP), SPINDLE_RAMP_MIN, SPINDLE_RAMP_MAX); break;
    default: break;
  }
}

void adjustSetup(uint8_t i, int16_t d, bool fast) {
  MachineSetup& s = g_draft;
  switch (i) {
    case S_SPINSTEP: {  // 1, 2, 4, 8, 16, 32
      int8_t p = 0;
      while ((1 << p) < s.spindleMicrosteps && p < 5) p++;
      p = (int8_t)(p + d);
      p = p < 0 ? 0 : (p > 5 ? 5 : p);
      s.spindleMicrosteps = (uint8_t)(1 << p);
      break;
    }
    case S_STEPSMM:
      s.guideStepsPerMm = clampf(s.guideStepsPerMm + d * (fast ? STEP_STEPS_PER_MM_FAST : STEP_STEPS_PER_MM),
                                 SETUP_STEPS_PER_MM_MIN, SETUP_STEPS_PER_MM_MAX);
      break;
    case S_TRAVEL:
      s.travelMm = clampf(snap(s.travelMm + d * (fast ? STEP_TRAVEL_MM_FAST : STEP_TRAVEL_MM), STEP_TRAVEL_MM),
                          SETUP_TRAVEL_MIN, SETUP_TRAVEL_MAX);
      break;
    case S_MAXRPM: s.maxRpm = clampf(s.maxRpm + d * STEP_RPM, SPINDLE_RPM_MIN, SPINDLE_RPM_LIMIT); break;
    default: break;
  }
}

void openPicker(bool save) {
  g_pickSave = save;
  g_pickSlot = g_m->activeProfile();
  g_screen = Screen::Pick;
}

void activate(uint8_t i) {
  switch (i) {
    case I_HOME: g_m->home(); g_screen = Screen::Status; break;
    case I_START: g_m->start(); g_screen = Screen::Status; break;
    case I_PROFILE: if (g_m->recipeEditable()) openPicker(false); break;
    case I_DIR: if (g_m->recipeEditable()) g_m->recipe().ccw = !g_m->recipe().ccw; break;
    case I_JOG: g_jogReturn = Screen::Menu; g_screen = Screen::Jog; break;
    case I_SAVE: if (g_m->recipeEditable()) openPicker(true); break;
    case I_SETUP: g_screen = Screen::Setup; break;
    case I_BACK: g_screen = Screen::Status; break;
    default: if (isValue(i) && g_m->recipeEditable()) g_screen = Screen::Edit; break;
  }
}

// Setup items: toggles apply and save at once; values open SetupEdit; tests show their result on line 2.
void activateSetup(uint8_t i) {
  MachineSetup s = g_m->setup();
  switch (i) {
    case S_INPUTS: g_screen = Screen::Inputs; return;
    case S_STOPBTN: s.stopButton = !s.stopButton; g_m->applySetup(s); break;
    case S_MANBTN: s.manualButton = !s.manualButton; g_m->applySetup(s); break;
    case S_SPINDIR: s.spindleReverse = !s.spindleReverse; g_m->applySetup(s); break;
    case S_GUIDEDIR: s.guideReverse = !s.guideReverse; g_m->applySetup(s); break;
    case S_KNOBDIR: s.knobReverse = !s.knobReverse; g_m->applySetup(s); break;
    case S_SPINTEST: g_m->testSpin(SETUP_TEST_TURNS); break;
    case S_MOVETEST:
      if (g_m->testMove(SETUP_TEST_MOVE_MM)) {
        g_measured = SETUP_TEST_MOVE_MM;
        g_screen = Screen::Measure;
        return;
      }
      break;
    case S_HOME: g_m->home(); break;
    case S_JOG: g_jogReturn = Screen::Setup; g_screen = Screen::Jog; return;
    case S_SETEND: g_m->setTravelEnd(); break;
    case S_DONE: g_m->markSetupDone(); break;
    case S_BACK: g_screen = Screen::Menu; return;
    default:
      if (isSetupValue(i)) {
        g_draft = s;
        g_screen = Screen::SetupEdit;
      }
      return;
  }
  toast();
}

void moveCursor(uint8_t& cursor, uint8_t& top, uint8_t count, int16_t d) {
  const int16_t c = (int16_t)cursor + d;
  cursor = (uint8_t)(c < 0 ? 0 : (c >= count ? count - 1 : c));
  if (cursor < top) top = cursor;
  if (cursor >= top + MENU_ROWS) top = cursor - MENU_ROWS + 1;
}

void handleInputs() {
  int16_t d;
  bool click, hold;
  noInterrupts();
  d = g_detents; g_detents = 0;
  click = g_click; g_click = false;
  hold = g_hold; g_hold = false;
  interrupts();
  if (d == 0 && !click && !hold) return;
  g_dirty = true;
  const MachineState s = g_m->state();
  const uint32_t now = millis();
  const bool fast = now - g_lastEditMs < FAST_KNOB_MS;
  if (d != 0) g_lastEditMs = now;
  switch (g_screen) {
    case Screen::Status:
      if (click) {
        if (s == MachineState::Winding || s == MachineState::Positioning) g_m->pause();
        else if (s == MachineState::Paused) g_m->resume();
        else if (s == MachineState::Idle || s == MachineState::Ready || s == MachineState::Done) {
          g_screen = Screen::Menu; g_cursor = 0; g_top = 0;
        }
      }
      if (hold) {
        if (s == MachineState::Fault || s == MachineState::EStop) g_m->reset();
        else g_m->stop();
      }
      break;
    case Screen::Menu:
      if (d != 0) moveCursor(g_cursor, g_top, I_COUNT, d);
      if (click) activate(g_cursor);
      if (hold) g_screen = Screen::Status;
      break;
    case Screen::Edit:
      if (!g_m->recipeEditable()) {  // a wind was started meanwhile (from the app): no changes mid-coil
        g_screen = Screen::Status;
        break;
      }
      if (d != 0) adjust(g_cursor, d, fast);
      if (click || hold) g_screen = Screen::Menu;
      break;
    case Screen::Jog:
      if (d != 0) g_m->jogTraverse(d * STEP_JOG_MM);
      if (click || hold) g_screen = g_jogReturn;
      break;
    case Screen::Pick:
      if (d != 0) {
        const int16_t p = (int16_t)g_pickSlot + d;
        g_pickSlot = (uint8_t)(p < 0 ? 0 : (p >= PROFILE_SLOTS ? PROFILE_SLOTS - 1 : p));
      }
      if (click) {
        if (g_pickSave) g_m->saveProfile(g_pickSlot, "");
        else g_m->loadProfile(g_pickSlot);
        g_screen = Screen::Status;  // shows "Saved ..." / "Loaded ..." or why not
      }
      if (hold) g_screen = Screen::Menu;
      break;
    case Screen::Setup:
      if (d != 0) moveCursor(g_sCursor, g_sTop, S_COUNT, d);
      if (click) activateSetup(g_sCursor);
      if (hold) g_screen = Screen::Menu;
      break;
    case Screen::SetupEdit:
      if (d != 0) adjustSetup(g_sCursor, d, fast);
      if (click) { g_m->applySetup(g_draft); toast(); g_screen = Screen::Setup; }
      if (hold) g_screen = Screen::Setup;  // cancel
      break;
    case Screen::Inputs:
      if (click || hold) g_screen = Screen::Setup;
      break;
    case Screen::Measure:
      if (d != 0) g_measured = clampf(snap(g_measured + d * (fast ? STEP_MEASURED_MM_FAST : STEP_MEASURED_MM), STEP_MEASURED_MM),
                                      0.1f, SETUP_TEST_MOVE_MM * 50.0f);
      if (click) { g_m->calibrateGuide(SETUP_TEST_MOVE_MM, g_measured); toast(); g_screen = Screen::Setup; }
      if (hold) g_screen = Screen::Setup;  // cancel
      break;
  }
}

// ---------------- screens ----------------
// Line 1: state, "NH" = no home set yet.  Line 2: turns + layer while a coil is running, else the machine's message.
void drawStatus() {
  char line[32];
  const MachineState s = g_m->state();
  put(0, 0, Machine::stateName(s));
  if (!g_m->homed()) putRight(0, "NH");
  const bool running = s == MachineState::Positioning || s == MachineState::Winding || s == MachineState::Pausing ||
                       s == MachineState::Paused || s == MachineState::Stopping || s == MachineState::Done;
  if (running) {
    snprintf(line, sizeof line, "T%ld/%ld L%ld/%ld", (long)g_m->turnsDone(), (long)g_m->recipe().turns,
             (long)g_m->layerNumber(), (long)g_m->layerTotal());
    put(1, 0, line);
  } else {
    putScrolling(1, g_m->message());
  }
}

// A two-row window onto a list: "> label      value"
void drawList(const char* const* labels, uint8_t count, uint8_t cursor, uint8_t top, bool setupList) {
  char val[12];
  for (uint8_t row = 0; row < MENU_ROWS && top + row < count; row++) {
    const uint8_t i = top + row;
    put(row, 0, i == cursor ? ">" : " ");
    put(row, 1, labels[i]);
    if (setupList) setupValueText(i, g_m->setup(), val, sizeof val);
    else valueText(i, val, sizeof val);
    // Shorten the value so it never covers the label (profile names can be long). The Profile row keeps
    // room for a * that says the settings were changed and not saved yet.
    const bool star = !setupList && i == I_PROFILE && g_m->recipeChanged();
    const size_t room = LCD_COLS - 2 - strlen(labels[i]) - (star ? 1 : 0);
    if (strlen(val) > room) val[room] = '\0';
    if (star) strcat(val, "*");
    if (val[0]) putRight(row, val);
  }
}

void drawMenu() {
  char val[12], line[32];
  switch (g_screen) {
    case Screen::Jog:
      put(0, 0, "Jog  click=done");
      dtostrf(g_m->traverseMm(), 1, 2, val);
      snprintf(line, sizeof line, "X = %s mm", val);
      put(1, 0, line);
      return;
    case Screen::Edit:
      put(0, 0, "Set ");
      put(0, 4, LABELS[g_cursor]);
      valueText(g_cursor, val, sizeof val);
      put(1, 0, val);
      putRight(1, "click=OK");
      return;
    case Screen::SetupEdit:
      put(0, 0, "Set ");
      put(0, 4, SLABELS[g_sCursor]);
      setupValueText(g_sCursor, g_draft, val, sizeof val);
      put(1, 0, val);
      putRight(1, "click=OK");
      return;
    case Screen::Pick: {
      // Line 1: "Load profile  #3" / "Save profile  #3". Line 2: that slot's name, or (empty)
      char name[PROFILE_NAME_LEN + 1];
      put(0, 0, g_pickSave ? "Save profile" : "Load profile");
      snprintf(line, sizeof line, "#%u", (unsigned)(g_pickSlot + 1));
      putRight(0, line);
      g_m->profileName(g_pickSlot, name, sizeof name);
      put(1, 0, name[0] ? name : "(empty)");
      return;
    }
    case Screen::Inputs:
      // Press each button and watch it change to DN. Nothing changes: check its wire (Stop = pin 28, Manual = 31).
      g_m->muteButtons();
      put(0, 0, "Press a button:");
      snprintf(line, sizeof line, "Stop:%s  Man:%s", g_m->stopPressed() ? "DN" : "up", g_m->manualPressed() ? "DN" : "up");
      put(1, 0, line);
      return;
    case Screen::Measure:
      put(0, 0, "Moved how far?");
      dtostrf(g_measured, 1, 1, val);
      snprintf(line, sizeof line, "%s mm", val);
      put(1, 0, line);
      putRight(1, "click=OK");
      return;
    case Screen::Setup:
      drawList(SLABELS, S_COUNT, g_sCursor, g_sTop, true);
      break;
    default:
      drawList(LABELS, I_COUNT, g_cursor, g_top, false);
      break;
  }
  // Result of the last Setup action, on line 2 for a moment
  if ((int32_t)(g_toastUntilMs - millis()) > 0) {
    memset(g_next[1], ' ', LCD_COLS);
    putScrolling(1, g_m->message());
  }
}
}  // namespace

namespace Hmi {
void begin(Machine* machine) {
  g_m = machine;
  g_knobReverse = g_m->setup().knobReverse;
  pinMode(PIN_ENC_CLK, INPUT_PULLUP);
  pinMode(PIN_ENC_DT, INPUT_PULLUP);
  pinMode(PIN_ENC_SW, INPUT_PULLUP);
  g_encPrev = (uint8_t)((digitalRead(PIN_ENC_CLK) << 1) | digitalRead(PIN_ENC_DT));
  if (HAS_DISPLAY) {
#if LCD_USE_I2C
    g_lcd.init();  // also starts Wire
    Wire.setWireTimeout(LCD_I2C_TIMEOUT_US, true);
    g_lcd.backlight();
#else
    g_lcd.begin(LCD_COLS, LCD_ROWS);
#endif
    g_lcd.clear();
  }
  // Timer2: CTC, clk/64, 1 kHz input sampling
  noInterrupts();
  TCCR2A = _BV(WGM21);
  TCCR2B = _BV(CS22);
  OCR2A = 249;
  TIMSK2 = _BV(OCIE2A);
  interrupts();
}

void update() {
  if (g_m == nullptr) return;
  g_knobReverse = g_m->setup().knobReverse;
  handleInputs();
  if (!HAS_DISPLAY) return;
  const uint32_t now = millis();
  // The input test and test results change without the knob moving, so those screens redraw on the timer too
  if (!g_dirty && now - g_lastDrawMs < LCD_REFRESH_MS) return;
  clearNext();
  if (g_screen == Screen::Status) drawStatus(); else drawMenu();
  flush();
  g_lastDrawMs = now;
  g_dirty = false;
}
}  // namespace Hmi
