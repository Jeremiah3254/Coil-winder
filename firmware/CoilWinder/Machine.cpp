// Machine.cpp — see Machine.h
#include "Machine.h"
#include <Arduino.h>
#include <EEPROM.h>
#include <math.h>
#include <string.h>
#include "SyncStepper.h"
#include "config.h"

// ---- Module tunables ----
constexpr uint16_t    STORE_MAGIC         = 0xC0E3;  // marks EEPROM that holds profiles (0xC0E2 = old single recipe)
constexpr uint16_t    SETUP_MAGIC         = 0x5E70;  // marks EEPROM that holds a machine setup
constexpr int         SETUP_ADDR          = 1024;    // after the profiles
constexpr uint8_t     ESTOP_CONFIRM_READS = 2;
constexpr float       HOMING_CLEAR_MM     = 5.0f;
constexpr const char* MSG_HOME_HINT       = HAS_HOME_SWITCH ? "Press: Home axis" : "Jog, Set home";
constexpr const char* MSG_HOME_FIRST      = HAS_HOME_SWITCH ? "Home first" : "Set home first";
constexpr const char* MSG_SETUP_FIRST     = "New machine: Menu > Setup";

namespace {
// ---- EEPROM layout: header, then PROFILE_SLOTS profiles; the machine setup at SETUP_ADDR ----
struct StoreHeader {
  uint16_t magic;
  uint8_t version;
  uint8_t active;  // slot loaded at power-up
};
struct Profile {
  char name[PROFILE_NAME_LEN + 1];  // "" = empty slot
  Recipe recipe;
};
struct SetupRecord {
  uint16_t magic;
  uint8_t version;
  MachineSetup setup;
};
constexpr int HEADER_ADDR = 0;
constexpr int slotAddr(uint8_t slot) { return (int)sizeof(StoreHeader) + slot * (int)sizeof(Profile); }
static_assert(sizeof(StoreHeader) + PROFILE_SLOTS * sizeof(Profile) <= SETUP_ADDR, "profiles overlap the setup");
static_assert(SETUP_ADDR + sizeof(SetupRecord) <= 4096, "setup doesn't fit in the Mega's EEPROM");

const Recipe DEFAULT_RECIPE = {DEFAULT_TURNS, DEFAULT_PITCH_MM, DEFAULT_WIDTH_MM, DEFAULT_OFFSET_MM,
                               DEFAULT_RPM,   DEFAULT_RAMP,     DEFAULT_CCW};
const MachineSetup DEFAULT_SETUP = {DEFAULT_SPINDLE_MICROSTEPS, DEFAULT_GUIDE_STEPS_PER_MM, DEFAULT_TRAVEL_MM,
                                    DEFAULT_MAX_RPM, DEFAULT_STOP_BUTTON,
                                    DEFAULT_MANUAL_BUTTON, false, false, false, false};

bool validMicrosteps(uint8_t m) { return m == 1 || m == 2 || m == 4 || m == 8 || m == 16 || m == 32; }

Profile readSlot(uint8_t slot) {
  Profile p;
  EEPROM.get(slotAddr(slot), p);
  p.name[PROFILE_NAME_LEN] = '\0';
  return p;
}

void writeActive(uint8_t slot) {
  StoreHeader h{STORE_MAGIC, PROFILE_STORE_VERSION, slot};
  EEPROM.put(HEADER_ADDR, h);
}

// Keeps printable ASCII the LCD can show, trims spaces, max PROFILE_NAME_LEN characters.
void cleanName(const char* in, char* out) {
  uint8_t n = 0;
  while (*in == ' ') in++;
  for (; *in && n < PROFILE_NAME_LEN; in++) {
    if (*in >= 32 && *in <= 126) out[n++] = *in;
  }
  while (n > 0 && out[n - 1] == ' ') n--;
  out[n] = '\0';
}
}  // namespace

