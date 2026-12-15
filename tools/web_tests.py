"""Runs coldx's web test pages (src/core/tests and the demo's, built for Emscripten with
COLDX_BUILD_TESTS) in headless Edge: each on WebGPU (SwiftShader's adapter: headless Edge
has no other) and on the CPU renderer. Prints PASS or FAIL, and a failing page's console.
Exit 0 when all pass.

    python tools/web_tests.py <folder with the .html pages> [name ...]

Nothing shows on screen. The browser's profile goes in a temporary folder, removed after.
EDGE sets the browser; the DevTools port is 9331 (COLDX_CDP_PORT overrides).
"""
import base64
import functools
import http.server
import json
import os
import shutil
import socket
import struct
import subprocess
import sys
import tempfile
import threading
import time
import urllib.request

EDGE = os.environ.get("EDGE", r"C:\Program Files (x86)\Microsoft\Edge\Application\msedge.exe")
PORT = int(os.environ.get("COLDX_CDP_PORT", "9331"))
TIMEOUT = 180
RENDERERS = [("webgpu", ""), ("cpu", "COLDX_RENDERER=cpu")]

# Pages that need more than an exit code of 0. query: added to the address. expect: in the
# console. refuse: none of these in the console (the demo's desktop test has the same).
# visits: opened that many times in one browser profile, expect checked on the last.
SPECIAL = {
    "demo": {"query": "ARGS=--profile test&COLDX_HEADLESS=1&COLDX_INPUT=/demo_run.txt",
             "expect": "demo: high score saved, Tester",
             "refuse": ["not found", "failed", "has no parameter", "ignored"]},
    "storage_web": {"visits": 2, "expect": "storage: found the earlier visit's file"},
}


