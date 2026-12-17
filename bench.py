#!/usr/bin/env python3
r"""Local WebKitGTK PSS benchmark. Requires Linux, Python 3.8+, Xvfb, xauth,
xdotool, and a via-lite binary that accepts one URL and forwards the page title
into its GTK window title. Optional screenshots use xwd or ImageMagick import.

Debian VPS example (ordinary user; one isolated D-Bus session for all trials):
  dbus-run-session -- python3 bench.py --use-session-bus --binary ./via-lite \
    --browser-arg=--software --browser-arg=--private --runs 3
The session bus address is only inherited with --use-session-bus.
Each trial gets a fresh browser process, home/profile and Xvfb. The OS page
cache is not flushed. Blank proves a mapped window, not page content. Fixture
proof is a JS-calculated title after load, image/layout checks and two frames;
it is not a pixel comparison. Optional live trials require an expected title.
No window manager is used.
PSS (KiB) is read sequentially, not atomically, after proof and a settle delay.
Per-trial medians use only complete, stable browser-tree samples. Xvfb is
sampled separately; the fixture server and external services are not counted.
"""
import argparse
import contextlib
import json
import math
import os
from pathlib import Path
import re
import secrets
import select
import shutil
import signal
import statistics
import subprocess as sp
import sys
import tempfile
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

READY = "Via Bench Ready 12-650-320"
ASSETS = {
    "/": ("text/html", """<!doctype html><html lang="en"><meta charset="utf-8">
<title>Via Bench Loading</title><link rel="stylesheet" href="/bench.css">
<script defer src="/bench.js"></script><body><header><div><h1>Via Lite</h1>
<p>Local WebKitGTK benchmark</p><p id="status">Loading</p></div>
<img src="/bench.svg" width="320" height="96" alt="Blue hills"></header>
<main id="cards" aria-label="Sample articles"></main></body></html>"""),
    "/bench.css": ("text/css", """body{margin:0;background:#edf2f7;color:#162536;
font:16px sans-serif}header,main{max-width:960px;margin:auto;padding:18px}
header{display:flex;justify-content:space-between;align-items:center;background:#fff}
main{display:grid;grid-template-columns:repeat(3,1fr);gap:12px}
article{padding:12px;background:#fff;border:1px solid #c5d1e0;border-radius:8px}
h1,h2,p{margin:0 0 6px}h2{font-size:18px}#status{color:#075980}"""),
    "/bench.js": ("text/javascript", """const cards = document.querySelector('#cards');
for (let n = 1; n <= 12; n++) {
  const card = document.createElement('article');
  const heading = document.createElement('h2');
  const body = document.createElement('p');
  heading.textContent = 'Article ' + n;
  body.textContent = 'A small local page for measuring idle browser memory.';
  card.dataset.value = n * n;
  card.append(heading, body);
  cards.append(card);
}
window.addEventListener('load', () => requestAnimationFrame(() => requestAnimationFrame(() => {
  const img = document.querySelector('img');
  if (!img.naturalWidth || !cards.firstChild.offsetWidth || getComputedStyle(cards).display !== 'grid') return;
  const checksum = Array.from(cards.children).reduce((s, e) => s + Number(e.dataset.value), 0);
  document.querySelector('#status').textContent = 'Rendered locally';
  document.title = `Via Bench Ready ${cards.children.length}-${checksum}-${img.naturalWidth}`;
})));"""),
    "/bench.svg": ("image/svg+xml", """<svg xmlns="http://www.w3.org/2000/svg" width="320" height="96" viewBox="0 0 320 96">
<rect width="320" height="96" fill="#bde4fa"/><circle cx="254" cy="25" r="14" fill="#fff1ad"/>
<path d="M0 96 72 29 122 64 189 18 320 96Z" fill="#386aa3"/>
<path d="M0 96 85 57 149 89 236 52 320 96Z" fill="#167992"/></svg>"""),
}


class Fixture(BaseHTTPRequestHandler):
    timeout = 3

    def do_GET(self):
        if self.path not in ASSETS:
            self.send_error(404)
            return
        mime, text = ASSETS[self.path]
        data = text.encode("utf-8")
        self.send_response(200)
        self.send_header("Content-Type", mime + "; charset=utf-8")
        self.send_header("Content-Length", str(len(data)))
        self.send_header("Cache-Control", "no-store")
        self.send_header("Content-Security-Policy", "default-src 'none'; "
                         "script-src 'self'; style-src 'self'; img-src 'self'; base-uri 'none'")
        self.end_headers()
        self.wfile.write(data)

    def log_message(self, *args):
        pass