void Machine::begin() {
  if (HAS_HOME_SWITCH) pinMode(PIN_LIMIT_HOME, INPUT_PULLUP);
  if (HAS_END_SWITCH) pinMode(PIN_LIMIT_END, INPUT_PULLUP);
  if (HAS_ESTOP) pinMode(PIN_ESTOP_SENSE, INPUT_PULLUP);
  pinMode(PIN_STOP_BUTTON, INPUT_PULLUP);  // pull-ups: a button that isn't fitted reads as never pressed
  pinMode(PIN_MANUAL_BUTTON, INPUT_PULLUP);
  SyncStepper::begin();
  loadSetup();
  loadProfiles();
  state_ = MachineState::Idle;
  setMessage(idleMessage());
}

// What the LCD says while waiting: do Setup on a new machine, else set home.
const char* Machine::idleMessage() const {
  if (!setup_.done) return MSG_SETUP_FIRST;
  return homed_ ? "Ready" : MSG_HOME_HINT;
}

// Spindle DIR level for the working recipe's CW/CCW. Only takes effect while the spindle is stopped.
void Machine::applyDirection() { SyncStepper::setInvert(SyncStepper::SPINDLE, setup_.spindleReverse != recipe_.ccw); }

int32_t Machine::spindleStepsPerRev() const { return MOTOR_FULL_STEPS * (int32_t)setup_.spindleMicrosteps; }
int32_t Machine::mmToSteps(float mm) const { return (int32_t)lroundf(mm * setup_.guideStepsPerMm); }
float Machine::spindleHz(float rpm) const { return rpm / 60.0f * spindleStepsPerRev(); }
float Machine::traverseHz(float mmPerS) const { return mmPerS * setup_.guideStepsPerMm; }

void Machine::setMessage(const char* m) {
  strncpy(message_, m, sizeof(message_) - 1);
  message_[sizeof(message_) - 1] = '\0';
}

RecipeLimits Machine::limits() const {
  RecipeLimits l;
  l.maxTravelMm = setup_.travelMm;
  l.minOffsetMm = MIN_FIRST_TURN_OFFSET_MM;
  l.rpmMin = SPINDLE_RPM_MIN;
  // Setup's limit, or less if the spindle's step size would need more steps per second than the Mega makes
  const float stepCap = MAX_STEP_RATE_HZ * 60.0f / spindleStepsPerRev();
  l.rpmMax = setup_.maxRpm < stepCap ? setup_.maxRpm : stepCap;
  return l;
}

bool Machine::homeSwitch() const { return HAS_HOME_SWITCH && digitalRead(PIN_LIMIT_HOME) == LIMIT_TRIGGERED_LEVEL; }
bool Machine::endSwitch() const { return HAS_END_SWITCH && digitalRead(PIN_LIMIT_END) == LIMIT_TRIGGERED_LEVEL; }

bool Machine::estopPressed() const {
  return HAS_ESTOP && digitalRead(PIN_ESTOP_SENSE) == ESTOP_ACTIVE_LEVEL;
}
bool Machine::stopPressed() const { return digitalRead(PIN_STOP_BUTTON) == BUTTON_ACTIVE_LEVEL; }
bool Machine::manualPressed() const { return digitalRead(PIN_MANUAL_BUTTON) == BUTTON_ACTIVE_LEVEL; }

bool Machine::estopActive() {
  if (estopPressed()) {
    if (estopCount_ < ESTOP_CONFIRM_READS) estopCount_++;
  } else {
    estopCount_ = 0;
  }
  return estopCount_ >= ESTOP_CONFIRM_READS;
}

// Debounced button: returns true while the button is held down. A button that is down from power-up is
// not reported until it has been seen released once.
bool Machine::readButton(Button& b, uint8_t pin) {
  const bool pressed = digitalRead(pin) == BUTTON_ACTIVE_LEVEL;
  const uint32_t now = millis();
  if (!b.started) {  // first reading: take it as the settled state, so a button held from power-up isn't armed
    b.started = true;
    b.raw = b.stable = b.wasDown = pressed;
    b.changeMs = now;
  }
  if (pressed != b.raw) {
    b.raw = pressed;
    b.changeMs = now;
  }
  if (b.stable != b.raw && now - b.changeMs >= BUTTON_DEBOUNCE_MS) b.stable = b.raw;
  if (!b.stable) b.armed = true;
  return b.stable && b.armed;
}

