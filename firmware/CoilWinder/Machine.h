// Machine.h — state machine: homing (switch or "set home here"), layer-by-layer winding, pause/resume/stop,
// manual winding, limits, E-stop, Stop button, saved profiles, machine setup.
#pragma once
#include <stddef.h>
#include <stdint.h>
#include "WindPlan.h"

enum class MachineState : uint8_t { Idle, Homing, Ready, Positioning, Winding, Pausing, Paused, Stopping, Done, Manual, Fault, EStop };
enum class FaultCode : uint8_t { None, HomeFailed, LimitHit, EStop };

// Everything about the physical machine that the BOM doesn't pin down. Saved in EEPROM and changed from the
// knob's Setup menu or the app, so none of it needs a re-upload. Defaults are in config.h.
struct MachineSetup {
  uint8_t   spindleMicrosteps;  // step size set on the spindle driver: 1 (full), 2, 4, 8, 16 or 32
  float     guideStepsPerMm;    // traverse motor steps per mm of guide travel (found with "Move 20mm")
  float     travelMm;           // furthest the guide may go from home
  float     maxRpm;             // spindle speed limit: lower it if the spindle motor skips or stalls
  bool      stopButton;         // Stop button fitted
  bool      manualButton;       // Manual winding button fitted
  bool      spindleReverse;     // flip if CW turns the bobbin the wrong way
  bool      guideReverse;       // flip if + moves the guide toward home
  bool      knobReverse;        // flip if turning the knob right moves the menu the wrong way
  bool      done;               // the user has been through Setup ("Setup done"); Start is refused until then
};

struct RunSummary {
  bool completed;
  int32_t targetTurns;
  float turnsWound;
  int32_t layers;
  uint32_t durationMs;
};

class Machine {
 public:
  void begin();
  void update();  // call every loop()

  bool home();    // with a home switch: seek it. Without: the guide's current spot becomes 0 mm
  bool start();
  bool pause();
  bool resume();
  bool stop();
  bool reset();
  bool jogTraverse(float mm);

  // The working recipe is what Start uses. Editing it (knob or app) does not touch the saved profiles
  // until you save. Profiles live in EEPROM slots 0..PROFILE_SLOTS-1; an empty slot has no name.
  Recipe& recipe() { return recipe_; }
  RecipeLimits limits() const;
  bool recipeEditable() const;
  const char* recipeProblem(const Recipe& r) const;  // nullptr if r can be wound, else why not
  bool loadProfile(uint8_t slot);
  bool saveProfile(uint8_t slot, const char* name);  // name empty = keep the slot's name, or "Profile N" if new
  bool eraseProfile(uint8_t slot);
  bool profileUsed(uint8_t slot) const;
  void profileName(uint8_t slot, char* buf, size_t n) const;
  bool profileRecipe(uint8_t slot, Recipe& out) const;  // a saved profile's values, without loading it
  uint8_t activeProfile() const { return activeSlot_; }
  bool recipeChanged() const;  // working recipe differs from the active profile as saved

  // Machine setup. applySetup checks the values, uses them and saves them at once.
  const MachineSetup& setup() const { return setup_; }
  const char* setupProblem(const MachineSetup& s) const;  // nullptr if usable, else why not
  bool applySetup(const MachineSetup& s);
  bool markSetupDone();
  bool testSpin(int32_t turns);          // spin the bobbin exactly this many turns so you can count them
  bool testMove(float mm);               // move the guide exactly this far (refused if it would pass the limit)
  void muteButtons();                    // Stop/Manual only show on the input test for the next 1.5 s
  bool calibrateGuide(float commandedMm, float measuredMm);  // after a test move: fix steps/mm
  bool setTravelEnd();                   // the guide's current position becomes the travel limit
  int32_t spindleStepsPerRev() const;
  bool estopPressed() const;             // E-stop input as read now (always false: HAS_ESTOP is off on this unit)
  bool stopPressed() const;              // Stop button input as read now
  bool manualPressed() const;            // Manual winding button input as read now

  MachineState state() const { return state_; }
  FaultCode fault() const { return fault_; }
  static const char* stateName(MachineState s);
  static const char* faultName(FaultCode f);
  const char* message() const { return message_; }

  float turnsDone() const;
  int32_t layerNumber() const;
  int32_t layerTotal() const;
  float traverseMm() const;
  float rpm() const;
  bool homed() const { return homed_; }
  bool busy() const;
  bool takeSummary(RunSummary& out);

 private:
  enum class HomePhase : uint8_t { Clear, Seek, Backoff };
  struct Button {
    bool raw = false;
    bool stable = false;
    bool wasDown = false;
    bool armed = false;  // seen released at least once: a button stuck down at power-up does nothing
    bool started = false;
    uint32_t changeMs = 0;
  };
  void setMessage(const char* m);
  void hardFault(FaultCode f, const char* msg);
  bool homeSwitch() const;
  bool endSwitch() const;
  bool estopActive();
  void checkLimits();
  void updateHoming();
  void updateButtons();
  bool readButton(Button& b, uint8_t pin);
  bool startManual();
  void stopManual();
  bool moveTraverseTo(float mm);
  bool startLayer(int32_t index);
  bool continueLayer();
  void finishRun(bool completed);
  void loadProfiles();
  void loadSetup();
  void applyDirection();
  const char* idleMessage() const;
  int32_t mmToSteps(float mm) const;
  float spindleHz(float rpm) const;
  float traverseHz(float mmPerS) const;

  WindPlan plan_;
  Recipe recipe_{};
  MachineSetup setup_{};
  MachineState state_ = MachineState::Idle;
  MachineState pausedFrom_ = MachineState::Winding;
  FaultCode fault_ = FaultCode::None;
  HomePhase homePhase_ = HomePhase::Seek;
  bool homed_ = false;
  char message_[40] = "";
  int32_t layerIndex_ = 0;
  int32_t spindleTarget_ = 0;
  int32_t traverseTarget_ = 0;
  bool runActive_ = false;
  bool hasRun_ = false;
  uint32_t runStartMs_ = 0;
  uint8_t estopCount_ = 0;
  RunSummary summary_{};
  bool summaryReady_ = false;
  Button stopButton_;
  Button manualButton_;
  int32_t spindleBeforeManual_ = 0;
  bool testSpinning_ = false;
  uint32_t muteUntilMs_ = 0;
  uint8_t activeSlot_ = 0;
};
