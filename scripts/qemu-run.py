#!/usr/bin/env python3
# TheoryCraftOS - a minimal UEFI x86_64 operating system.
# Copyright (C) 2026 Christopher Schaefer
#
# This program is free software: you can redistribute it and/or modify
# it under the terms of the GNU Affero General Public License as published
# by the Free Software Foundation, either version 3 of the License, or
# (at your option) any later version.
#
# This program is distributed in the hope that it will be useful,
# but WITHOUT ANY WARRANTY; without even the implied warranty of
# MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
# GNU Affero General Public License for more details.
#
# You should have received a copy of the GNU Affero General Public License
# along with this program.  If not, see <https://www.gnu.org/licenses/>.

"""Boots the OS in QEMU unattended, watches the debug console and ends the machine when the run is decided.

    scripts/qemu-run.py [options] [-- extra QEMU arguments]

    scripts/qemu-run.py --until 'autorun: ended' --grep '^fork'          # boot, wait for a line, print the matching lines
    scripts/qemu-run.py --build-dir build-fork-qemu --timeout 300         # an autorun build: ends when the program does

The machine is the one a run target of the build starts (--target, default run-std; CMake writes its command to <build>/qemu/<target>.args),
made headless: no window (egl-headless for the 3D device), no sound, stdin closed, the debug console (port 0x402) to <build>/debugcon.log, a
QMP socket of its own, and QEMU's isa-debug-exit device with the fw_cfg request that makes an autorun or Wine test build end the machine as
soon as its program ended (hardware::QemuTestExit). A guest reset (a triple fault) ends the run instead of rebooting, and a kernel panic
(pvpanic) pauses the machine so its registers can be read before it is ended.

The run ends at the first of:
  --until REGEX     a debug console line matching it (any of several)        -> passed
  --fail REGEX      a line matching it (any of several)                       -> failed
  the guest's exit  an autorun or Wine test build said its program ended    -> passed or failed, as the program did (with --until, the line
                    must also have been seen)
  a panic, a reset or QEMU stopping on its own                               -> crashed
  --idle SECONDS    the debug console silent that long: hung; the registers and local APICs of every CPU go to <build>/qemu-hang-dump.txt
  --timeout SECONDS the whole run                                            -> timed out

Exit status: 0 passed, 1 failed, 2 timed out, 3 hung, 4 crashed, 5 could not start. One summary line ("qemu-run: PASSED ...") is printed, then
the lines --grep picks and the last --tail lines of the console. The machine is always ended (QMP quit, then the process group is killed).

One run per build directory at a time: they share the disk image, the firmware variables and the log. A lock (<build>/qemu-run.lock) makes a
second run wait up to --wait-lock seconds, then give up with status 5. Use another build directory (another worktree) to run in parallel.
"""

import argparse
import fcntl
import json
import os
import re
import shutil
import signal
import socket
import subprocess
import sys
import tempfile
import time
import struct
import zlib


PASSED, FAILED, TIMED_OUT, HUNG, CRASHED, NOT_STARTED = 0, 1, 2, 3, 4, 5
NAMES = {PASSED: "PASSED", FAILED: "FAILED", TIMED_OUT: "TIMED OUT", HUNG: "HUNG", CRASHED: "CRASHED", NOT_STARTED: "NOT STARTED"}

# The line kernel::panic begins its report with. The run ends as crashed when pvpanic says so (after the whole report), or 3 s after this line.
PANIC_LINE = re.compile(r"\*\*\* KERNEL PANIC")

# hardware::QemuTestExit: the fw_cfg file that asks for it and the port of the device. QEMU exits with (value << 1) | 1.
TEST_EXIT_FW_CFG = "opt/org.theorycraftos/test-exit"
# hardware::QemuDisplay: the fw_cfg file that tells the guest this display shows a virtio-gpu blob scanout (the Venus desktop straight from the host GPU's
# memory). egl-headless does; QEMU's SDL window accepts the scanout and shows nothing, so a run that keeps the build's window passes only what CMake gave.
BLOB_SCANOUT_FW_CFG = "opt/org.theorycraftos/blob-scanout"
TEST_EXIT_PORT = 0xF4
GUEST_EXIT_STATUS = {1: PASSED, 3: FAILED}