// Stop button: stops whatever is running (same as holding the knob).
// Manual winding button: spins the bobbin at MANUAL_WIND_RPM while held.
void Machine::updateButtons() {
  // While a button test is showing, Manual must not start the spindle. Stop always works.
  const bool muted = (int32_t)(muteUntilMs_ - millis()) > 0;
  if (setup_.stopButton) {
    const bool down = readButton(stopButton_, PIN_STOP_BUTTON);
    if (down && !stopButton_.wasDown && (busy() || state_ == MachineState::Paused)) stop();
    stopButton_.wasDown = down;
  }
  if (setup_.manualButton) {
    const bool down = readButton(manualButton_, PIN_MANUAL_BUTTON);
    if (!muted && down && !manualButton_.wasDown) startManual();
    else if (!down && manualButton_.wasDown && state_ == MachineState::Manual && !testSpinning_) stopManual();
    manualButton_.wasDown = down;
  }
}

void Machine::muteButtons() { muteUntilMs_ = millis() + 1500; }

bool Machine::startManual() {
  if (!(state_ == MachineState::Idle || state_ == MachineState::Ready || state_ == MachineState::Done) ||
      SyncStepper::busy()) {
    return false;
  }
  spindleBeforeManual_ = SyncStepper::position(SyncStepper::SPINDLE);
  applyDirection();  // same direction as the loaded profile winds
  SyncStepper::enable(true);
  SyncStepper::startContinuous(SyncStepper::SPINDLE, 1, spindleHz(MANUAL_WIND_RPM), spindleHz(SPINDLE_ACCEL_RPM_PER_S));
  state_ = MachineState::Manual;
  setMessage("Manual winding");
  return true;
}

void Machine::stopManual() {
  SyncStepper::requestStop();
  setMessage("Stopping...");
}

void Machine::hardFault(FaultCode f, const char* msg) {
  SyncStepper::hardStop();
  SyncStepper::enable(false);
  homed_ = false;
  if (runActive_) finishRun(false);
  fault_ = f;
  setMessage(msg);
  state_ = MachineState::Fault;
}

void Machine::checkLimits() {
  if (endSwitch()) hardFault(FaultCode::LimitHit, "END limit hit");
  else if (homeSwitch()) hardFault(FaultCode::LimitHit, "HOME limit hit");
}

void Machine::update() {
  SyncStepper::update();

  if (estopActive()) {
    if (state_ != MachineState::EStop) {
      SyncStepper::hardStop();
      SyncStepper::enable(false);
      homed_ = false;
      if (runActive_) finishRun(false);
      fault_ = FaultCode::EStop;
      testSpinning_ = false;
      setMessage("E-stop pressed");
      state_ = MachineState::EStop;
    }
    return;
  }

  updateButtons();

  switch (state_) {
    case MachineState::Homing:
      updateHoming();
      break;
    case MachineState::Idle:
    case MachineState::Ready:
    case MachineState::Done:
      if (SyncStepper::busy()) checkLimits();  // jogging
      break;
    case MachineState::Manual:
      if (!SyncStepper::busy()) {
        SyncStepper::setPosition(SyncStepper::SPINDLE, spindleBeforeManual_);  // manual turns don't count toward a coil
        state_ = homed_ ? MachineState::Ready : MachineState::Idle;
        setMessage(testSpinning_ ? "Spin test done" : idleMessage());
        testSpinning_ = false;
      }
      break;
    case MachineState::Positioning:
      checkLimits();
      if (state_ == MachineState::Positioning && !SyncStepper::busy()) {
        if (startLayer(0)) state_ = MachineState::Winding;
        else hardFault(FaultCode::LimitHit, "Could not start");
      }
      break;
    case MachineState::Winding:
      checkLimits();
      if (state_ != MachineState::Winding || SyncStepper::busy()) break;
      if (SyncStepper::position(SyncStepper::SPINDLE) == spindleTarget_ &&
          SyncStepper::position(SyncStepper::TRAVERSE) == traverseTarget_) {
        if (layerIndex_ + 1 < plan_.layerCount()) {
          startLayer(layerIndex_ + 1);
        } else {
          finishRun(true);
          state_ = MachineState::Done;
          setMessage("Coil complete");
        }
      } else {
        continueLayer();
      }
      break;
    case MachineState::Pausing:
      checkLimits();
      if (state_ == MachineState::Pausing && !SyncStepper::busy()) {
        state_ = MachineState::Paused;
        setMessage("Paused");
      }
      break;
    case MachineState::Stopping:
      if (!SyncStepper::busy()) {
        if (runActive_) finishRun(false);
        state_ = homed_ ? MachineState::Ready : MachineState::Idle;
        setMessage(homed_ ? "Stopped" : "Stopped. Home again");
      }
      break;
    default:
      break;
  }
}

