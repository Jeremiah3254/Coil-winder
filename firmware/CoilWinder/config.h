// config.h — Automated Coil Winder (Arduino Mega 2560 + 2x DRV8825 on expansion boards).
//
// Three kinds of settings:
//  1. FIXED HERE: pins (Josh's wiring list), the parts the BOM names (NEMA 17 = 200 steps/turn, SFU1605 = 5 mm
//     lead, LCD1602, KY-040), and firmware limits. Change these only if the hardware changes, then upload.
//  2. MACHINE SETUP: anything the BOM can't tell us (driver step-size switches, which buttons are fitted,
//     real travel, motor directions, speed limit). Saved on the Mega and changed from Menu > Setup or the app.
//     The defaults below are only a safe starting point: Start is refused until Setup has been done once.
//  3. PROFILES: one per wire/bobbin (turns, wire diameter, width, start, speed, ramp, direction). Saved on the
//     Mega, picked and edited from the knob or the app.
#pragma once
#include <Arduino.h>

constexpr const char* FW_VERSION = "1.4.1";

// ============================ SIMULATION SWITCH ============================
// Only matters if limit switches are turned on below (Wokwi push buttons read the opposite way from real NC switches).
constexpr bool SIMULATION = false;

// ============================ HARDWARE ON THE UNIT ============================
// No limit switches (not in the BOM or the wiring list): the guide's start point is set by hand with
// "Set home here", and the Setup travel limit is the only thing keeping it off the stage ends.
constexpr bool HAS_HOME_SWITCH = false;
constexpr bool HAS_END_SWITCH  = false;
constexpr bool HAS_DISPLAY     = true;   // LCD1602 + KY-040 knob. false = control from the app only
// No emergency stop on this unit (the team confirmed: only the Stop button on pin 28), so pin 27 is ignored.
// If one is added later: wire it to pin 27, set HAS_ESTOP = true and ESTOP_ACTIVE_LEVEL, and upload again.
constexpr bool HAS_ESTOP          = false;
constexpr int  ESTOP_ACTIVE_LEVEL = LOW;  // LOW = pressing connects pin 27 to GND; HIGH = a normally-closed E-stop

// ============================ LCD1602 DISPLAY ============================
// 0 = plain 16-pin LCD1602 wired to PIN_LCD_RS..PIN_LCD_D7 (this unit). Library: "LiquidCrystal".
// 1 = LCD1602 with an I2C backpack on SDA 20 / SCL 21. Library: "LiquidCrystal I2C" by Frank de Brabander.
#define LCD_USE_I2C 0
constexpr uint8_t LCD_I2C_ADDR = 0x27;  // I2C backpack only: most are 0x27, some 0x3F
constexpr uint8_t LCD_COLS     = 16;
constexpr uint8_t LCD_ROWS     = 2;

// ============================ PINS (Josh's wiring) ============================
constexpr uint8_t PIN_TRAVERSE_STEP = 8;
constexpr uint8_t PIN_TRAVERSE_DIR  = 9;
constexpr uint8_t PIN_TRAVERSE_EN   = 26;  // DRV8825 EN. LOW = enabled (fixed by the DRV8825 chip)
constexpr uint8_t PIN_SPINDLE_STEP  = 10;
constexpr uint8_t PIN_SPINDLE_DIR   = 11;
constexpr uint8_t PIN_SPINDLE_EN    = 25;  // DRV8825 EN. LOW = enabled
constexpr uint8_t PIN_ENC_CLK       = 22;
constexpr uint8_t PIN_ENC_DT        = 23;
constexpr uint8_t PIN_ENC_SW        = 24;
constexpr uint8_t PIN_ESTOP_SENSE   = 27;
constexpr uint8_t PIN_STOP_BUTTON   = 28;
constexpr uint8_t PIN_MANUAL_BUTTON = 31;
constexpr uint8_t PIN_LCD_RS        = 7;
constexpr uint8_t PIN_LCD_E         = 6;
constexpr uint8_t PIN_LCD_D4        = 5;
constexpr uint8_t PIN_LCD_D5        = 4;
constexpr uint8_t PIN_LCD_D6        = 3;
constexpr uint8_t PIN_LCD_D7        = 2;
constexpr uint8_t PIN_LIMIT_HOME    = 18;  // only used if HAS_HOME_SWITCH = true (switch C -> GND, NC -> pin)
constexpr uint8_t PIN_LIMIT_END     = 19;  // only used if HAS_END_SWITCH = true
constexpr uint8_t PIN_STATUS_LED    = 13;  // on-board LED

// Stop and Manual buttons: pressing connects the pin to GND (the Mega's pull-ups hold them HIGH otherwise).
// A button that reads pressed at power-up is ignored until it is released, so a wiring fault can't start a motor.
constexpr int BUTTON_ACTIVE_LEVEL   = LOW;
// Real NC limit switch: opens (reads HIGH) when pressed. Wokwi button: reads LOW when pressed.
constexpr int LIMIT_TRIGGERED_LEVEL = SIMULATION ? LOW : HIGH;

// ============================ FIXED BY THE BOM ============================
constexpr int32_t MOTOR_FULL_STEPS  = 200;   // NEMA 17, 1.8 degrees per step (both motors)
constexpr float   LEADSCREW_LEAD_MM = 5.0f;  // SFU1605 ball screw: 5 mm per motor turn