def parse_arguments():
    p = argparse.ArgumentParser(description=__doc__.split("\n\n")[0], formatter_class=argparse.RawDescriptionHelpFormatter, epilog=__doc__.split("\n\n", 1)[1])
    p.add_argument("--build-dir", default=os.environ.get("BUILD_DIR", "build"), help="the CMake build directory (default: build, or $BUILD_DIR)")
    p.add_argument("--target", default="run-std", choices=["run", "run-std", "run-gl", "run-virgl"], help="whose machine to start (default run-std)")
    p.add_argument("--make", action="store_true", help="build the esp, vars and primary targets first")
    p.add_argument("--until", action="append", default=[], metavar="REGEX", help="end, passed, at a line matching this")
    p.add_argument("--fail", action="append", default=[], metavar="REGEX", help="end, failed, at a line matching this")
    p.add_argument("--timeout", type=float, default=float(os.environ.get("QEMU_SECONDS", 600)), help="seconds for the whole run (default 600, or $QEMU_SECONDS)")
    p.add_argument("--idle", type=float, default=180, help="seconds of a silent debug console that count as a hang (default 180; 0 never)")
    p.add_argument("--no-guest-exit", action="store_true", help="do not let the guest end the machine (an autorun build then keeps running)")
    p.add_argument("--grep", action="append", default=[], metavar="REGEX", help="print the console lines matching this at the end")
    p.add_argument("--tail", type=int, default=15, help="console lines to print at the end (default 15)")
    p.add_argument("-q", "--quiet", action="store_true", help="print the summary line only (for scripts that read the log themselves)")
    p.add_argument("--echo", action="store_true", help="print the console as it comes")
    p.add_argument("--log", help="where the debug console goes (default <build>/debugcon.log)")
    p.add_argument("--keep-log", action="store_true", help="append to the log instead of starting it empty")
    p.add_argument("--audio", action="store_true", help="keep the build's sound backend (default: none)")
    p.add_argument("--display", action="store_true", help="keep the window (for watching a run; still ends by itself)")
    p.add_argument("--gpu-device", metavar="DEVICE", help="the virtio-gpu-gl device instead of the target's, e.g. virtio-gpu-gl-pci,venus=on,blob=on,hostmem=1G")
    p.add_argument("--no-kvm", action="store_true", help="emulate the CPU in software even where KVM is usable")
    p.add_argument("--qemu", help="the QEMU program (default: the build's, or qemu-system-x86_64)")
    p.add_argument("--wait-lock", type=float, default=0, help="seconds to wait for another run of this build directory to end (default 0)")
    p.add_argument("--screenshot-at", metavar="REGEX", help="with --screenshot: also save the screen each time a line matches this, to <PNG without its ending>-1.png, -2.png, ...")
    p.add_argument("--screenshot", metavar="PNG", help="save the screen to this PNG file when the run is decided (before the machine is ended)")
    p.add_argument("--no-disks", action="store_true",
                   help="leave out the build's disks (the ESP folder and primary.img): the machine starts from the disks given after -- (tests/installer_qemu.sh)")
    p.add_argument("--dry-run", action="store_true", help="print the QEMU command and stop")
    p.add_argument("qemu_args", nargs="*", help="more QEMU arguments, after --")
    return p.parse_args()


def kvm_usable():
    return os.access("/dev/kvm", os.R_OK | os.W_OK)


