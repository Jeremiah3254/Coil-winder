"""winder_app.py — control app for the coil winder (runs on a laptop, talks to the Mega over USB).

Pick or edit a coil profile (wire diameter, turns, bobbin, speed, ramp, direction), set home,
start/pause/stop, watch progress, and log every run:
  runs/<timestamp>_run.csv   progress samples (4 per second)
  runs/summary.csv           one row per finished or stopped coil
Profiles are stored on the Mega (10 slots), so the knob menu and this app see the same list.
"Back up" copies them all to a JSON file on the laptop; "Restore" writes such a file back.

Run:  pip install -r requirements.txt   then   python winder_app.py
To use the Wokwi simulator instead of the real Mega, type rfc2217://localhost:4000 in the port box.
"""
import collections
import csv
import json
import sys
import time
from datetime import datetime
from pathlib import Path

import serial
import serial.tools.list_ports
from PySide6 import QtCore, QtGui, QtWidgets

# ---- Tunables ----
BAUD = 115200
READ_TIMEOUT_S = 0.1
JOG_STEP_MM = 1.0
ACK_TIMEOUT_MS = 2000   # stop waiting for the Mega's reply to a command after this long
SET_DELAY_MS = 400      # send an edited value to the Mega this long after the last change
BOOT_WAIT_MS = 2500     # opening a real Mega's port restarts it; it is ready again after about 2 s
PROFILE_SLOTS = 10      # must match PROFILE_SLOTS in config.h
NAME_MAX = 12           # must match PROFILE_NAME_LEN in config.h
BACKUP_VERSION = 1
LOG_DIR = Path(__file__).resolve().parent / "runs"
RECIPE_KEYS = ["turns", "pitch", "width", "offset", "rpm", "ramp", "ccw"]
TELEMETRY_FIELDS = ["pc_time", "ms", "state", "fault", "turns", "target", "layer", "layers", "x", "rpm"]
SUMMARY_FIELDS = ["finished_at", "completed", "profile", "target", "turns", "layers", "dur_ms",
                  "pitch", "width", "offset", "rpm", "ramp", "ccw", "log_file"]
URGENT = {"stop", "pause", "resume"}  # sent at once, never queued behind other commands
INPUTS_POLL_MS = 300    # how often the Machine setup window reads the Stop and Manual buttons
MICROSTEPS = [1, 2, 4, 8, 16, 32]
ENAMEL_FACTOR = 1.10    # AWG helper: enamel adds roughly 10% to fine copper wire. A starting point, not a measurement
COLOR_PANEL, COLOR_SURFACE, COLOR_INK, COLOR_MUTED = "#E9EEEC", "#F6F8F7", "#1C2B2D", "#5B6B6A"
COLOR_ACCENT, COLOR_OK, COLOR_FAULT, COLOR_GRID = "#B5602C", "#2E6A4F", "#B42318", "#C8D2CE"
FONT_FAMILIES = ["Bahnschrift", "Segoe UI", "Helvetica Neue", "Arial"]

BUSY = {"HOMING", "POSITIONING", "WINDING", "PAUSING", "STOPPING", "MANUAL"}
STATE_COLORS = {"WINDING": COLOR_OK, "POSITIONING": COLOR_OK, "READY": COLOR_OK, "DONE": COLOR_OK,
                "PAUSING": COLOR_ACCENT, "PAUSED": COLOR_ACCENT, "MANUAL": COLOR_ACCENT,
                "FAULT": COLOR_FAULT, "E-STOP": COLOR_FAULT}


class Link(QtCore.QThread):
    """Reads JSON lines from the Mega on a background thread."""
    message = QtCore.Signal(dict)
    lost = QtCore.Signal(str)

    def __init__(self, port_name):
        super().__init__()
        self.port_name = port_name
        self.ser = None
        self._stop = False

    def open(self):
        # serial_for_url takes a COM port name or a URL such as rfc2217://localhost:4000 (Wokwi)
        ser = serial.serial_for_url(self.port_name, baudrate=BAUD, timeout=READ_TIMEOUT_S, do_not_open=True)
        ser.open()   # opening a real Mega's port restarts it; it boots in about 2 s and says hello
        self.ser = ser

    def run(self):
        pending = b""
        while not self._stop:
            try:
                chunk = self.ser.readline()
            except Exception as exc:  # cable unplugged
                self.lost.emit(str(exc))
                return
            if not chunk:
                continue
            if not chunk.endswith(b"\n"):   # partial line after a timeout
                pending += chunk
                continue
            line, pending = pending + chunk, b""
            try:
                obj = json.loads(line.decode(errors="ignore"))
            except ValueError:
                continue
            if isinstance(obj, dict):
                self.message.emit(obj)

    def send(self, obj):
        self.ser.write((json.dumps(obj) + "\n").encode())

    def close(self):
        self._stop = True
        self.wait(1500)
        if self.ser is not None:
            self.ser.close()


class RunLogger:
    def __init__(self):
        self.file = self.writer = self.path = None

    @property
    def active(self):
        return self.file is not None

    def start(self):
        LOG_DIR.mkdir(exist_ok=True)
        self.path = LOG_DIR / f"{datetime.now():%Y%m%d_%H%M%S}_run.csv"
        self.file = open(self.path, "w", newline="")
        self.writer = csv.DictWriter(self.file, fieldnames=TELEMETRY_FIELDS, extrasaction="ignore")
        self.writer.writeheader()

    def row(self, tel):
        if self.active:
            self.writer.writerow(dict(tel, pc_time=f"{time.time():.3f}"))

    def finish(self, summary, recipe):
        LOG_DIR.mkdir(exist_ok=True)
        path = LOG_DIR / "summary.csv"
        new = not path.exists()
        with open(path, "a", newline="") as f:
            w = csv.DictWriter(f, fieldnames=SUMMARY_FIELDS, extrasaction="ignore")
            if new:
                w.writeheader()
            w.writerow(dict(summary, **recipe, finished_at=datetime.now().isoformat(timespec="seconds"),
                            log_file=self.path.name if self.path else ""))
        if self.file:
            self.file.close()
        self.file = self.writer = None


