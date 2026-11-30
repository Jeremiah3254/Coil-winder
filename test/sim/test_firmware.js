// test_firmware.js — end-to-end checks of the firmware on a simulated Mega wired with the unit's pins:
// USB commands, profiles, winding pulses on the real step/dir/enable pins, Stop, Manual, knob menu.
const { MegaSim, HEX } = require("./mega_sim.js");

const results = [];
function check(name, ok, detail) {
  results.push(!!ok);
  console.log(`${ok ? "PASS" : "FAIL"}  ${name}${!ok && detail !== undefined ? "   -> " + JSON.stringify(detail) : ""}`);
}
const near = (a, b, tol = 1e-6) => Math.abs(a - b) <= tol;
const lcdHas = (s, text) => s.lcd().join("|").includes(text);

const s = new MegaSim(HEX);

// ---------------- 1. power-up ----------------
s.run(3000);
check("power-up LCD: 'IDLE ... NH'", s.lcd()[0] === "IDLE          NH", s.lcd());
// The unit has no E-stop: pin 27 is ignored
s.ports.A.setPin(5, false); s.run(400);
check("no E-stop fitted: pin 27 pressed does nothing", s.last("tel").state === "IDLE" && s.lcd()[0].startsWith("IDLE"), s.lcd());
s.ports.A.setPin(5, true); s.run(200);
// The unit's Setup as the Setup tests would find it on a 1/8-step build: then mark Setup done
let su = s.cmd({ cmd: "setup", spindle_usteps: 8, steps_mm: 320, travel: 140, max_rpm: 300 });
su = s.cmd({ cmd: "setup_done" });
check("Setup saved and done", su.ack.ok && su.msgs.find((m) => m.type === "setup").done === true, su.ack);
check("drivers off at power-up (EN pins 25 and 26 HIGH)", s.enPins().spindleEN_25 === 1 && s.enPins().traverseEN_26 === 1, s.enPins());
check("no step pulses at power-up", s.steps.spindleHigh + s.steps.spindleLow + s.steps.traverseHigh + s.steps.traverseLow === 0, s.steps);

// ---------------- 2. profile commands over USB ----------------
let r = s.cmd({ cmd: "get" });
let rec = r.msgs.find((m) => m.type === "recipe");
check("default profile 38AWG 14mm (0.11 mm, 14 mm, 60 RPM, ramp 30, CW)", rec && rec.name === "38AWG 14mm" && near(rec.pitch, 0.11) &&
  rec.width === 14 && rec.rpm === 60 && rec.ramp === 30 && rec.ccw === false && rec.changed === false, rec);

r = s.cmd({ cmd: "set", turns: 30, pitch: 0.2, width: 3, offset: 5, rpm: 200, ramp: 300, ccw: true });
rec = r.msgs.find((m) => m.type === "recipe");
check("set marks the settings as changed", r.ack && r.ack.ok && rec && rec.changed === true, r.ack);

r = s.cmd({ cmd: "save", slot: 2, name: "  Test 30AWG wire!  " });
let prof = r.msgs.find((m) => m.type === "profiles");
check("save to slot 3 (name trimmed to 12 chars)", r.ack && r.ack.ok && prof && prof.names[2] === "Test 30AWG w" && prof.active === 2 && prof.changed === false, prof);

r = s.cmd({ cmd: "load", slot: 0 });
rec = r.msgs.find((m) => m.type === "recipe");
check("load slot 1 restores 0.11 mm", r.ack && r.ack.ok && rec && near(rec.pitch, 0.11) && rec.slot === 0, rec);

r = s.cmd({ cmd: "profile", slot: 2 });
const p2 = r.msgs.find((m) => m.type === "profile");
check("read slot 3 without loading it", p2 && p2.turns === 30 && near(p2.pitch, 0.2) && p2.ramp === 300 && p2.ccw === true, p2);

check("load an empty slot: refused", (r = s.cmd({ cmd: "load", slot: 5 })).ack && r.ack.ok === false, r.ack);
check("save to slot 13: refused", (r = s.cmd({ cmd: "save", slot: 12 })).ack && r.ack.ok === false, r.ack);
s.cmd({ cmd: "set", ramp: 2 });
check("ramp below minimum can't be saved", (r = s.cmd({ cmd: "save" })).ack && r.ack.ok === false && /Ramp/.test(r.ack.msg), r.ack);
s.cmd({ cmd: "set", ramp: 30 });

// ---------------- 3. profiles survive a power cycle ----------------
const eeprom = s.eepromBackend.memory.slice();
const s2 = new MegaSim(HEX);
s2.eepromBackend.memory.set(eeprom);
s2.run(1500);
rec = s2.last("recipe");
prof = s2.last("profiles");
check("after power-off: slot 1 still active, slot 3 still saved", rec && rec.name === "38AWG 14mm" && prof && prof.names[2] === "Test 30AWG w", prof);