def load_machine(args, build, log):
    """The target's QEMU command, made headless. Returns (argv, qmp socket path)."""
    path = os.path.join(build, "qemu", args.target + ".args")
    if not os.path.isfile(path):
        raise SystemExit(f"qemu-run: no {path}: configure the build again (cmake -S . -B {build}) so CMake writes it")
    with open(path) as f:
        lines = [line.rstrip("\n") for line in f if line.strip()]
    program, rest = lines[0], lines[1:]
    if args.qemu:
        program = args.qemu
    elif not os.path.basename(program).startswith("qemu-system"):
        # (a wrapper left in the cache, such as an older Wine test runner's: start QEMU itself)
        program = shutil.which("qemu-system-x86_64") or program
    out = [program]
    qmp_dir = tempfile.mkdtemp(prefix="tcos-qmp-")      # (a short path: a UNIX socket path is limited to 107 bytes)
    qmp = os.path.join(qmp_dir, "qmp.sock")
    have_accel = False
    dropped_drives = set()   # (--no-disks: the drives left out, whose devices go too)
    i = 0
    while i < len(rest):
        a = rest[i]
        value = rest[i + 1] if i + 1 < len(rest) else None
        if a == "-qmp":
            i += 2
            continue
        if a in ("-accel", "-enable-kvm") or (a == "-machine" and value and "accel=" in value):
            have_accel = True
        if a == "-display" and not args.display:
            if value and "gl=on" in value:
                out += ["-display", "egl-headless"]
                if not any(BLOB_SCANOUT_FW_CFG in r for r in rest):
                    out += ["-fw_cfg", f"name={BLOB_SCANOUT_FW_CFG},string=1"]
            else:
                out += ["-display", "none"]
            i += 2
            continue
        if a == "-audiodev" and value and not args.audio:
            # (only the id is kept: the options of another driver, a wav file's path or ALSA's poll mode, are not ones `none` takes)
            ident = re.search(r"(?:^|,)id=([^,]+)", value)
            out += ["-audiodev", "none" + (f",id={ident.group(1)}" if ident else "")]
            i += 2
            continue
        if a == "-device" and value and args.gpu_device and value.startswith("virtio-gpu-gl-pci"):
            out += ["-device", args.gpu_device]
            i += 2
            continue
        if args.no_disks and a == "-drive" and value and "if=pflash" not in value:
            ident = re.search(r"(?:^|,)id=([^,]+)", value)
            if ident:
                dropped_drives.add(ident.group(1))
            i += 2
            continue
        if args.no_disks and a == "-device" and value and any(re.search(rf"(?:^|,)drive={re.escape(d)}(?:,|$)", value) for d in dropped_drives):
            i += 2
            continue
        if a == "-chardev" and value and value.startswith("stdio,") and "id=dbg" in value:
            out += ["-chardev", f"file,id=dbg,path={log}"]
            i += 2
            continue
        out.append(a)
        i += 1
    if not args.display and "-display" not in out:
        out += ["-display", "none"]
    if not have_accel and not args.no_kvm and kvm_usable():
        out += ["-accel", "kvm", "-cpu", "host"]
    out += ["-qmp", f"unix:{qmp},server=on,wait=off", "-no-reboot", "-action", "reboot=shutdown,panic=pause"]
    if not args.no_guest_exit:
        out += ["-device", f"isa-debug-exit,iobase={TEST_EXIT_PORT:#x},iosize=0x04", "-fw_cfg", f"name={TEST_EXIT_FW_CFG},string=1"]
    if args.screenshot and not args.display:
        # (a 3D scanout has no surface for QMP's screendump; the egl-headless display copies it to a VNC server, read by vnc_screenshot)
        out += ["-vnc", f"unix:{os.path.join(qmp_dir, 'vnc.sock')}"]
    out += args.qemu_args
    return out, qmp