@contextlib.contextmanager
def fixture():
    with ThreadingHTTPServer(("127.0.0.1", 0), Fixture) as server:
        worker = threading.Thread(target=server.serve_forever, args=(0.1,), daemon=True)
        worker.start()
        try:
            yield f"http://127.0.0.1:{server.server_port}/"
        finally:
            server.shutdown()
            worker.join()


def command(args, env, **kwargs):
    return sp.run(args, env=env, text=True, errors="replace", timeout=3,
                  stdout=sp.PIPE, stderr=sp.PIPE, **kwargs)


def stop(proc):
    if proc.poll() is None:
        proc.terminate()
        try:
            proc.wait(timeout=2)
        except sp.TimeoutExpired:
            proc.kill()
            proc.wait(timeout=2)


@contextlib.contextmanager
def display(home, env, disable_glx):
    authority = home / "bench.xauth"
    authority.touch(mode=0o600)
    cookie = secrets.token_hex(16)

    def authorize(name):
        # A benchmark-only cookie; keep it out of argv and all output.
        command(["xauth", "-q", "-f", str(authority), "source", "-"], env,
                input=f"add {name} MIT-MAGIC-COOKIE-1 {cookie}\n", check=True)

    authorize(":0")  # Xvfb loads the cookies regardless of the entry's display number.
    with tempfile.TemporaryFile(dir=home) as log, contextlib.ExitStack() as stack:
        read_fd, write_fd = os.pipe()
        stack.callback(os.close, read_fd)
        try:
            extra = ["-extension", "GLX"] if disable_glx else []
            xvfb = sp.Popen(["Xvfb", "-displayfd", str(write_fd), "-screen", "0",
                             "1024x768x24", "-nolisten", "tcp", "-noreset", *extra,
                             "-auth", str(authority)], env=env, pass_fds=(write_fd,),
                            stdin=sp.DEVNULL, stdout=log, stderr=log)
        finally:
            os.close(write_fd)
        stack.callback(stop, xvfb)
        if not select.select([read_fd], [], [], 10)[0]:
            raise RuntimeError("Xvfb did not report a ready display after 10 seconds")
        number = os.read(read_fd, 64).strip()
        if not number.isdigit():
            log.seek(0)
            raise RuntimeError("Xvfb failed to start: " + log.read(2000).decode(errors="replace").strip())
        name = ":" + number.decode("ascii")
        authorize(name)
        env.update(DISPLAY=name, XAUTHORITY=str(authority))
        if command(["xdotool", "getdisplaygeometry"], env).returncode:
            raise RuntimeError("xdotool could not connect to the private Xvfb display")
        yield xvfb


def proc_stat(pid):
    try:
        raw = Path(f"/proc/{pid}/stat").read_text(errors="replace")
        left, right = raw.index("("), raw.rindex(")")
        fields = raw[right + 2:].split()
        if fields[0] in {"Z", "X", "x"}:
            return None
        return int(fields[1]), int(fields[3]), int(fields[19]), raw[left + 1:right]
    except (OSError, ValueError, IndexError):
        return None


class BrowserTree:
    def __init__(self, pid):
        self.pid = pid
        self.seen = {}

    def members(self):
        live = {}
        with os.scandir("/proc") as entries:
            for entry in entries:
                if entry.name.isdecimal():
                    pid = int(entry.name)
                    info = proc_stat(pid)
                    if info:
                        live[pid] = info
        # The launch has its own session. Also follow PPIDs across sessions,
        # retaining previously observed descendants if they are reparented.
        result = {p: v for p, v in live.items()
                  if p == self.pid or v[1] == self.pid or self.seen.get(p) == v[2]}
        while True:
            more = {p: v for p, v in live.items() if p not in result and v[0] in result}
            if not more:
                break
            result.update(more)
        self.seen = {p: v[2] for p, v in result.items()}
        return result

    def stop(self, proc):
        for sig in (signal.SIGTERM, signal.SIGKILL):
            for pid, info in self.members().items():
                current = proc_stat(pid)
                if current and current[2] == info[2]:
                    with contextlib.suppress(ProcessLookupError):
                        os.kill(pid, sig)
            if sig == signal.SIGTERM:
                with contextlib.suppress(sp.TimeoutExpired):
                    proc.wait(timeout=1)
        proc.wait(timeout=2)


def read_pss(pid):
    for name in ("smaps_rollup", "smaps"):
        try:
            with open(f"/proc/{pid}/{name}", "rb") as src:
                values = [int(line.split()[1]) for line in src if line.startswith(b"Pss:")]
            if values:
                return sum(values)
        except OSError:
            continue
    return None


