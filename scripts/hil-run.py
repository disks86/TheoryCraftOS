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

"""Boots the OS on a real machine through a KVM over IP (GL.iNet GLKVM, PiKVM), watches its log and ends the run when it is decided.

    scripts/hil-run.py login https://192.168.1.50        once: asks for the KVM's password and keeps a session, never the password
    scripts/hil-run.py config --power atx --boot-key F11 once: how this machine is restarted and how its firmware is told to start from USB
    scripts/hil-run.py status                            what the KVM can do and sees
    scripts/hil-run.py run --make --until 'Boot: .*starting the desktop'

    scripts/hil-run.py snapshot screen.jpg | power reset | keys F11 wait:3 ArrowDown Enter | type 'text' | logout

A run makes an image of the build like the installer's USB stick, with a request for the kernel on its boot volume, uploads it to the KVM, attaches
it as a USB drive, restarts the machine and presses the boot key. The kernel then connects back to this computer and sends its log, from the first
line on. See docs/HardwareTesting.md, also for what is sent and what the kernel leaves alone (by default, every disk of the machine but the USB drive).

The run ends at the first of:
  --until REGEX     a log line matching it (any of several)                 -> passed
  --fail REGEX      a line matching it (any of several)                      -> failed
  the test's end    an autorun, selftest or Wine test build said it ended   -> passed or failed, as it did (with --until, the line must also
                    have been seen)
  a panic, or the machine starting again on its own                          -> crashed
  --dead SECONDS    no sign of life from a machine that was connected       -> crashed if the screen or the log shows a panic, else hung
  --idle SECONDS    alive, but nothing logged for that long                  -> hung
  --connect-timeout SECONDS  no connection at all: the log's copy is read from the USB drive and judged instead; without one, not started
  --timeout SECONDS the whole run after the restart                          -> timed out

Exit status, as scripts/qemu-run.py: 0 passed, 1 failed, 2 timed out, 3 hung, 4 crashed, 5 not started. The log goes to <build>/hil/log.txt and the
last picture of the screen to <build>/hil/screen.jpg (screen.png: sent by the kernel, because the KVM had none). Afterwards the machine is restarted without the drive, which is how it was before.
"""

import argparse
import base64
import bisect
import contextlib
import fcntl
import getpass
import hashlib
import http.client
import importlib.util
import json
import os
import re
import secrets
import shutil
import socket
import ssl
import struct
import subprocess
import sys
import threading
import time
import urllib.parse