// ---------------- 4. winding: real pulses on pins 8/9/26 and 10/11/25 ----------------
s.cmd({ cmd: "load", slot: 2 });  // 30 turns, 0.2 mm pitch, 3 mm wide, first turn at 5 mm, 200 RPM, CCW
check("start before setting home: refused", (r = s.cmd({ cmd: "start" })).ack && r.ack.ok === false && /home/i.test(r.ack.msg), r.ack);

s.resetSteps();
r = s.cmd({ cmd: "jog", mm: 2 });
s.run(800);
check("jog before home works (no limit switches): 640 steps on pin 8, DIR pin 9 HIGH", r.ack.ok && s.steps.traverseHigh === 640 && s.steps.traverseLow === 0, s.steps);
check("traverse driver enabled for the jog (pin 26 LOW)", s.enPins().traverseEN_26 === 0, s.enPins());

r = s.cmd({ cmd: "home" });
check("Set home here -> READY", r.ack.ok && s.runUntil(() => s.last("tel") && s.last("tel").state === "READY", 1000), s.last("tel"));

s.resetSteps();
r = s.cmd({ cmd: "start" });
check("start winding", r.ack && r.ack.ok, r.ack);
s.run(3000);
const midLcd = s.lcd();
const midEn = s.enPins();
check("LCD while winding: 'WINDING' / 'T../30 L../2'", midLcd[0].startsWith("WINDING") && /^T\d+\/30 L[12]\/2/.test(midLcd[1]), midLcd);
check("both drivers enabled while winding (pins 25 and 26 LOW)", midEn.spindleEN_25 === 0 && midEn.traverseEN_26 === 0, midEn);
s.runUntil(() => s.last("done"), 60000, 50);
const done = s.last("done");
check("coil finishes: 30 turns, 2 layers", done && done.completed && near(done.turns, 30, 0.001) && done.layers === 2, done);
check("spindle: exactly 48000 pulses (30 x 1600) on pin 10", s.steps.spindleHigh + s.steps.spindleLow === 48000, s.steps);
check("CCW profile: spindle DIR pin 11 LOW for every pulse", s.steps.spindleLow === 48000 && s.steps.spindleHigh === 0, s.steps);
check("traverse: 2560 pulses out (DIR pin 9 HIGH), 960 back (LOW)", s.steps.traverseHigh === 2560 && s.steps.traverseLow === 960, s.steps);
const winding = s.msgs.filter((m) => m.type === "tel" && m.state === "WINDING");
check("reached 200 RPM", winding.some((m) => m.rpm > 195), winding.map((m) => m.rpm).slice(-3));
check("guide stayed between 5.0 and 8.0 mm while winding", winding.length && Math.min(...winding.map((m) => m.x)) >= 4.999 &&
  Math.max(...winding.map((m) => m.x)) <= 8.001);

// CW: same wind, direction flipped
s.cmd({ cmd: "set", ccw: false, turns: 3 });
s.resetSteps();
s.cmd({ cmd: "start" });
s.runUntil(() => s.last("done") !== done, 20000, 50);
check("CW: spindle DIR pin 11 HIGH, 4800 pulses", s.steps.spindleHigh === 4800 && s.steps.spindleLow === 0, s.steps);

// ---------------- 5. Stop button (pin 28) during a wind ----------------
s.cmd({ cmd: "set", turns: 200 });
const before = s.last("done");
s.cmd({ cmd: "start" });
s.run(1500);
s.press("A", 6, 100);  // pin 28 = PA6
s.runUntil(() => s.last("done") !== before, 5000, 20);
const stopped = s.last("done");
check("Stop button stops a wind early", stopped && stopped.completed === false && stopped.turns < 200, stopped);
s.run(300);
check("back to READY after Stop", s.last("tel").state === "READY", s.last("tel"));

// ---------------- 6. Manual winding button (pin 31) ----------------
s.resetSteps();
s.ports.C.setPin(6, false);  // hold
s.run(1500);
const manualLcd = s.lcd();
const manualState = s.last("tel").state;
s.ports.C.setPin(6, true);   // release
s.run(1500);
check("Manual button held: state MANUAL, LCD 'Manual winding'", manualState === "MANUAL" && manualLcd[0].startsWith("MANUAL") && manualLcd[1].startsWith("Manual winding"), manualLcd);
check("Manual button turns the spindle (pin 10 pulses) and stops on release", s.steps.spindleHigh + s.steps.spindleLow > 300 && s.last("tel").state === "READY", s.steps);

