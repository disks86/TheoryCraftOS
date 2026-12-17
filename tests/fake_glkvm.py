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

"""A pretend GLKVM with a QEMU machine on the end of its cables, for testing scripts/hil-run.py without hardware (tests/hil_qemu.py).

It answers the part of kvmd's HTTP interface the runner uses as gl-inet/glkvm's sources do (kvmd/apps/kvmd/api/*.py): HTTPS with a certificate of its
own, a login, the virtual drive with its refusals (parameters only while disconnected, an image only when complete), pictures only while a websocket
watches. The power button starts QEMU from the attached image; `trouble` makes the machine fail in the ways real ones do.
"""

import http.server
import json
import os
import re
import secrets
import shutil
import socket
import ssl
import struct
import subprocess
import tempfile
import threading
import time
import urllib.parse


class Machine:
    """A PC with a USB port the KVM is plugged into, and nothing else to start from."""

    def __init__(self, folder, ovmf_code, ovmf_vars, trouble):
        self.folder, self.ovmf_code, self.ovmf_vars, self.trouble = folder, ovmf_code, ovmf_vars, trouble
        self.process = None
        self.image = None
        self.starts = 0
        self.qmp_path = os.path.join(tempfile.mkdtemp(prefix="tcos-hil-"), "qmp.sock")      # (a short path: a UNIX socket's is limited to 107 bytes)

    def debugcon(self, start=None):
        """What the machine's debug port was sent since its last start, or the one given (1: the first)."""
        try:
            with open(os.path.join(self.folder, f"debugcon-{start or self.starts}.log"), errors="replace") as f:
                return f.read()
        except FileNotFoundError:
            return ""

    def on(self):
        return self.process is not None and self.process.poll() is None

    def qmp(self, *commands):
        s = socket.socket(socket.AF_UNIX)
        s.settimeout(10)
        s.connect(self.qmp_path)
        stream = s.makefile("rw")
        stream.readline()
        for command in ({"execute": "qmp_capabilities"},) + commands:
            stream.write(json.dumps(command) + "\n")
            stream.flush()
            while "event" in (reply := json.loads(stream.readline())):
                pass
        s.close()
        return reply

    def start(self):
        self.stop()
        self.starts += 1
        shutil.copy(self.ovmf_vars, os.path.join(self.folder, "vars.fd"))
        argv = ["qemu-system-x86_64", "-machine", "q35", "-smp", "4", "-m", "4G", "-display", "none", "-vga", "none", "-device", "VGA,vgamem_mb=64", "-serial", "null",
                "-drive", f"if=pflash,format=raw,readonly=on,file={self.ovmf_code}", "-drive", f"if=pflash,format=raw,file={self.folder}/vars.fd",
                "-device", "qemu-xhci,id=xhci", "-device", "usb-kbd,bus=xhci.0", "-chardev", f"file,id=dbg,path={self.folder}/debugcon-{self.starts}.log", "-device", "isa-debugcon,iobase=0x402,chardev=dbg",
                "-qmp", f"unix:{self.qmp_path},server=on,wait=off", "-no-reboot"]
        if os.access("/dev/kvm", os.R_OK | os.W_OK):
            argv += ["-accel", "kvm", "-cpu", "host"]
        if self.trouble != "no-network":
            argv += ["-netdev", "user,id=net0", "-device", "e1000e,netdev=net0"]
        else:
            argv += ["-nic", "none"]
        # A disk of the machine's own, with somebody's volume on it: a run must not change a byte of it.
        argv += ["-drive", f"if=none,id=own,format=raw,file={self.folder}/own.img", "-device", "virtio-blk-pci,drive=own"]
        if self.image:
            argv += ["-drive", f"if=none,id=stick,format=raw,file={self.image}", "-device", "usb-storage,id=usbstick,bus=xhci.0,drive=stick,removable=on,bootindex=0"]
        with open(os.path.join(self.folder, "qemu.txt"), "w") as log:
            self.process = subprocess.Popen(argv, stdin=subprocess.DEVNULL, stdout=log, stderr=log)
        time.sleep(1)
        if self.process.poll() is not None:
            with open(os.path.join(self.folder, "qemu.txt")) as log:
                print(f"fake_glkvm: QEMU did not start: {log.read().strip()}", flush=True)
            os._exit(1)
        if self.trouble in ("panic", "freeze"):
            threading.Thread(target=self.make_trouble, args=(self.process,), daemon=True).start()

    def make_trouble(self, process):
        while process.poll() is None and "starting the desktop" not in self.debugcon():
            time.sleep(0.2)
        time.sleep(3)
        if process.poll() is None:
            self.qmp({"execute": "inject-nmi"} if self.trouble == "panic" else {"execute": "stop"})

    def stop(self):
        if self.on():
            self.process.kill()
            self.process.wait()

    def unplug(self):
        if not self.on():
            return
        try:
            self.qmp({"execute": "device_del", "arguments": {"id": "usbstick"}})
        except (OSError, ValueError):     # (a machine that is just switching itself off: QEMU no longer answers, and the drive is out of it all the same)
            try:
                self.process.wait(timeout=10)
            except subprocess.TimeoutExpired:
                raise OSError("QEMU does not answer, but runs")