class Qmp:
    """A QMP connection: commands and the events that come between their replies."""

    def __init__(self, path, deadline):
        self.events = []
        self.sock = None
        while time.monotonic() < deadline:
            try:
                s = socket.socket(socket.AF_UNIX)
                s.connect(path)
                self.sock = s
                break
            except OSError:
                time.sleep(0.05)
        if not self.sock:
            return
        self.sock.settimeout(5)
        self.buffer = b""
        self.read_message()      # (the greeting)
        self.call("qmp_capabilities")

    def read_message(self):
        while b"\n" not in self.buffer:
            chunk = self.sock.recv(65536)
            if not chunk:
                raise OSError("QMP closed")
            self.buffer += chunk
        line, self.buffer = self.buffer.split(b"\n", 1)
        return json.loads(line)

    def call(self, command, **arguments):
        message = {"execute": command}
        if arguments:
            message["arguments"] = arguments
        self.sock.sendall(json.dumps(message).encode() + b"\n")
        while True:
            reply = self.read_message()
            if "event" in reply:
                self.events.append(reply)
                continue
            return reply

    def poll_events(self):
        """Events that arrived since the last look, without waiting."""
        self.sock.setblocking(False)
        try:
            while True:
                try:
                    chunk = self.sock.recv(65536)
                except BlockingIOError:
                    break
                if not chunk:
                    break
                self.buffer += chunk
        except OSError:
            pass
        finally:
            self.sock.settimeout(5)
        while b"\n" in self.buffer:
            line, self.buffer = self.buffer.split(b"\n", 1)
            try:
                message = json.loads(line)
            except ValueError:
                continue
            if "event" in message:
                self.events.append(message)
        events, self.events = self.events, []
        return events

    def hmp(self, command, cpu=None):
        arguments = {"command-line": command}
        if cpu is not None:
            arguments["cpu-index"] = cpu
        reply = self.call("human-monitor-command", **arguments)
        return reply.get("return", reply.get("error", {}).get("desc", ""))


def write_png(path, width, height, rgb):
    """An 8-bit RGB PNG of `rgb` (width * height * 3 bytes, rows top first)."""
    def chunk(kind, data):
        return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data) & 0xFFFFFFFF)
    stride = width * 3
    raw = b"".join(b"\0" + rgb[y * stride:(y + 1) * stride] for y in range(height))
    with open(path, "wb") as f:
        f.write(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0)) +
                chunk(b"IDAT", zlib.compress(raw, 6)) + chunk(b"IEND", b""))


def vnc_screenshot(sock_path, png_path):
    """The screen as QEMU's VNC server shows it (RFB 3.8, no authentication, raw rectangles), saved as a PNG. Returns an error text or None."""
    s = socket.socket(socket.AF_UNIX)
    s.settimeout(10)
    try:
        s.connect(sock_path)

        def read(n):
            data = b""
            while len(data) < n:
                chunk = s.recv(n - len(data))
                if not chunk:
                    raise OSError("VNC closed")
                data += chunk
            return data
        read(12)
        s.sendall(b"RFB 003.008\n")
        count = read(1)[0]
        if count == 0 or 1 not in read(count):
            return "the VNC server wants authentication"
        s.sendall(b"\x01")
        if struct.unpack(">I", read(4))[0] != 0:
            return "VNC security handshake failed"
        s.sendall(b"\x01")                                          # (shared)
        width, height = struct.unpack(">HH", read(4))
        read(16)
        read(struct.unpack(">I", read(4))[0])                        # (the name)
        # 32 bits a pixel, little-endian, true colour: red at bit 16, green 8, blue 0
        s.sendall(struct.pack(">BxxxBBBBHHHBBBxxx", 0, 32, 24, 0, 1, 255, 255, 255, 16, 8, 0))
        s.sendall(struct.pack(">BxH", 2, 1) + struct.pack(">i", 0))  # (raw encoding only)
        s.sendall(struct.pack(">BBHHHH", 3, 0, 0, 0, width, height))
        frame = bytearray(width * height * 3)
        covered = 0
        while covered < width * height:
            kind = read(1)[0]
            if kind != 0:                                            # (a colour map, bell or cut text: none is expected for this format)
                return f"unexpected VNC message {kind}"
            read(1)
            for _ in range(struct.unpack(">H", read(2))[0]):
                x, y, w, h, encoding = struct.unpack(">HHHHi", read(12))
                if encoding != 0:
                    return f"unexpected VNC encoding {encoding}"
                pixels = read(w * h * 4)
                for row in range(h):
                    src = pixels[row * w * 4:(row + 1) * w * 4]
                    at = ((y + row) * width + x) * 3
                    frame[at:at + w * 3:3] = src[2::4]
                    frame[at + 1:at + w * 3:3] = src[1::4]
                    frame[at + 2:at + w * 3:3] = src[0::4]
                covered += w * h
        write_png(png_path, width, height, bytes(frame))
        return None
    except (OSError, struct.error) as e:
        return str(e)
    finally:
        s.close()


