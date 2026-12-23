#!/usr/bin/env python3
"""Flash a microcontroller through a DALHAL device (SWD_BRIDGE): upload the image to the device over HTTP, start the
flash over the WebSocket API and wait for the result. Only the Python standard library, nothing to install.

    python dalhal_flash.py build/firmware.uf2       (.uf2 or .bin; an .elf takes the .uf2 next to it)
    python dalhal_flash.py --probe                  (only reads the IDs of the target: is the wiring OK?)

The settings come from dalhal.json, looked for in the current folder and the folders above it (put it in the root
of the firmware project):

    {
      "host": "192.168.50.29",      the DALHAL device (IP or name, ":port" when not 80)
      "swd":  "swd"                 uid of the SWD_BRIDGE; can be left out when the device has only one
    }

Optional keys: "dir" (folder on the device for the image, default "/swd"), "timeout" (s, default 120).
Command line options override the file: --host, --swd, --config <file>.
Exit code 0 = flashed (or probed), 1 = failed: usable as a VS Code task or a build step.

The source of truth is dalhalla-iot/tools/dalhal_flash.py; a firmware project may keep a copy of it.
"""
import argparse
import base64
import json
import os
import socket
import struct
import sys
import time
import urllib.error
import urllib.parse
import urllib.request

CONFIG_NAME = "dalhal.json"


# ── settings ──
def find_config(start):
    d = os.path.abspath(start)
    while True:
        p = os.path.join(d, CONFIG_NAME)
        if os.path.isfile(p):
            return p
        parent = os.path.dirname(d)
        if parent == d:
            return None
        d = parent


def load_settings(args):
    cfg = {}
    path = args.config or find_config(os.getcwd())
    if path is None and args.file:
        path = find_config(os.path.dirname(os.path.abspath(args.file)))
    if path:
        with open(path, "r", encoding="utf-8") as f:
            cfg = json.load(f)
        print("settings: %s" % path)
    elif args.config:
        sys.exit("no such config file: %s" % args.config)
    if args.host:
        cfg["host"] = args.host
    if args.swd:
        cfg["swd"] = args.swd
    if not cfg.get("host"):
        sys.exit("no host: put {\"host\": \"<ip of the DALHAL device>\"} in %s (in the project folder) or use --host"
                 % CONFIG_NAME)
    cfg.setdefault("dir", "/swd")
    cfg.setdefault("timeout", 120)
    host, _, port = cfg["host"].partition(":")
    cfg["_host"], cfg["_port"] = host, int(port or 80)
    return cfg


# ── a minimal WebSocket client (RFC 6455, text out, text/binary in) ──
class WebSocket:
    def __init__(self, host, port, timeout=5):
        self.s = socket.create_connection((host, port), timeout=timeout)
        self.s.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        key = base64.b64encode(os.urandom(16)).decode()
        self.s.sendall(("GET /ws HTTP/1.1\r\nHost: %s\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
                        "Sec-WebSocket-Key: %s\r\nSec-WebSocket-Version: 13\r\n\r\n" % (host, key)).encode())
        self.buf = b""
        while b"\r\n\r\n" not in self.buf:
            d = self.s.recv(1024)
            if not d:
                raise ConnectionError("the device closed the connection")
            self.buf += d
        head, self.buf = self.buf.split(b"\r\n\r\n", 1)
        if b" 101 " not in head.split(b"\r\n")[0]:
            raise ConnectionError("no WebSocket at /ws: " + head.split(b"\r\n")[0].decode("latin-1"))
        self.frag, self.frag_op = b"", 1

    def send(self, text):
        p = text.encode("utf-8")
        mask = os.urandom(4)
        n = len(p)
        head = bytes([0x81]) + (bytes([0x80 | n]) if n < 126 else bytes([0x80 | 126]) + struct.pack(">H", n))
        self.s.sendall(head + mask + bytes(b ^ mask[i % 4] for i, b in enumerate(p)))

    def _frame(self):
        """one complete frame from the buffer: (opcode, fin, payload) or None"""
        b = self.buf
        if len(b) < 2:
            return None
        n, o = b[1] & 0x7F, 2
        if n == 126:
            if len(b) < 4:
                return None
            n, o = struct.unpack(">H", b[2:4])[0], 4
        elif n == 127:
            if len(b) < 10:
                return None
            n, o = struct.unpack(">Q", b[2:10])[0], 10
        if b[1] & 0x80:
            o += 4  # masked (a server does not mask, but be safe)
        if len(b) < o + n:
            return None
        payload = b[o:o + n]
        if b[1] & 0x80:
            m = b[o - 4:o]
            payload = bytes(x ^ m[i % 4] for i, x in enumerate(payload))
        self.buf = b[o + n:]
        return b[0] & 0x0F, bool(b[0] & 0x80), payload

    def recv(self, timeout):
        """the next message as (is_binary, payload bytes), or None after timeout seconds"""
        end = time.time() + timeout
        while True:
            f = self._frame()
            if f:
                op, fin, payload = f
                if op == 9:  # ping
                    self.s.sendall(bytes([0x8A, 0x80 | len(payload)]) + b"\0\0\0\0" + payload)
                    continue
                if op == 8:
                    raise ConnectionError("the device closed the WebSocket")
                if op in (1, 2):
                    self.frag_op = op
                    self.frag = payload
                elif op == 0:
                    self.frag += payload
                else:
                    continue
                if fin:
                    return self.frag_op == 2, self.frag
                continue
            left = end - time.time()
            if left <= 0:
                return None
            self.s.settimeout(left)
            try:
                d = self.s.recv(65536)
            except socket.timeout:
                return None
            if not d:
                raise ConnectionError("the device closed the connection")
            self.buf += d

    def close(self):
        try:
            self.s.close()
        except OSError:
            pass