void Machine::updateHoming() {
  const float hz = traverseHz(HOMING_SPEED_MM_S);
  const float acc = traverseHz(TRAVERSE_ACCEL_MM_S2);
  switch (homePhase_) {
    case HomePhase::Clear:
      if (!SyncStepper::busy()) {
        if (homeSwitch()) {
          hardFault(FaultCode::HomeFailed, "Home switch stuck");
        } else {
          homePhase_ = HomePhase::Seek;
          SyncStepper::setPosition(SyncStepper::TRAVERSE, 0);
          SyncStepper::startContinuous(SyncStepper::TRAVERSE, -1, hz, acc);
        }
      }
      break;
    case HomePhase::Seek:
      if (homeSwitch()) {
        SyncStepper::hardStop();
        SyncStepper::setPosition(SyncStepper::TRAVERSE, 0);  // trip point is 0 mm
        homePhase_ = HomePhase::Backoff;
        SyncStepper::startMove(0, mmToSteps(HOMING_BACKOFF_MM), hz, acc);
      } else if (endSwitch()) {
        hardFault(FaultCode::HomeFailed, "Wrong way: flip Guide dir");
      } else if (SyncStepper::position(SyncStepper::TRAVERSE) < -mmToSteps(HOMING_MAX_SEEK_MM)) {
        hardFault(FaultCode::HomeFailed, "Home switch not found");
      }
      break;
    case HomePhase::Backoff:
      if (!SyncStepper::busy()) {
        if (homeSwitch()) {
          hardFault(FaultCode::HomeFailed, "Switch did not release");
        } else {
          homed_ = true;
          state_ = MachineState::Ready;
          setMessage("Homed. Ready");
        }
      }
      break;
  }
}

bool Machine::moveTraverseTo(float mm) {
  if (mm < TRAVERSE_MIN_MM) mm = TRAVERSE_MIN_MM;
  if (mm > setup_.travelMm) mm = setup_.travelMm;
  const int32_t d = mmToSteps(mm) - SyncStepper::position(SyncStepper::TRAVERSE);
  if (d == 0) return true;
  return SyncStepper::startMove(0, d, traverseHz(TRAVERSE_MOVE_SPEED_MM_S), traverseHz(TRAVERSE_ACCEL_MM_S2));
}

bool Machine::startLayer(int32_t index) {
  LayerMove lm;
  if (!plan_.layer(index, lm)) return false;
  layerIndex_ = index;
  spindleTarget_ = (plan_.turnsBeforeLayer(index) + lm.turns) * spindleStepsPerRev();
  traverseTarget_ = lm.traverseEndSteps;
  return continueLayer();
}

bool Machine::continueLayer() {
  const int32_t dSp = spindleTarget_ - SyncStepper::position(SyncStepper::SPINDLE);
  const int32_t dTr = traverseTarget_ - SyncStepper::position(SyncStepper::TRAVERSE);
  return SyncStepper::startMove(dSp, dTr, spindleHz(recipe_.rpm), spindleHz(recipe_.rampRpmS));
}

void Machine::finishRun(bool completed) {
  summary_.completed = completed;
  summary_.targetTurns = recipe_.turns;
  summary_.turnsWound = turnsDone();
  summary_.layers = layerIndex_ + 1;
  summary_.durationMs = millis() - runStartMs_;
  summaryReady_ = true;
  runActive_ = false;
}

bool Machine::takeSummary(RunSummary& out) {
  if (!summaryReady_) return false;
  out = summary_;
  summaryReady_ = false;
  return true;
}

