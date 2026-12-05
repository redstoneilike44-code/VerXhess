#!/usr/bin/env python3
"""VerXhess live viewer.

Starts the engine and opens a window where you can play against Vx while a map of its
search tree is drawn live. Only needs Python 3 (no extra packages).

    make                                   (build the engine first, in the folder above)
    python3 tools/viewer.py                (opens the app window)
    python3 tools/viewer.py --install-launcher   (adds VerXhess to your application menu)

The window is a Chromium-style "app window" (Chromium, Chrome, Brave, Edge or Vivaldi, whichever
is installed) or, if there is none, a pywebview window if that package is installed. Otherwise
your normal browser opens the page. Closing the window stops the viewer.

Options:  --engine PATH   --port N   --browser (use a normal browser tab)   --no-window
"""
import json
import os
import re
import shutil
import subprocess
import sys
import threading
import webbrowser
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
MOVE_RE = re.compile(r"^[a-h][1-8][a-h][1-8][qrbn]?$")
FEN_RE = re.compile(r"^[0-9A-Za-z/ \-]{10,100}$")


class Engine:
    """The engine process, talked to over UCI. A reader thread keeps the latest results."""

    def __init__(self, path):
        self.proc = subprocess.Popen([path], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                     stderr=subprocess.DEVNULL, text=True, bufsize=1)
        self.lock = threading.Lock()
        self.job = 0
        self.thinking = False
        self.bestmove = None
        self.info = None
        self.tree = None
        self.treeseq = 0
        threading.Thread(target=self._read, daemon=True).start()
        self.send("uci")
        self.send("setoption name ShowTree value true")
        self.send("isready")

    def send(self, line):
        try:
            self.proc.stdin.write(line + "\n")
            self.proc.stdin.flush()
        except (BrokenPipeError, OSError):
            pass

    def _read(self):
        for line in self.proc.stdout:
            line = line.strip()
            with self.lock:
                if line.startswith("info string vxtree "):
                    try:
                        self.tree = json.loads(line[len("info string vxtree "):])
                        self.treeseq += 1
                    except ValueError:
                        pass
                elif line.startswith("info depth"):
                    self.info = self._parse_info(line)
                elif line.startswith("bestmove"):
                    parts = line.split()
                    self.bestmove = parts[1] if len(parts) > 1 else None
                    self.thinking = False

    @staticmethod
    def _parse_info(line):
        t = line.split()
        info = {}
        try:
            info["depth"] = int(t[t.index("depth") + 1])
            info["nodes"] = int(t[t.index("nodes") + 1])
            info["time"] = float(t[t.index("time") + 1])
            i = t.index("score")
            info["scoretype"] = t[i + 1]
            info["score"] = int(t[i + 2])
            if "pv" in t:
                info["pv"] = t[t.index("pv") + 1:]
        except (ValueError, IndexError):
            pass
        return info

    def think(self, fen, moves, movetime):
        with self.lock:
            if self.thinking:
                return None
            self.job += 1
            self.thinking = True
            self.bestmove = None
            self.info = None
            job = self.job
        base = "position startpos" if fen == "startpos" else "position fen " + fen
        self.send(base + (" moves " + " ".join(moves) if moves else ""))
        self.send("go movetime %d" % movetime)
        return job

    def new_game(self):
        with self.lock:
            if self.thinking:
                return False
            self.tree = None
            self.info = None
            self.bestmove = None
            self.treeseq += 1
        self.send("ucinewgame")
        return True

    def state(self, seen):
        with self.lock:
            out = {"job": self.job, "thinking": self.thinking, "bestmove": self.bestmove,
                   "info": self.info, "treeseq": self.treeseq}
            if self.treeseq != seen:
                out["tree"] = self.tree
            return out

    def close(self):
        self.send("quit")
        try:
            self.proc.wait(timeout=2)
        except subprocess.TimeoutExpired:
            self.proc.kill()


APP_BROWSERS = ["chromium", "chromium-browser", "google-chrome-stable", "google-chrome", "brave",
                "brave-browser", "microsoft-edge-stable", "microsoft-edge", "vivaldi", "vivaldi-stable"]


def find_app_browser():
    for name in APP_BROWSERS:
        path = shutil.which(name)
        if path:
            return path
    return None


