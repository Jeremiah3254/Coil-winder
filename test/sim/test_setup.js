// test_setup.js — Machine setup on a simulated Mega: safe defaults, the Setup menu tests, stuck buttons.
const { MegaSim, HEX } = require("./mega_sim.js");

const results = [];
function check(name, ok, detail) {
  results.push(!!ok);
  console.log(`${ok ? "PASS" : "FAIL"}  ${name}${!ok && detail !== undefined ? "   -> " + JSON.stringify(detail) : ""}`);
}
const near = (a, b, tol = 1e-3) => Math.abs(a - b) <= tol;
const pulses = (s) => s.steps.spindleHigh + s.steps.spindleLow;
const guidePulses = (s) => s.steps.traverseHigh + s.steps.traverseLow;
function setupMsg(s) { return s.cmd({ cmd: "setup" }).msgs.find((m) => m.type === "setup"); }

// Knob navigation: main menu -> Setup (item 12) -> item n of the Setup list
function openSetup(s, item) {
  s.hold(); s.hold(); s.hold();  // back to the status screen from wherever we are
  s.click();            // status -> menu (cursor at top)
  s.turn(12);           // Setup
  s.click();            // into Setup (remembers its own cursor)
  s.turn(-20);          // top of the Setup list
  if (item) s.turn(item);
}
function backToStatus(s) { s.hold(); s.hold(); }

// ================= A fresh Mega: safe defaults, Setup required =================
let s = new MegaSim(HEX);
s.run(3000);
let st = setupMsg(s);
check("fresh Mega: full step, 40 steps/mm, 60 mm travel, 150 RPM cap, Setup not done",
  st && st.spindle_usteps === 1 && st.steps_mm === 40 && st.travel === 60 && st.max_rpm === 150 && st.done === false && !("estop" in st), st);
check("power-up message asks for Setup", s.msgs.some((m) => m.type === "state" && m.msg === "New machine: Menu > Setup"), s.last("state"));
check("LCD line 1 'IDLE ... NH'", s.lcd()[0] === "IDLE          NH", s.lcd());
let r = s.cmd({ cmd: "home" });
r = s.cmd({ cmd: "start" });
check("Start refused until Setup is done", r.ack && r.ack.ok === false && /Setup first/.test(r.ack.msg), r.ack);

// Full-step default really is the safe guess: a 10 mm jog sends 400 steps (40/mm). On a driver set finer
// than full step the guide moves less than 10 mm, never more.
s.resetSteps();
s.cmd({ cmd: "jog", mm: 10 });
s.run(2000);
check("default jog of 10 mm = 400 pulses on pin 8 (full step)", s.steps.traverseHigh === 400, s.steps);

// ================= Knob: Setup > Test buttons =================
openSetup(s, 0);
check("Setup menu opens on 'Test buttons' (no E-stop item)", s.lcd()[0].startsWith(">Test buttons") && s.lcd()[1].startsWith(" Stop btn"), s.lcd());
s.click();
check("button test: all up", s.lcd()[0].startsWith("Press a button:") && s.lcd()[1].startsWith("Stop:up  Man:up"), s.lcd());
s.resetSteps();
s.ports.A.setPin(6, false); s.ports.C.setPin(6, false); s.run(400);
check("input test: Stop and Manual show DN", s.lcd()[1].startsWith("Stop:DN  Man:DN"), s.lcd());
check("input test: pressing Manual here does NOT spin the bobbin", pulses(s) === 0 && s.last("tel").state !== "MANUAL", s.steps);
s.ports.A.setPin(6, true); s.ports.C.setPin(6, true); s.run(300);
s.ports.A.setPin(5, false); s.run(400);
check("pin 27 does nothing (no E-stop on this unit)", s.last("tel").state === "READY", s.last("tel").state);
s.ports.A.setPin(5, true); s.run(300);
s.click();   // back to the Setup list
backToStatus(s);
check("after the button test: still READY", s.lcd()[0].startsWith("READY"), s.lcd());