// ------------------------------- commands -------------------------------
bool Machine::home() {
  if (!(state_ == MachineState::Idle || state_ == MachineState::Ready || state_ == MachineState::Done)) {
    setMessage("Can't home now");
    return false;
  }
  if (!HAS_HOME_SWITCH) {
    // No limit switch: wherever the guide sits now becomes 0 mm. Jog it to the start end first.
    if (SyncStepper::busy()) {
      setMessage("Wait for jog");
      return false;
    }
    fault_ = FaultCode::None;
    SyncStepper::enable(true);  // hold the guide in place
    SyncStepper::setPosition(SyncStepper::TRAVERSE, 0);
    homed_ = true;
    state_ = MachineState::Ready;
    setMessage("Home set. Ready");
    return true;
  }
  fault_ = FaultCode::None;
  homed_ = false;
  SyncStepper::enable(true);
  SyncStepper::setPosition(SyncStepper::TRAVERSE, 0);
  const float hz = traverseHz(HOMING_SPEED_MM_S), acc = traverseHz(TRAVERSE_ACCEL_MM_S2);
  if (homeSwitch()) {
    homePhase_ = HomePhase::Clear;
    SyncStepper::startMove(0, mmToSteps(HOMING_CLEAR_MM), hz, acc);
  } else {
    homePhase_ = HomePhase::Seek;
    SyncStepper::startContinuous(SyncStepper::TRAVERSE, -1, hz, acc);
  }
  state_ = MachineState::Homing;
  setMessage("Homing...");
  return true;
}

bool Machine::start() {
  if (!setup_.done) {
    setMessage("Do Menu > Setup first");
    return false;
  }
  if (!homed_ || !(state_ == MachineState::Ready || state_ == MachineState::Done)) {
    setMessage(MSG_HOME_FIRST);
    return false;
  }
  if (SyncStepper::busy()) {
    setMessage("Wait for jog");
    return false;
  }
  const char* problem = recipeProblem(recipe_);
  if (problem != nullptr) {
    setMessage(problem);
    return false;
  }
  applyDirection();
  plan_.begin(recipe_, setup_.guideStepsPerMm);
  LayerMove first;
  plan_.layer(0, first);
  SyncStepper::setPosition(SyncStepper::SPINDLE, 0);
  layerIndex_ = 0;
  spindleTarget_ = 0;
  traverseTarget_ = first.traverseStartSteps;
  runActive_ = true;
  hasRun_ = true;
  runStartMs_ = millis();
  summaryReady_ = false;
  fault_ = FaultCode::None;
  moveTraverseTo(first.traverseStartMm);
  state_ = MachineState::Positioning;
  setMessage("Winding");
  return true;
}

bool Machine::pause() {
  if (!(state_ == MachineState::Winding || state_ == MachineState::Positioning)) {
    setMessage("Nothing to pause");
    return false;
  }
  pausedFrom_ = state_;
  SyncStepper::requestStop();
  state_ = MachineState::Pausing;
  setMessage("Pausing...");
  return true;
}

bool Machine::resume() {
  if (state_ != MachineState::Paused) {
    setMessage("Not paused");
    return false;
  }
  if (pausedFrom_ == MachineState::Positioning) {
    LayerMove first;
    plan_.layer(0, first);
    moveTraverseTo(first.traverseStartMm);
    state_ = MachineState::Positioning;
  } else {
    continueLayer();
    state_ = MachineState::Winding;
  }
  setMessage("Winding");
  return true;
}

bool Machine::stop() {
  if (state_ == MachineState::Manual) {
    stopManual();
    return true;
  }
  if (!busy() && state_ != MachineState::Paused) {
    setMessage("Nothing to stop");
    return false;
  }
  if (state_ == MachineState::Homing) homed_ = false;
  SyncStepper::requestStop();
  state_ = MachineState::Stopping;
  setMessage("Stopping...");
  return true;
}

bool Machine::reset() {
  if (state_ == MachineState::EStop && estopActive()) {
    setMessage("Release E-stop first");
    return false;
  }
  if (!(state_ == MachineState::Fault || state_ == MachineState::EStop)) {
    setMessage("No fault to reset");
    return false;
  }
  fault_ = FaultCode::None;
  state_ = MachineState::Idle;
  setMessage(idleMessage());
  return true;
}