// ============================ MACHINE SETUP DEFAULTS ============================
// Used until the Setup menu saves real values. Each default is the SAFE guess, not the likely one:
// full step means a wrong guess moves the guide LESS than asked, never more (finer driver settings only shrink
// moves); a short travel limit keeps the guide away from the far end.
constexpr uint8_t DEFAULT_SPINDLE_MICROSTEPS = 1;
constexpr float   DEFAULT_GUIDE_STEPS_PER_MM = MOTOR_FULL_STEPS / LEADSCREW_LEAD_MM;  // 40 = full step
constexpr float   DEFAULT_TRAVEL_MM          = 60.0f;
constexpr float   DEFAULT_MAX_RPM            = 150.0f;
constexpr bool    DEFAULT_STOP_BUTTON        = true;  // a button that isn't fitted just reads as never pressed
constexpr bool    DEFAULT_MANUAL_BUTTON      = true;

// Ranges the Setup menu allows
constexpr float SETUP_STEPS_PER_MM_MIN = 5.0f;
constexpr float SETUP_STEPS_PER_MM_MAX = 2000.0f;
constexpr float SETUP_TRAVEL_MIN       = 10.0f;
constexpr float SETUP_TRAVEL_MAX       = 300.0f;
constexpr float SETUP_TEST_MOVE_MM     = 20.0f;  // "Move 20mm" calibration distance
constexpr int32_t SETUP_TEST_TURNS     = 10;     // "Spin 10 turns" test

// ============================ MOTION ============================
constexpr float    SPINDLE_RPM_MIN          = 10.0f;
constexpr float    SPINDLE_RPM_LIMIT        = 600.0f;  // highest Max RPM the Setup menu allows
constexpr float    SPINDLE_RAMP_MIN         = 5.0f;    // slowest speed-up a profile can ask for, RPM per second
constexpr float    SPINDLE_RAMP_MAX         = 600.0f;  // fastest
constexpr float    SPINDLE_ACCEL_RPM_PER_S  = 60.0f;   // manual winding and the spin test
constexpr float    MANUAL_WIND_RPM          = 30.0f;   // spindle speed while the Manual winding button is held
constexpr float    TRAVERSE_MOVE_SPEED_MM_S = 10.0f;   // jogs and the move to the first turn
constexpr float    TRAVERSE_ACCEL_MM_S2     = 40.0f;
constexpr float    HOMING_SPEED_MM_S        = 4.0f;    // home switch only
constexpr float    HOMING_BACKOFF_MM        = 2.0f;    // home switch only
constexpr float    HOMING_MAX_SEEK_MM       = 170.0f;  // home switch only: the 150 mm stage plus margin
constexpr float    TRAVERSE_MIN_MM          = HAS_HOME_SWITCH ? HOMING_BACKOFF_MM : 0.0f;  // closest the guide goes to home
constexpr float    MIN_FIRST_TURN_OFFSET_MM = TRAVERSE_MIN_MM + 0.5f;
constexpr float    MAX_STEP_RATE_HZ         = 12000.0f;  // the speed limit also drops if the step size needs more than this
constexpr uint32_t DRIVER_ENABLE_SETTLE_MS  = 5;

// ============================ SAVED PROFILES ============================
// Profiles and Setup are kept in the Mega's EEPROM, so they survive power-off and re-uploads.
// Change a *_STORE_VERSION only if that layout changes (it resets that store to the defaults).
constexpr uint8_t PROFILE_SLOTS         = 10;
constexpr uint8_t PROFILE_NAME_LEN      = 12;  // characters
constexpr uint8_t PROFILE_STORE_VERSION = 1;
constexpr uint8_t SETUP_STORE_VERSION   = 2;  // 2: E-stop type removed from the setup

// The one profile a fresh Mega starts with: the BOM's 38 AWG wire on the poster's 3D-printed bobbin.
// These are starting points to tune on the machine (see the README), not measurements.
constexpr const char* DEFAULT_PROFILE_NAME = "38AWG 14mm";
constexpr int32_t DEFAULT_TURNS     = 200;
constexpr float   DEFAULT_PITCH_MM  = 0.11f;   // 38 AWG copper is 0.10 mm; enamel adds a little. Tune with a test layer
constexpr float   DEFAULT_WIDTH_MM  = 14.0f;   // poster: bobbin ~14 mm wide
constexpr float   DEFAULT_OFFSET_MM = 10.0f;   // guide position of the first turn, measured from home
constexpr float   DEFAULT_RPM       = 60.0f;
constexpr float   DEFAULT_RAMP      = 30.0f;   // RPM per second
constexpr bool    DEFAULT_CCW       = false;   // winding direction

// ============================ DISPLAY / KNOB / BUTTONS / USB ============================
constexpr uint32_t LCD_REFRESH_MS             = 200;
constexpr uint8_t  ENC_TRANSITIONS_PER_DETENT = 4;
constexpr uint32_t BUTTON_DEBOUNCE_MS         = 30;
constexpr uint32_t LONG_PRESS_MS              = 800;
constexpr uint32_t SERIAL_BAUD                = 115200;
constexpr uint32_t TELEMETRY_PERIOD_MS        = 250;