class SaveAsDialog(QtWidgets.QDialog):
    """Pick a slot and a name for the current settings."""

    def __init__(self, parent, names, active_slot, active_name):
        super().__init__(parent)
        self.setWindowTitle("Save profile as")
        self.names = names
        form = QtWidgets.QFormLayout(self)
        self.slot = QtWidgets.QComboBox()
        for i, n in enumerate(names):
            self.slot.addItem(f"{i + 1}   {n or '(empty)'}")
        empty = [i for i, n in enumerate(names) if not n]
        self.slot.setCurrentIndex(empty[0] if empty else active_slot)
        self.name = QtWidgets.QLineEdit(active_name)
        self.name.setMaxLength(NAME_MAX)
        self.name.setPlaceholderText("e.g. 30AWG 20mm")
        form.addRow("Slot", self.slot)
        form.addRow(f"Name (up to {NAME_MAX} characters)", self.name)
        sb = QtWidgets.QDialogButtonBox.StandardButton
        buttons = QtWidgets.QDialogButtonBox(sb.Ok | sb.Cancel)
        buttons.accepted.connect(self.accept)
        buttons.rejected.connect(self.reject)
        form.addRow(buttons)


class MachineSetupDialog(QtWidgets.QDialog):
    """The machine's own settings (what the BOM can't tell us) and the tests that find them."""

    def __init__(self, main):
        super().__init__(main)
        self.main = main
        self.setWindowTitle("Machine setup")
        self.setMinimumWidth(560)
        lay = QtWidgets.QVBoxLayout(self)
        intro = QtWidgets.QLabel(
            "Set these once for this machine. Work top to bottom; each test tells you what to change.\n"
            "They are saved on the Mega, so the knob's Setup menu shows the same values.")
        intro.setWordWrap(True)
        lay.addWidget(intro)

        # ---- controls ----
        box = QtWidgets.QGroupBox("1. Buttons")
        f = QtWidgets.QFormLayout(box)
        self.stop_btn = QtWidgets.QCheckBox("Stop button fitted (pin 28)")
        self.manual_btn = QtWidgets.QCheckBox("Manual winding button fitted (pin 31)")
        self.live = QtWidgets.QLabel("–")
        self.live.setObjectName("readout")
        f.addRow("", self.stop_btn)
        f.addRow("", self.manual_btn)
        f.addRow("Live test", self.live)
        hint = QtWidgets.QLabel("Press each button and watch it change to DOWN here. If it doesn't change, check "
                                "its wire (Stop = pin 28, Manual = pin 31). Untick a button that isn't fitted.")
        hint.setWordWrap(True)
        hint.setObjectName("muted")
        f.addRow("", hint)
        lay.addWidget(box)

        # ---- spindle ----
        box = QtWidgets.QGroupBox("2. Bobbin motor (spindle)")
        f = QtWidgets.QFormLayout(box)
        self.usteps = QtWidgets.QComboBox()
        self.usteps.addItems(["Full step" if m == 1 else f"1/{m} step" for m in MICROSTEPS])
        spin_test = QtWidgets.QPushButton("Spin 10 turns")
        spin_test.clicked.connect(lambda: self.main._send({"cmd": "test_spin", "turns": 10}))
        row = QtWidgets.QHBoxLayout()
        row.addWidget(self.usteps, 1)
        row.addWidget(spin_test)
        f.addRow("Driver step size", row)
        hint = QtWidgets.QLabel("Save, mark the shaft with tape, click Spin 10 turns and count. Fewer than 10 "
                                "(5, 2½, 1¼…): pick the next finer step size. More (20…): the next coarser. "
                                "Repeat until it's 10.")
        hint.setWordWrap(True)
        hint.setObjectName("muted")
        f.addRow("", hint)
        self.spindle_rev = QtWidgets.QCheckBox("Reverse (if CW turns the bobbin the wrong way)")
        f.addRow("", self.spindle_rev)
        self.max_rpm = QtWidgets.QSpinBox()
        self.max_rpm.setRange(10, 600)
        self.max_rpm.setSingleStep(10)
        self.max_rpm.setSuffix(" RPM")
        f.addRow("Speed limit", self.max_rpm)
        hint = QtWidgets.QLabel("Raise it in steps while winding; if the motor buzzes, stalls or the turn count "
                                "comes up short, set it back down. Profiles can't go above it.")
        hint.setWordWrap(True)
        hint.setObjectName("muted")
        f.addRow("", hint)
        lay.addWidget(box)

        # ---- guide ----
        box = QtWidgets.QGroupBox("3. Wire guide (traverse)")
        f = QtWidgets.QFormLayout(box)
        self.steps_mm = QtWidgets.QDoubleSpinBox()
        self.steps_mm.setRange(5, 2000)
        self.steps_mm.setDecimals(2)
        f.addRow("Steps per mm", self.steps_mm)
        move = QtWidgets.QPushButton("Move guide 20 mm")
        move.clicked.connect(lambda: self.main._send({"cmd": "test_move", "mm": 20}))
        self.measured = QtWidgets.QDoubleSpinBox()
        self.measured.setRange(0.5, 1000)
        self.measured.setDecimals(1)
        self.measured.setValue(20.0)
        self.measured.setSuffix(" mm")
        fix = QtWidgets.QPushButton("Correct steps/mm")
        fix.clicked.connect(lambda: self.main._send({"cmd": "calibrate", "commanded": 20, "measured": self.measured.value()}))
        row = QtWidgets.QHBoxLayout()
        row.addWidget(move)
        row.addWidget(QtWidgets.QLabel("it moved"))
        row.addWidget(self.measured)
        row.addWidget(fix)
        f.addRow("Calibrate", row)
        hint = QtWidgets.QLabel("Mark the carriage, click Move guide 20 mm, measure how far it really went with a ruler, "
                                "enter it and click Correct. Then set home again.")
        hint.setWordWrap(True)
        hint.setObjectName("muted")
        f.addRow("", hint)
        self.guide_rev = QtWidgets.QCheckBox("Reverse (if Jog + moves the guide toward home)")
        f.addRow("", self.guide_rev)
        self.travel = QtWidgets.QDoubleSpinBox()
        self.travel.setRange(10, 300)
        self.travel.setDecimals(1)
        self.travel.setSuffix(" mm")
        end = QtWidgets.QPushButton("Use the guide's position now")
        end.clicked.connect(lambda: self.main._send({"cmd": "set_end"}))
        row = QtWidgets.QHBoxLayout()
        row.addWidget(self.travel, 1)
        row.addWidget(end)
        f.addRow("Travel limit", row)
        hint = QtWidgets.QLabel("Set home at the start end, jog carefully to the far end (stop a few mm short), "
                                "then click Use the guide's position now.")
        hint.setWordWrap(True)
        hint.setObjectName("muted")
        f.addRow("", hint)
        self.knob_rev = QtWidgets.QCheckBox("Reverse the knob")
        f.addRow("Knob", self.knob_rev)
        lay.addWidget(box)

        buttons = QtWidgets.QHBoxLayout()
        self.status = QtWidgets.QLabel("")
        self.status.setObjectName("muted")
        save = QtWidgets.QPushButton("Save")
        save.setObjectName("primary")
        save.clicked.connect(self.save)
        done = QtWidgets.QPushButton("Setup done")
        done.clicked.connect(self.mark_done)
        close = QtWidgets.QPushButton("Close")
        close.clicked.connect(self.close)
        buttons.addWidget(self.status, 1)
        buttons.addWidget(save)
        buttons.addWidget(done)
        buttons.addWidget(close)
        lay.addLayout(buttons)

        self.poll = QtCore.QTimer(self)
        self.poll.timeout.connect(self.poll_inputs)
        self.poll.start(INPUTS_POLL_MS)
        if self.main.setup:
            self.load(self.main.setup)

    def load(self, s):
        self.stop_btn.setChecked(bool(s.get("stop_btn", True)))
        self.manual_btn.setChecked(bool(s.get("manual_btn", True)))
        us = int(s.get("spindle_usteps", 1))
        self.usteps.setCurrentIndex(MICROSTEPS.index(us) if us in MICROSTEPS else 0)
        self.spindle_rev.setChecked(bool(s.get("spindle_rev", False)))
        self.max_rpm.setValue(int(round(s.get("max_rpm", 150))))
        self.steps_mm.setValue(float(s.get("steps_mm", 40)))
        self.guide_rev.setChecked(bool(s.get("guide_rev", False)))
        self.travel.setValue(float(s.get("travel", 60)))
        self.knob_rev.setChecked(bool(s.get("knob_rev", False)))
        done = s.get("done", False)
        self.status.setText("Setup done" if done else "Not done yet: Start stays off until you click Setup done")

    def fields(self):
        return {"stop_btn": self.stop_btn.isChecked(),
                "manual_btn": self.manual_btn.isChecked(), "spindle_usteps": MICROSTEPS[self.usteps.currentIndex()],
                "spindle_rev": self.spindle_rev.isChecked(), "max_rpm": self.max_rpm.value(),
                "steps_mm": round(self.steps_mm.value(), 3), "guide_rev": self.guide_rev.isChecked(),
                "travel": round(self.travel.value(), 1), "knob_rev": self.knob_rev.isChecked()}

    def save(self):
        self.main._send(dict(self.fields(), cmd="setup"))

    def mark_done(self):
        self.save()
        self.main._send({"cmd": "setup_done"})

    def poll_inputs(self):
        # One request at a time: skip if the last one hasn't been answered yet
        if self.main.waiting_for != "inputs" and not any(o.get("cmd") == "inputs" for o in self.main.queue):
            self.main._send({"cmd": "inputs"})

    def show_inputs(self, m):
        self.live.setText(f"Stop: {'DOWN' if m.get('stop') else 'up'}    Manual: {'DOWN' if m.get('manual') else 'up'}")

    def closeEvent(self, event):
        self.poll.stop()
        self.main.setup_dialog = None
        super().closeEvent(event)

    def reject(self):  # Esc
        self.close()