def take_screenshot(qmp, qmp_path, png_path):
    try:
        reply = qmp.call("screendump", filename=os.path.abspath(png_path), format="png")
        if "error" in reply:
            vnc = os.path.join(os.path.dirname(qmp_path), "vnc.sock")
            error = vnc_screenshot(vnc, png_path) if os.path.exists(vnc) else reply["error"].get("desc", reply["error"])
            if error:
                print(f"qemu-run: no screenshot: {error}")
    except OSError as e:
        print(f"qemu-run: no screenshot: {e}")


def dump_cpus(qmp, path, log_text):
    """Where every CPU is: registers (twice, a second apart, to tell a loop from a stop) and each local APIC."""
    with open(path, "w") as out:
        base = re.search(r".*TCOS_IMAGE_BASE.*", log_text)
        if base:
            out.write(base.group(0) + "\n")
        try:
            cpus = qmp.call("query-cpus-fast").get("return", [])
            out.write(f"--- {len(cpus)} CPUs ---\n")
            for attempt in (1, 2):
                out.write(f"--- registers, look {attempt} ---\n")
                out.write(qmp.hmp("info registers -a"))
                time.sleep(1)
            for cpu in cpus:
                index = cpu.get("cpu-index", 0)
                out.write(f"--- CPU {index} local APIC ---\n")
                out.write(qmp.hmp("info lapic", cpu=index))
        except (OSError, ValueError) as e:
            out.write(f"(the monitor stopped answering: {e})\n")


def end_qemu(process, qmp):
    if process.poll() is not None:
        return
    try:
        if qmp and qmp.sock:
            qmp.call("quit")
    except (OSError, ValueError):
        pass
    try:
        process.wait(timeout=5)
        return
    except subprocess.TimeoutExpired:
        pass
    for sig in (signal.SIGTERM, signal.SIGKILL):
        try:
            os.killpg(process.pid, sig)
        except ProcessLookupError:
            return
        try:
            process.wait(timeout=3)
            return
        except subprocess.TimeoutExpired:
            continue


class Console:
    """The debug console log, read as it grows: whole lines, carriage returns and control characters taken out."""

    CONTROL = re.compile(r"[\x00-\x08\x0b-\x1f\x7f]")

    def __init__(self, path):
        self.path = path
        self.offset = 0
        self.partial = ""
        self.lines = []
        self.last_growth = time.monotonic()

    def read(self):
        try:
            with open(self.path, "rb") as f:
                f.seek(self.offset)
                data = f.read()
        except FileNotFoundError:
            return []
        if not data:
            return []
        self.offset += len(data)
        self.last_growth = time.monotonic()
        text = self.partial + data.decode("utf-8", errors="replace").replace("\r", "")
        pieces = text.split("\n")
        self.partial = pieces.pop()
        new = [self.CONTROL.sub("", line) for line in pieces]
        self.lines += new
        return new

    def finish(self):
        self.read()
        if self.partial:
            self.lines.append(self.CONTROL.sub("", self.partial))
            self.partial = ""


