// mega_sim.js — runs the compiled firmware (CoilWinder.ino.hex) on a simulated ATmega2560 with the unit's wiring:
// steppers on 8/9/26 and 10/11/25, knob 22/23/24, E-stop 27, Stop 28, Manual 31, LCD1602 on 7/6/5/4/3/2.
// It counts the real step pulses, reads the LCD off its data pins, and presses the knob and buttons through
// their pins. Uses avr8js, the open-source AVR simulator Wokwi is built on (no Wokwi account needed).
const fs = require("fs");
const path = require("path");
const {
  CPU, avrInstruction, AVRIOPort, AVRTimer, AVRUSART, AVREEPROM, EEPROMMemoryBackend,
  portAConfig, portBConfig, portCConfig, portDConfig, portEConfig, portFConfig, portGConfig, portHConfig,
  portJConfig, portKConfig, portLConfig, timer0Config, timer1Config, timer2Config, usart0Config, eepromConfig,
} = require("avr8js");

const F_CPU = 16e6;
const CYCLES_PER_MS = F_CPU / 1000;
// The firmware as built by Arduino IDE (Sketch > Export Compiled Binary)
const HEX = path.join(__dirname, "..", "..", "firmware", "CoilWinder", "build", "arduino.avr.mega", "CoilWinder.ino.hex");

// ATmega2560 interrupt vectors (word addresses) differ from the ATmega328P ones avr8js ships with.
const T0 = { ...timer0Config, compAInterrupt: 0x2a, compBInterrupt: 0x2c, ovfInterrupt: 0x2e,
             compPortA: 0x25, compPinA: 7, compPortB: 0x34, compPinB: 5 };
const T1 = { ...timer1Config, captureInterrupt: 0x20, compAInterrupt: 0x22, compBInterrupt: 0x24, ovfInterrupt: 0x28,
             compPortA: 0x25, compPinA: 5, compPortB: 0x25, compPinB: 6 };
const T2 = { ...timer2Config, compAInterrupt: 0x1a, compBInterrupt: 0x1c, ovfInterrupt: 0x1e,
             compPortA: 0x25, compPinA: 4, compPortB: 0x102, compPinB: 6 };
const U0 = { ...usart0Config, rxCompleteInterrupt: 0x32, dataRegisterEmptyInterrupt: 0x34, txCompleteInterrupt: 0x36 };
const EE = { ...eepromConfig, eepromReadyInterrupt: 0x3c };

// Mega pin -> [port register address, bit]
const PORTA = 0x22, PORTB = 0x25, PORTC = 0x28, PORTE = 0x2e, PORTG = 0x34, PORTH = 0x102;

function loadHex(path) {
  const prog = new Uint16Array(0x20000);  // 256 KB flash
  const bytes = new Uint8Array(prog.buffer);
  let base = 0;
  for (const line of fs.readFileSync(path, "utf8").split(/\r?\n/)) {
    if (!line.startsWith(":")) continue;
    const n = parseInt(line.substr(1, 2), 16), addr = parseInt(line.substr(3, 4), 16), type = parseInt(line.substr(7, 2), 16);
    if (type === 0) for (let i = 0; i < n; i++) bytes[base + addr + i] = parseInt(line.substr(9 + i * 2, 2), 16);
    else if (type === 2) base = parseInt(line.substr(9, 4), 16) << 4;
    else if (type === 4) base = parseInt(line.substr(9, 4), 16) << 16;
    else if (type === 1) break;
  }
  return prog;
}

class MegaSim {
  constructor(hexPath) {
    this.cpu = new CPU(loadHex(hexPath), 0x2100);  // data space up to 0x21FF = Mega 2560 RAMEND
    const c = this.cpu;
    this.ports = {};
    for (const [k, cfg] of Object.entries({ A: portAConfig, B: portBConfig, C: portCConfig, D: portDConfig,
      E: portEConfig, F: portFConfig, G: portGConfig, H: portHConfig, J: portJConfig, K: portKConfig, L: portLConfig })) {
      this.ports[k] = new AVRIOPort(c, cfg);
    }
    new AVRTimer(c, T0); new AVRTimer(c, T1); new AVRTimer(c, T2);
    this.usart = new AVRUSART(c, U0, F_CPU);
    this.eepromBackend = new EEPROMMemoryBackend(4096);
    new AVREEPROM(c, this.eepromBackend, EE);

    // ---- inputs: everything released (buttons pull to GND when pressed) ----
    for (const bit of [0, 1, 2, 5, 6]) this.ports.A.setPin(bit, true);  // CLK DT SW E-stop Stop
    this.ports.C.setPin(6, true);                                       // Manual (pin 31 = PC6)
    this.ports.D.setPin(2, true); this.ports.D.setPin(3, true);         // pins 19/18 (unused limit inputs)

    // ---- serial ----
    this.rx = [];
    this.rxSince = null;
    this.maxRxLatencyUs = 0;  // longest a received byte waited before the firmware read it
    this.msgs = [];
    this.txLine = "";
    this.usart.onByteTransmit = (b) => {
      const ch = String.fromCharCode(b);
      if (ch === "\n") {
        const line = this.txLine.trim();
        this.txLine = "";
        try { const m = JSON.parse(line); m._t = this.ms(); this.msgs.push(m); } catch (e) { /* not JSON */ }
      } else this.txLine += ch;
    };

    // ---- step / dir counters on the real pins ----
    this.resetSteps();
    this.ports.B.addListener((v, old) => {           // pin 10 = PB4 spindle STEP, pin 11 = PB5 spindle DIR
      if ((v & 0x10) && !(old & 0x10)) { (v & 0x20) ? this.steps.spindleHigh++ : this.steps.spindleLow++; }
    });
    this.ports.H.addListener((v, old) => {           // pin 8 = PH5 traverse STEP, pin 9 = PH6 traverse DIR
      if ((v & 0x20) && !(old & 0x20)) { (v & 0x40) ? this.steps.traverseHigh++ : this.steps.traverseLow++; }
      if ((old & 0x08) && !(v & 0x08)) this.lcdNibble(); // pin 6 = PH3 LCD E falling edge
    });

    // ---- LCD1602 (HD44780, 4-bit) decoded from pins RS=7(PH4) D4=5(PE3) D5=4(PG5) D6=3(PE5) D7=2(PE4) ----
    this.ddram = new Array(0x80).fill(" ");
    this.addr = 0;
    this.lastNibbleCycle = -1e12;
    this.initLeft = 0;
    this.half = null;
  }