class MainWindow(QtWidgets.QMainWindow):
    def __init__(self):
        super().__init__()
        self.setWindowTitle("Coil Winder")
        self.link = None
        self.state = "DISCONNECTED"
        self.logger = RunLogger()
        self.run_recipe = {}
        self.names = [""] * PROFILE_SLOTS
        self.active_slot = 0
        self.changed = False
        self.queue = collections.deque()
        self.waiting_for = None
        self.backup = None
        self.setup = {}           # the Mega's machine setup, as last reported
        self.setup_dialog = None
        self.ack_timer = QtCore.QTimer(self)
        self.ack_timer.setSingleShot(True)
        self.ack_timer.timeout.connect(self._ack_timeout)
        self.set_timer = QtCore.QTimer(self)
        self.set_timer.setSingleShot(True)
        self.set_timer.timeout.connect(self._send_set)
        self._build_ui()
        self._refresh_ports()
        self._apply_state()

    # ---------------- layout ----------------
    def _build_ui(self):
        root = QtWidgets.QWidget()
        self.setCentralWidget(root)
        outer = QtWidgets.QHBoxLayout(root)
        outer.setContentsMargins(16, 16, 16, 16)
        outer.setSpacing(16)
        side = QtWidgets.QVBoxLayout()
        side.setSpacing(12)
        outer.addLayout(side, 0)
        side.addWidget(self._connection_box())
        side.addWidget(self._profile_box())
        side.addWidget(self._machine_box())
        side.addStretch(1)

        main = QtWidgets.QVBoxLayout()
        main.setSpacing(10)
        outer.addLayout(main, 1)
        head = QtWidgets.QHBoxLayout()
        self.state_label = QtWidgets.QLabel("Not connected")
        self.state_label.setObjectName("statePill")
        self.msg_label = QtWidgets.QLabel("")
        self.msg_label.setObjectName("muted")
        head.addWidget(self.state_label, 0)
        head.addWidget(self.msg_label, 1)
        main.addLayout(head)

        counter = QtWidgets.QHBoxLayout()
        self.turns_label = QtWidgets.QLabel("0.0")
        self.turns_label.setObjectName("counter")
        self.target_label = QtWidgets.QLabel("of 0 turns")
        self.target_label.setObjectName("counterUnit")
        counter.addWidget(self.turns_label, 0, QtCore.Qt.AlignBottom)
        counter.addWidget(self.target_label, 0, QtCore.Qt.AlignBottom)
        counter.addStretch(1)
        main.addLayout(counter)
        self.progress = QtWidgets.QProgressBar()
        self.progress.setTextVisible(False)
        self.progress.setFixedHeight(8)
        main.addWidget(self.progress)

        grid = QtWidgets.QGridLayout()
        grid.setHorizontalSpacing(32)
        self.readout = {}
        for col, (key, label) in enumerate([("layer", "Layer"), ("x", "Guide position"), ("rpm", "Spindle speed")]):
            name = QtWidgets.QLabel(label)
            name.setObjectName("muted")
            value = QtWidgets.QLabel("–")
            value.setObjectName("readout")
            grid.addWidget(name, 0, col)
            grid.addWidget(value, 1, col)
            self.readout[key] = value
        main.addLayout(grid)

        self.log = QtWidgets.QPlainTextEdit()
        self.log.setReadOnly(True)
        self.log.setMaximumBlockCount(500)
        main.addWidget(self.log, 1)

    def _group(self, title):
        box = QtWidgets.QGroupBox(title)
        box.setFixedWidth(340)
        return box

    def _connection_box(self):
        box = self._group("Connection")
        lay = QtWidgets.QGridLayout(box)
        self.port_combo = QtWidgets.QComboBox()
        self.port_combo.setEditable(True)  # so a Wokwi URL can be typed in
        refresh = QtWidgets.QPushButton("Refresh")
        refresh.clicked.connect(self._refresh_ports)
        self.connect_btn = QtWidgets.QPushButton("Connect")
        self.connect_btn.setObjectName("primary")
        self.connect_btn.clicked.connect(self._toggle_connection)
        lay.addWidget(self.port_combo, 0, 0, 1, 2)
        lay.addWidget(refresh, 1, 0)
        lay.addWidget(self.connect_btn, 1, 1)
        return box

    def _spin(self, lo, hi, step, decimals, suffix):
        w = QtWidgets.QSpinBox() if decimals == 0 else QtWidgets.QDoubleSpinBox()
        if decimals:
            w.setDecimals(decimals)
        w.setRange(lo, hi)
        w.setSingleStep(step)
        w.setSuffix(suffix)
        w.setKeyboardTracking(False)  # send the value when typing is finished, not on every keystroke
        return w

    def _profile_box(self):
        box = self._group("Coil profile")
        form = QtWidgets.QFormLayout(box)
        self.profile_combo = QtWidgets.QComboBox()
        self.profile_combo.activated.connect(self._pick_profile)
        form.addRow("Profile", self.profile_combo)
        self.profile_status = QtWidgets.QLabel("")
        self.profile_status.setObjectName("muted")
        form.addRow("", self.profile_status)

        self.fields = {
            "turns": self._spin(1, 100000, 10, 0, " turns"),
            "pitch": self._spin(0.02, 5.0, 0.005, 3, " mm"),
            "width": self._spin(0.5, 150.0, 0.5, 1, " mm"),
            "offset": self._spin(0.5, 150.0, 0.5, 1, " mm"),
            "rpm": self._spin(10, 300, 10, 0, " RPM"),
            "ramp": self._spin(5, 600, 5, 0, " RPM/s"),
        }
        labels = {"turns": "Turns", "pitch": "Wire diameter", "width": "Bobbin width",
                  "offset": "First turn at", "rpm": "Speed", "ramp": "Speed-up ramp"}
        tips = {"pitch": "The wire's outside diameter (copper + enamel), measured with calipers.\n"
                         "The guide moves this far per turn. Turns overlap: raise it. Gaps: lower it.",
                "width": "Inside width between the bobbin's flanges.",
                "offset": "Guide position of the first turn, measured from where you set home.",
                "rpm": "Spindle speed while winding. Thin wire: go slower.",
                "ramp": "How quickly the spindle speeds up and slows down.\n"
                        "Thin wire snaps or the motor skips (short turn counts): lower it."}
        for key, w in self.fields.items():
            w.setToolTip(tips.get(key, ""))
            w.valueChanged.connect(self._field_edited)
            if key == "pitch":  # wire diameter, with a helper that estimates it from the gauge
                awg = QtWidgets.QPushButton("From AWG…")
                awg.setToolTip("Fill in an estimated diameter from the wire gauge (no calipers needed).")
                awg.clicked.connect(self._from_awg)
                self.awg_btn = awg
                row = QtWidgets.QHBoxLayout()
                row.addWidget(w, 1)
                row.addWidget(awg)
                form.addRow(labels[key], row)
            else:
                form.addRow(labels[key], w)
        self.dir_combo = QtWidgets.QComboBox()
        self.dir_combo.addItems(["CW", "CCW"])
        self.dir_combo.setToolTip("Winding direction. If CW turns the bobbin the wrong way on your machine,\n"
                                  "flip SPINDLE_INVERT_DIR in config.h once.")
        self.dir_combo.currentIndexChanged.connect(self._field_edited)
        form.addRow("Direction", self.dir_combo)

        row = QtWidgets.QHBoxLayout()
        self.save_btn = QtWidgets.QPushButton("Save")
        self.save_btn.clicked.connect(self._save_profile)
        self.save_as_btn = QtWidgets.QPushButton("Save as…")
        self.save_as_btn.clicked.connect(self._save_profile_as)
        self.delete_btn = QtWidgets.QPushButton("Delete")
        self.delete_btn.clicked.connect(self._delete_profile)
        for b in (self.save_btn, self.save_as_btn, self.delete_btn):
            row.addWidget(b)
        form.addRow(row)
        row2 = QtWidgets.QHBoxLayout()
        self.backup_btn = QtWidgets.QPushButton("Back up…")
        self.backup_btn.clicked.connect(self._backup_profiles)
        self.restore_btn = QtWidgets.QPushButton("Restore…")
        self.restore_btn.clicked.connect(self._restore_profiles)
        row2.addWidget(self.backup_btn)
        row2.addWidget(self.restore_btn)
        form.addRow(row2)
        self._fill_profile_combo()
        return box

    def _machine_box(self):
        box = self._group("Machine")
        lay = QtWidgets.QGridLayout(box)
        self.btn = {}
        specs = [("home", "Set home here", 0, 0, ""), ("start", "Start winding", 0, 1, "primary"),
                 ("pause", "Pause", 1, 0, ""), ("resume", "Resume", 1, 1, ""),
                 ("stop", "Stop", 2, 0, "danger"), ("reset", "Clear fault", 2, 1, ""),
                 ("jog-", f"Jog −{JOG_STEP_MM:g} mm", 3, 0, ""), ("jog+", f"Jog +{JOG_STEP_MM:g} mm", 3, 1, "")]
        for key, text, r, c, role in specs:
            b = QtWidgets.QPushButton(text)
            if role:
                b.setObjectName(role)
            lay.addWidget(b, r, c)
            self.btn[key] = b
        self.btn["home"].clicked.connect(lambda: self._send({"cmd": "home"}))
        self.btn["start"].clicked.connect(self._start)
        self.btn["pause"].clicked.connect(lambda: self._send({"cmd": "pause"}))
        self.btn["resume"].clicked.connect(lambda: self._send({"cmd": "resume"}))
        self.btn["stop"].clicked.connect(lambda: self._send({"cmd": "stop"}))
        self.btn["reset"].clicked.connect(lambda: self._send({"cmd": "reset"}))
        self.btn["jog-"].clicked.connect(lambda: self._send({"cmd": "jog", "mm": -JOG_STEP_MM}))
        self.btn["jog+"].clicked.connect(lambda: self._send({"cmd": "jog", "mm": JOG_STEP_MM}))
        self.setup_btn = QtWidgets.QPushButton("Machine setup…")
        self.setup_btn.clicked.connect(self._open_setup)
        lay.addWidget(self.setup_btn, 4, 0, 1, 2)
        return box

    def _open_setup(self):
        if self.setup_dialog is None:
            self.setup_dialog = MachineSetupDialog(self)
        self.setup_dialog.show()
        self.setup_dialog.raise_()

    def _from_awg(self):
        awg, ok = QtWidgets.QInputDialog.getInt(self, "Wire gauge", "AWG (10-44):", 38, 10, 44)
        if not ok:
            return
        bare = 0.127 * 92 ** ((36 - awg) / 39)  # standard AWG copper diameter, mm
        estimate = round(bare * ENAMEL_FACTOR / 0.005) * 0.005
        self.fields["pitch"].setValue(estimate)
        self._log(f"{awg} AWG: copper {bare:.3f} mm, with enamel about {estimate:.3f} mm. "
                  "That's an estimate: measure the wire or wind a test layer and adjust.")

    # ---------------- connection ----------------
    def _refresh_ports(self):
        current = self.port_combo.currentText()
        self.port_combo.clear()
        self.port_combo.addItems([p.device for p in serial.tools.list_ports.comports()])
        if current:
            self.port_combo.setCurrentText(current)

    def _toggle_connection(self):
        if self.link:
            self._disconnect("Disconnected")
            return
        name = self.port_combo.currentText().strip()
        if not name:
            self._log("No port selected. Plug in the Mega and click Refresh.")
            return
        link = Link(name)
        try:
            link.open()
        except Exception as exc:
            self._log(f"Could not open {name}: {exc} (is the Arduino IDE serial monitor still open?)")
            return
        link.message.connect(self._on_message)
        link.lost.connect(lambda why: self._disconnect(f"Connection lost: {why}"))
        link.start()
        self.link = link
        self.state = "CONNECTING"
        self.connect_btn.setText("Disconnect")
        self._log(f"Connected to {name}. Waiting for the Mega to start...")
        # The Mega announces its recipe and profiles when it boots; ask again in case it was already running
        QtCore.QTimer.singleShot(BOOT_WAIT_MS, self._request_all)
        self._apply_state()

    def _request_all(self):
        if self.link:
            self._send({"cmd": "setup"})
            self._send({"cmd": "get"})
            self._send({"cmd": "profiles"})

    def _disconnect(self, why):
        if self.link:
            self.link.close()
        self.link = None
        self.queue.clear()
        self.waiting_for = None
        self.ack_timer.stop()
        self.set_timer.stop()
        self.backup = None
        if self.setup_dialog is not None:
            self.setup_dialog.close()
        self.setup = {}
        self.state = "DISCONNECTED"
        self.connect_btn.setText("Connect")
        self.state_label.setText("Not connected")
        self._log(why)
        self._apply_state()

    # Commands go out one at a time: the next is sent when the Mega acknowledges the previous one.
    # (Saving a profile pauses the Mega for a moment; lines sent meanwhile could be lost.)
    def _send(self, obj):
        if not self.link:
            return
        if obj.get("cmd") in URGENT:
            self._write(obj)
            return
        self.queue.append(obj)
        self._pump()

    def _pump(self):
        if self.waiting_for is not None or not self.queue or not self.link:
            return
        obj = self.queue.popleft()
        if self._write(obj):
            self.waiting_for = obj.get("cmd")
            self.ack_timer.start(ACK_TIMEOUT_MS)

    def _write(self, obj):
        try:
            self.link.send(obj)
            return True
        except Exception as exc:
            self._disconnect(f"Send failed: {exc}")
            return False

    def _ack_timeout(self):
        self.waiting_for = None
        self._pump()

    def _recipe(self):
        r = {k: w.value() for k, w in self.fields.items()}
        r["ccw"] = self.dir_combo.currentIndex() == 1
        return r

    def _field_edited(self, *_):
        self.set_timer.start(SET_DELAY_MS)

    def _send_set(self):
        self._send(dict(self._recipe(), cmd="set"))

    def _flush_edits(self):
        if self.set_timer.isActive():
            self.set_timer.stop()
            self._send_set()

    def _start(self):
        self.set_timer.stop()
        self._send(dict(self._recipe(), cmd="start"))

    # ---------------- profiles ----------------
    def _fill_profile_combo(self):
        self.profile_combo.blockSignals(True)
        self.profile_combo.clear()
        for i, n in enumerate(self.names):
            self.profile_combo.addItem(f"{i + 1}   {n or '(empty)'}")
        self.profile_combo.setCurrentIndex(self.active_slot)
        self.profile_combo.blockSignals(False)
        name = self.names[self.active_slot] if self.active_slot < len(self.names) else ""
        if not self.link:
            self.profile_status.setText("Connect to see the machine's profiles")
        elif not name:
            self.profile_status.setText("Not saved in a profile yet: use Save as")
        elif self.changed:
            self.profile_status.setText("Edited, not saved yet: Save keeps the changes")
        else:
            self.profile_status.setText("Saved")

    def _pick_profile(self, slot):
        if not self.names[slot]:
            self._log(f"Slot {slot + 1} is empty. Use Save as to put the current settings there.")
            self._fill_profile_combo()
            return
        self.set_timer.stop()
        self._send({"cmd": "load", "slot": slot})

    def _save_profile(self):
        if not self.names[self.active_slot]:
            self._save_profile_as()
            return
        self._flush_edits()
        self._send({"cmd": "save", "slot": self.active_slot})

    def _save_profile_as(self):
        dlg = SaveAsDialog(self, self.names, self.active_slot, self.names[self.active_slot])
        if not dlg.exec():  # cancelled
            return
        slot, name = dlg.slot.currentIndex(), dlg.name.text().strip()
        if not name:
            self._log("Give the profile a name.")
            return
        if self.names[slot] and slot != self.active_slot:
            ask = QtWidgets.QMessageBox.question(self, "Replace profile",
                                                 f"Slot {slot + 1} holds \"{self.names[slot]}\". Replace it?")
            if ask != QtWidgets.QMessageBox.StandardButton.Yes:
                return
        self._flush_edits()
        self._send({"cmd": "save", "slot": slot, "name": name})

    def _delete_profile(self):
        slot = self.profile_combo.currentIndex()
        if not self.names[slot]:
            return
        ask = QtWidgets.QMessageBox.question(self, "Delete profile",
                                             f"Delete \"{self.names[slot]}\" from slot {slot + 1} on the machine?")
        if ask == QtWidgets.QMessageBox.StandardButton.Yes:
            self._send({"cmd": "erase", "slot": slot})

    def _backup_profiles(self):
        used = [i for i, n in enumerate(self.names) if n]
        if not used:
            self._log("No saved profiles to back up.")
            return
        default = str(Path.home() / f"coil-winder-profiles-{datetime.now():%Y%m%d}.json")
        path, _ = QtWidgets.QFileDialog.getSaveFileName(self, "Back up profiles", default, "JSON (*.json)")
        if not path:
            return
        self.backup = {"path": path, "want": set(used), "got": {}}
        for slot in used:
            self._send({"cmd": "profile", "slot": slot})

    def _finish_backup(self):
        b, self.backup = self.backup, None
        profiles = [b["got"][s] for s in sorted(b["got"])]
        data = {"app": "coil-winder", "version": BACKUP_VERSION,
                "saved_at": datetime.now().isoformat(timespec="seconds"), "profiles": profiles}
        Path(b["path"]).write_text(json.dumps(data, indent=2))
        self._log(f"Backed up {len(profiles)} profiles to {b['path']}")

    def _restore_profiles(self):
        path, _ = QtWidgets.QFileDialog.getOpenFileName(self, "Restore profiles", str(Path.home()), "JSON (*.json)")
        if not path:
            return
        try:
            data = json.loads(Path(path).read_text())
            profiles = [p for p in data["profiles"]
                        if 0 <= int(p["slot"]) < PROFILE_SLOTS and all(k in p for k in RECIPE_KEYS)]
        except (OSError, ValueError, KeyError, TypeError) as exc:
            self._log(f"Could not read {path}: {exc}")
            return
        if not profiles:
            self._log("That file has no profiles in it.")
            return
        slots = ", ".join(str(int(p["slot"]) + 1) for p in profiles)
        ask = QtWidgets.QMessageBox.question(self, "Restore profiles",
                                             f"Write {len(profiles)} profiles to the machine (slots {slots})?\n"
                                             "Profiles already in those slots are replaced.")
        if ask != QtWidgets.QMessageBox.StandardButton.Yes:
            return
        self.set_timer.stop()
        for p in profiles:
            self._send(dict({k: p[k] for k in RECIPE_KEYS}, cmd="set"))
            self._send({"cmd": "save", "slot": int(p["slot"]), "name": str(p.get("name", ""))[:NAME_MAX]})

    # ---------------- messages from the Mega ----------------
    def _on_message(self, m):
        kind = m.get("type")
        if kind == "tel":
            self._on_telemetry(m)
        elif kind == "state":
            self._log(f"{m.get('state')}: {m.get('msg', '')}")
            if m.get("state") == "POSITIONING" and not self.logger.active:
                self._start_log()
        elif kind == "ack":
            if m.get("cmd") in (self.waiting_for, "?"):
                self.waiting_for = None
                self.ack_timer.stop()
            if not m.get("ok"):
                self._log(f"{m.get('cmd')} refused: {m.get('msg', '')}")
                if m.get("cmd") == "profile" and self.backup:
                    # Requests go out in slot order, so the one that failed is the first still missing
                    missing = sorted(self.backup["want"] - set(self.backup["got"]))
                    if missing:
                        self.backup["want"].discard(missing[0])
                    if set(self.backup["got"]) >= self.backup["want"]:
                        self._finish_backup()
            elif m.get("cmd") in ("save", "load", "erase", "setup", "setup_done", "test_spin", "test_move",
                                  "calibrate", "set_end"):
                msg = m.get("msg", "")
                if m.get("cmd") == "setup_done":
                    msg = "Setup done. Next: jog the guide to the start of the bobbin and Set home here"
                self._log(msg)
                if self.setup_dialog is not None:
                    self.setup_dialog.status.setText(msg)
            self._pump()
        elif kind == "recipe":
            self._on_recipe(m)
        elif kind == "setup":
            self.setup = m
            if self.setup_dialog is not None:
                self.setup_dialog.load(m)
            self._apply_state()
        elif kind == "inputs":
            if self.setup_dialog is not None:
                self.setup_dialog.show_inputs(m)
        elif kind == "profiles":
            self.names = [str(n) for n in m.get("names", [])][:PROFILE_SLOTS]
            self.names += [""] * (PROFILE_SLOTS - len(self.names))
            self.active_slot = int(m.get("active", 0))
            self.changed = bool(m.get("changed", False))
            self._fill_profile_combo()
            self._apply_state()
        elif kind == "profile" and self.backup:
            slot = int(m.get("slot", -1))
            self.backup["got"][slot] = {"slot": slot, "name": m.get("name", ""),
                                        **{k: m.get(k) for k in RECIPE_KEYS}}
            if set(self.backup["got"]) >= self.backup["want"]:
                self._finish_backup()
        elif kind == "done":
            verdict = "Coil complete" if m.get("completed") else "Run stopped early"
            layers = m.get("layers", 0)
            self._log(f"{verdict}: {m.get('turns')} of {m.get('target')} turns, {layers} layer{'' if layers == 1 else 's'}, "
                      f"{m.get('dur_ms', 0) / 1000:.0f} s")
            self.logger.finish(m, self.run_recipe or self._run_info())
            self.statusBar().showMessage(f"Summary saved to {LOG_DIR / 'summary.csv'}")
        elif kind == "hello":
            self._log(f"Machine firmware {m.get('fw')} ready")

    def _on_recipe(self, m):
        # Ranges come from the machine's config.h, so the app never offers a value the machine refuses
        # Signals are blocked so a range change never counts as an edit (that would send stale values back).
        # A loaded value outside the limits is still shown as-is; the machine says what to fix when you Start.
        if "max_travel" in m:
            ranges = {"width": (0.5, float(m["max_travel"])), "offset": (float(m["min_offset"]), float(m["max_travel"])),
                      "rpm": (int(m["rpm_min"]), int(m["rpm_max"])), "ramp": (int(m["ramp_min"]), int(m["ramp_max"]))}
            for k, (lo, hi) in ranges.items():
                w = self.fields[k]
                shown = m.get(k, w.value())
                w.blockSignals(True)
                w.setRange(min(lo, shown), max(hi, shown))
                w.blockSignals(False)
        if not self.set_timer.isActive():  # don't overwrite a value the user is still editing
            for k, w in self.fields.items():
                if k in m:
                    w.blockSignals(True)
                    w.setValue(m[k])
                    w.blockSignals(False)
            if "ccw" in m:
                self.dir_combo.blockSignals(True)
                self.dir_combo.setCurrentIndex(1 if m["ccw"] else 0)
                self.dir_combo.blockSignals(False)
        if "slot" in m:
            self.active_slot = int(m["slot"])
            self.changed = bool(m.get("changed", False))
            self._fill_profile_combo()
        if "setup_done" in m and self.setup.get("done") != m["setup_done"]:
            self.setup["done"] = m["setup_done"]
            self._apply_state()

    def _run_info(self):
        return dict(self._recipe(), profile=self.names[self.active_slot])

    def _start_log(self):
        self.logger.start()
        self.run_recipe = self._run_info()
        self.statusBar().showMessage(f"Logging to {self.logger.path}")

    def _on_telemetry(self, m):
        prev = self.state
        self.state = m.get("state", self.state)
        if self.state in ("WINDING", "POSITIONING") and not self.logger.active:
            self._start_log()
        self.logger.row(m)
        target = max(1, int(m.get("target", 1)))
        turns = float(m.get("turns", 0.0))
        self.turns_label.setText(f"{turns:,.1f}")
        self.target_label.setText(f"of {target:,} turns")
        self.progress.setValue(int(min(100, 100 * turns / target)))
        layers = m.get("layers", 0)
        self.readout["layer"].setText(f"{m.get('layer', 0)} of {layers}" if layers else "–")
        self.readout["x"].setText(f"{m.get('x', 0):.2f} mm")
        self.readout["rpm"].setText(f"{m.get('rpm', 0):.0f} RPM")
        fault = m.get("fault", "NONE")
        self.state_label.setText((self.state if fault == "NONE" else f"{self.state}  {fault}").replace("_", " ").title())
        if prev != self.state:
            self._apply_state()
        if not m.get("homed", True) and self.state == "IDLE" and self.setup.get("done", True):
            self.msg_label.setText("Jog the guide to the start of the bobbin, then click Set home here")

    # ---------------- enable/disable ----------------
    def _apply_state(self):
        s = self.state
        connected = self.link is not None
        idle = connected and s in ("IDLE", "READY", "DONE")
        editable = connected and s not in BUSY and s != "PAUSED" and s != "CONNECTING"
        setup_done = bool(self.setup.get("done", False))
        enable = {"home": idle, "start": connected and setup_done and s in ("READY", "DONE"),
                  "pause": connected and s in ("WINDING", "POSITIONING"), "resume": connected and s == "PAUSED",
                  "stop": connected and (s in BUSY or s == "PAUSED"), "reset": connected and s in ("FAULT", "E-STOP"),
                  "jog-": idle, "jog+": idle}  # IDLE too: with no limit switch you jog before setting home
        for k, b in self.btn.items():
            b.setEnabled(enable[k])
        for w in list(self.fields.values()) + [self.dir_combo, self.profile_combo, self.save_btn, self.awg_btn,
                                               self.save_as_btn, self.delete_btn, self.backup_btn, self.restore_btn,
                                               self.setup_btn]:
            w.setEnabled(editable)
        self.port_combo.setEnabled(not connected)
        self.state_label.setStyleSheet(f"background:{STATE_COLORS.get(s, COLOR_MUTED)}; color:white;")
        self.turns_label.setStyleSheet(f"color:{COLOR_FAULT if s in ('FAULT', 'E-STOP') else COLOR_INK};")
        if not connected:
            self.msg_label.setText("Plug in the Mega, pick its COM port, and click Connect.")
        elif self.setup and not setup_done:
            self.msg_label.setText("New machine: click Machine setup and work through it before winding")
        else:
            self.msg_label.setText("")
        self._fill_profile_combo()

    def _log(self, text):
        self.log.appendPlainText(f"{datetime.now():%H:%M:%S}  {text}")

    def closeEvent(self, event):
        if self.link:
            self.link.close()
        super().closeEvent(event)