def sample(tree, xvfb):
    before = tree.members()
    procs = [{"pid": pid, "name": info[3], "pss_kib": read_pss(pid)}
             for pid, info in sorted(before.items())]
    xpss = read_pss(xvfb.pid) if xvfb.poll() is None else None
    after = tree.members()
    stable = (tree.pid in before and
              {p: v[2] for p, v in before.items()} == {p: v[2] for p, v in after.items()})
    total = (sum(p["pss_kib"] for p in procs)
             if stable and all(p["pss_kib"] is not None for p in procs) else None)
    return {"browser_pss_kib": total, "xvfb_pss_kib": xpss,
            "tree_changed": not stable, "processes": procs}


def prove_window(proc, tree, env, expected, proof, deadline):
    last_title = None
    while time.monotonic() < deadline and proc.poll() is None:
        tree.members()  # Observe children early, before any can be reparented.
        # GTK publishes _NET_WM_PID even when there is no window manager. Do
        # not accept Xvfb's root window or require a nonempty blank-page title.
        result = command(["xdotool", "search", "--onlyvisible", "--maxdepth", "1",
                          "--pid", str(proc.pid)], env)
        for wid in result.stdout.split():
            if not wid.isdecimal():
                continue
            title = command(["xdotool", "getwindowname", wid], env)
            geometry = command(["xdotool", "getwindowgeometry", "--shell", wid], env)
            dimensions = dict(re.findall(r"^(WIDTH|HEIGHT)=(\d+)$", geometry.stdout, re.M))
            if (geometry.returncode or int(dimensions.get("WIDTH", 0)) < 100 or
                    int(dimensions.get("HEIGHT", 0)) < 70):
                continue
            last_title = title.stdout.rstrip("\n") if title.returncode == 0 else ""
            if expected is None or expected in last_title:
                return {"window_id": int(wid), "title": last_title,
                        "width": int(dimensions["WIDTH"]), "height": int(dimensions["HEIGHT"]),
                        "proof": proof}
        time.sleep(0.1)
    if proc.poll() is not None:
        raise RuntimeError(f"browser exited before proof (status {proc.returncode})")
    description = repr(expected) if expected is not None else "a mapped browser window"
    raise RuntimeError(f"timed out waiting for {description}; last window title: {last_title!r}")


def screenshot(path, wid, env):
    if path.suffix.lower() == ".xwd":
        args = ["xwd", "-silent", "-id", str(wid)]
    else:
        args = ["import", "-silent", "-window", str(wid), "png:-"]
    with tempfile.NamedTemporaryFile(dir=path.parent, prefix="bench-", delete=False) as out:
        temp = Path(out.name)
        try:
            result = sp.run(args, env=env, stdout=out, stderr=sp.PIPE, timeout=10)
            if result.returncode or not temp.stat().st_size:
                raise RuntimeError(f"{args[0]} did not capture the browser window")
            os.replace(temp, path)
        finally:
            temp.unlink(missing_ok=True)