class FakeKvm(http.server.ThreadingHTTPServer):
    daemon_threads = True

    def __init__(self, folder, machine, user, password, free=6_000_000_000):
        super().__init__(("127.0.0.1", 0), Handler)
        self.folder, self.machine, self.user, self.password, self.free = folder, machine, user, password, free
        self.atx_asked = 0
        self.deaf_presses = 0               # (so many presses of the power button do not switch the machine on)
        self.gl_board = True                 # (False: a PiKVM's power board)
        self.blind = False                   # (True: the capture is stuck, no pictures)
        self.tokens = set()
        self.images = {}                  # (name: complete)
        self.drive = {"image": None, "connected": False, "cdrom": False, "rw": False}
        self.watchers = 0
        self.keys = []
        self.keys_before_attach = 0
        self.log = []
        os.makedirs(os.path.join(folder, "images"), exist_ok=True)
        certificate, key = os.path.join(folder, "kvm.crt"), os.path.join(folder, "kvm.key")
        subprocess.run(["openssl", "req", "-x509", "-newkey", "ec", "-pkeyopt", "ec_paramgen_curve:prime256v1", "-nodes", "-keyout", key, "-out", certificate, "-days", "2",
                        "-subj", "/CN=glkvm"], check=True, capture_output=True)
        context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        context.load_cert_chain(certificate, key)
        self.socket = context.wrap_socket(self.socket, server_side=True, do_handshake_on_connect=False)
        self.url = f"https://127.0.0.1:{self.server_address[1]}"

    def path_of(self, name):
        return os.path.join(self.folder, "images", name)

    def handle_error(self, request, client_address):
        pass                              # (a client that went away)


class Refused(Exception):
    def __init__(self, status, name, text):
        super().__init__(text)
        self.status, self.name = status, name