class Device:
    """the WebSocket API of DALHAL (docs/API.md): every command gets a request id, {"type":"cmd","id":n}; its
    answers are blocks start_chunked .. end_chunked (text frames with "id":n) around binary frames with the prefix
    byte n, then {"type":"done","id":n}. Log lines (id 0) and broadcasts (e.g. swd_flash) come in between."""

    def __init__(self, cfg):
        self.cfg = cfg
        self.ws = WebSocket(cfg["_host"], cfg["_port"])
        self.events = []   # log lines / broadcasts that came while waiting for an answer
        self.blocks = {}   # request id -> data of the open block
        self.my_id = None  # the request id of the command that waits for its answer

    def _message(self, timeout):
        """the next whole message: ("answer", text) or ("event", text), None after timeout seconds"""
        end = time.time() + timeout
        while True:
            m = self.ws.recv(max(0.0, end - time.time()))
            if m is None:
                return None
            binary, payload = m
            if binary:
                if payload:
                    self.blocks.setdefault(payload[0], []).append(payload[1:])
                continue
            text = payload.decode("utf-8", "replace")
            try:
                j = json.loads(text)
            except ValueError:
                j = None
            if not isinstance(j, dict):
                return "event", text
            t, rid = j.get("type"), j.get("id")
            if t == "cmd":
                if j.get("error"):
                    return "answer", json.dumps({"error": j["error"]})
                self.my_id = rid
                continue
            if t == "done":
                continue
            if t == "start_chunked":
                self.blocks[rid] = []
                continue
            if t == "end_chunked":
                data = b"".join(self.blocks.pop(rid, [])).decode("utf-8", "replace")
                if rid is not None and rid != 0 and rid == self.my_id and j.get("tag") != "log entry":
                    return "answer", data
                return "event", data
            return "event", text  # a broadcast (e.g. swd_flash) or a short status text

    def cmd(self, command, timeout=10):
        self.my_id = None
        self.ws.send(command)
        end = time.time() + timeout
        while time.time() < end:
            m = self._message(end - time.time())
            if m is None:
                break
            kind, text = m
            if kind == "answer":
                try:
                    return json.loads(text)
                except ValueError:
                    return {"text": text}
            self.events.append(text)
        raise TimeoutError("no answer to %s" % command)

    def next_event(self, timeout):
        if self.events:
            return self.events.pop(0)
        end = time.time() + timeout
        while time.time() < end:
            m = self._message(end - time.time())
            if m is None:
                return None
            if m[0] == "event":
                return m[1]
        return None

    def put_file(self, path, data):
        base = "http://%s:%d/fs?fs=littlefs" % (self.cfg["_host"], self.cfg["_port"])
        d = os.path.dirname(path)
        if d and d != "/":
            req = urllib.request.Request(base + "&op=mkdir&path=" + urllib.parse.quote(d), method="POST", data=b"")
            try:
                urllib.request.urlopen(req, timeout=10).read()
            except urllib.error.HTTPError as e:
                if e.code != 409:  # 409 = exists
                    raise RuntimeError("mkdir %s: %d %s" % (d, e.code, e.read().decode("utf-8", "replace")))
        req = urllib.request.Request(base + "&path=" + urllib.parse.quote(path), method="PUT", data=data,
                                     headers={"Content-Type": "application/octet-stream"})
        try:
            urllib.request.urlopen(req, timeout=60).read()
        except urllib.error.HTTPError as e:
            raise RuntimeError("upload %s: %d %s" % (path, e.code, e.read().decode("utf-8", "replace")))


def find_swd(dev, cfg):
    """the uid of the SWD_BRIDGE: from the settings, else the only one on the device"""
    lst = dev.cmd("hal/config/list")
    bridges = [d for d in lst.get("devices", []) if d.get("type") == "SWD_BRIDGE"]
    uid = cfg.get("swd")
    if uid:
        for d in lst.get("devices", []):
            if d.get("uid") == uid:
                if d.get("type") != "SWD_BRIDGE":
                    sys.exit("'%s' on %s is a %s, not a SWD_BRIDGE (SWD_BRIDGE devices: %s)"
                             % (uid, cfg["host"], d.get("type"), ", ".join(b["uid"] for b in bridges) or "none"))
                return uid
        sys.exit("no device '%s' on %s (SWD_BRIDGE devices: %s)"
                 % (uid, cfg["host"], ", ".join(b["uid"] for b in bridges) or "none"))
    if len(bridges) == 1:
        print("SWD_BRIDGE: %s (the only one)" % bridges[0]["uid"])
        return bridges[0]["uid"]
    if not bridges:
        sys.exit("%s has no SWD_BRIDGE device (add one in /hal/cfg.json, see docs/SWD_BRIDGE.md)" % cfg["host"])
    sys.exit("%s has several SWD_BRIDGE devices (%s): put \"swd\": \"<uid>\" in %s"
             % (cfg["host"], ", ".join(b["uid"] for b in bridges), CONFIG_NAME))