// ---------------- 7. No E-stop: pin 27 is ignored even while winding; holding the knob stops ----------------
s.cmd({ cmd: "start" });
s.run(1000);
s.ports.A.setPin(5, false);  // something on pin 27
s.run(500);
check("pin 27 during a wind changes nothing (no E-stop fitted)", s.last("tel").state === "WINDING", s.last("tel"));
s.ports.A.setPin(5, true);
const beforeHold = s.last("done");
s.hold();  // hold the knob on the status screen = stop
s.runUntil(() => s.last("done") !== beforeHold, 5000, 20);
check("holding the knob stops the wind", s.last("done") && s.last("done").completed === false, s.last("done"));
s.run(300);
check("after the stop: READY, home still set", s.lcd()[0] === "READY           ", s.lcd());

// ---------------- 8. knob menu on the LCD ----------------
s.click();
check("click opens the menu", s.lcd()[0] === ">Set home here  " && s.lcd()[1] === " Start wind     ", s.lcd());
s.turn(2);
check("turn 2: Profile row shows the active profile", s.lcd()[1].startsWith(">Profile") || s.lcd()[0].startsWith(">Profile"), s.lcd());
s.click();
check("Profile opens the picker on the active slot", s.lcd()[0] === "Load profile  #3" && s.lcd()[1].startsWith("Test 30AWG w"), s.lcd());
s.turn(-2);
check("turn to #1 shows its name", s.lcd()[0] === "Load profile  #1" && s.lcd()[1].startsWith("38AWG 14mm"), s.lcd());
s.click();
check("click loads it", s.last("state") && /Loaded 38AWG 14mm/.test(s.cmd({ cmd: "ping" }).ack.msg) && near(s.cmd({ cmd: "get" }).msgs.find((m) => m.type === "recipe").pitch, 0.11), s.lcd());
s.click();      // open menu (cursor resets to the top)
s.turn(4);      // Wire mm
s.click();      // edit
check("edit Wire mm screen", s.lcd()[0].startsWith("Set Wire mm") && s.lcd()[1].startsWith("0.110"), s.lcd());
s.turn(1);
check("one detent = +0.005 mm", s.lcd()[1].startsWith("0.115"), s.lcd());
s.click();      // back to menu
s.turn(-2);     // Profile row
check("Profile row shows * after an unsaved edit", s.lcd().some((l) => l.startsWith(">Profile") && l.trimEnd().endsWith("*")), s.lcd());
s.turn(7);      // Direction (Profile=2 -> Direction=9)
s.click();      // toggle
check("Direction toggles CW -> CCW", s.lcd().some((l) => l.startsWith(">Direction") && l.trimEnd().endsWith("CCW")), s.lcd());
s.turn(2);      // Save profile (9 -> 11)
s.click();
check("Save profile opens the picker on slot #1", s.lcd()[0] === "Save profile  #1", s.lcd());
s.turn(3);      // slot #4 (empty)
s.click();
prof = s.cmd({ cmd: "profiles" }).msgs.find((m) => m.type === "profiles");
check("saving to empty slot #4 names it 'Profile 4'", prof && prof.names[3] === "Profile 4" && prof.active === 3 && prof.changed === false, prof);
const p4 = s.cmd({ cmd: "profile", slot: 3 }).msgs.find((m) => m.type === "profile");
check("slot #4 holds the edited values (0.115 mm, CCW)", p4 && near(p4.pitch, 0.115, 1e-4) && p4.ccw === true, p4);
s.click(); s.turn(1); s.click();  // menu -> Start wind (home is still set: there's no E-stop to clear it)
check("Start wind from the knob starts the coil", /^(POSITIONING|WINDING)/.test(s.lcd()[0]), s.lcd());
s.hold();                          // hold on the status screen = stop
s.runUntil(() => s.last("tel").state === "READY", 8000, 20);

// ---------------- 9. timing: turning the Turns value fast ----------------
s.click(); s.turn(3); s.click();  // Turns edit
const t0 = s.cmd({ cmd: "get" }).msgs.find((m) => m.type === "recipe").turns;
for (let i = 0; i < 3; i++) { for (const st of [0b01, 0b00, 0b10, 0b11]) { s.ports.A.setPin(0, !!(st & 2)); s.ports.A.setPin(1, !!(st & 1)); s.run(3); } }
s.run(300);
const t1 = s.cmd({ cmd: "get" }).msgs.find((m) => m.type === "recipe").turns;
check("spinning the knob fast changes Turns by 100 per click", t1 - t0 >= 210, { before: t0, after: t1 });
s.hold();

// The firmware must read each USB byte quickly or a real Mega would drop it (its serial port holds ~3 bytes,
// about 260 us at 115200 baud). This also covers long commands arriving while the LCD and reports are busy.
check("every USB byte read within 170 us (real chip allows ~260 us)", s.maxRxLatencyUs > 0 && s.maxRxLatencyUs < 170,
  s.maxRxLatencyUs.toFixed(1) + " us");

console.log(`\n${results.filter(Boolean).length} of ${results.length} checks passed (simulated ${(s.ms() / 1000).toFixed(1)} s)`);
process.exit(results.every(Boolean) ? 0 : 1);