def main():
    args = parse_arguments()
    build = os.path.abspath(args.build_dir if os.path.isabs(args.build_dir) else os.path.join(os.getcwd(), args.build_dir))
    if not os.path.isfile(os.path.join(build, "CMakeCache.txt")):
        print(f"qemu-run: {build} is not a configured build directory", file=sys.stderr)
        return NOT_STARTED
    log = os.path.abspath(args.log) if args.log else os.path.join(build, "debugcon.log")
    until = [re.compile(r) for r in args.until]
    fail = [re.compile(r) for r in args.fail]
    picks = [re.compile(r) for r in args.grep]

    lock = open(os.path.join(build, "qemu-run.lock"), "w")
    deadline = time.monotonic() + args.wait_lock
    while True:
        try:
            fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
            break
        except BlockingIOError:
            if time.monotonic() >= deadline:
                print(f"qemu-run: NOT STARTED: another run is using {build} (wait with --wait-lock, or use another build directory)")
                return NOT_STARTED
            time.sleep(1)

    if args.make:
        built = subprocess.run(["cmake", "--build", build, "-j", str(os.cpu_count() or 4), "--target", "esp", "vars", "primary"],
                               stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        if built.returncode != 0:
            print("\n".join(built.stdout.splitlines()[-30:]))
            print("qemu-run: NOT STARTED: the build failed")
            return NOT_STARTED
    if not os.path.isfile(os.path.join(build, "OVMF_VARS.fd")):
        print(f"qemu-run: NOT STARTED: no {build}/OVMF_VARS.fd (build the vars target, or pass --make)")
        return NOT_STARTED

    argv, qmp_path = load_machine(args, build, log)
    if args.dry_run:
        print(" ".join(argv))
        return PASSED
    if not args.keep_log:
        open(log, "w").close()
    console = Console(log)
    if args.keep_log:
        console.offset = os.path.getsize(log)
    stderr_path = os.path.join(build, "qemu-stderr.txt")
    dump_path = os.path.join(build, "qemu-hang-dump.txt")
    if os.path.exists(dump_path):
        os.remove(dump_path)

    start = time.monotonic()
    with open(stderr_path, "w") as stderr:
        process = subprocess.Popen(argv, stdin=subprocess.DEVNULL, stdout=stderr, stderr=subprocess.STDOUT, start_new_session=True, cwd=build)
    qmp = None
    outcome, reason = None, ""
    seen_until = None
    panic_at = None
    shutdown_at = None
    shot_at = re.compile(args.screenshot_at) if args.screenshot and args.screenshot_at else None
    shots = 0
    try:
        qmp = Qmp(qmp_path, time.monotonic() + 15)
        if not qmp.sock and process.poll() is None:
            outcome, reason = NOT_STARTED, "QEMU's monitor did not answer"
        while outcome is None:
            for line in console.read():
                if args.echo:
                    print(line, flush=True)
                if shot_at and shot_at.search(line) and qmp and qmp.sock and process.poll() is None:
                    shots += 1
                    base, ending = os.path.splitext(args.screenshot)
                    take_screenshot(qmp, qmp_path, f"{base}-{shots}{ending}")
                if panic_at is None and PANIC_LINE.search(line):
                    panic_at = time.monotonic()
                if any(r.search(line) for r in fail):
                    outcome, reason = FAILED, f"line: {line.strip()}"
                    break
                if any(r.search(line) for r in until):
                    seen_until = line
                    outcome, reason = PASSED, f"line: {line.strip()}"
                    break
            if outcome is not None:
                break
            if qmp and qmp.sock:
                for event in qmp.poll_events():
                    name = event.get("event")
                    data = event.get("data", {})
                    if name == "GUEST_PANICKED":
                        console.read()
                        dump_cpus(qmp, dump_path, "\n".join(console.lines))
                        outcome, reason = CRASHED, f"the kernel panicked (pvpanic); registers in {dump_path}"
                    elif name == "SHUTDOWN" and data.get("reason") == "guest-reset":
                        outcome, reason = CRASHED, "the machine reset (a triple fault, or the kernel rebooted)"
                    elif name == "SHUTDOWN" and data.get("reason") == "guest-shutdown" and shutdown_at is None:
                        # (a power-off, or isa-debug-exit, which QEMU 9 and later also report as a guest shutdown: the exit status, below, tells them apart)
                        shutdown_at = time.monotonic()
                    if outcome is not None:
                        break
            if outcome is not None:
                break
            status = process.poll()
            if status is not None:
                console.finish()
                for line in console.lines[-50:]:
                    if any(r.search(line) for r in until):
                        seen_until = line
                if status in GUEST_EXIT_STATUS and not args.no_guest_exit and not console.lines:
                    # (QEMU refusing its arguments also ends with status 1, the code of a guest's test-exit: a guest that said nothing did not run)
                    outcome, reason = NOT_STARTED, f"QEMU stopped with status {status} before the guest said anything (see {stderr_path})"
                elif status in GUEST_EXIT_STATUS and not args.no_guest_exit:
                    guest = GUEST_EXIT_STATUS[status]
                    if guest == FAILED:
                        outcome, reason = FAILED, "the guest's program failed (test-exit)"
                    elif until and not seen_until:
                        outcome, reason = FAILED, "the guest's program ended without the expected line"
                    else:
                        outcome, reason = PASSED, "the guest's program ended (test-exit)"
                elif status == 0:
                    outcome, reason = (FAILED, "QEMU ended before the expected line") if until and not seen_until else (PASSED, "the guest powered off")
                else:
                    outcome, reason = CRASHED, f"QEMU stopped with status {status} (see {stderr_path})"
                break
            now = time.monotonic()
            if shutdown_at is not None and now - shutdown_at > 10:
                outcome, reason = (FAILED, "the guest powered off before the expected line") if until and not seen_until else (PASSED, "the guest powered off")
                break
            if panic_at is not None and now - panic_at > 3:
                outcome, reason = CRASHED, "the kernel panicked"
                break
            if now - start > args.timeout:
                outcome, reason = TIMED_OUT, f"no decision in {args.timeout:.0f} s"
                break
            if args.idle and now - console.last_growth > args.idle:
                if qmp and qmp.sock:
                    dump_cpus(qmp, dump_path, "\n".join(console.lines))
                outcome, reason = HUNG, f"the debug console was silent {args.idle:.0f} s; registers in {dump_path}"
                break
            time.sleep(0.1)
    except KeyboardInterrupt:
        outcome, reason = FAILED, "interrupted"
    finally:
        if args.screenshot and qmp and qmp.sock and process.poll() is None:
            take_screenshot(qmp, qmp_path, args.screenshot)
        end_qemu(process, qmp)
        if qmp and qmp.sock:
            qmp.sock.close()
        shutil.rmtree(os.path.dirname(qmp_path), ignore_errors=True)
        console.finish()

    if outcome == NOT_STARTED or (outcome == CRASHED and not console.lines):
        with open(stderr_path, errors="replace") as f:
            err = f.read().strip()
        if err:
            reason += "\n" + "\n".join("  qemu: " + line for line in err.splitlines()[-10:])
    elapsed = time.monotonic() - start
    print(f"qemu-run: {NAMES[outcome]} after {elapsed:.1f} s: {reason}")
    if args.quiet:
        return outcome
    print(f"qemu-run: console {log} ({len(console.lines)} lines)")
    if picks:
        for line in console.lines:
            if any(r.search(line) for r in picks):
                print(line)
    if args.tail > 0 and not args.echo:
        print(f"--- last {args.tail} console lines ---")
        for line in console.lines[-args.tail:]:
            print(line)
    return outcome


if __name__ == "__main__":
    sys.exit(main())