// ================= Setup > Spin step + Spin 10 turns =================
openSetup(s, 3);        // Spin step
check("Spin step shows 'full'", s.lcd().some((l) => l.startsWith(">Spin step") && l.trimEnd().endsWith("full")), s.lcd());
s.click(); s.turn(3); s.click();   // full -> 1/2 -> 1/4 -> 1/8
check("Spin step set to 1/8 and saved", setupMsg(s).spindle_usteps === 8, setupMsg(s));
openSetup(s, 4);        // Spin 10 turns
s.resetSteps();
s.click();
s.runUntil(() => s.last("state") && s.last("state").msg === "Spin test done", 40000, 50);
check("Spin 10 turns at 1/8 = exactly 16000 pulses on pin 10", pulses(s) === 16000, s.steps);
check("spin test doesn't count toward a coil", s.last("tel").turns === 0, s.last("tel"));
backToStatus(s);

// ================= Setup > Steps/mm via Move 20mm + measure =================
// Pretend the traverse driver is really on 1/8: the default 40 steps/mm moves the guide only 20/8 = 2.5 mm.
openSetup(s, 7);        // Move 20mm
s.resetSteps();
s.click();
s.run(3000);
check("Move 20mm with 40 steps/mm = 800 pulses on pin 8", s.steps.traverseHigh === 800, s.steps);
check("asks 'Moved how far?' starting at 20.0", s.lcd()[0].startsWith("Moved how far?") && s.lcd()[1].startsWith("20.0 mm"), s.lcd());
s.turn(-18);            // spun quickly: first click 0.1 mm, then 1 mm per click: 20.0 -> 2.9
for (let i = 0; i < 4; i++) { s.turn(-1); s.run(150); }  // slowly: 0.1 mm per click, 2.9 -> 2.5
check("measured 2.5 mm entered", s.lcd()[1].startsWith("2.5 mm"), s.lcd());
s.click();
st = setupMsg(s);
check("steps/mm corrected to 320 (= 1/8 step on a 5 mm screw)", near(st.steps_mm, 320, 0.01), st);
check("changing steps/mm forgets home (NH)", st.homed === false, st);
backToStatus(s);

// ================= Setup > Set home, jog, Set end here =================
s.cmd({ cmd: "home" });
s.cmd({ cmd: "jog", mm: 55 });
s.run(8000);
r = s.cmd({ cmd: "set_end" });
st = r.msgs.find((m) => m.type === "setup");
check("Set end here: travel limit = 55 mm", r.ack.ok && st && near(st.travel, 55, 0.01), [r.ack, st]);
s.resetSteps();
s.cmd({ cmd: "jog", mm: 5 });
s.run(1500);
check("jogging past the travel limit is blocked (no pulses)", s.steps.traverseHigh === 0, s.steps);
r = s.cmd({ cmd: "test_move", mm: 20 });
check("Move 20mm refused near the end ('No room')", r.ack.ok === false && /No room/.test(r.ack.msg), r.ack);

// ================= Max RPM limits profiles =================
r = s.cmd({ cmd: "set", rpm: 200 });
r = s.cmd({ cmd: "save" });
check("profile above Max RPM (150) can't be saved", r.ack.ok === false && /RPM/.test(r.ack.msg), r.ack);
s.cmd({ cmd: "set", rpm: 60 });

// ================= Setup done -> wind =================
r = s.cmd({ cmd: "setup_done" });
check("Setup done", r.ack.ok && r.msgs.find((m) => m.type === "setup").done === true, r.ack);
s.cmd({ cmd: "jog", mm: -45 });
s.run(6000);
s.cmd({ cmd: "home" });
s.cmd({ cmd: "set", turns: 20, pitch: 0.2, width: 2, offset: 5, rpm: 120, ramp: 100, ccw: false });
s.resetSteps();
r = s.cmd({ cmd: "start" });
s.runUntil(() => s.last("done"), 60000, 50);
const done = s.last("done");
check("after Setup: 20-turn coil completes", r.ack.ok && done && done.completed && near(done.turns, 20), [r.ack, done]);
check("spindle 20 x 1600 = 32000 pulses (1/8 step)", pulses(s) === 32000, s.steps);
check("guide 1600 (to 5 mm) + 640 out (10 turns x 0.2 mm) + 640 back at 320 steps/mm", s.steps.traverseHigh === 2240 && s.steps.traverseLow === 640, s.steps);