bool Machine::jogTraverse(float mm) {
  if (!(state_ == MachineState::Idle || state_ == MachineState::Ready || state_ == MachineState::Done) ||
      SyncStepper::busy()) {
    return false;
  }
  if (homed_) return moveTraverseTo(traverseMm() + mm);  // kept between home and max travel
  if (HAS_HOME_SWITCH) return false;                    // with a switch, home first
  // No switch and no home yet: free jog so the guide can be moved to its start point.
  SyncStepper::enable(true);
  return SyncStepper::startMove(0, mmToSteps(mm), traverseHz(TRAVERSE_MOVE_SPEED_MM_S), traverseHz(TRAVERSE_ACCEL_MM_S2));
}

// ------------------------------- profiles -------------------------------
const char* Machine::recipeProblem(const Recipe& r) const {
  const RecipeError err = WindPlan::validate(r, limits());
  if (err != RecipeError::Ok) return WindPlan::errorText(err);
  if (!(r.rampRpmS >= SPINDLE_RAMP_MIN && r.rampRpmS <= SPINDLE_RAMP_MAX)) return "Ramp out of range";
  return nullptr;
}

void Machine::loadProfiles() {
  recipe_ = DEFAULT_RECIPE;
  activeSlot_ = 0;
  StoreHeader h;
  EEPROM.get(HEADER_ADDR, h);
  if (h.magic != STORE_MAGIC || h.version != PROFILE_STORE_VERSION) {
    // Fresh Mega, or one that ran older firmware: one default profile in slot 1, the rest empty.
    Profile p{};
    for (uint8_t i = 1; i < PROFILE_SLOTS; i++) EEPROM.put(slotAddr(i), p);
    strncpy(p.name, DEFAULT_PROFILE_NAME, PROFILE_NAME_LEN);
    p.recipe = DEFAULT_RECIPE;
    EEPROM.put(slotAddr(0), p);
    writeActive(0);
    return;
  }
  if (h.active < PROFILE_SLOTS && profileUsed(h.active)) {
    activeSlot_ = h.active;
    // Loaded even if it no longer fits the setup (say Max RPM was lowered): Start names the problem, and
    // the profile can then be fixed and saved instead of being stuck.
    recipe_ = readSlot(h.active).recipe;
  }
}

bool Machine::profileUsed(uint8_t slot) const {
  if (slot >= PROFILE_SLOTS) return false;
  const uint8_t first = EEPROM.read(slotAddr(slot));
  return first != 0 && first != 0xFF;
}

void Machine::profileName(uint8_t slot, char* buf, size_t n) const {
  if (n == 0) return;
  buf[0] = '\0';
  if (!profileUsed(slot)) return;
  const Profile p = readSlot(slot);
  strncpy(buf, p.name, n - 1);
  buf[n - 1] = '\0';
}

bool Machine::profileRecipe(uint8_t slot, Recipe& out) const {
  if (!profileUsed(slot)) return false;
  out = readSlot(slot).recipe;
  return true;
}

bool Machine::loadProfile(uint8_t slot) {
  if (!recipeEditable()) {
    setMessage("Can't load now");
    return false;
  }
  if (!profileUsed(slot)) {
    setMessage("Empty slot");
    return false;
  }
  const Profile p = readSlot(slot);
  recipe_ = p.recipe;
  activeSlot_ = slot;
  writeActive(slot);
  // Loaded even if it no longer fits the setup, so it can be fixed; the message says what to fix.
  const char* problem = recipeProblem(p.recipe);
  char msg[sizeof(message_)];
  if (problem != nullptr) snprintf(msg, sizeof msg, "Loaded. Fix: %s", problem);
  else snprintf(msg, sizeof msg, "Loaded %s", p.name);
  setMessage(msg);
  return true;
}

bool Machine::saveProfile(uint8_t slot, const char* name) {
  if (slot >= PROFILE_SLOTS) {
    setMessage("No such slot");
    return false;
  }
  if (!recipeEditable()) {
    setMessage("Can't save now");
    return false;
  }
  const char* problem = recipeProblem(recipe_);
  if (problem != nullptr) {
    setMessage(problem);
    return false;
  }
  Profile p{};
  cleanName(name != nullptr ? name : "", p.name);
  if (p.name[0] == '\0') {
    if (profileUsed(slot)) profileName(slot, p.name, sizeof p.name);
    else snprintf(p.name, sizeof p.name, "Profile %u", (unsigned)(slot + 1));
  }
  p.recipe = recipe_;
  EEPROM.put(slotAddr(slot), p);
  activeSlot_ = slot;
  writeActive(slot);
  char msg[sizeof(message_)];
  snprintf(msg, sizeof msg, "Saved %s", p.name);
  setMessage(msg);
  return true;
}