def open_app_window(url):
    """Open the page in its own window. Returns a Popen that ends when the window is closed,
    the string 'webview' if pywebview should be used, or None to fall back to a browser tab."""
    exe = find_app_browser()
    if exe:
        profile = os.path.join(os.path.expanduser("~"), ".cache", "verxhess-app")
        cmd = [exe, "--app=" + url, "--user-data-dir=" + profile, "--window-size=1500,920",
               "--class=VerXhess", "--no-first-run", "--no-default-browser-check"]
        try:
            return subprocess.Popen(cmd, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        except OSError:
            pass
    try:
        import webview  # noqa: F401  (optional package: pywebview)
        return "webview"
    except ImportError:
        return None


def install_launcher():
    """Create an entry in the application menu (Linux desktops: KDE, GNOME, ...)."""
    folder = os.path.join(os.path.expanduser("~"), ".local", "share", "applications")
    os.makedirs(folder, exist_ok=True)
    script = os.path.abspath(__file__)
    icon = os.path.join(ROOT, "assets", "icon-512.png")
    path = os.path.join(folder, "verxhess.desktop")
    with open(path, "w") as f:
        f.write("[Desktop Entry]\nType=Application\nName=VerXhess\n"
                "Comment=Play the VerXhess chess engine and watch it think\n"
                'Exec=%s "%s"\nIcon=%s\nTerminal=false\nCategories=Game;BoardGame;\n'
                "StartupWMClass=VerXhess\n" % (sys.executable, script, icon))
    os.chmod(path, 0o755)
    print("Launcher written to " + path)
    print("Search for 'VerXhess' in your application menu.")


def notify(text):
    print(text)
    if shutil.which("notify-send"):
        subprocess.run(["notify-send", "VerXhess", text])


ENGINE = None
FILES = {
    "/": ("viewer.html", "text/html; charset=utf-8", HERE),
    "/chess.js": ("chess.js", "application/javascript; charset=utf-8", HERE),
    "/icon.png": ("icon-128.png", "image/png", os.path.join(ROOT, "assets")),
}


class Handler(BaseHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def _send(self, code, body, ctype="application/json"):
        if isinstance(body, (dict, list)):
            body = json.dumps(body).encode()
        elif isinstance(body, str):
            body = body.encode()
        self.send_response(code)
        self.send_header("Content-Type", ctype)
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-store")
        self.end_headers()
        self.wfile.write(body)

    def do_GET(self):
        path, _, query = self.path.partition("?")
        if path in FILES:
            name, ctype, folder = FILES[path]
            try:
                with open(os.path.join(folder, name), "rb") as f:
                    self._send(200, f.read(), ctype)
            except OSError:
                self._send(404, {"error": "missing file " + name})
        elif path == "/state":
            seen = -1
            for part in query.split("&"):
                if part.startswith("seen="):
                    try:
                        seen = int(part[5:])
                    except ValueError:
                        pass
            self._send(200, ENGINE.state(seen))
        else:
            self._send(404, {"error": "not found"})

    def do_POST(self):
        try:
            n = int(self.headers.get("Content-Length", 0))
            data = json.loads(self.rfile.read(min(n, 100000)) or b"{}")
        except ValueError:
            return self._send(400, {"error": "bad json"})
        if self.path == "/think":
            fen = str(data.get("fen", "startpos"))
            moves = data.get("moves", [])
            try:
                movetime = max(100, min(int(data.get("movetime", 2000)), 60000))
            except (TypeError, ValueError):
                return self._send(400, {"error": "bad movetime"})
            if fen != "startpos" and not FEN_RE.match(fen):
                return self._send(400, {"error": "bad fen"})
            if not isinstance(moves, list) or not all(isinstance(m, str) and MOVE_RE.match(m) for m in moves):
                return self._send(400, {"error": "bad moves"})
            job = ENGINE.think(fen, moves, movetime)
            if job is None:
                return self._send(409, {"error": "engine is busy"})
            self._send(200, {"job": job})
        elif self.path == "/newgame":
            ok = ENGINE.new_game()
            self._send(200 if ok else 409, {"ok": ok})
        else:
            self._send(404, {"error": "not found"})


def main():
    global ENGINE
    args = sys.argv[1:]
    engine_path = os.path.join(ROOT, "verxhess")
    port = 8000
    window = True          # open an app window
    use_tab = False        # open a normal browser tab instead
    i = 0
    while i < len(args):
        if args[i] == "--engine" and i + 1 < len(args):
            engine_path = args[i + 1]; i += 1
        elif args[i] == "--port" and i + 1 < len(args):
            port = int(args[i + 1]); i += 1
        elif args[i] in ("--no-browser", "--no-window"):
            window = False
        elif args[i] == "--browser":
            use_tab = True
        elif args[i] == "--install-launcher":
            install_launcher(); return 0
        else:
            print(__doc__); return 1
        i += 1
    if not os.path.isfile(engine_path) and os.path.isfile(os.path.join(ROOT, "Makefile")) and shutil.which("make"):
        print("Building the engine...")
        subprocess.run(["make", "-C", ROOT], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    if not os.path.isfile(engine_path):
        notify("Engine not found at %s. Build it first with: make" % engine_path)
        return 1
    ENGINE = Engine(engine_path)
    server = ThreadingHTTPServer(("127.0.0.1", port), Handler)
    url = "http://localhost:%d" % port
    print("VerXhess viewer running at %s  (Ctrl+C to stop)" % url)
    server_thread = threading.Thread(target=server.serve_forever, daemon=True)
    server_thread.start()
    try:
        handle = None
        if window and not use_tab:
            handle = open_app_window(url)
        if handle == "webview":
            import webview
            webview.create_window("VerXhess", url, width=1500, height=920)
            webview.start()                       # returns when the window is closed
        elif handle is not None:
            handle.wait()                         # returns when the window is closed
        else:
            if window:
                if not use_tab:
                    print("No Chromium-style browser or pywebview found, opening your normal browser.")
                threading.Timer(0.5, lambda: webbrowser.open(url)).start()
            while server_thread.is_alive():
                server_thread.join(1.0)
    except KeyboardInterrupt:
        pass
    finally:
        server.shutdown()
        ENGINE.close()
    return 0


if __name__ == "__main__":
    sys.exit(main())
