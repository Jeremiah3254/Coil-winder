# Automated Coil Winder

University of Toledo senior design. An Arduino Mega 2560 winds magnet wire onto a bobbin. One stepper
spins the bobbin (spindle); a second moves the wire guide along a ball-screw stage (traverse) exactly one
wire diameter per turn, reversing at each end to build layers.

The code does not guess at anything the BOM doesn't tell us. Those things are set on the machine instead:
* **Machine setup** (once per machine): driver step sizes, which buttons are fitted, travel limit,
  motor directions, speed limit. Each has a built-in test so you can find the right value without special tools.
* **Profiles** (one per wire and bobbin): turns, wire diameter, bobbin width, start position, speed, ramp, direction.

Both are saved on the Mega, and both can be changed from the LCD and knob or from the laptop app. Neither needs a
re-upload.

```
firmware/CoilWinder/     the program that goes on the Arduino Mega
app/                     the control app that runs on the laptop
test/                    unit test for the winding math (runs on a PC)
diagram.json, wokwi.toml Wokwi simulation of the Mega, drivers, knob, buttons and LCD
```

## What is fixed in the code, and what you set up
**Fixed in `firmware/CoilWinder/config.h`** (from the BOM, the poster and Josh's wiring list):

| Part | Code |
|---|---|
| Arduino Mega 2560 | |
| 2x NEMA 17, 1.8° (200 steps per turn) | `MOTOR_FULL_STEPS` |
| SFU1605 ball screw, 5 mm per turn | `LEADSCREW_LEAD_MM` (starting point for steps/mm) |
| 2x DRV8825 on expansion boards: STEP, DIR, EN (EN low = on) | pins below |
| LCD1602, plain 16-pin | `LCD_USE_I2C 0` |
| KY-040 knob | pins below |
| No limit switches | `HAS_HOME_SWITCH`, `HAS_END_SWITCH` = false |
| No emergency stop (the team confirmed: only a Stop button) | `HAS_ESTOP` = false |

**Set on the machine (Menu > Setup, or Machine setup in the app):**

| Setting | Why it can't be fixed in code | How you find it | Safe default |
|---|---|---|---|
| Spindle driver step size | DIP switches on the expansion board; nobody knows how they are set | Spin 10 turns and count | full step |
| Guide steps per mm | depends on that driver's switches too | Move 20 mm and measure with a ruler | 40 (full step) |
| Travel limit | the real usable stroke, and no limit switches to find it | jog to the far end, Set end here | 60 mm |
| Speed limit | depends on the driver current setting (a screw on each driver) and the motor | raise it until the motor skips, back off | 150 RPM |
| Stop / Manual buttons fitted | | Test buttons | yes (a missing button reads as never pressed) |
| Motor and knob directions | depends on how the motor wires went in | jog / spin and look | normal |

The defaults are chosen so a wrong guess is harmless. Full step means the guide moves **less** than asked if the
driver is really set finer, never more. The short travel limit keeps it away from the far end. Starting a coil is
refused until you have been through Setup and chosen **Setup done**.

**Things code can't do anything about:** the driver current screw (Vref), wire tension (the tensioner), the spool
and guide-eye position. There is no sensor for wire diameter, tension or real turns: the machine counts motor
steps. That is why wire settings live in profiles you tune by winding test layers.

The BOM still lists a Nokia 5110 display. The unit and the poster use an LCD1602, which is what this code drives.

## Wiring (Josh's pinout)
| Mega pin | Connects to |
|---|---|
| 8 / 9 / 26 | Traverse DRV8825 STEP / DIR / EN |
| 10 / 11 / 25 | Spindle DRV8825 STEP / DIR / EN |
| 22 / 23 / 24 | KY-040 CLK / DT / SW (KY-040 + to 5 V, GND to GND) |
| 28 | Stop button |
| 31 | Manual winding button |
| 7 / 6 | LCD RS / E |
| 5 / 4 / 3 / 2 | LCD D4 / D5 / D6 / D7 |
| 13 | on-board LED: short blink = idle, on = winding, fast = fault |

* **Buttons:** between the pin and GND. No resistor needed (the code turns on the Mega's pull-ups). A button
  that reads pressed at power-up is ignored until it has been released once.
* **Stopping:** press the **Stop button** (pin 28) or hold the knob; both slow the bobbin to a stop over a second
  or so. There is no emergency stop: in an emergency, switch off the 24 V supply and the motors stop at once.
  (If an E-stop is added later, wire it to pin 27 and set `HAS_ESTOP = true` in `config.h`.)
* **LCD:** VSS, RW and K to GND; VDD and A to 5 V; V0 to the middle pin of a 10 kΩ pot (contrast).
* **Grounds:** the Mega's GND must connect to the GND of both expansion boards.

**Power**
* **Motors:** 24 V into both expansion boards' power input.
* **Mega:** USB from the laptop, or 7-12 V on the barrel jack. **Do not connect the 24 V supply to the Mega's
  barrel jack or VIN**: 24 V is above what its regulator can take. (The poster's block diagram shows the supply
  feeding the Mega; if it has to run from that supply, add a buck converter set to 9 V.)
* **Never plug or unplug a motor with power on.**

**Driver current (Vref):** each DRV8825 has a small screw (potentiometer) that sets the motor current; the code
can't read or change it. With the board powered, the voltage between the screw and GND is Vref, and the current
limit is 2 × Vref, so stay at or below 0.75 V for a 1.5 A motor. If a motor is weak or skips, raise Vref a little
at a time. If you have no meter, leave the screw alone and use a lower Max RPM and ramp instead.

## Upload the firmware (Arduino IDE)
1. Install the Arduino IDE (arduino.cc/en/software).
2. File → Open → `firmware/CoilWinder/CoilWinder.ino` (the other files open as tabs).
3. Tools → Manage Libraries → install **ArduinoJson** (by Benoit Blanchon) and **LiquidCrystal** (by Arduino).
4. Tools → Board → **Arduino Mega or Mega 2560**; Tools → Port → the Mega's COM port.
5. Click **Upload**. Close the Serial Monitor afterwards so the app can use the port.

The LCD then shows `IDLE  NH` and `New machine: Menu > Setup`. Uploading again later keeps the setup and profiles.

## First run: Machine setup
Do this once, with no bobbin and no wire. On the knob: click → turn to **Setup** → click. In the app: **Machine setup…**.
Go down the list in order:

1. **Test buttons.** Press the Stop and Manual buttons one at a time: `Stop:up  Man:up` changes to `DN` while each
   is held (pressing them here doesn't start or stop anything).
   * Nothing changes: check that button's wire (Stop = pin 28, Manual = pin 31, other side to GND).
   * A button that isn't fitted: set **Stop btn** or **Manual btn** to `no`.
2. **Spin step** + **Spin 10 turns.** Put a piece of tape on the shaft, choose Spin 10 turns and count.
   * 10 turns: correct.
   * Fewer (5, 2½, 1¼…): the driver is set finer than Spin step. Choose the next finer step
     (full → 1/2 → 1/4 → 1/8 → 1/16 → 1/32) and test again. Example: 1¼ turns at "full" = the driver is on 1/8.
   * More (20, 40…): choose the next coarser step.
3. **Spin dir.** Spin 10 turns again. Wrong way for "CW": set Spin dir to `rev`.
4. **Move 20mm** → **Steps/mm.** Mark the carriage, choose Move 20mm, measure how far it really moved with a ruler,
   turn the knob to that number and click. Steps/mm is corrected (do it twice for best accuracy).
   Example: a 1/8-step driver moves only 2.5 mm at the default; entering 2.5 gives 320 steps/mm.
5. **Guide dir.** Jog `+`: the guide must move away from the start end. If not, set Guide dir to `rev`.
6. **Set home here** with the guide at the start end, **Jog guide** carefully to the far end (stop a few mm short),
   then **Set end here**. That is the travel limit.
7. **Max RPM.** Leave it at 150 at first. Later, raise it in steps while winding; if the motor buzzes, stalls or
   the turn count is short, set it back.
8. **Knob dir** if turning right moves the menus the wrong way.
9. **Setup done.** Start winding is allowed from now on.

The setup is saved as you go. Changing Steps/mm or Guide dir forgets home, so set home again afterwards.

## Profiles: tuning for each wire and bobbin
There are 10 profile slots on the Mega. A fresh Mega has one, `38AWG 14mm` (the BOM's wire on the poster's
14 mm bobbin, at a gentle 60 RPM). Its numbers are starting points to tune, not measurements.

| Setting | What it does | How to tune it |
|---|---|---|
| **Wire diameter** | how far the guide moves per turn | Calipers if you have them. If not: **From AWG…** in the app gives an estimate (38 AWG → 0.110 mm), then wind a test layer. Gaps between turns: lower it. Overlaps: raise it. |
| **Turns** | total turns | from your coil design |
| **Bobbin width** | inside width between the flanges | Measure it, or start smaller and widen until the wire reaches the flanges without climbing them. |
| **First turn at** | guide position of the first turn, measured from home | Jog until the guide eye lines up with the inside of the start flange and read the position. |
| **Speed** | spindle RPM while winding | Thin wire: slower. Can't go above Setup's Max RPM. |
| **Speed-up ramp** | how quickly the spindle speeds up and slows down (RPM per second) | Wire snaps when starting or stopping, or short turn counts: lower it. |
| **Direction** | CW or CCW winding | |

**Tuning a new wire:**
1. Load the closest profile and **Save as** a new slot with a name like `30AWG 20mm`.
2. Set the wire diameter (calipers or From AWG…) and the bobbin width.
3. Wind one layer slowly (Speed 60, ramp 30, Turns = width ÷ wire diameter) and look at it:
   * gaps → lower the wire diameter by 0.005 mm; overlaps → raise it;
   * wire bunched or missing at the flanges → adjust Bobbin width or First turn at.
4. Raise the speed in steps until the wire breaks, the layering gets worse or the turn count is short, then back off.
5. **Save** the profile.

**On the knob:** Menu → `Profile` → turn to a slot → click to load it. Edit values, then `Save profile` → pick a
slot → click. A `*` after the profile name means the settings were changed and not saved yet. A new slot saved
from the knob is named `Profile N`; rename it from the app.

**In the app:** pick a profile from the list to load it; edits go to the machine as you make them;
**Save** / **Save as…** / **Delete** manage the slots; **Back up…** saves all profiles to a JSON file on the laptop and
**Restore…** writes them back (for example to a replacement Mega).

## Run the control app
```
python -m venv .venv
.venv\Scripts\activate.bat          (Mac: source .venv/bin/activate)
pip install -r app/requirements.txt
python app/winder_app.py
```
Pick the Mega's COM port → **Connect** → (first time: **Machine setup…**) → jog the guide to the start of the
bobbin → **Set home here** → pick a profile → **Start winding**. Runs are logged to `app/runs/` (one CSV per run
plus `summary.csv`, which records the profile and settings of every coil).

## Every time you wind
* **Set home** after every power-up and after any fault, with the guide at the start end of the bobbin.
  The machine only knows positions relative to that point.
* First coil on a new wire: wind 100 turns and count them. Short counts mean the spindle skipped steps:
  lower the speed or ramp (or the Max RPM in Setup).

## On the machine (display + knob)
* **Status screen:** line 1 is the state (`NH` = home not set); line 2 is the message, or turns and layer while winding.
  Click to open the menu; while winding, click to pause, click again to resume, hold to stop. Hold to clear a fault.
* **Menu:** Set home here · Start wind · Profile · Turns · Wire mm · Width mm · Start mm · RPM · Ramp · Direction ·
  Jog guide · Save profile · Setup · Back. Turn to move, click to select or edit, hold to go back. Turning the knob
  quickly while editing changes Turns by 100 (instead of 10), Steps/mm by 10 and Travel by 10.
* **Setup:** Test buttons · Stop btn · Manual btn · Spin step · Spin 10 turns · Spin dir · Steps/mm ·
  Move 20mm · Guide dir · Set home here · Jog guide · Set end here · Travel · Max RPM · Knob dir · Setup done · Back.
* **Stop button:** stops whatever is running. **Manual winding button:** spins the bobbin at 30 RPM while held
  (those turns don't count toward a coil).

## USB commands (what the app sends)
One JSON object per line, 115200 baud. Every command gets an `ack` reply; send the next one after it arrives.
* **Coil:** `{"cmd":"get"}` · `{"cmd":"set","turns":500,"pitch":0.11,"width":14,"offset":10,"rpm":60,"ramp":30,"ccw":false}` ·
  `{"cmd":"start"}` (may include the same fields as `set`) · `{"cmd":"home"}` (= set home here) · `{"cmd":"pause"}` ·
  `{"cmd":"resume"}` · `{"cmd":"stop"}` · `{"cmd":"reset"}` · `{"cmd":"jog","mm":1}`
* **Profiles:** `{"cmd":"profiles"}` · `{"cmd":"profile","slot":0}` · `{"cmd":"load","slot":0}` ·
  `{"cmd":"save","slot":0,"name":"30AWG 20mm"}` (no slot = the loaded profile) · `{"cmd":"erase","slot":0}`.
  Slots are numbered from 0 here and from 1 on the LCD and in the app.
* **Setup:** `{"cmd":"setup"}` (read) · `{"cmd":"setup","spindle_usteps":8,"steps_mm":320,"travel":120,"max_rpm":200,
  "stop_btn":true,"manual_btn":true,"spindle_rev":false,"guide_rev":false,"knob_rev":false}` (any of these) ·
  `{"cmd":"setup_done"}` · `{"cmd":"inputs"}` · `{"cmd":"test_spin","turns":10}` · `{"cmd":"test_move","mm":20}` ·
  `{"cmd":"calibrate","commanded":20,"measured":19.6}` · `{"cmd":"set_end"}`

The Mega sends `hello` at start-up, `tel` 4 times a second, and `setup`, `recipe`, `profiles`, `profile`, `inputs`,
`state`, `ack` and `done` messages.

## Test it yourself (no hardware needed)
Both tests run the real firmware, so build it first whenever the code changes:
Arduino IDE → Sketch → **Export Compiled Binary** (puts the files in `firmware/CoilWinder/build/`).

**1. Automatic test (about 2 minutes).** Double-click `test\sim\run_tests.bat`. It runs the firmware on a
simulated Mega wired exactly like the unit and checks the step pulses on pins 8 and 10, direction on 9 and 11,
enable on 25 and 26, the LCD text, the knob, the Stop and Manual buttons, profiles and every Setup test. It should end with `ALL TESTS PASSED`. Needs Node.js (nodejs.org); the first run downloads the
simulator (avr8js, the engine Wokwi is built on).

**2. By hand in Wokwi (VS Code).**
1. In VS Code's left bar click the **W** (Wokwi) icon → **Start Simulation**.
2. **Knob:** click it to press, keep the mouse button down for a second to hold. To turn it, click the knob once and
   use the ← → arrow keys (Space also presses), or click the small arrows above (clockwise) and below it.
   **Buttons:** click and hold the yellow Stop and blue Manual buttons (or keys S, M).
3. The simulated drivers are wired for 1/8 step, so Setup in Wokwi is a real rehearsal of the first run:
   * The LCD starts on `IDLE  NH` / `New machine: Menu > Setup`. Click → turn to **Setup** → click.
   * **Test buttons**: press each button and watch it change.
   * **Spin 10 turns** at "full": the Spindle motor turns only 1¼ turns. Set **Spin step** to 1/8 and spin again: 10 turns.
   * **Move 20mm**: the Traverse motor turns only half a turn (a real guide would move 2.5 mm). Enter **2.5**;
     Steps/mm becomes 320.
   * **Setup done**, then back to the menu → **Set home here** → **Start wind**, and watch the turn count on the LCD.
4. To try the laptop app on the simulation, type `rfc2217://localhost:4000` in its port box and click Connect.

**3. On the real machine:** follow "First run: Machine setup" above.

## Unit test
Tests the winding math on a PC (no hardware). From the top Coil-winder folder:
```
g++ -std=c++17 -I firmware/CoilWinder test/windplan_unit_test.cpp firmware/CoilWinder/WindPlan.cpp -o windplan_unit_test
windplan_unit_test
```