bool Machine::eraseProfile(uint8_t slot) {
  if (slot >= PROFILE_SLOTS) {
    setMessage("No such slot");
    return false;
  }
  if (!profileUsed(slot)) {
    setMessage("Already empty");
    return false;
  }
  const Profile p{};
  EEPROM.put(slotAddr(slot), p);
  setMessage("Profile erased");
  return true;
}

bool Machine::recipeChanged() const {
  if (!profileUsed(activeSlot_)) return true;
  const Profile p = readSlot(activeSlot_);
  return memcmp(&p.recipe, &recipe_, sizeof(Recipe)) != 0;
}

// ------------------------------- machine setup -------------------------------
void Machine::loadSetup() {
  SetupRecord rec;
  EEPROM.get(SETUP_ADDR, rec);
  setup_ = (rec.magic == SETUP_MAGIC && rec.version == SETUP_STORE_VERSION && setupProblem(rec.setup) == nullptr)
               ? rec.setup
               : DEFAULT_SETUP;
  SyncStepper::setInvert(SyncStepper::TRAVERSE, setup_.guideReverse);
}

const char* Machine::setupProblem(const MachineSetup& s) const {
  if (!validMicrosteps(s.spindleMicrosteps)) return "Step size must be 1-32";
  if (!(s.guideStepsPerMm >= SETUP_STEPS_PER_MM_MIN && s.guideStepsPerMm <= SETUP_STEPS_PER_MM_MAX)) return "Steps/mm out of range";
  if (!(s.travelMm >= SETUP_TRAVEL_MIN && s.travelMm <= SETUP_TRAVEL_MAX)) return "Travel out of range";
  if (!(s.maxRpm >= SPINDLE_RPM_MIN && s.maxRpm <= SPINDLE_RPM_LIMIT)) return "Max RPM out of range";
  return nullptr;
}

bool Machine::applySetup(const MachineSetup& s) {
  if (busy() || state_ == MachineState::Paused) {
    setMessage("Can't change setup now");
    return false;
  }
  if (SyncStepper::busy()) {  // a jog or Move 20mm still running: direction and steps/mm can't change mid-move
    setMessage("Wait for it to stop");
    return false;
  }
  const char* problem = setupProblem(s);
  if (problem != nullptr) {
    setMessage(problem);
    return false;
  }
  // A new steps/mm or guide direction changes what every saved step count means: home must be set again
  const bool guideChanged = s.guideStepsPerMm != setup_.guideStepsPerMm || s.guideReverse != setup_.guideReverse;
  setup_ = s;
  SyncStepper::setInvert(SyncStepper::TRAVERSE, setup_.guideReverse);
  if (guideChanged && homed_) {
    homed_ = false;
    if (state_ == MachineState::Ready || state_ == MachineState::Done) state_ = MachineState::Idle;
  }
  const SetupRecord rec{SETUP_MAGIC, SETUP_STORE_VERSION, setup_};
  EEPROM.put(SETUP_ADDR, rec);
  setMessage(guideChanged && !homed_ ? "Setup saved. Set home" : "Setup saved");
  return true;
}

bool Machine::markSetupDone() {
  MachineSetup s = setup_;
  s.done = true;
  if (!applySetup(s)) return false;
  setMessage(idleMessage());
  return true;
}


// Spins the bobbin exactly `turns` turns (by the current step size) so you can count them.
// It turned half as many: the driver is set finer, so double "Spin step". Twice as many: halve it.
bool Machine::testSpin(int32_t turns) {
  if (!(state_ == MachineState::Idle || state_ == MachineState::Ready || state_ == MachineState::Done) ||
      SyncStepper::busy() || turns < 1 || turns > 100) {
    setMessage("Can't spin now");
    return false;
  }
  spindleBeforeManual_ = SyncStepper::position(SyncStepper::SPINDLE);
  applyDirection();
  SyncStepper::enable(true);
  SyncStepper::startMove(turns * spindleStepsPerRev(), 0, spindleHz(MANUAL_WIND_RPM), spindleHz(SPINDLE_ACCEL_RPM_PER_S));
  state_ = MachineState::Manual;
  testSpinning_ = true;
  char msg[sizeof(message_)];
  snprintf(msg, sizeof msg, "Count turns: %ld", (long)turns);
  setMessage(msg);
  return true;
}

