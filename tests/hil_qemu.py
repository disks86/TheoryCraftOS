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

"""scripts/hil-run.py from end to end without hardware: a pretend GLKVM (tests/fake_glkvm.py) whose machine is QEMU, started from nothing but the image the
runner uploads, with the real kernel sending its log back. Each case is one way a run on a real machine goes.

    tests/hil_qemu.py [case ...]      cases: login good blind fail late full panic freeze no-network        build: $BUILD (default build), made if needed
"""

import hashlib
import json
import os
import pty
import shutil
import subprocess
import sys
import threading
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.dont_write_bytecode = True
sys.path.insert(0, os.path.join(ROOT, "tests"))
from fake_glkvm import FakeKvm, Machine   # noqa: E402

BUILD = os.path.join(ROOT, os.environ.get("BUILD", "build"))
RUNNER = os.path.join(ROOT, "scripts", "hil-run.py")
USER, PASSWORD = "admin", "pretend-password"
failures = 0


def check(what, good, detail=""):
    global failures
    print(f"  {'ok  ' if good else 'FAIL'} {what}" + (f": {detail}" if detail and not good else ""), flush=True)
    failures += not good


def cached(name):
    with open(os.path.join(BUILD, "CMakeCache.txt")) as f:
        return next(line.rstrip("\n").split("=", 1)[1] for line in f if line.startswith(name + ":"))


def digest(path):
    with open(path, "rb") as f:
        return hashlib.file_digest(f, "sha256").hexdigest()