def trial(binary, page, url, args, capture):
    row = {"page": page, "samples": []}
    with tempfile.TemporaryDirectory(prefix="bench-via-") as tmp, contextlib.ExitStack() as stack:
        home = Path(tmp)
        # Do not inherit real profiles, proxy settings or sandbox overrides.
        env = {"PATH": os.environ.get("PATH", os.defpath), "HOME": tmp,
               "TMPDIR": tmp, "GDK_BACKEND": "x11", "LC_ALL": "C.UTF-8"}
        if args.use_session_bus:
            env["DBUS_SESSION_BUS_ADDRESS"] = os.environ["DBUS_SESSION_BUS_ADDRESS"]
        for name in ("CACHE", "CONFIG", "DATA", "STATE", "RUNTIME"):
            directory = home / name.lower()
            directory.mkdir(mode=0o700)
            env[f"XDG_{name}_" + ("DIR" if name == "RUNTIME" else "HOME")] = str(directory)
        if page == "real" and args.real_profile_data:
            # Seed only data from an explicitly selected, already verified test profile.
            # Each browser still gets a new process, Xvfb, cache and writable profile.
            shutil.copytree(args.real_profile_data, home / "data", dirs_exist_ok=True)
        xvfb = stack.enter_context(display(home, env, args.disable_glx))
        log = stack.enter_context(tempfile.TemporaryFile(dir=home))
        browser_env = {**env, **args.browser_env}
        begin = time.monotonic()
        proc = sp.Popen([binary, *args.browser_arg, url], env=browser_env, cwd=home, start_new_session=True,
                        stdin=sp.DEVNULL, stdout=log, stderr=log)
        tree = BrowserTree(proc.pid)
        stack.callback(tree.stop, proc)
        try:
            expected = {"blank": None, "fixture": READY, "real": args.real_title}[page]
            proof = {"blank": "mapped_x11_window", "fixture": "fixture_js_title",
                     "real": "expected_live_title"}[page]
            row["window"] = prove_window(proc, tree, env, expected, proof, begin + args.timeout)
            ready = time.monotonic()
            row["proof_ms"] = round((ready - begin) * 1000)
            for i in range(args.samples):
                target = ready + args.settle + i * args.interval
                time.sleep(max(0, target - time.monotonic()))
                if proc.poll() is not None or xvfb.poll() is not None:
                    raise RuntimeError("browser or Xvfb exited during sampling")
                offset = time.monotonic() - ready
                reading = sample(tree, xvfb)
                if reading["browser_pss_kib"] is not None and reading["xvfb_pss_kib"] is not None:
                    reading["total_pss_kib"] = reading["browser_pss_kib"] + reading["xvfb_pss_kib"]
                else:
                    reading["total_pss_kib"] = None
                reading["since_proof_s"] = round(offset, 3)
                row["samples"].append(reading)
            for metric in ("browser_pss_kib", "xvfb_pss_kib", "total_pss_kib"):
                values = [s[metric] for s in row["samples"] if s[metric] is not None]
                row[metric + "_median"] = statistics.median(values) if values else None
                row[metric + "_valid_samples"] = len(values)
                if not values:
                    row["error"] = "No complete PSS samples; check /proc access and process churn"
            if expected:
                title = command(["xdotool", "getwindowname", str(row["window"]["window_id"])], env)
                row["end_title"] = title.stdout.strip()
                if title.returncode or expected not in row["end_title"]:
                    raise RuntimeError("expected page did not survive sampling")
            if capture:
                screenshot(capture, row["window"]["window_id"], env)
                row["screenshot"] = str(capture)
        except (OSError, RuntimeError, sp.SubprocessError) as exc:
            row["error"] = str(exc)
        if "error" in row:
            log.seek(max(0, os.fstat(log.fileno()).st_size - 2000))
            tail = log.read(2000).decode(errors="replace").strip()
            if tail:
                row["browser_log_tail"] = tail
    return row


