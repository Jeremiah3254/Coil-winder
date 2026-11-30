# Automated Coil Winder

Code for our senior design project at the University of Toledo: a machine that winds magnet wire onto a bobbin by itself. One stepper motor spins the bobbin and a second one slides the wire guide back and forth, so the wire goes on in even layers and the machine stops at the number of turns you asked for.

It runs on an Arduino Mega 2560. You control it with the knob and LCD on the machine, or from a laptop over USB.

## What's in here

- `firmware/CoilWinder/` is the Arduino program.
- `firmware/Coil Winder Guide.html` is a step-by-step guide with pictures of every screen. Download it and open it in a browser. If you're setting up the machine, start there.
- `app/` is an optional laptop app (Python) that does the same things as the knob and also keeps a log.
- `test/` has tests that run on a PC without the machine.
- `diagram.json` and `wokwi.toml` are for simulating the electronics in Wokwi.

## Hardware

- Arduino Mega 2560
- 2 NEMA 17 stepper motors, each on a DRV8825 driver
- 150 mm ball screw stage (SFU1605) that carries the wire guide
- LCD1602 display and a KY-040 rotary knob
- Stop button and Manual wind button
- 24 V power supply for the motors

## Wiring

| Mega pin | Goes to |
|---|---|
| 8, 9, 26 | Wire guide driver: STEP, DIR, ENABLE |
| 10, 11, 25 | Bobbin driver: STEP, DIR, ENABLE |
| 22, 23, 24 | Knob: CLK, DT, SW |
| 28 | Stop button (other side to GND) |
| 31 | Manual wind button (other side to GND) |
| 7, 6 | LCD RS, E |
| 5, 4, 3, 2 | LCD D4, D5, D6, D7 |

The Mega gets its power from USB. The 24 V supply only goes to the two driver boards. Don't plug 24 V into the Mega, it can't take more than 12 V. There is no emergency stop button, so if something goes wrong, switch off the 24 V supply.

## Uploading the code

1. Open `firmware/CoilWinder/CoilWinder.ino` in the Arduino IDE. Keep all the files in that folder together.
2. In the Library Manager, install ArduinoJson and LiquidCrystal.
3. Pick the board "Arduino Mega or Mega 2560" and the right COM port.
4. Click Upload.

The LCD should show `IDLE` and tell you to go to Menu > Setup.

## First-time setup

The program has no way of knowing how the step-size switches on the driver boards are set, or how far the wire guide can travel, so the first time you run it you have to show it. Click the knob, go to Setup, and work down the list. You spin the bobbin 10 turns and count them, move the guide 20 mm and measure it with a ruler, and jog the guide to the far end of the rail so it knows where to stop. It takes about 15 minutes and the machine remembers it afterwards. The guide has pictures for every step.

Winding is locked until you finish and pick "Setup done".

## Winding a coil

1. Jog the wire guide to the start end of the rail and choose "Set home here". You have to do this every time you power on, because there are no limit switches.
2. Pick a profile, or enter the turns, wire thickness, bobbin width, start position and speed yourself.
3. Thread the wire and fix the end to the bobbin.
4. Choose "Start wind". Click the knob to pause, hold it (or press Stop) to stop.

## Profiles

The machine can't measure the wire, so the settings for each wire and bobbin are saved as a profile. There are 10 slots and they stay saved when the power is off. For a new wire, wind one slow layer and look at it. If there are gaps between turns, lower the wire thickness a little. If turns pile on top of each other, raise it. Then save it.

## Laptop app

```
pip install -r app/requirements.txt
python app/winder_app.py
```

Pick the Mega's COM port and click Connect. The app shows the turn count live, lets you edit, rename and back up profiles, and saves a log of every coil in `app/runs/`.

## Tests

`test/sim/run_tests.bat` runs the real firmware on a simulated Mega (needs Node.js) and checks the motor pulses, the screen and the buttons. `test/windplan_unit_test.cpp` tests the layer math on its own.