class Handler(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, *_):
        pass

    def answer(self, result, status=200):
        body = json.dumps({"ok": status == 200, "result": result}).encode()
        self.send_response(status)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def handle_one(self, method):
        parts = urllib.parse.urlsplit(self.path)
        self.query = dict(urllib.parse.parse_qsl(parts.query))
        path = parts.path.removeprefix("/api")
        kvm = self.server
        kvm.log.append(f"{method} {path} {self.query}")
        try:
            token = re.search(r"auth_token=([0-9a-f]{64})", self.headers.get("Cookie", ""))
            if path != "/auth/login":
                if not token:
                    raise Refused(401, "UnauthorizedError", "Unauthorized")
                if token.group(1) not in kvm.tokens:
                    raise Refused(403, "ForbiddenError", "Forbidden")
            function = getattr(self, method.lower() + path.replace("/", "_"), None)
            if not function:
                raise Refused(404, "NotFound", path)
            function()
        except Refused as e:
            self.answer({"error": e.name, "error_msg": str(e)}, e.status)

    def do_GET(self):
        self.handle_one("GET")

    def do_POST(self):
        self.handle_one("POST")

    def body(self):
        return self.rfile.read(int(self.headers.get("Content-Length", 0)))

    def flag(self, name):
        return self.query.get(name, "0").lower() in ("1", "true", "yes")

    # auth

    def post_auth_login(self):
        form = dict(urllib.parse.parse_qsl(self.body().decode()))
        if (form.get("user"), form.get("passwd")) != (self.server.user, self.server.password):
            raise Refused(403, "ForbiddenError", "Forbidden")
        token = secrets.token_hex(32)
        self.server.tokens.add(token)
        self.answer({"token": token, "failed_since_last_success": 0})

    def get_auth_check(self):
        self.answer({})

    def post_auth_logout(self):
        self.server.tokens.clear()
        self.answer({})

    # msd

    def get_msd(self):
        kvm = self.server
        images = {name: {"size": os.path.getsize(kvm.path_of(name)), "complete": complete, "removable": True, "mod_ts": 0} for name, complete in kvm.images.items()}
        drive = dict(kvm.drive, image={"name": kvm.drive["image"]} if kvm.drive["image"] else None)
        self.answer({"enabled": True, "online": True, "busy": False, "drive": drive,
                     "storage": {"images": images, "parts": {"": {"size": 6_500_000_000, "free": kvm.free, "writable": True}}, "downloading": None, "uploading": None}})

    def need_disconnected(self):
        if self.server.drive["connected"]:
            raise Refused(400, "MsdConnectedError", "MSD is connected to Server, but shouldn't for this operation")

    def image(self):
        name = self.query.get("image", "")
        if name not in self.server.images:
            raise Refused(400, "MsdUnknownImageError", "The image is not found in the storage")
        return name

    def post_msd_write(self):
        kvm, size = self.server, int(self.headers["Content-Length"])
        name = self.query["image"]
        if size > kvm.free:
            raise Refused(507, "MsdNoSpaceError", "No space")
        self.need_disconnected()
        if name in kvm.images:
            raise Refused(400, "MsdImageExistsError", "This image is already exists")
        kvm.images[name] = False
        with open(kvm.path_of(name), "wb") as f:
            left = size
            while left and (chunk := self.rfile.read(min(left, 1 << 20))):
                left -= len(chunk)
                if chunk.count(0) == len(chunk):
                    f.seek(len(chunk), os.SEEK_CUR)
                else:
                    f.write(chunk)
            f.truncate(size)
        kvm.images[name] = left == 0
        self.answer({"image": {"name": name, "size": size, "written": size - left}})

    def post_msd_set_params(self):
        self.need_disconnected()
        drive = self.server.drive
        if "image" in self.query:
            drive["image"] = self.image()
        if "cdrom" in self.query:
            drive["cdrom"] = self.flag("cdrom")
        if "rw" in self.query:
            drive["rw"] = self.flag("rw") and not drive["cdrom"]
        self.answer({})

    def post_msd_set_connected(self):
        kvm = self.server
        if self.flag("connected"):
            self.need_disconnected()
            if not kvm.drive["image"]:
                raise Refused(400, "MsdImageNotSelected", "The image is not selected")
            if not kvm.images.get(kvm.drive["image"]):
                raise Refused(400, "MsdUnknownImageError", "The image is not complete")
            kvm.machine.image = kvm.path_of(kvm.drive["image"])
            kvm.drive["connected"] = True
            kvm.keys_before_attach = len(kvm.keys)
        else:
            if not kvm.drive["connected"]:
                raise Refused(400, "MsdDisconnectedError", "MSD is disconnected from Server, but should be for this operation")
            kvm.machine.unplug()
            kvm.machine.image = None
            kvm.drive["connected"] = False
        self.answer({})

    def post_msd_remove(self):
        name = self.image()
        if self.server.drive["connected"] and self.server.drive["image"] == name:
            raise Refused(400, "MsdImageInUseError", "In use")
        if self.server.drive["image"] == name:
            self.server.drive["image"] = None
        os.remove(self.server.path_of(name))
        del self.server.images[name]
        self.answer({})

    def get_msd_read(self):
        self.need_disconnected()
        path = self.server.path_of(self.image())
        self.send_response(200)
        self.send_header("Content-Type", "application/octet-stream")
        self.send_header("Content-Length", str(os.path.getsize(path)))
        self.end_headers()
        with open(path, "rb") as f:
            shutil.copyfileobj(f, self.wfile, 1 << 20)

    # atx, hid

    def get_atx(self):
        on = self.server.machine.on()
        self.server.atx_asked += 1
        if self.server.gl_board and self.server.atx_asked % 3 == 0:      # (now and then it says that there is no board, as a real one does)
            self.answer({"enabled": False, "busy": False, "power": "off", "leds": {"power": False, "hdd": False}})
        elif self.server.gl_board:             # (GL.iNet's own board: the LEDs are never told, as a real GLKVM answers)
            self.answer({"enabled": True, "busy": False, "power": "on" if on else "off", "leds": {"power": False, "hdd": False}})
        else:
            self.answer({"enabled": True, "busy": False, "leds": {"power": on, "hdd": False}})

    def post_atx_power(self):
        machine, action = self.server.machine, self.query["action"]
        if self.server.gl_board and self.flag("wait"):
            raise Refused(500, "InternalError", "500 Internal Server Error")     # (so does a real GLKVM)
        if action == "on" and self.server.deaf_presses:
            self.server.deaf_presses -= 1
        elif (action == "on" and not machine.on()) or (action == "reset_hard" and machine.on() and not self.server.gl_board):
            machine.start()
        elif action == "off_hard" or action == "reset_hard":
            machine.stop()                # (the reset button of a real machine on a GLKVM switched it off and left it off)
        self.answer({})

    def get_hid(self):
        self.answer({"online": True, "keyboard": {"online": self.server.machine.on()}})

    def post_hid_events_send_key(self):
        self.server.keys.append(self.query["key"])
        self.answer({})

    def post_hid_events_send_mouse_move(self):
        self.server.keys.append(f"move {self.query['to_x']} {self.query['to_y']}")
        self.answer({})

    def post_hid_events_send_mouse_button(self):
        self.server.keys.append(f"{self.query['button']} {self.query['state']}")
        self.answer({})

    def post_hid_events_send_shortcut(self):
        self.server.keys.append(self.query["keys"])
        self.answer({})

    # streamer, and the websocket that keeps it running

    def get_streamer(self):
        self.answer({"streamer": {"source": {"online": self.server.machine.on(), "resolution": {"width": 1024, "height": 768}}} if self.server.watchers else None})

    def get_streamer_ocr(self):
        self.answer({"ocr": {"enabled": True, "langs": {"default": [], "available": []}}})

    def get_streamer_snapshot(self):
        if not self.server.watchers or not self.server.machine.on() or self.server.blind:
            raise Refused(503, "UnavailableError", "Service Unavailable")
        if "ocr" in self.query:
            # (what the kernel printed stands in for what a reader would make of the screen)
            text = self.server.machine.debugcon()[-2000:].encode()
            self.send_response(200)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(text)))
            self.end_headers()
            self.wfile.write(text)
            return
        picture = os.path.join(self.server.folder, "picture.png")
        self.server.machine.qmp({"execute": "screendump", "arguments": {"filename": picture, "format": "png"}})
        with open(picture, "rb") as f:
            data = f.read()
        self.send_response(200)
        self.send_header("Content-Type", "image/jpeg")
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)

    def get_ws(self):
        self.send_response(101)
        self.send_header("Upgrade", "websocket")
        self.send_header("Connection", "Upgrade")
        self.end_headers()
        self.close_connection = True
        self.server.watchers += 1
        try:
            event = json.dumps({"event_type": "loop", "event": {}}).encode()
            self.wfile.write(bytes([0x81, len(event)]) + event)
            while True:
                self.wfile.write(b"\x89\x04ping")                # (and each ping wants its pong, or the client is gone)
                header = self.rfile.read(2)
                if len(header) < 2 or header[0] != 0x8A:
                    break
                mask, data = self.rfile.read(4), self.rfile.read(header[1] & 0x7F)
                if bytes(b ^ mask[i % 4] for i, b in enumerate(data)) != b"ping":
                    break
                time.sleep(1)
        except (OSError, struct.error):
            pass
        finally:
            self.server.watchers -= 1