// Calibration move: must be able to go the whole distance, or the measurement would be wrong.
bool Machine::testMove(float mm) {
  if (homed_ && traverseMm() + mm > setup_.travelMm) {
    setMessage("No room: jog back first");
    return false;
  }
  if (!jogTraverse(mm)) {
    setMessage("Can't move now");
    return false;
  }
  setMessage("Measure how far it moved");
  return true;
}

// After asking for commandedMm and measuring measuredMm, scale steps/mm so the next move is right.
bool Machine::calibrateGuide(float commandedMm, float measuredMm) {
  if (!(commandedMm > 0.0f) || !(measuredMm > 0.5f) || measuredMm > commandedMm * 50.0f) {
    setMessage("Measured value looks wrong");
    return false;
  }
  MachineSetup s = setup_;
  s.guideStepsPerMm = setup_.guideStepsPerMm * commandedMm / measuredMm;
  if (!applySetup(s)) return false;
  char num[12], msg[sizeof(message_)];
  dtostrf(s.guideStepsPerMm, 1, 1, num);
  snprintf(msg, sizeof msg, "Steps/mm now %s. Set home", num);
  setMessage(msg);
  return true;
}

bool Machine::setTravelEnd() {
  if (!homed_) {
    setMessage(MSG_HOME_FIRST);
    return false;
  }
  MachineSetup s = setup_;
  s.travelMm = floorf(traverseMm() * 10.0f + 0.05f) / 10.0f;  // to 0.1 mm (54.999 counts as 55.0)
  if (!applySetup(s)) return false;
  char num[12], msg[sizeof(message_)];
  dtostrf(s.travelMm, 1, 1, num);
  snprintf(msg, sizeof msg, "Travel limit %s mm", num);
  setMessage(msg);
  return true;
}

// ------------------------------- status -------------------------------
bool Machine::recipeEditable() const { return !busy() && state_ != MachineState::Paused; }

bool Machine::busy() const {
  return state_ == MachineState::Homing || state_ == MachineState::Positioning || state_ == MachineState::Winding ||
         state_ == MachineState::Pausing || state_ == MachineState::Stopping || state_ == MachineState::Manual;
}

float Machine::turnsDone() const {
  return hasRun_ ? (float)SyncStepper::position(SyncStepper::SPINDLE) / spindleStepsPerRev() : 0.0f;
}

int32_t Machine::layerNumber() const { return (runActive_ || state_ == MachineState::Done) ? layerIndex_ + 1 : 0; }
int32_t Machine::layerTotal() const { return hasRun_ ? plan_.layerCount() : 0; }
float Machine::traverseMm() const { return SyncStepper::position(SyncStepper::TRAVERSE) / setup_.guideStepsPerMm; }
float Machine::rpm() const { return SyncStepper::spindleStepHz() * 60.0f / spindleStepsPerRev(); }

const char* Machine::stateName(MachineState s) {
  switch (s) {
    case MachineState::Idle: return "IDLE";
    case MachineState::Homing: return "HOMING";
    case MachineState::Ready: return "READY";
    case MachineState::Positioning: return "POSITIONING";
    case MachineState::Winding: return "WINDING";
    case MachineState::Pausing: return "PAUSING";
    case MachineState::Paused: return "PAUSED";
    case MachineState::Stopping: return "STOPPING";
    case MachineState::Done: return "DONE";
    case MachineState::Manual: return "MANUAL";
    case MachineState::Fault: return "FAULT";
    case MachineState::EStop: return "E-STOP";
  }
  return "?";
}

const char* Machine::faultName(FaultCode f) {
  switch (f) {
    case FaultCode::None: return "NONE";
    case FaultCode::HomeFailed: return "HOME_FAILED";
    case FaultCode::LimitHit: return "LIMIT_HIT";
    case FaultCode::EStop: return "ESTOP";
  }
  return "?";
}