class Cdp:
    """Enough of a WebSocket client for DevTools: masked text frames out, text in."""

    def __init__(self, url):
        host, rest = url[len("ws://"):].split("/", 1)
        h, p = host.split(":")
        self.s = socket.create_connection((h, int(p)), 10)
        key = base64.b64encode(os.urandom(16)).decode()
        self.s.sendall(("GET /%s HTTP/1.1\r\nHost: %s\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
                        "Sec-WebSocket-Key: %s\r\nSec-WebSocket-Version: 13\r\n\r\n" % (rest, host, key)).encode())
        head = b""
        while b"\r\n\r\n" not in head:
            c = self.s.recv(1)
            if not c:
                raise OSError("DevTools closed the socket")
            head += c
        self.n = 0
        self.events = []

    def _recv(self, n):
        out = b""
        while len(out) < n:
            c = self.s.recv(n - len(out))
            if not c:
                raise OSError("closed")
            out += c
        return out

    def frame(self):
        _, b1 = self._recv(2)
        ln = b1 & 127
        if ln == 126:
            ln = struct.unpack(">H", self._recv(2))[0]
        elif ln == 127:
            ln = struct.unpack(">Q", self._recv(8))[0]
        return json.loads(self._recv(ln))

    def call(self, method, **params):
        self.n += 1
        body = json.dumps({"id": self.n, "method": method, "params": params}).encode()
        mask = os.urandom(4)
        n = len(body)
        if n < 126:
            head = bytes([0x81, 0x80 | n])
        elif n < 65536:
            head = bytes([0x81, 0x80 | 126]) + struct.pack(">H", n)
        else:
            head = bytes([0x81, 0x80 | 127]) + struct.pack(">Q", n)
        key = (mask * (n // 4 + 1))[:n]
        self.s.sendall(head + mask + bytes(a ^ b for a, b in zip(body, key)))
        while True:
            msg = self.frame()
            if msg.get("id") == self.n:
                return msg.get("result", msg)
            self.events.append(msg)


def run_page(url):
    """Opens url in a new tab and returns (exit text, console lines) once the page exits."""
    req = urllib.request.Request("http://127.0.0.1:%d/json/new?about:blank" % PORT, method="PUT")
    target = json.load(urllib.request.urlopen(req, timeout=10))
    cdp = Cdp(target["webSocketDebuggerUrl"])
    lines, result = [], None
    try:
        cdp.call("Runtime.enable")
        cdp.call("Page.navigate", url=url)
        end = time.time() + TIMEOUT
        while result is None and time.time() < end:
            if cdp.events:
                msg = cdp.events.pop(0)
            else:
                cdp.s.settimeout(max(0.1, end - time.time()))
                try:
                    msg = cdp.frame()
                except (socket.timeout, TimeoutError):
                    break
            m, p = msg.get("method"), msg.get("params", {})
            if m == "Runtime.consoleAPICalled":
                text = " ".join(str(a.get("value", a.get("description", ""))) for a in p["args"])
                if text.startswith("coldx test exit "):
                    result = text[len("coldx test exit "):]
                else:
                    lines.append(text)
            elif m == "Runtime.exceptionThrown":
                d = p["exceptionDetails"]
                lines.append("exception: " + str(d.get("exception", {}).get("description", d.get("text"))))
    finally:
        cdp.s.close()
        urllib.request.urlopen("http://127.0.0.1:%d/json/close/%s" % (PORT, target["id"]), timeout=10).read()
    return result if result is not None else "timeout", lines


def main():
    if len(sys.argv) < 2:
        print(__doc__)
        return 2
    folder, wanted = sys.argv[1], sys.argv[2:]
    pages = sorted(f for f in os.listdir(folder) if f.startswith("coldx_") and f.endswith("_test.html"))
    if wanted:
        pages = [p for p in pages if any(w in p for w in wanted)]
    if not pages:
        print("no test pages in", folder)
        return 2

    class Quiet(http.server.SimpleHTTPRequestHandler):
        def log_message(self, *args):
            pass

    handler = functools.partial(Quiet, directory=folder)
    server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), handler)
    server.handle_error = lambda *a: None  # a tab closed while its page still loads
    threading.Thread(target=server.serve_forever, daemon=True).start()
    base = "http://127.0.0.1:%d/" % server.server_address[1]

    profile = tempfile.mkdtemp(prefix="coldx-web-tests-")
    edge = subprocess.Popen([EDGE, "--headless=new", "--remote-debugging-port=%d" % PORT, "--user-data-dir=" + profile,
                             "--no-first-run", "--enable-unsafe-webgpu", "--use-webgpu-adapter=swiftshader",
                             "--enable-features=Vulkan", "--use-angle=swiftshader", "--enable-unsafe-swiftshader",
                             "about:blank"], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    failed = []
    try:
        for _ in range(100):
            try:
                urllib.request.urlopen("http://127.0.0.1:%d/json/version" % PORT, timeout=1)
                break
            except OSError:
                time.sleep(0.2)
        for page in pages:
            test = page[len("coldx_"):-len("_test.html")]
            test = test[len("core_"):] if test.startswith("core_") else test
            special = SPECIAL.get(test, {})
            for renderer, query in RENDERERS:
                name = "%s.%s" % (test, renderer)
                address = base + page + "?" + "&".join(q for q in (query, special.get("query", "")) if q)
                started = time.time()
                lines = []
                for _ in range(special.get("visits", 1)):
                    result, lines = run_page(address)
                    if result != "0":
                        break
                text = "\n".join(lines)
                ok = (result == "0" and special.get("expect", "") in text
                      and not any(word in text for word in special.get("refuse", [])))
                print("== %s: %s (exit %s, %.1f s)" % (name, "PASS" if ok else "FAIL", result, time.time() - started))
                if not ok:
                    failed.append(name)
                    for line in lines:
                        print("   " + line)
    finally:
        edge.terminate()
        try:
            edge.wait(10)
        except subprocess.TimeoutExpired:
            edge.kill()
        server.shutdown()
        time.sleep(1)
        shutil.rmtree(profile, ignore_errors=True)
    print("%d of %d passed" % (len(pages) * len(RENDERERS) - len(failed), len(pages) * len(RENDERERS)))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