class Case:
    def __init__(self, name, trouble=None):
        print(f"== {name}", flush=True)
        self.folder = os.path.join(BUILD, "hil-test", name)
        shutil.rmtree(self.folder, ignore_errors=True)
        os.makedirs(self.folder)
        own = os.path.join(self.folder, "own.img")
        subprocess.run(["truncate", "-s", "64M", own], check=True)
        subprocess.run([shutil.which("mkfs.fat") or "/usr/sbin/mkfs.fat", "-n", "PRECIOUS", own], check=True, capture_output=True)
        self.own, self.own_before = own, digest(own)
        self.machine = Machine(self.folder, cached("OVMF_CODE"), cached("OVMF_VARS"), trouble)
        self.kvm = FakeKvm(self.folder, self.machine, USER, PASSWORD)
        threading.Thread(target=self.kvm.serve_forever, daemon=True).start()
        self.settings = os.path.join(self.folder, "hil.json")
        self.environment = {**os.environ, "TCOS_HIL_CONFIG": self.settings}

    def __enter__(self):
        return self

    def __exit__(self, *_):
        self.machine.stop()
        shutil.rmtree(os.path.dirname(self.machine.qmp_path), ignore_errors=True)
        self.kvm.shutdown()
        self.kvm.server_close()
        shutil.rmtree(os.path.join(self.folder, "images"), ignore_errors=True)

    def command(self, *arguments):
        done = subprocess.run([RUNNER, *arguments], env=self.environment, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        with open(os.path.join(self.folder, "runner.txt"), "a") as f:
            f.write(done.stdout)
        return done.returncode, done.stdout

    def login(self, password=PASSWORD):
        """The login as a person does it: on a terminal."""
        pid, terminal = pty.fork()
        if pid == 0:
            os.execve(RUNNER, [RUNNER, "login", self.kvm.url], self.environment)
        text = b""
        answers = [(b"]: ", b"\n"), (b"Password: ", password.encode() + b"\n")]
        while True:
            try:
                chunk = os.read(terminal, 1024)
            except OSError:
                break
            if not chunk:
                break
            text += chunk
            if answers and text.endswith(answers[0][0]):
                os.write(terminal, answers.pop(0)[1])
        os.close(terminal)
        return os.waitstatus_to_exitcode(os.waitpid(pid, 0)[1]), text.decode(errors="replace")

    def run(self, *arguments):
        assert self.login()[0] == 0
        # (QEMU's user network: the machine reaches this computer's loopback at 10.0.2.2)
        status, text = self.command("run", "--build-dir", BUILD, "--listen", "127.0.0.1", "--advertise", "10.0.2.2", "--port", "0", "--boot-key", "F11", "--boot-key-seconds", "3",
                                    "--timeout", "300", *arguments)
        print("    " + "\n    ".join(line for line in text.splitlines() if line.startswith("hil-run:")))
        return status, text

    def check_put_back(self):
        check("the drive was taken away", not self.kvm.drive["connected"])
        check("the image was removed", not self.kvm.images, str(self.kvm.images))
        check("the machine's own disk was not changed", digest(self.own) == self.own_before)

    def log(self):
        with open(os.path.join(BUILD, "hil", "log.txt"), errors="replace") as f:
            return f.read()


def case_login():
    with Case("login") as c:
        status, text = c.command("status")
        check("no KVM is known at first", status == 5 and "no KVM yet" in text, text)
        status, text = c.login("wrong-password")
        check("a wrong password is refused", status == 5 and "403" in text and not os.path.exists(c.settings), text)
        status, text = c.login()
        check("the right one is taken", status == 0, text)
        with open(c.settings) as f:
            kept = f.read()
        check("the password is not kept", PASSWORD not in kept)
        check("the settings are the owner's only", os.stat(c.settings).st_mode & 0o777 == 0o600)
        status, text = c.command("status")
        check("status", status == 0 and "ATX board, the machine is off" in text and "nothing attached" in text, text)
        for gl_board in (True, False):
            c.kvm.gl_board = gl_board
            c.kvm.deaf_presses = int(gl_board)      # (the first press is ignored once, as on a real machine: the tool must notice and press again)
            c.command("power", "on")
            status, text = c.command("status")
            check(f"the machine is switched on and seen to be ({'GLKVM' if gl_board else 'PiKVM'})", c.machine.on() and "the machine is on" in text, text)
            c.command("power", "off-hard")
            check("and off again", not c.machine.on())
        status, text = c.command("config", "--power", "keys", "--boot-key", "F12", "--boot-menu", "wait:0.1 ArrowDown Enter")
        check("config keeps the choices and hides the session", status == 0 and "F12" in text and json.loads(kept)["token"] not in text, text)
        c.command("keys", "KeyA", "ControlLeft+AltLeft+Delete")
        check("keys", c.kvm.keys == ["KeyA", "ControlLeft,AltLeft,Delete"], str(c.kvm.keys))
        status, text = c.command("run", "--build-dir", BUILD, "--listen", "127.0.0.1", "--port", "0", "--power", "command")
        check("a run without a way to restart the machine ends before the upload", status == 5 and "no command is set" in text, text)
        settings = json.loads(kept)
        with open(c.settings, "w") as f:
            json.dump({**settings, "fingerprint": "0" * 64}, f)
        before = len(c.kvm.log)
        status, text = c.command("status")
        check("another certificate is refused before anything is sent", status == 5 and "certificate" in text and len(c.kvm.log) == before, text)
        with open(c.settings, "w") as f:
            json.dump(settings, f)
        c.kvm.tokens.clear()
        status, text = c.command("status")
        check("an ended session says to log in again", status == 5 and "login" in text, text)


def case_good():
    with Case("good") as c:
        # What somebody had attached before comes back afterwards.
        with open(c.kvm.path_of("somebodys.iso"), "wb") as f:
            f.write(b"\1" * 4096)
        c.kvm.images["somebodys.iso"] = True
        c.kvm.drive.update(image="somebodys.iso", connected=True, cdrom=True)
        status, text = c.run("--until", "starting the desktop", "--grep", "^Hardware test|Hardware test")
        check("passed", status == 0, text)
        log = c.log()
        check("the log begins with its first line", "Hardware test" in log.split("\n")[0] and "TCOS_IMAGE_BASE=" in log[:400], log[:400])
        sent = [line for line in c.machine.debugcon(1).replace("\r", "").split("\n")]
        got = log.replace("\r", "").split("\n")
        start = next((i for i, line in enumerate(sent) if line == got[0]), None)
        check("the log is the debug console's, line for line", start is not None and len(got) > 50 and sent[start:start + len(got) - 1] == got[:-1])
        check("the kernel's times are taken off the log", "\x01" not in log)
        with open(os.path.join(BUILD, "hil", "log-times.txt"), errors="replace") as f:
            header, *timed = f.read().splitlines()
        stamps = [float(line[9:17]) for line in timed if line[9:17].strip()]
        check("and kept beside it", "the kernel's own from its start at" in header and "boot menu at" in header and len(stamps) == len(timed) and
              stamps == sorted(stamps) and stamps[-1] > stamps[0], header)
        until = time.monotonic() + 20     # (the log's connection closes before the disks and the USB controllers are released)
        while c.machine.on() and time.monotonic() < until:
            time.sleep(0.2)
        check("the machine shut down in order when told to", "powering off" in c.machine.debugcon(1) and c.machine.starts == 1 and not c.machine.on())
        check("the boot file went without its debugging information", "without its debugging information" in text and "WARNING" not in text, text)
        check("the boot key was pressed", "F11" in c.kvm.keys, str(c.kvm.keys))
        picture = os.path.join(BUILD, "hil", "screen.jpg")
        check("there is a picture of the screen", os.path.isfile(picture) and os.path.getsize(picture) > 2000)
        check("the other image is attached again", c.kvm.drive == {"image": "somebodys.iso", "connected": True, "cdrom": True, "rw": False}, str(c.kvm.drive))
        check("only it is left on the KVM", list(c.kvm.images) == ["somebodys.iso"], str(c.kvm.images))
        check("the machine's own disk was not changed", digest(c.own) == c.own_before)


def case_blind():
    with Case("blind") as c:
        c.kvm.blind = True                # (its capture is stuck: the machine itself sends the picture)
        status, text = c.run("--until", "starting the desktop")
        check("passed", status == 0 and "the machine sent its own" in text, text)
        picture = os.path.join(BUILD, "hil", "screen.png")
        data = b""
        if os.path.exists(picture):
            with open(picture, "rb") as f:
                data = f.read()
        size = (int.from_bytes(data[16:20], "big"), int.from_bytes(data[20:24], "big"))
        check("the machine's picture is a whole one", data[:4] == b"\x89PNG" and data[-8:-4] == b"IEND" and size[0] >= 640 and size[1] >= 480, f"{len(data)} bytes, {size}")
        check("with something on it", len(data) > 10000, str(len(data)))
        c.check_put_back()


def case_fail():
    with Case("fail") as c:
        c.machine.start()                 # (a machine that runs is switched off and on: the reset button switches it off for good)
        status, text = c.run("--until", "never logged", "--fail", "UEFI [0-9]")
        check("failed at the line", status == 1 and "Firmware" in text, text)
        check("the machine was switched off and on", c.machine.starts >= 2 and "off and on" in text, text)
        c.check_put_back()


def case_late():
    with Case("late") as c:
        # (the pretend machine does not notice a drive that comes later, so nothing starts: this is about the order)
        status, text = c.run("--until", "never logged", "--boot-menu", "wait:0.1 attach wait:0.1 click:25,50 Enter", "--connect-timeout", "6")
        check("nothing started", status == 5, text)
        check("the drive came after the boot key and before the choice", c.kvm.keys[-4:] == ["move -16384 0", "left 1", "left 0", "Enter"] and
              c.kvm.keys_before_attach == len(c.kvm.keys) - 4 and c.kvm.keys_before_attach > 0, f"{c.kvm.keys} {c.kvm.keys_before_attach}")
        c.check_put_back()


def case_full():
    with Case("full") as c:
        # A run that ends before it restarted the machine leaves it as it is: somebody may be working on it.
        c.kvm.free = 1_000_000
        c.machine.start()
        status, text = c.run("--until", "never logged")
        check("a KVM without room ends the run", status == 5 and "GB free" in text, text)
        check("the machine was not touched", c.machine.on() and c.machine.starts == 1 and not c.kvm.keys, f"{c.machine.starts} {c.kvm.keys}")
        c.check_put_back()


def case_panic():
    with Case("panic", "panic") as c:
        status, text = c.run("--until", "never logged", "--dead", "8", "--panic-restart", "25")
        check("crashed", status == 4 and "panicked" in text, text)
        check("the panic is on the machine's console", "*** KERNEL PANIC" in c.machine.debugcon(1))
        c.check_put_back()
    with Case("panic-restart", "panic") as c:
        # Without the runner's reset the machine restarts by itself, after the time the request gives. (QEMU ends at a reset: -no-reboot.)
        assert c.login()[0] == 0
        with open(c.settings) as f:
            settings = json.load(f)
        with open(c.settings, "w") as f:
            json.dump({**settings, "power_command": "true"}, f)
        runner = threading.Thread(target=lambda: c.command("run", "--build-dir", BUILD, "--listen", "127.0.0.1", "--advertise", "10.0.2.2", "--port", "0", "--boot-key", "",
                                                           "--power", "command", "--dead", "8", "--panic-restart", "12"))
        runner.start()
        while not c.kvm.drive["connected"] and runner.is_alive():
            time.sleep(0.2)
        c.machine.start()
        runner.join()
        until = time.monotonic() + 30
        while c.machine.on() and time.monotonic() < until:
            time.sleep(0.5)
        check("a panicked machine restarts by itself", "*** KERNEL PANIC" in c.machine.debugcon(1) and not c.machine.on())


def case_freeze():
    with Case("freeze", "freeze") as c:
        status, text = c.run("--until", "never logged", "--dead", "8")
        check("hung", status == 3 and "no sign of life" in text, text)
        check("the machine was reset", c.machine.starts == 2, str(c.machine.starts))
        c.check_put_back()


def case_no_network():
    with Case("no-network", "no-network") as c:
        status, text = c.run("--until", "starting the desktop", "--connect-timeout", "75")
        check("judged by the log's copy on the drive", status == 0 and "reading the log's copy" in text, text)
        check("the copy begins with the first line", "Hardware test" in c.log().split("\n")[0], c.log()[:200])
        c.check_put_back()


def main():
    if subprocess.run(["cmake", "--build", BUILD, "-j", str(os.cpu_count() or 4), "--target", "esp", "primary"], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL).returncode:
        sys.exit("hil_qemu: the build failed")
    cases = {"login": case_login, "good": case_good, "blind": case_blind, "fail": case_fail, "late": case_late, "full": case_full, "panic": case_panic, "freeze": case_freeze, "no-network": case_no_network}
    for name in sys.argv[1:] or cases:
        cases[name]()
    print(f"hil_qemu: {'PASSED' if not failures else str(failures) + ' FAILED'}")
    return failures != 0


if __name__ == "__main__":
    sys.exit(main())