// ================= setup survives power-off =================
const eeprom = s.eepromBackend.memory.slice();
const s2 = new MegaSim(HEX);
s2.eepromBackend.memory.set(eeprom);
s2.run(1500);
st = s2.last("setup");
check("after power-off: setup kept (1/8, 320 steps/mm, 55 mm, done)", st && st.spindle_usteps === 8 && near(st.steps_mm, 320, 0.01) &&
  st.travel === 55 && st.done === true, st);
check("after power-off with Setup done: LCD says 'Jog, Set home'", s2.lcd()[1].startsWith("Jog, Set home"), s2.lcd());

// ================= a button stuck down at power-up does nothing =================
const s3 = new MegaSim(HEX);
s3.eepromBackend.memory.set(eeprom);
s3.ports.C.setPin(6, false);   // Manual button held (or shorted) from power-up
s3.run(2500);
check("Manual held at power-up: bobbin does not turn", pulses(s3) === 0 && s3.last("tel").state === "IDLE", s3.steps);
s3.ports.C.setPin(6, true); s3.run(300); s3.ports.C.setPin(6, false); s3.run(1000);
check("released and pressed again: Manual winding works", pulses(s3) > 0 && s3.last("tel").state === "MANUAL", s3.steps);
s3.ports.C.setPin(6, true); s3.run(1500);

// ================= a button set to "no" is ignored =================
s3.resetSteps();
s3.cmd({ cmd: "setup", manual_btn: false });
s3.ports.C.setPin(6, false); s3.run(600);
check("Manual btn 'no': pressing it does nothing", s3.last("tel").state === "IDLE" && pulses(s3) === 0, [s3.last("tel"), s3.steps]);

// ================= regressions from the code review =================
// Stop must work even while a button test is showing (the app's setup window keeps it showing)
s3.run(1500);
s3.resetSteps();
s3.cmd({ cmd: "inputs" });               // what the app's Machine setup window sends every 300 ms
s3.cmd({ cmd: "test_spin", turns: 10 });
s3.run(1500);
s3.cmd({ cmd: "inputs" });
s3.press("A", 6, 100);                  // Stop button, pin 28
s3.run(4000);
check("Stop button stops a spin test while the button test is open", pulses(s3) > 0 && pulses(s3) < 16000 && s3.last("tel").state !== "MANUAL", s3.steps);

// Setup can't change while the guide is still moving (the direction change would be lost)
r = s3.cmd({ cmd: "jog", mm: 10 });
const mid = s3.cmd({ cmd: "setup", guide_rev: true });
s3.run(4000);
st = s3.cmd({ cmd: "setup" }).msgs.find((m) => m.type === "setup");
check("Guide dir change refused while the guide is moving", mid.ack && mid.ack.ok === false && /Wait/.test(mid.ack.msg) && st.guide_rev === false, [mid.ack, st && st.guide_rev]);

// A profile above a lowered Max RPM still loads (so it can be fixed); Start says what's wrong
s3.cmd({ cmd: "setup", max_rpm: 300 });
s3.cmd({ cmd: "set", turns: 20, pitch: 0.2, width: 3, offset: 5, rpm: 250, ramp: 100 });
r = s3.cmd({ cmd: "save", slot: 5, name: "Fast" });
s3.cmd({ cmd: "setup", max_rpm: 150 });
s3.cmd({ cmd: "load", slot: 0 });
r = s3.cmd({ cmd: "load", slot: 5 });
const fastRec = r.msgs.find((m) => m.type === "recipe");
check("profile over the new Max RPM still loads, with a 'Fix:' message", r.ack.ok && /Fix: RPM/.test(r.ack.msg) && fastRec && fastRec.rpm === 250, [r.ack, fastRec && fastRec.rpm]);
s3.cmd({ cmd: "home" });
r = s3.cmd({ cmd: "start" });
check("...and Start refuses it with the reason", r.ack.ok === false && /RPM out of range/.test(r.ack.msg), r.ack);

// The firmware must read each USB byte quickly or a real Mega would drop it (its serial port holds ~3 bytes,
// about 260 us at 115200 baud). This also covers long commands arriving while the LCD and reports are busy.
check("every USB byte read within 170 us (real chip allows ~260 us)", s.maxRxLatencyUs > 0 && s.maxRxLatencyUs < 170,
  s.maxRxLatencyUs.toFixed(1) + " us");

console.log(`\n${results.filter(Boolean).length} of ${results.length} checks passed`);
process.exit(results.every(Boolean) ? 0 : 1);