def load_qemu_run():
    """scripts/qemu-run.py as a module (its name is not one Python can import): the exit statuses and the panic line are the same."""
    path = os.path.join(os.path.dirname(os.path.abspath(__file__)), "qemu-run.py")
    spec = importlib.util.spec_from_file_location("qemu_run", path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


sys.dont_write_bytecode = True
_qemu_run = load_qemu_run()
PASSED, FAILED, TIMED_OUT, HUNG, CRASHED, NOT_STARTED = range(6)
NAMES, PANIC_LINE = _qemu_run.NAMES, _qemu_run.PANIC_LINE

IMAGE_PREFIX = "tcos-hil-"                     # (the only images on the KVM this program ever removes)
DEFAULT_PORT = 47110
TEST_EXIT = re.compile(r"test-exit: (passed|failed)")
CONTROL = re.compile(r"[\x00-\x08\x0b-\x1f\x7f]")
TIME_STAMP = re.compile(rb"\x01([0-9a-f]{8}) ")                # (in front of each line the kernel logs: its milliseconds)
# Where the installer puts the EFI system partition (src/Install/DiskLayout): 512 MiB at 1 MiB. Only so much is read back for the log's copy.
ESP_START, ESP_BYTES = 1 << 20, 512 << 20
ATTACH = "attach"                               # (in the boot menu's keys: plug the USB drive in now, not before the restart)
REBOOT_GRACE = 5                               # (seconds from the end of the connection to the drive being taken away: the last writes)
MAX_PICTURE = 64 << 20                         # (bytes of a picture that the machine sends)
POWER_ON_WAIT = 15            # seconds for the power board to say that the machine is on (about 7 were seen)


class HilError(Exception):
    """Something that ends the program with a message."""


def say(text):
    print(f"hil-run: {text}", flush=True)


# --- The settings: ~/.config/theorycraftos/hil.json, readable by its owner only since it holds the KVM's session.

def settings_path():
    return os.environ.get("TCOS_HIL_CONFIG") or os.path.join(os.environ.get("XDG_CONFIG_HOME") or os.path.expanduser("~/.config"), "theorycraftos", "hil.json")


def load_settings():
    try:
        with open(settings_path()) as f:
            return json.load(f)
    except FileNotFoundError:
        return {}
    except ValueError as e:
        raise HilError(f"{settings_path()} is damaged: {e}")


def save_settings(settings):
    path = settings_path()
    os.makedirs(os.path.dirname(path), mode=0o700, exist_ok=True)
    temporary = path + ".new"
    with os.fdopen(os.open(temporary, os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o600), "w") as f:
        json.dump(settings, f, indent=2)
        f.write("\n")
    os.replace(temporary, path)


# --- The KVM: the HTTP interface of kvmd, PiKVM's daemon, which GLKVM is built on.

class KvmError(HilError):
    def __init__(self, text, status=0):
        super().__init__(text)
        self.status = status


class Kvm:
    """Requests to kvmd. The KVM's certificate is its own (nobody signed it), so the one seen at login is remembered and no other is accepted."""

    def __init__(self, url, token=None, fingerprint=None):
        parts = urllib.parse.urlsplit(url)
        if parts.scheme not in ("http", "https") or not parts.hostname:
            raise HilError(f"{url} is not an address like https://192.168.1.50")
        self.url = f"{parts.scheme}://{parts.netloc}"
        self.tls, self.host = parts.scheme == "https", parts.hostname
        self.port = parts.port or (443 if self.tls else 80)
        self.token, self.fingerprint = token, fingerprint

    def connect(self, timeout):
        if not self.tls:
            connection = http.client.HTTPConnection(self.host, self.port, timeout=timeout)
            connection.connect()
            return connection
        context = ssl.create_default_context()
        context.check_hostname = False
        context.verify_mode = ssl.CERT_NONE      # (checked below, against the fingerprint)
        connection = http.client.HTTPSConnection(self.host, self.port, timeout=timeout, context=context)
        connection.connect()
        seen = hashlib.sha256(connection.sock.getpeercert(binary_form=True)).hexdigest()
        if self.fingerprint is None:
            self.fingerprint = seen
        elif seen != self.fingerprint:
            connection.close()
            raise HilError(f"the certificate of {self.url} is not the one seen at login (now {seen[:16]}..., then {self.fingerprint[:16]}...). "
                           "If the KVM was reset or updated, log in again: scripts/hil-run.py login")
        return connection

    def headers(self):
        return {"Cookie": f"auth_token={self.token}"} if self.token else {}

    @contextlib.contextmanager
    def open(self, method, path, query=None, body=None, headers=None, timeout=30):
        """A request whose answer is read by the caller. Anything but success is a KvmError."""
        target = "/api" + path + ("?" + urllib.parse.urlencode(query) if query else "")
        connection = None
        try:
            connection = self.connect(timeout)
            connection.request(method, target, body=body, headers={**self.headers(), **(headers or {})})
            response = connection.getresponse()
            if response.status != 200:
                text = response.read(65536).decode("utf-8", errors="replace")
                try:
                    result = json.loads(text).get("result", {})
                    text = result.get("error_msg") or result.get("error") or text
                except (ValueError, AttributeError):
                    text = text.strip().split("\n")[0][:200]
                if response.status in (401, 403) and self.token:
                    text = "the session is not valid (any more): run scripts/hil-run.py login"
                raise KvmError(f"the KVM refused {method} {path}: {response.status} {text}", response.status)
            yield response
        except (OSError, http.client.HTTPException) as e:
            raise KvmError(f"no answer from the KVM at {self.url} ({method} {path}): {e or type(e).__name__}")
        finally:
            if connection:
                connection.close()

    def call(self, method, path, query=None, body=None, headers=None, timeout=30):
        with self.open(method, path, query, body, headers, timeout) as response:
            try:
                return json.loads(response.read()).get("result", {})
            except (ValueError, AttributeError):
                raise KvmError(f"the KVM's answer to {method} {path} is not one of kvmd's")

    # The session

    def login(self, user, password):
        form = {"Content-Type": "application/x-www-form-urlencoded"}
        result = self.call("POST", "/auth/login", body=urllib.parse.urlencode({"user": user, "passwd": password, "expire": 0}), headers=form)
        if result.get("two_step_required"):
            say("approve the login on the KVM's own screen...")
            give_up = time.monotonic() + float(result.get("expires_in") or 120)
            pending = urllib.parse.urlencode({"two_step_token": result["two_step_token"]})
            while not result.get("token"):
                if time.monotonic() > give_up:
                    raise HilError("the login was not approved")
                time.sleep(2)
                result = self.call("POST", "/auth/two_step_complete", body=pending, headers=form)
        self.token = result.get("token")
        if not self.token:
            # (kvmd without authentication answers success and no token)
            self.call("GET", "/auth/check")

    # The virtual USB drive

    def drive(self):
        return self.call("GET", "/msd")

    def disconnect_drive(self):
        if ((self.drive().get("drive") or {}).get("connected")):
            self.call("POST", "/msd/set_connected", {"connected": 0})

    def remove_images(self):
        for name in list(((self.drive().get("storage") or {}).get("images") or {})):
            if os.path.basename(name).startswith(IMAGE_PREFIX):
                self.call("POST", "/msd/remove", {"image": name}, timeout=120)

    def upload(self, path, name):
        size = os.path.getsize(path)
        started = reported = time.monotonic()

        def chunks():
            nonlocal reported
            sent = 0
            with open(path, "rb") as f:
                while chunk := f.read(1 << 20):
                    yield chunk
                    sent += len(chunk)
                    if time.monotonic() - reported > 15:
                        reported = time.monotonic()
                        say(f"  {sent * 100 // size}% ({sent / (reported - started) / 1e6:.0f} MB/s)")
        self.call("POST", "/msd/write", {"image": name, "remove_incomplete": 1}, body=chunks(),
                  headers={"Content-Length": str(size), "Content-Type": "application/octet-stream"}, timeout=300)
        return time.monotonic() - started

    def insert(self, name, read_write=True, cdrom=False):
        self.call("POST", "/msd/set_params", {"image": name, "cdrom": int(cdrom), "rw": int(read_write)})

    def plug_in(self):
        self.call("POST", "/msd/set_connected", {"connected": 1})

    def read_image_start(self, name, count, path):
        """The first `count` bytes of an image on the KVM, to the file `path`."""
        with self.open("GET", "/msd/read", {"image": name}, timeout=120) as response, open(path, "wb") as out:
            while count > 0 and (chunk := response.read(min(count, 1 << 20))):
                out.write(chunk)
                count -= len(chunk)

    # Keyboard and power

    def key(self, name):
        self.call("POST", "/hid/events/send_key", {"key": name})

    def shortcut(self, names):
        self.call("POST", "/hid/events/send_shortcut", {"keys": ",".join(names)})

    def click(self, x, y):
        """A click at a place of the screen, in percent of its width and height."""
        self.call("POST", "/hid/events/send_mouse_move", {"to_x": round(x * 655.35) - 32768, "to_y": round(y * 655.35) - 32768})
        time.sleep(0.3)
        for state in (1, 0):
            self.call("POST", "/hid/events/send_mouse_button", {"button": "left", "state": state})
            time.sleep(0.15)

    def type_text(self, text):
        self.call("POST", "/hid/print", {"limit": 0}, body=text.encode(), headers={"Content-Type": "text/plain"}, timeout=120)

    def atx(self):
        """The state of the power board; None if the KVM has none. GLKVM now and then says that of a board that is there (it was slow to answer), so a
        "no" counts only when it is said several times."""
        for attempt in range(4):
            if attempt:
                time.sleep(1)
            try:
                state = self.call("GET", "/atx")
            except KvmError as e:
                if e.status:
                    return None
                raise
            if state.get("enabled"):
                return state
        return None

    @staticmethod
    def is_on(atx):
        """GLKVM's own power board has the state in "power" and leaves the LEDs, where PiKVM has it, always dark."""
        return atx["power"] == "on" if "power" in atx else bool((atx.get("leds") or {}).get("power"))

    def powered(self):
        return self.is_on(self.atx() or {})

    def atx_power(self, action):
        """on, off, off_hard or reset_hard; returns when the button was released, and after "on" when the machine is on."""
        if action != "on":
            return self.press_atx_button(action)
        # (a real machine let a press go by without starting, so the state decides. The board tells it some seconds late: no second press before that)
        for attempt in range(3):
            if attempt:
                say("  (the machine did not switch on: pressing the power button again)")
            self.press_atx_button(action)
            give_up = time.monotonic() + POWER_ON_WAIT
            while time.monotonic() < give_up:
                if self.powered():
                    return
                time.sleep(0.5)
        raise HilError("the machine does not switch on: the KVM pressed its power button 3 times")

    def atx_power_cycle(self):
        """Off and on again. (Not the reset button: on a Framework Desktop with GLKVM's board that switches the machine off and leaves it off.)"""
        self.atx_power("off_hard")
        give_up = time.monotonic() + POWER_ON_WAIT
        while self.powered():
            if time.monotonic() > give_up:
                raise HilError("the machine does not switch off: the KVM held its power button down")
            time.sleep(0.5)
        time.sleep(2)
        self.atx_power("on")

    def press_atx_button(self, action):
        """(Not with wait=1: GLKVM answers that with an internal error.)"""
        self.call("POST", "/atx/power", {"action": action})
        give_up = time.monotonic() + 15
        while time.monotonic() < give_up:
            time.sleep(0.5)
            if not (self.atx() or {}).get("busy"):
                return
        raise HilError("the KVM's power board is still busy after 15 s")


class Screen:
    """Pictures of the machine's screen. kvmd captures only while somebody watches, so a websocket that asks for the stream is kept open."""

    def __init__(self, kvm):
        self.kvm = kvm
        self.socket = None
        self.ocr_works = None
        try:
            self.open()
        except (OSError, HilError, http.client.HTTPException) as e:
            say(f"no video stream from the KVM ({e}): pictures of the screen may be missing")

    def open(self):
        connection = self.kvm.connect(10)
        key = base64.b64encode(secrets.token_bytes(16)).decode()
        request = ["GET /api/ws?stream=1 HTTP/1.1", f"Host: {self.kvm.host}", "Upgrade: websocket", "Connection: Upgrade", f"Sec-WebSocket-Key: {key}",
                   "Sec-WebSocket-Version: 13"] + [f"{n}: {v}" for n, v in self.kvm.headers().items()]
        sock = connection.sock
        sock.sendall(("\r\n".join(request) + "\r\n\r\n").encode())
        stream = sock.makefile("rb")
        status = stream.readline(1024).decode("latin-1").strip()
        while stream.readline(8192).strip():
            pass
        if " 101 " not in status + " ":
            sock.close()
            raise HilError(status or "the KVM closed the connection")
        sock.settimeout(None)
        self.socket = sock
        threading.Thread(target=self.drain, args=(sock, stream), daemon=True).start()

    @staticmethod
    def drain(sock, stream):
        """Reads the events, which nobody needs, and answers the pings that keep the connection."""
        def read(count):
            data = stream.read(count)
            if len(data) < count:
                raise OSError("closed")
            return data
        try:
            while True:
                first, length = read(2)
                length &= 0x7F
                if length == 126:
                    length = struct.unpack(">H", read(2))[0]
                elif length == 127:
                    length = struct.unpack(">Q", read(8))[0]
                payload = read(length)
                if first & 0x0F == 8:
                    break
                if first & 0x0F == 9:
                    mask = secrets.token_bytes(4)
                    sock.sendall(bytes([0x8A, 0x80 | len(payload)]) + mask + bytes(b ^ mask[i % 4] for i, b in enumerate(payload)))
        except (OSError, ValueError, struct.error):
            pass

    def save(self, path, tries=4):
        """The screen to the file `path`; an error text or None."""
        error = None
        for attempt in range(tries):
            if attempt:
                time.sleep(1.5)                  # (the capture starts with the first watcher, and again when the machine changes its mode)
            try:
                with self.kvm.open("GET", "/streamer/snapshot", {"allow_offline": 1}) as response:
                    data = response.read()
                with open(path, "wb") as f:
                    f.write(data)
                return None
            except KvmError as e:
                error = str(e)
        return error

    def text(self):
        """What the KVM reads on the screen; empty if it cannot read."""
        if self.ocr_works is None:
            try:
                self.ocr_works = bool(self.kvm.call("GET", "/streamer/ocr").get("ocr", {}).get("enabled"))
            except KvmError:
                self.ocr_works = False
        if not self.ocr_works:
            return ""
        try:
            with self.kvm.open("GET", "/streamer/snapshot", {"ocr": 1}, timeout=60) as response:
                return response.read().decode("utf-8", errors="replace")
        except KvmError:
            return ""

    def close(self):
        if self.socket:
            with contextlib.suppress(OSError):
                self.socket.shutdown(socket.SHUT_RDWR)
            self.socket.close()
            self.socket = None


# --- The machine: how it is restarted, and the keys its firmware wants.

def press(kvm, keys):
    """Keys by their names (KeyboardEvent.code: F11, ArrowDown, Enter, KeyA), A+B for keys held together, wait:SECONDS between them, "attach" to plug in
    the USB drive that was chosen, click:X,Y for the mouse (percent of the screen's width and height)."""
    for key in keys:
        if key == ATTACH:
            kvm.plug_in()
        elif key.startswith("click:"):
            place = re.fullmatch(r"click:(\d{1,2}(?:\.\d+)?),(\d{1,2}(?:\.\d+)?)", key)
            if not place:
                raise HilError(f"{key} is not click:X,Y with two numbers below 100 (percent of the screen)")
            kvm.click(float(place[1]), float(place[2]))
        elif key.startswith("wait:"):
            time.sleep(float(key[5:]))
        elif "+" in key:
            kvm.shortcut(key.split("+"))
        else:
            kvm.key(key)
            time.sleep(0.15)


def power_method(args, settings, kvm):
    method = getattr(args, "power", None) or settings.get("power") or "auto"
    if method == "auto":
        method = "atx" if kvm.atx() else "command" if settings.get("power_command") else ""
    if not method:
        raise HilError("there is no way to restart the machine: the KVM reports no ATX power board. Choose one with scripts/hil-run.py config: "
                       "--power command --power-command 'ssh machine sudo systemctl reboot', --power keys (Ctrl+Alt+Delete), or --power manual")
    if method == "command" and not settings.get("power_command"):
        raise HilError("no command is set: scripts/hil-run.py config --power command --power-command '...'")
    return method


def restart_machine(kvm, method, settings):
    if method == "atx":
        if kvm.powered():
            say("switching the machine off and on")
            kvm.atx_power_cycle()
        else:
            say("switching the machine on")
            kvm.atx_power("on")
    elif method == "command":
        say(f"restarting the machine: {settings['power_command']}")
        try:
            done = subprocess.run(settings["power_command"], shell=True, stdin=subprocess.DEVNULL, capture_output=True, text=True, timeout=60)
            # (ssh ends with 255 when the machine goes down under it: that is what was asked for)
            if done.returncode not in (0, 255):
                raise HilError(f"the restart command ended with status {done.returncode}: {done.stderr.strip()[-300:]}")
        except subprocess.TimeoutExpired:
            say("  (the command did not end in a minute; going on)")
    elif method == "keys":
        say("pressing Ctrl+Alt+Delete")
        kvm.shortcut(["ControlLeft", "AltLeft", "Delete"])
    else:
        say("RESTART THE MACHINE NOW (no remote power control is set up)")


# --- The log's connection

class LogReceiver:
    """Where the kernel connects to (src/HardwareTest/HardwareTestService.hpp): its greeting with this run's token, then the log."""

    def __init__(self, address, port, token, path):
        self.token = token
        self.listener = socket.socket(socket.AF_INET)
        self.listener.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        try:
            self.listener.bind((address, port))
        except OSError as e:
            raise HilError(f"cannot listen on {address}:{port} for the log: {e.strerror}")
        self.listener.listen(4)
        self.listener.setblocking(False)
        self.port = self.listener.getsockname()[1]
        self.file = open(path, "wb")
        self.waiting = []                        # (connections that have not greeted yet: [socket, bytes, deadline])
        self.machine = None
        self.position = 0                        # (how much of the log is here)
        self.skip = 0                            # (bytes the machine sends a second time)
        self.partial = b""
        self.lines = []
        self.times = []                          # (when each line was complete, time.monotonic())
        self.stamps = []                         # (the kernel's own time of each line in seconds, None for a line without)
        self.handed_out = 0                      # (how many of them poll() returned)
        self.connections = 0
        self.restarted = False                   # (a second boot: the log began again)
        self.closed = False                      # (the machine closed the connection itself, as it does when it shuts down)
        self.last_sign = self.last_growth = time.monotonic()
        self.pictures = []                       # (connections that bring a picture of the screen: [socket, bytes, size])
        self.picture = None                      # (the last one that came whole; empty if the machine has none to give)
        self.longest_silence = 0.0                   # (seconds between two signs of life of one connection)

    def poll(self):
        """Takes what has come; returns the whole lines not returned before."""
        self.receive()
        new = self.lines[self.handed_out:]
        self.handed_out = len(self.lines)
        return new

    def receive(self):
        now = time.monotonic()
        with contextlib.suppress(BlockingIOError):
            while True:
                sock, _ = self.listener.accept()
                sock.setblocking(False)
                self.waiting.append([sock, b"", now + 10])
        for entry in list(self.waiting):
            self.greet(entry, now)
        for entry in list(self.pictures):
            self.take_picture(entry)
        if self.machine:
            try:
                while data := self.machine.recv(65536):
                    now = time.monotonic()
                    self.longest_silence = max(self.longest_silence, now - self.last_sign)
                    self.last_sign = now
                    self.take(data)
                self.end_connection(closed=True)
            except BlockingIOError:
                pass
            except OSError:
                self.end_connection(closed=False)

    def greet(self, entry, now):
        sock, data, deadline = entry
        try:
            while b"\n" not in data:
                chunk = sock.recv(256)
                if not chunk or len(data) > 256:
                    raise OSError("no greeting")
                data += chunk
        except BlockingIOError:
            entry[1] = data
            if now < deadline:
                return
            data = b""
        except OSError:
            data = b""
        self.waiting.remove(entry)
        greeting, _, rest = data.partition(b"\n")
        words = greeting.split(b" ")
        if len(words) != 4 or words[0] not in (b"TCOS-HARDWARE-TEST", b"TCOS-HARDWARE-PICTURE") or words[1] != b"1" or not secrets.compare_digest(words[2], self.token.encode()) or not words[3].isdigit():
            sock.close()                         # (not the machine this run started)
            return
        if words[0] == b"TCOS-HARDWARE-PICTURE":
            self.pictures.append([sock, rest, min(int(words[3]), MAX_PICTURE)])
            self.take_picture(self.pictures[-1])
            return
        if self.machine:
            self.end_connection(closed=False)
        self.machine, self.closed = sock, False
        start = int(words[3])
        self.connections += 1
        self.last_sign = time.monotonic()
        if start == 0 and self.position > 0 and self.connections > 1:
            self.restarted = True
        elif start > self.position:
            self.take(f"\n[hil-run: {start - self.position} bytes of the log are missing here]\n".encode())
            self.position = start
        self.skip = max(0, self.position - start)
        self.take(rest)

    def take_picture(self, entry):
        sock, data, size = entry
        try:
            while len(data) < size:
                chunk = sock.recv(65536)
                if not chunk:
                    raise OSError("cut short")
                data += chunk
                entry[1] = data
            self.picture = data[:size]
        except BlockingIOError:
            return
        except OSError:
            pass
        self.pictures.remove(entry)
        sock.close()

    def ask_picture(self, seconds=10):
        """The screen as the machine itself sees it, a PNG file read back from its video memory; None if it does not answer or cannot."""
        self.picture = None
        if not self.command("picture"):
            return None
        give_up = time.monotonic() + seconds
        while self.picture is None and self.machine and time.monotonic() < give_up:
            self.receive()
            time.sleep(0.02)
        return self.picture if self.picture and self.picture.startswith(b"\x89PNG") else None

    def take(self, data):
        data = data.replace(b"\0", b"")          # (the signs of life)
        drop = min(self.skip, len(data))
        self.skip -= drop
        data = data[drop:]
        if not data:
            return
        self.last_growth = time.monotonic()
        self.position += len(data)
        pieces = (self.partial + data).split(b"\n")
        self.partial = pieces.pop()
        for piece in pieces:
            self.add_line(piece, b"\n")
        self.file.flush()

    def add_line(self, piece, end):
        """One line of the log, without the kernel's time in front of it (TimedWriter in src/HardwareTest/HardwareTestLog.hpp)."""
        stamp = TIME_STAMP.match(piece)
        text = piece[stamp.end():] if stamp else piece
        self.file.write(text + end)
        self.lines.append(CONTROL.sub("", text.decode("utf-8", errors="replace")))
        self.times.append(self.last_growth)
        self.stamps.append(int(stamp.group(1), 16) / 1000 if stamp else None)

    def kernel_start(self):
        """When the kernel's clock started, time.monotonic(): no line can come before it was written, and the quickest one took next to no time."""
        starts = [at - stamp for at, stamp in zip(self.times, self.stamps) if stamp is not None]
        return min(starts) if starts and self.connections and not self.restarted else None   # (a log read from the drive came long after)

    def end_connection(self, closed):
        self.machine.close()
        self.machine, self.closed = None, closed

    def command(self, word):
        if not self.machine:
            return False
        try:
            self.machine.sendall(word.encode() + b"\n")
            return True
        except OSError:
            return False

    def finish(self):
        if self.partial:
            self.add_line(self.partial, b"")
            self.partial = b""

    def close(self):
        for sock in [self.listener, self.machine] + [entry[0] for entry in self.waiting + self.pictures]:
            if sock:
                sock.close()
        self.file.close()


class Judge:
    """Whether the lines seen so far decide the run."""

    def __init__(self, until, fail):
        self.until = [re.compile(r) for r in until]
        self.fail = [re.compile(r) for r in fail]
        self.seen_until = False
        self.panic = False

    def line(self, text):
        """(outcome, reason) once a line decides, else None."""
        self.panic = self.panic or bool(PANIC_LINE.search(text))
        if any(r.search(text) for r in self.fail):
            return FAILED, f"line: {text.strip()}"
        if any(r.search(text) for r in self.until):
            self.seen_until = True
            return PASSED, f"line: {text.strip()}"
        if ended := TEST_EXIT.search(text):
            if ended.group(1) == "failed":
                return FAILED, "the test failed (test-exit)"
            return (FAILED, "the test ended without the expected line") if self.until else (PASSED, "the test ended (test-exit)")
        return None

    def shut_down(self):
        return (FAILED, "the machine shut down before the expected line") if self.until else (PASSED, "the machine shut down in order")


def save_picture(screen, receiver, path, tries=4):
    """The screen to `path` (.jpg) from the KVM, or, when that has no picture, from the machine itself (.png). (the file or None, an error text or None)"""
    error = screen.save(path, tries) if screen else "no video"
    if not error:
        return path, None
    if not (data := receiver.ask_picture()):
        return None, error
    path = os.path.splitext(path)[0] + ".png"
    with open(path, "wb") as f:
        f.write(data)
    return path, None


def watch(args, receiver, judge, screen, folder, started):
    """Follows the run, whose machine was restarted at `started`, to its decision: (outcome, reason)."""
    next_picture = started + args.snapshot_every if args.snapshot_every else None
    pictures = 0
    announced = False
    while True:
        for line in receiver.poll():
            if args.echo:
                print(line, flush=True)
            if decided := judge.line(line):
                return decided
        now = time.monotonic()
        if receiver.connections and not announced:
            announced = True
            say(f"the machine is connected ({now - started:.0f} s after the restart)")
        if receiver.restarted:
            return CRASHED, "the machine started again on its own" + (" after a panic" if judge.panic else "")
        if receiver.closed:
            receiver.finish()
            return judge.shut_down()
        if receiver.connections and now - receiver.last_sign > args.dead:
            # Dead, or only its network: a panic is still on the screen (the kernel leaves it there for a minute), so look now.
            screen.save(os.path.join(folder, "screen.jpg"))
            if judge.panic or re.search(r"KERNEL\s+PANIC", screen.text()):
                return CRASHED, "the kernel panicked (see the picture of the screen)"
            return HUNG, f"no sign of life for {args.dead:.0f} s (a hang, a panic or a dead network: see the picture of the screen)"
        if args.idle and receiver.machine and now - receiver.last_growth > args.idle:
            return HUNG, f"the machine is alive but logged nothing for {args.idle:.0f} s"
        if not receiver.connections and now - started > args.connect_timeout:
            return NOT_STARTED, f"the kernel did not connect within {args.connect_timeout:.0f} s"
        if now - started > args.timeout:
            return TIMED_OUT, f"no decision in {args.timeout:.0f} s"
        if next_picture and now >= next_picture:
            save_picture(screen, receiver, os.path.join(folder, f"screen-{pictures:03}.jpg"), tries=1)
            pictures += 1
            next_picture = time.monotonic() + args.snapshot_every
        time.sleep(0.05)


# --- The image

def cached(build, name):
    with open(os.path.join(build, "CMakeCache.txt")) as f:
        for line in f:
            if line.startswith(name + ":"):
                return line.rstrip("\n").split("=", 1)[1]
    return ""


def cmake_build(build, targets):
    built = subprocess.run(["cmake", "--build", build, "-j", str(os.cpu_count() or 4), "--target", *targets], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    if built.returncode != 0:
        print("\n".join(built.stdout.splitlines()[-30:]))
        raise HilError("the build failed")


def strip_debug_data(build, staged):
    """Most of a build's boot file is debugging information, which the kernel does not use but a firmware reads (through a KVM's slow USB link) before
    it starts the kernel. The build keeps its own file whole, for the debugger."""
    boot = os.path.join(staged, "EFI", "BOOT")
    tool = cached(build, "CMAKE_STRIP")
    for name in os.listdir(boot):
        if not name.upper().endswith(".EFI"):
            continue
        path = os.path.join(boot, name)
        before = os.path.getsize(path)
        try:
            done = subprocess.run([tool or "strip", "--strip-debug", "-o", path + ".small", path], stdin=subprocess.DEVNULL, capture_output=True, text=True)
            error = done.stderr.strip()[-300:] if done.returncode else None
        except OSError as e:
            error = str(e)
        if error is not None:
            with contextlib.suppress(FileNotFoundError):
                os.remove(path + ".small")
            say(f"WARNING: {name} keeps its debugging information, a slow start ({error})")
            continue
        os.replace(path + ".small", path)
        say(f"{name}: {before / 1e6:.0f} MB, {os.path.getsize(path) / 1e6:.0f} MB without its debugging information")


def name_stacks(build, lines):
    """Where the kernel's main thread was stuck, in words: the lines "Main thread: quiet for 15 s, ... called from <addresses>" of the log with the names
    of the functions, from the build's own boot file (the one on the test drive has no symbols)."""
    stuck = [line for line in lines if "Main thread: " in line and re.search(r"0x[0-9a-fA-F]+", line)]
    bases = [m.group(1) for line in lines if (m := re.search(r"TCOS_IMAGE_BASE=0x([0-9a-fA-F]+)", line))]
    files = [os.path.join(folder, name) for folder, _, names in os.walk(os.path.join(build, "esp", "EFI", "BOOT")) for name in names if name.upper() == "BOOTX64.EFI"]
    if not stuck or not bases or not files:
        return []
    try:
        head = subprocess.run(["objdump", "-p", files[0]], stdin=subprocess.DEVNULL, capture_output=True, text=True, check=True).stdout
        names = subprocess.run(["nm", "--defined-only", "-C", files[0]], stdin=subprocess.DEVNULL, capture_output=True, text=True, check=True).stdout
    except (OSError, subprocess.CalledProcessError) as e:
        return [f"(the addresses have no names: {e})"]
    linked = re.search(r"^ImageBase\s+([0-9a-fA-F]+)", head, re.M)
    shift = int(bases[-1], 16) - (int(linked.group(1), 16) if linked else 0)
    table = sorted((int(p[0], 16) + shift, p[2]) for line in names.splitlines() if len(p := line.split(" ", 2)) == 3 and p[1] in "tTwW")
    starts = [address for address, _ in table]
    out = []
    for line in stuck:
        out.append(line.strip())
        if "in the firmware" in line:
            continue
        for address in (int(a, 16) for a in re.findall(r"0x([0-9a-fA-F]+)", line)):
            i = bisect.bisect_right(starts, address) - 1
            if i >= 0 and address - starts[i] < 0x40000:
                out.append(f"    0x{address:x}  {table[i][1][:150]} + 0x{address - starts[i]:x}")
    return out


def make_image(args, build, folder, request):
    if args.make:
        say("building")
        cmake_build(build, ["esp", "primary"])
    cmake_build(build, ["install-image-tool"])
    esp, primary = os.path.join(build, "esp"), os.path.join(build, "primary.img")
    if not os.path.isdir(esp) or not os.path.isfile(primary):
        raise HilError(f"no {esp} or {primary}: build the esp and primary targets, or pass --make")
    staged = os.path.join(folder, "esp")
    shutil.rmtree(staged, ignore_errors=True)
    shutil.copytree(esp, staged)
    os.makedirs(os.path.join(staged, "hardware-test"), exist_ok=True)
    with open(os.path.join(staged, "hardware-test", "request.txt"), "w") as f:
        f.write(request)
    strip_debug_data(build, staged)
    image = os.path.join(folder, "tcos-hil.img")
    # (a build that starts a program of its own has it on the primary disk, outside the system's folders)
    everything = args.everything or bool(cached(build, "TCOS_AUTORUN"))
    say(f"making the {args.size} USB image" + (" (with everything on the primary disk)" if everything else ""))
    made = subprocess.run([os.path.join(build, "tools", "install_image"), image, args.size, staged, primary] + (["everything"] if everything else []),
                          stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    shutil.rmtree(staged, ignore_errors=True)
    if made.returncode != 0:
        raise HilError(f"the image could not be made: {made.stdout.strip()[-500:]}")
    return image


def log_from_drive(kvm, name, folder, receiver, judge):
    """The kernel's copy of its log on the USB drive, for a machine that did not connect: into the receiver's file. A decision, or None if there is no copy."""
    if not shutil.which("mcopy"):
        say("cannot look for the log on the USB drive: mcopy is missing (package mtools)")
        return None
    say("reading the log's copy from the USB drive")
    start, copy = os.path.join(folder, "drive.img"), os.path.join(folder, "drive-log.txt")
    with contextlib.suppress(FileNotFoundError):
        os.remove(copy)
    try:
        kvm.read_image_start(name, ESP_START + ESP_BYTES, start)
        subprocess.run(["mcopy", "-n", "-i", f"{start}@@{ESP_START}", "::/hardware-test/log.txt", copy], stdin=subprocess.DEVNULL, capture_output=True,
                       env={**os.environ, "MTOOLS_SKIP_CHECK": "1"})
        with open(copy, "rb") as f:
            data = f.read()
    except (KvmError, FileNotFoundError) as e:
        say(f"  none ({e if isinstance(e, KvmError) else 'the kernel wrote no log there'})")
        return None
    finally:
        with contextlib.suppress(FileNotFoundError):
            os.remove(start)
    decided = None
    receiver.take(data + b"\n")
    for line in receiver.poll():
        decided = decided or judge.line(line)
    return decided or (NOT_STARTED, "the kernel ran but did not connect (its network: see the log, read from the USB drive)")


def local_address(towards, port):
    """This computer's address on the network `towards` is on."""
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as s:
        try:
            s.connect((towards, port))           # (sends nothing)
            return s.getsockname()[0]
        except OSError as e:
            raise HilError(f"no way to {towards}: {e.strerror}")


def command_run(args):
    settings, kvm = connected_kvm()
    build = os.path.abspath(args.build_dir)
    if not os.path.isfile(os.path.join(build, "CMakeCache.txt")):
        raise HilError(f"{build} is not a configured build directory")
    if not re.fullmatch(r"[0-9]+[MG]", args.size):
        raise HilError(f"the size {args.size} is not one like 2G or 4096M")
    judge = Judge(args.until, args.fail)
    picks = [re.compile(r) for r in args.grep]
    boot_key = args.boot_key if args.boot_key is not None else settings.get("boot_key", "")
    boot_menu = args.boot_menu.split() if args.boot_menu is not None else settings.get("boot_menu", [])
    boot_key_seconds = args.boot_key_seconds or settings.get("boot_key_seconds", 25)

    folder = os.path.join(build, "hil")
    os.makedirs(folder, exist_ok=True)
    for name in os.listdir(folder):
        if name.startswith("screen"):
            os.remove(os.path.join(folder, name))
    lock = open(settings_path() + ".lock", "w")
    give_up = time.monotonic() + args.wait_lock
    while True:
        try:
            fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
            break
        except BlockingIOError:
            if time.monotonic() >= give_up:
                raise HilError("another run is using the machine (wait for it with --wait-lock)")
            time.sleep(1)

    method = power_method(args, settings, kvm)   # (before the long upload: a machine that cannot be restarted ends it here)
    before = kvm.drive()
    if not before.get("online"):
        raise HilError("the KVM's virtual USB drive is off (its settings call it virtual media, or MSD)")
    token = secrets.token_hex(16)
    listen = args.listen or local_address(kvm.host, kvm.port)
    log_path = os.path.join(folder, "log.txt")
    receiver = LogReceiver(listen, args.port or settings.get("port", DEFAULT_PORT), token, log_path)
    name = f"{IMAGE_PREFIX}{token[:8]}.img"
    screen = picture = None
    touched = False                              # (the drive is ours: put it back at the end)
    ours = False                                 # (the machine too: until this run restarts it, it is somebody else's and is never reset)
    outcome, reason, started = NOT_STARTED, "", time.monotonic()
    chosen = None                                # (when the drive was chosen in the firmware's boot menu)
    try:
        request = "\n".join(["tcos-hardware-test 1", f"host={args.advertise or listen}", f"port={receiver.port}", f"token={token}", f"end={args.end}",
                             f"disks={'all' if args.internal_disks else 'boot'}", f"panic-restart={args.panic_restart}", ""])
        image = make_image(args, build, folder, request)
        touched = True
        kvm.disconnect_drive()
        kvm.remove_images()
        free = (((kvm.drive().get("storage") or {}).get("parts") or {}).get("") or {}).get("free")
        if free is not None and free < os.path.getsize(image):
            raise HilError(f"the KVM has {free / 1e9:.1f} GB free and the image is {os.path.getsize(image) / 1e9:.1f} GB: remove images in its web page")
        say("uploading the image to the KVM")
        seconds = kvm.upload(image, name)
        say(f"uploaded in {seconds:.0f} s")
        os.remove(image)
        kvm.insert(name)
        if ATTACH not in boot_menu:
            kvm.plug_in()
        screen = Screen(kvm)
        ours = True
        restart_machine(kvm, method, settings)
        started = time.monotonic()
        if boot_key:
            say(f"pressing {boot_key} for {boot_key_seconds:.0f} s")
            while time.monotonic() - started < boot_key_seconds and not receiver.connections:
                kvm.key(boot_key)
                receiver.receive()
                time.sleep(0.4)
            press(kvm, boot_menu)
            chosen = time.monotonic()
        outcome, reason = watch(args, receiver, judge, screen, folder, started)
        if os.path.exists(os.path.join(folder, "screen.jpg")):
            picture = os.path.join(folder, "screen.jpg")
        else:
            picture, error = save_picture(screen, receiver, os.path.join(folder, "screen.jpg"))
            if error:
                say(f"no picture of the screen: {error}")
            elif picture.endswith(".png"):
                say("the KVM has no picture of the screen: the machine sent its own")
    except KeyboardInterrupt:
        outcome, reason = FAILED, "interrupted"
    finally:
        elapsed = time.monotonic() - started
        try:
            if touched:
                decided = put_back(args, settings, kvm, method if ours else None, receiver, before, name, outcome, folder, judge, screen)
                if decided:
                    outcome, reason = decided
        except HilError as e:
            say(f"the machine was not put back: {e}")
        if screen:
            screen.close()
        receiver.finish()
        receiver.close()

    with open(os.path.join(folder, "log-times.txt"), "w") as f:
        kernel = receiver.kernel_start()
        if kernel is not None:
            f.write(f"# seconds from the restart, the kernel's own from its start at {kernel - started:.2f}" +
                    (f"; the drive was chosen in the boot menu at {chosen - started:.2f}" if chosen else "") + "\n")
        for at, stamp, line in zip(receiver.times, receiver.stamps, receiver.lines):
            when = at if kernel is None or stamp is None else kernel + stamp
            f.write(f"{when - started:8.2f} " + (f"{stamp:8.2f}" if stamp is not None else " " * 8) + f"  {line}\n")

    print(f"hil-run: {NAMES[outcome]} after {elapsed:.1f} s: {reason}")
    if args.quiet:
        return outcome
    print(f"hil-run: log {log_path} ({len(receiver.lines)} lines)" +
          (f", screen {picture}" if picture else ""))
    if receiver.longest_silence > 5:
        print(f"hil-run: the machine was silent for {receiver.longest_silence:.0f} s at the longest (a heartbeat comes every second)")
    for line in receiver.lines:
        if any(r.search(line) for r in picks):
            print(line)
    if stacks := name_stacks(build, receiver.lines):
        print("--- where the main thread was ---")
        print("\n".join(stacks))
    if args.tail > 0 and not args.echo and receiver.lines:
        print(f"--- last {args.tail} log lines ---")
        for line in receiver.lines[-args.tail:]:
            print(line)
    return outcome


def put_back(args, settings, kvm, method, receiver, before, name, outcome, folder, judge, screen):
    """Ends the OS on the machine, takes the drive away and restores what the KVM had attached. A new decision if the drive's log gave one.
    `method` is None when this run had not restarted the machine yet: then the machine itself is left as it is."""
    decided = None
    in_order = receiver.closed
    if receiver.machine:
        # (a test that ended by itself is already shutting down: then this changes nothing. One that panicked and started again must be told too)
        receiver.command(args.end)
        give_up = time.monotonic() + args.shutdown_timeout
        while receiver.machine and time.monotonic() < give_up and time.monotonic() - receiver.last_sign < args.dead:
            receiver.poll()
            time.sleep(0.05)
        in_order = receiver.closed
        if not in_order and outcome not in (HUNG, CRASHED):
            # (the test's own result stands, but this is a bug of the kernel's worth seeing: the screen has the panic, if it was one)
            picture = os.path.join(folder, "screen-shutdown.jpg")
            error = screen.save(picture) if screen else "no video"
            say(f"WARNING: the machine did not shut down in order when told to; its screen then: {error or picture}")
    if in_order:
        time.sleep(REBOOT_GRACE)
    kvm.disconnect_drive()
    if method and outcome == NOT_STARTED and not receiver.connections and name in (kvm.drive().get("storage") or {}).get("images", {}):
        decided = log_from_drive(kvm, name, folder, receiver, judge)
    if not args.keep_image:
        kvm.remove_images()
    old = before.get("drive") or {}
    old_image = (old.get("image") or {}).get("name")
    if old_image and not os.path.basename(old_image).startswith(IMAGE_PREFIX):
        kvm.call("POST", "/msd/set_params", {"image": old_image, "cdrom": int(bool(old.get("cdrom"))), "rw": int(bool(old.get("rw")))})
        if old.get("connected"):
            kvm.call("POST", "/msd/set_connected", {"connected": 1})
    if method and not in_order:
        if method == "atx":
            if args.end == "poweroff":
                kvm.atx_power("off_hard")
            elif kvm.powered():
                kvm.atx_power_cycle()
        else:
            say("the machine may still be stuck: without an ATX power board only its own button restarts it (after a panic it restarts by itself)")
    return decided


# --- The other commands

def connected_kvm():
    settings = load_settings()
    if not settings.get("url"):
        raise HilError("no KVM yet: scripts/hil-run.py login https://<its address>")
    kvm = Kvm(settings["url"], settings.get("token"), settings.get("fingerprint"))
    kvm.call("GET", "/auth/check")
    return settings, kvm


def command_login(args):
    settings = load_settings()
    url = args.url or settings.get("url")
    if not url:
        raise HilError("which KVM? scripts/hil-run.py login https://<its address>")
    if "://" not in url:
        url = "https://" + url
    if not sys.stdin.isatty():
        raise HilError("the login asks for the password: run it in a terminal yourself")
    kvm = Kvm(url)
    with contextlib.suppress(KvmError):          # (to see the certificate before the password is typed)
        kvm.call("GET", "/auth/check")
    if kvm.fingerprint:
        known = settings.get("fingerprint") if settings.get("url") == kvm.url else None
        say(f"certificate SHA-256 {kvm.fingerprint}" + (" (as before)" if known == kvm.fingerprint else " (NOT the one seen last time)" if known else ""))
    user = input(f"User on {kvm.url} [{args.user}]: ").strip() or args.user
    kvm.login(user, getpass.getpass("Password: "))
    settings.update(url=kvm.url, token=kvm.token, fingerprint=kvm.fingerprint)
    save_settings(settings)
    say(f"logged in; the session (not the password) is in {settings_path()}")
    return PASSED


def command_logout(_):
    settings, kvm = connected_kvm()
    kvm.call("POST", "/auth/logout")
    settings.pop("token", None)
    save_settings(settings)
    say("logged out")
    return PASSED


def command_config(args):
    settings = load_settings()
    for name in ("power", "power_command", "boot_key", "boot_key_seconds", "port"):
        if getattr(args, name) is not None:
            settings[name] = getattr(args, name)
    if args.boot_menu is not None:
        settings["boot_menu"] = args.boot_menu.split()
    save_settings(settings)
    for name, value in settings.items():
        print(f"{name}: {'(kept)' if name == 'token' else value}")
    return PASSED


def command_status(args):
    settings, kvm = connected_kvm()
    print(f"KVM         {kvm.url}")
    streamer = (kvm.call("GET", "/streamer").get("streamer") or {})
    source = streamer.get("source") or {}
    if source:
        size = source.get("resolution") or {}
        print(f"Video       {'signal' if source.get('online') else 'no signal'}, {size.get('width')}x{size.get('height')}")
    else:
        print("Video       not capturing (it starts when somebody watches)")
    drive = kvm.drive()
    storage, state = drive.get("storage") or {}, drive.get("drive") or {}
    part = (storage.get("parts") or {}).get("") or {}
    print(f"USB drive   {'ready' if drive.get('online') else 'OFF'}, {part.get('free', 0) / 1e9:.1f} of {part.get('size', 0) / 1e9:.1f} GB free, "
          f"{'attached: ' + str((state.get('image') or {}).get('name')) if state.get('connected') else 'nothing attached'}")
    hid = kvm.call("GET", "/hid")
    print(f"Keyboard    {'ready' if (hid.get('keyboard') or {}).get('online') else 'OFFLINE (the machine is off, or the USB cable is not in)'}")
    atx = kvm.atx()
    print(f"Power       {'ATX board, the machine is ' + ('on' if kvm.is_on(atx) else 'off') if atx else 'no ATX board'}")
    try:
        print(f"Restart by  {power_method(args, settings, kvm)}")
    except HilError as e:
        print(f"Restart by  NOTHING: {e}")
    print(f"Boot key    {settings.get('boot_key') or 'none (the firmware must start from USB first)'} {' '.join(settings.get('boot_menu', []))}")
    print(f"Log to      {local_address(kvm.host, kvm.port)}:{settings.get('port', DEFAULT_PORT)} (TCP, must be let in by this computer's firewall)")
    return PASSED


def command_snapshot(args):
    _, kvm = connected_kvm()
    screen = Screen(kvm)
    error = screen.save(args.file)
    screen.close()
    if error:
        raise HilError(error)
    say(f"the screen is in {args.file}")
    return PASSED


def command_power(args):
    settings, kvm = connected_kvm()
    if args.action == "restart":
        restart_machine(kvm, power_method(args, settings, kvm), settings)
        return PASSED
    if not kvm.atx():
        raise HilError("the KVM reports no ATX power board")
    kvm.atx_power({"on": "on", "off": "off", "off-hard": "off_hard"}[args.action])
    return PASSED


def command_keys(args):
    _, kvm = connected_kvm()
    press(kvm, args.keys)
    return PASSED


def command_type(args):
    _, kvm = connected_kvm()
    kvm.type_text(args.text)
    return PASSED


def parse_arguments():
    p = argparse.ArgumentParser(description=__doc__.split("\n\n")[0], formatter_class=argparse.RawDescriptionHelpFormatter, epilog=__doc__.split("\n\n", 1)[1])
    commands = p.add_subparsers(dest="command", required=True, metavar="COMMAND")

    c = commands.add_parser("login", help="log in to the KVM (asks for the password)")
    c.add_argument("url", nargs="?", help="the KVM's address, https://...")
    c.add_argument("--user", default="admin", help="the user offered (default admin)")
    c.set_defaults(main=command_login)
    commands.add_parser("logout", help="end the session").set_defaults(main=command_logout)
    commands.add_parser("status", help="show what the KVM can do and sees").set_defaults(main=command_status)

    c = commands.add_parser("config", help="how the machine is restarted and started from USB")
    c.add_argument("--power", choices=["auto", "atx", "command", "keys", "manual"],
                   help="how to restart it: the KVM's ATX board, a command run here, Ctrl+Alt+Delete, or by hand (default auto: ATX if there, else the command)")
    c.add_argument("--power-command", metavar="COMMAND", help="the command, e.g. 'ssh machine sudo systemctl reboot'")
    c.add_argument("--boot-key", metavar="KEY", help="pressed over and over from the restart on: the firmware's boot menu key (F11, F12, F8, ...); '' for none")
    c.add_argument("--boot-key-seconds", type=float, metavar="SECONDS", help="for how long (default 25)")
    c.add_argument("--boot-menu", metavar="KEYS", help="then pressed to choose the drive, e.g. 'wait:2 ArrowDown Enter'")
    c.add_argument("--port", type=int, help=f"the TCP port the machine sends its log to (default {DEFAULT_PORT})")
    c.set_defaults(main=command_config)

    c = commands.add_parser("run", help="boot the build on the machine and judge it")
    c.add_argument("--build-dir", default=os.environ.get("BUILD_DIR", "build"), help="the CMake build directory (default: build, or $BUILD_DIR)")
    c.add_argument("--make", action="store_true", help="build the esp and primary targets first")
    c.add_argument("--until", action="append", default=[], metavar="REGEX", help="end, passed, at a line matching this")
    c.add_argument("--fail", action="append", default=[], metavar="REGEX", help="end, failed, at a line matching this")
    c.add_argument("--timeout", type=float, default=900, help="seconds from the restart to a decision (default 900)")
    c.add_argument("--connect-timeout", type=float, default=240, help="seconds from the restart to the kernel's connection (default 240)")
    c.add_argument("--idle", type=float, default=180, help="seconds of a silent log that count as a hang (default 180; 0 never)")
    c.add_argument("--dead", type=float, default=15, help="seconds without a sign of life that count as one (default 15)")
    c.add_argument("--grep", action="append", default=[], metavar="REGEX", help="print the log lines matching this at the end")
    c.add_argument("--tail", type=int, default=15, help="log lines to print at the end (default 15)")
    c.add_argument("-q", "--quiet", action="store_true", help="print the progress and the summary line only")
    c.add_argument("--echo", action="store_true", help="print the log as it comes")
    c.add_argument("--snapshot-every", type=float, default=0, metavar="SECONDS", help="also keep a picture of the screen this often (<build>/hil/screen-NNN.jpg)")
    c.add_argument("--size", default="2G", help="the USB image's size, all of which is uploaded (default and least: 2G)")
    c.add_argument("--everything", action="store_true", help="put all of the primary disk on it, not only the system (always so for a TCOS_AUTORUN build)")
    c.add_argument("--internal-disks", action="store_true", help="let the OS mount the machine's own disks, for writing too (default: it leaves them alone)")
    c.add_argument("--end", choices=["restart", "poweroff"], default="restart", help="what happens to the machine afterwards (default restart)")
    c.add_argument("--panic-restart", type=int, default=60, metavar="SECONDS", help="how long a panic stays on the screen before the machine restarts (default 60; 0 for ever)")
    c.add_argument("--shutdown-timeout", type=float, default=60, help="seconds the OS gets to shut down at the end (default 60)")
    c.add_argument("--keep-image", action="store_true", help="leave the image on the KVM")
    c.add_argument("--wait-lock", type=float, default=0, help="seconds to wait for another run to end (default 0)")
    c.add_argument("--power", choices=["auto", "atx", "command", "keys", "manual"], help="instead of the configured way")
    c.add_argument("--boot-key", metavar="KEY", help="instead of the configured key ('' for none)")
    c.add_argument("--boot-key-seconds", type=float, metavar="SECONDS")
    c.add_argument("--boot-menu", metavar="KEYS", help="instead of the configured keys")
    c.add_argument("--port", type=int, help="instead of the configured port (0: any free one)")
    c.add_argument("--listen", metavar="ADDRESS", help="this computer's address to listen on (default: the one on the KVM's network)")
    c.add_argument("--advertise", metavar="ADDRESS", help="the address the machine connects to, if it is another one")
    c.set_defaults(main=command_run)

    c = commands.add_parser("snapshot", help="save a picture of the screen")
    c.add_argument("file")
    c.set_defaults(main=command_snapshot)
    c = commands.add_parser("power", help="switch the machine on or off, or restart it")
    c.add_argument("action", choices=["on", "off", "off-hard", "restart"])
    c.set_defaults(main=command_power)
    c = commands.add_parser("keys", help="press keys (F11, ArrowDown, ControlLeft+AltLeft+Delete, wait:2)")
    c.add_argument("keys", nargs="+")
    c.set_defaults(main=command_keys)
    c = commands.add_parser("type", help="type text")
    c.add_argument("text")
    c.set_defaults(main=command_type)
    return p.parse_args()


def main():
    args = parse_arguments()
    try:
        return args.main(args)
    except HilError as e:
        print(f"hil-run: NOT STARTED: {e}" if args.command == "run" else f"hil-run: {e}", file=sys.stderr)
        return NOT_STARTED
    except KeyboardInterrupt:
        return FAILED


if __name__ == "__main__":
    sys.exit(main())