  ms() { return this.cpu.cycles / CYCLES_PER_MS; }
  bit(addr, b) { return (this.cpu.data[addr] >> b) & 1; }

  lcdNibble() {
    const d = this.cpu.data;
    const rs = (d[PORTH] >> 4) & 1;
    const nib = ((d[PORTE] >> 3) & 1) | (((d[PORTG] >> 5) & 1) << 1) | (((d[PORTE] >> 5) & 1) << 2) | (((d[PORTE] >> 4) & 1) << 3);
    const gap = this.cpu.cycles - this.lastNibbleCycle;
    this.lastNibbleCycle = this.cpu.cycles;
    // LiquidCrystal.begin(): after a long pause it sends 3, 3, 3, 2 as single nibbles, then bytes as nibble pairs
    if (rs === 0 && nib === 3 && gap > 10 * CYCLES_PER_MS) { this.initLeft = 3; this.half = null; return; }
    if (this.initLeft > 0) { this.initLeft--; return; }
    if (this.half === null) { this.half = nib; return; }
    const byte = (this.half << 4) | nib;
    this.half = null;
    if (rs) { this.ddram[this.addr & 0x7f] = String.fromCharCode(byte); this.addr = (this.addr + 1) & 0x7f; }
    else if (byte === 0x01) { this.ddram.fill(" "); this.addr = 0; }
    else if ((byte & 0xfe) === 0x02) this.addr = 0;
    else if (byte & 0x80) this.addr = byte & 0x7f;
  }

  lcd() { return [this.ddram.slice(0, 16).join(""), this.ddram.slice(0x40, 0x50).join("")]; }

  resetSteps() { this.steps = { spindleHigh: 0, spindleLow: 0, traverseHigh: 0, traverseLow: 0 }; }
  enPins() { return { spindleEN_25: this.bit(PORTA, 3), traverseEN_26: this.bit(PORTA, 4) }; }

  // USB bytes go in one at a time. avr8js has no receive FIFO (a real ATmega2560 buffers 2 bytes plus the one
  // arriving, about 260 us of slack), so the next byte is only sent once the firmware has read the previous one;
  // how long that took is recorded, to check it stays well inside what the real chip tolerates.
  run(ms) {
    const end = this.cpu.cycles + ms * CYCLES_PER_MS;
    const cpu = this.cpu;
    while (cpu.cycles < end) {
      const chunkEnd = Math.min(end, cpu.cycles + (this.rx.length ? 160 : 2000));
      while (cpu.cycles < chunkEnd) { avrInstruction(cpu); cpu.tick(); }
      const unread = (cpu.data[0xc0] & 0x80) !== 0;  // UCSR0A.RXC0: a received byte not yet read
      if (unread) {
        if (this.rxSince === null) this.rxSince = cpu.cycles;
      } else if (this.rxSince !== null) {
        this.maxRxLatencyUs = Math.max(this.maxRxLatencyUs, (cpu.cycles - this.rxSince) / 16);
        this.rxSince = null;
      }
      if (this.rx.length && !this.usart.rxBusy && !unread) this.usart.writeByte(this.rx.shift());
    }
  }

  runUntil(pred, timeoutMs, stepMs = 5) {
    const end = this.ms() + timeoutMs;
    while (this.ms() < end) { this.run(stepMs); if (pred()) return true; }
    return false;
  }

  send(obj) { for (const ch of JSON.stringify(obj) + "\n") this.rx.push(ch.charCodeAt(0)); }

  // Sends a command and returns {ack, msgs} where msgs are the messages that arrived up to the ack.
  cmd(obj, timeoutMs = 3000) {
    const from = this.msgs.length;
    this.send(obj);
    this.runUntil(() => this.msgs.slice(from).some((m) => m.type === "ack" && m.cmd === obj.cmd), timeoutMs);
    const msgs = this.msgs.slice(from);
    return { ack: msgs.find((m) => m.type === "ack" && m.cmd === obj.cmd), msgs };
  }

  last(type) { for (let i = this.msgs.length - 1; i >= 0; i--) if (this.msgs[i].type === type) return this.msgs[i]; return null; }

  // ---- knob and buttons (pins pulled to GND when pressed) ----
  turn(detents) {
    const seq = detents > 0 ? [0b01, 0b00, 0b10, 0b11] : [0b10, 0b00, 0b01, 0b11];  // (CLK << 1) | DT
    for (let i = 0; i < Math.abs(detents); i++) {
      for (const s of seq) { this.ports.A.setPin(0, !!(s & 2)); this.ports.A.setPin(1, !!(s & 1)); this.run(3); }
    }
    this.run(250);  // let the LCD refresh
  }
  press(port, bit, ms) { this.ports[port].setPin(bit, false); this.run(ms); this.ports[port].setPin(bit, true); this.run(250); }
  click() { this.press("A", 2, 100); }
  hold() { this.press("A", 2, 1000); }
}

module.exports = { MegaSim, HEX };