def stylesheet():
    return f"""
    QWidget {{ background:{COLOR_PANEL}; color:{COLOR_INK}; font-size:13px; }}
    QGroupBox {{ background:{COLOR_SURFACE}; border:1px solid {COLOR_GRID}; border-radius:6px;
                 margin-top:14px; padding:10px 10px 8px 10px; font-weight:600; }}
    QGroupBox::title {{ subcontrol-origin:margin; left:10px; padding:0 4px; color:{COLOR_MUTED}; }}
    QGroupBox QWidget {{ background:{COLOR_SURFACE}; font-weight:400; }}
    QPushButton {{ background:{COLOR_SURFACE}; border:1px solid {COLOR_INK}; border-radius:4px; padding:6px 10px; }}
    QPushButton:hover {{ background:#DDE5E2; }}
    QPushButton:disabled {{ color:#9AA7A5; border-color:{COLOR_GRID}; }}
    QPushButton#primary {{ background:{COLOR_ACCENT}; color:white; border-color:{COLOR_ACCENT}; font-weight:600; }}
    QPushButton#primary:disabled {{ background:#D9B9A6; border-color:#D9B9A6; }}
    QPushButton#danger {{ color:{COLOR_FAULT}; border-color:{COLOR_FAULT}; font-weight:600; }}
    QSpinBox, QDoubleSpinBox, QComboBox, QLineEdit {{ background:white; border:1px solid {COLOR_GRID}; border-radius:4px; padding:3px 6px; }}
    QSpinBox:disabled, QDoubleSpinBox:disabled, QComboBox:disabled {{ background:{COLOR_PANEL}; color:{COLOR_MUTED}; }}
    QLabel#statePill {{ border-radius:4px; padding:4px 12px; font-weight:700; font-size:14px; }}
    QLabel#muted {{ color:{COLOR_MUTED}; }}
    QLabel#counter {{ font-size:72px; font-weight:600; }}
    QLabel#counterUnit {{ font-size:20px; color:{COLOR_MUTED}; padding-bottom:14px; }}
    QLabel#readout {{ font-size:20px; font-weight:600; }}
    QProgressBar {{ background:{COLOR_GRID}; border:none; border-radius:4px; }}
    QProgressBar::chunk {{ background:{COLOR_ACCENT}; border-radius:4px; }}
    QPlainTextEdit {{ background:{COLOR_SURFACE}; border:1px solid {COLOR_GRID}; border-radius:6px; color:{COLOR_MUTED}; }}
    """


def main():
    app = QtWidgets.QApplication(sys.argv)
    font = QtGui.QFont()
    font.setFamilies(FONT_FAMILIES)
    app.setFont(font)
    app.setStyleSheet(stylesheet())
    win = MainWindow()
    win.resize(1100, 760)
    win.show()
    sys.exit(app.exec())


if __name__ == "__main__":
    main()