def image_of(path):
    ext = os.path.splitext(path)[1].lower()
    if ext == ".elf":  # the VS Code Pico extension gives the .elf: the build writes the .uf2 next to it
        uf2 = os.path.splitext(path)[0] + ".uf2"
        if not os.path.isfile(uf2):
            sys.exit("%s: no %s next to it (only .uf2 and .bin can be flashed)" % (path, os.path.basename(uf2)))
        return uf2, ".uf2"
    if ext not in (".uf2", ".bin"):
        sys.exit("%s: only .uf2, .bin (or an .elf with the .uf2 next to it)" % path)
    return path, ext


def main():
    ap = argparse.ArgumentParser(description="flash a target through the SWD_BRIDGE of a DALHAL device")
    ap.add_argument("file", nargs="?", help=".uf2 / .bin (an .elf: the .uf2 next to it)")
    ap.add_argument("--probe", action="store_true", help="only read the IDs of the target")
    ap.add_argument("--host", help="the DALHAL device (overrides %s)" % CONFIG_NAME)
    ap.add_argument("--swd", help="uid of the SWD_BRIDGE (overrides %s)" % CONFIG_NAME)
    ap.add_argument("--config", help="settings file (default: %s in this folder or above)" % CONFIG_NAME)
    args = ap.parse_args()
    if not args.file and not args.probe:
        ap.error("give the image to flash, or --probe")

    cfg = load_settings(args)
    try:
        dev = Device(cfg)
    except (OSError, ConnectionError) as e:
        sys.exit("can not reach %s: %s" % (cfg["host"], e))
    uid = find_swd(dev, cfg)

    if args.probe:
        r = dev.cmd("hal/read/string/%s#probe" % uid, timeout=15)
        print(json.dumps(r, indent=2))
        return 0 if r.get("ok") else 1

    path, ext = image_of(args.file)
    with open(path, "rb") as f:
        data = f.read()
    st = dev.cmd("hal/read/string/%s" % uid)
    if st.get("busy"):
        sys.exit("%s is busy with a flash already" % uid)

    remote = cfg["dir"].rstrip("/") + "/" + uid + ext  # one file per bridge, replaced every time
    t0 = time.time()
    print("upload %s (%d bytes) -> %s:%s" % (os.path.basename(path), len(data), cfg["host"], remote))
    try:
        dev.put_file(remote, data)
    except (OSError, RuntimeError) as e:
        sys.exit("upload failed: %s" % e)
    print("  %.1f s" % (time.time() - t0))

    r = dev.cmd("hal/write/string/%s#flash%s" % (uid, remote), timeout=15)
    if r.get("flash") != "started":
        sys.exit("the flash did not start: %s" % json.dumps(r))
    print("flashing %s ..." % uid)

    # the result is broadcast (swd_flash); the status is polled for the progress
    t1 = time.time()
    result = None
    last_poll = 0
    while result is None:
        if time.time() - t1 > cfg["timeout"]:
            dev.cmd("hal/exec/%s#abort" % uid)
            sys.exit("no result after %d s, the flash was aborted" % cfg["timeout"])
        ev = dev.next_event(0.3)
        if ev:
            if ev.startswith('{"type":"swd_flash"'):
                e = json.loads(ev)
                if e.get("uid") == uid:
                    result = e
                    break
            elif not ev.startswith("{"):
                print("  device: " + ev.strip())
        if time.time() - last_poll > 1.0:
            last_poll = time.time()
            fl = dev.cmd("hal/read/string/%s" % uid).get("flash", {})
            if fl.get("state") in ("done", "failed") and fl.get("path") == remote and not dev.events:
                result = dict(fl, uid=uid)  # the broadcast was missed
            elif fl.get("size"):
                print("  %s %d/%d bytes" % (fl.get("state", ""), fl.get("done", 0), fl["size"]))

    if result.get("state") != "done":
        print("FAILED: %s" % (result.get("error") or json.dumps(result)))
        return 1
    print("done: %d bytes in %d ms on the device (%.1f s in all)" % (result.get("size", 0), result.get("ms", 0),
                                                                      time.time() - t0))
    # what the device says right after (e.g. FX_RP2040: link up again)
    end = time.time() + 3
    while time.time() < end:
        ev = dev.next_event(end - time.time())
        if ev and not ev.startswith("{"):
            print("  device: " + ev.strip())
    dev.ws.close()
    return 0


if __name__ == "__main__":
    sys.exit(main())