def main():
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--binary", default="via-lite", help="executable path or name on PATH")
    parser.add_argument("--browser-arg", action="append", default=[], metavar="ARG",
                        help="repeatable; use --browser-arg=--software for flags")
    parser.add_argument("--use-session-bus", action="store_true",
                        help="pass DBUS_SESSION_BUS_ADDRESS; prefer a fresh dbus-run-session")
    parser.add_argument("--disable-glx", action="store_true", help="start Xvfb without its GLX extension (for CPU rendering)")
    parser.add_argument("--runs", type=int, default=3, help="fresh launches per page (default: 3)")
    parser.add_argument("--samples", type=int, default=3, help="samples per launch (default: 3)")
    parser.add_argument("--settle", type=float, default=1.0, help="seconds after proof (default: 1)")
    parser.add_argument("--interval", type=float, default=0.5, help="seconds between samples (default: 0.5)")
    parser.add_argument("--timeout", type=float, default=20.0, help="seconds to wait for window proof (default: 20)")
    parser.add_argument("--screenshot", type=Path, help="first fixture window only; .png (import) or .xwd (xwd)")
    parser.add_argument("--real-url", help="optional third scenario (HTTP(S) URL)")
    parser.add_argument("--real-title", help="required substring of the loaded live page title")
    parser.add_argument("--real-profile-data", type=Path,
                        help="test-only XDG_DATA_HOME from a verified ordinary session, copied for live trials")
    parser.add_argument("--real-screenshot", type=Path, help="first live window, .png or .xwd")
    parser.add_argument("--page", action="append", choices=("blank", "fixture", "real"),
                        help="repeat to select scenarios; default: all configured scenarios")
    parser.add_argument("--browser-env", action="append", default=[], metavar="NAME=VALUE",
                        help="pass an allowlisted experimental variable only to the browser")
    args = parser.parse_args()
    if bool(args.real_url) != bool(args.real_title) or (args.real_url and not
            re.match(r"^https?://[^/ ]+", args.real_url, re.I)):
        parser.error("provide both --real-url (HTTP(S)) and --real-title")
    env = {}
    for entry in args.browser_env:
        key, sep, value = entry.partition("=")
        if not sep or not re.fullmatch(
                r"JSC_use(JIT|DFGJIT|FTLJIT|BaselineJIT)|MALLOC_(ARENA_MAX|TRIM_THRESHOLD_)|"
                r"WEBKIT_DISABLE_(COMPOSITING_MODE|DMABUF_ATLAS)|WEBKIT_SKIA_(ENABLE_)?CPU_PAINTING_THREADS|"
                r"VIA_TEST_(PRESSURE|DISABLE|CACHE|TUNE)|GTK_A11Y|G_SLICE", key):
            parser.error(f"browser environment key not allowed: {key!r}")
        env[key] = value
    args.browser_env = env
    if args.real_profile_data and (not args.real_url or not args.real_profile_data.is_dir()):
        parser.error("--real-profile-data requires --real-url and an existing directory")
    pages = args.page or (["blank", "fixture", "real"] if args.real_url else ["blank", "fixture"])
    if "real" in pages and not args.real_url:
        parser.error("--page real requires --real-url and --real-title")
    if sys.platform != "linux":
        parser.error("Linux /proc and Xvfb are required")
    if 0 in (os.getuid(), os.geteuid()):
        parser.error("run as an ordinary non-root user; do not disable WebKitGTK sandboxing")
    if args.use_session_bus:
        address = os.environ.get("DBUS_SESSION_BUS_ADDRESS", "")
        if not address or any(not endpoint.startswith("unix:") for endpoint in address.split(";")):
            parser.error("--use-session-bus requires a local Unix D-Bus address; use dbus-run-session --")
    if args.runs < 1 or args.samples < 1:
        parser.error("--runs and --samples must be positive")
    for option, value in (("--settle", args.settle), ("--interval", args.interval), ("--timeout", args.timeout)):
        if not math.isfinite(value) or value < 0 or (option == "--timeout" and value == 0):
            parser.error(f"{option} must be finite and {'positive' if option == '--timeout' else 'non-negative'}")
    binary = shutil.which(args.binary)
    if not binary:
        parser.error(f"browser not executable: {args.binary!r}")
    binary = os.path.abspath(binary)
    tools = ["Xvfb", "xauth", "xdotool"]
    for attr in ("screenshot", "real_screenshot"):
        path = getattr(args, attr)
        if not path:
            continue
        setattr(args, attr, path.absolute())
        suffix = path.suffix.lower()
        if suffix not in {".xwd", ".png"} or not path.parent.is_dir():
            parser.error(f"{attr} must end in .xwd or .png and its parent must exist")
        tools.append("xwd" if suffix == ".xwd" else "import")
    missing = [tool for tool in tools if not shutil.which(tool)]
    if missing:
        parser.error("missing executables: " + ", ".join(missing))
    if read_pss(os.getpid()) is None:
        parser.error("cannot read PSS even for the benchmark itself")

    results = []
    with (fixture() if "fixture" in pages else contextlib.nullcontext(None)) as url:
        targets = {"blank": "about:blank", "fixture": url, "real": args.real_url}
        for run in range(1, args.runs + 1):
            for page in pages:
                target = targets[page]
                capture = {"fixture": args.screenshot, "real": args.real_screenshot}.get(page) if run == 1 else None
                try:
                    row = trial(binary, page, target, args, capture)
                except (OSError, RuntimeError, sp.SubprocessError) as exc:
                    row = {"page": page, "error": str(exc)}
                results.append({"run": run, **row})
    summary = {}
    for page in pages:
        rows = [r for r in results if r["page"] == page and "error" not in r]
        medians = {}
        for key in ("browser_pss_kib_median", "xvfb_pss_kib_median", "total_pss_kib_median"):
            medians[key] = statistics.median(r[key] for r in rows) if rows else None
        summary[page] = {"successful_runs": len(rows), **medians}
    print(json.dumps({"binary": binary, "browser_args": args.browser_arg,
                      "browser_env": args.browser_env, "real_url": args.real_url, "real_title": args.real_title,
                      "real_profile_seeded": bool(args.real_profile_data),
                      "use_session_bus": args.use_session_bus, "disable_glx": args.disable_glx,
                      "screen": "1024x768x24", "runs_per_page": args.runs,
                      "samples_per_run": args.samples, "settle_s": args.settle, "interval_s": args.interval,
                      "summary": summary, "trials": results}, separators=(",", ":")))
    return int(any("error" in r for r in results))


if __name__ == "__main__":
    try:
        sys.exit(main())
    except KeyboardInterrupt:
        sys.exit(130)
