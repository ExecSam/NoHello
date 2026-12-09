#!/usr/bin/env python3
"""Exercise the NoHello engine streaming protocol (engine/PROTOCOL.md) end to end, for real.

Runs the engine exactly like the app does (`<python> -I -B nohello_engine.py ...`, stdout piped,
stdin piped) and checks every stdout line is a JSON object of a known shape.

  python stream_check.py --python <python.exe> --data-dir DIR [--models-dir DIR] [--camera N] TEST...

TESTS
  cameras        exit 0, one "cameras" line, every thumbnail decodes as a JPEG
  preview        ~--seconds of frames, then "quit": exit 5 within 2 s, camera re-opens at once
  preview-eof    same but closes stdin instead of writing quit
  enroll         enroll --stream --user USER: frames with step/prompt/progress, "done" ok, exit 0, faces file written
  verify         verify --stream --user USER: frames with score/live/matched, "result" match, exit 0
  cancel-enroll  enroll --stream for a fresh user, quit after --cancel-after s: exit 5, "done" cancelled, no faces file
  v1-verify      plain verify (CP path, stdin closed): exactly one JSON line, v1 fields, exit 0 on match
  all            every test above, in that order

Needs opencv-python + numpy in the interpreter running this script (for JPEG decode / camera re-open).
Prints one JSON summary line per test; exit code 0 only if every test passed.
"""
from __future__ import annotations

import argparse
import base64
import json
import queue
import subprocess
import sys
import threading
import time
from collections import Counter
from pathlib import Path

ENGINE = Path(__file__).resolve().parent.parent / "nohello_engine.py"
FRAME_KEYS = {"type", "jpeg", "w", "h", "faces"}
BAD: list[str] = []                  # non-JSON / badly terminated stdout lines from any engine run


def decode_jpeg(b64: str):
    import cv2
    import numpy as np
    raw = base64.b64decode(b64, validate=True)
    if raw[:2] != b"\xff\xd8":
        raise AssertionError("not a JPEG (no SOI marker)")
    img = cv2.imdecode(np.frombuffer(raw, np.uint8), cv2.IMREAD_COLOR)
    if img is None:
        raise AssertionError("JPEG did not decode")
    return img


class Engine:
    """One engine process; stdout lines are parsed on a reader thread."""

    def __init__(self, opts, *cmd, stdin=subprocess.PIPE):
        argv = [opts.python, "-I", "-B", str(opts.engine), *cmd, "--data-dir", opts.data_dir]
        if opts.models_dir:
            argv += ["--models-dir", opts.models_dir]
        if opts.camera is not None:
            argv += ["--camera", str(opts.camera)]
        self.argv = argv
        self.t0 = time.monotonic()
        self.p = subprocess.Popen(argv, stdin=stdin, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                                  creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))
        self.q: queue.Queue = queue.Queue()
        self.lines: list[dict] = []
        self.stderr = b""
        threading.Thread(target=self._read, daemon=True).start()
        threading.Thread(target=self._read_err, daemon=True).start()

    def _read(self):
        for raw in self.p.stdout:
            try:
                obj = json.loads(raw.decode("utf-8"))
                if not isinstance(obj, dict):
                    raise ValueError("not an object")
                if not raw.endswith(b"\n") or raw.endswith(b"\r\n"):
                    BAD.append("line ending: " + repr(raw[-4:]))
                self.q.put(obj)
            except ValueError as e:
                BAD.append(f"{e}: {raw[:120]!r}")
        self.q.put(None)

    def _read_err(self):
        self.stderr = self.p.stderr.read()

    def messages(self, until: float | None = None):
        """Yield parsed messages until EOF (or until monotonic time `until`)."""
        while True:
            timeout = None if until is None else max(0.0, until - time.monotonic())
            try:
                m = self.q.get(timeout=timeout)
            except queue.Empty:
                return
            if m is None:
                return
            self.lines.append(m)
            yield m

    def quit(self, close=False):
        try:
            if not close:
                self.p.stdin.write(b"quit\n")
                self.p.stdin.flush()
            self.p.stdin.close()
        except OSError:
            pass

    def wait(self, timeout=60.0) -> int:
        try:
            return self.p.wait(timeout)
        except subprocess.TimeoutExpired:
            self.p.kill()
            raise AssertionError(f"engine did not exit within {timeout}s")


def check_frame(m: dict, decode=False):
    missing = FRAME_KEYS - m.keys()
    assert not missing, f"frame missing {missing}"
    for f in m["faces"]:
        assert len(f["box"]) == 4 and 0 <= f["score"] <= 1, f"bad face {f}"
    if decode:
        img = decode_jpeg(m["jpeg"])
        assert (img.shape[1], img.shape[0]) == (m["w"], m["h"]), "jpeg size != w/h"


def fps(frames: list[float]) -> float:
    return round((len(frames) - 1) / (frames[-1] - frames[0]), 1) if len(frames) > 1 else 0.0


# ---------------------------------------------------------------------------------------------
def t_cameras(o):
    e = Engine(o, "cameras", stdin=subprocess.DEVNULL)
    msgs = list(e.messages())
    rc = e.wait()
    assert rc == 0, f"exit {rc}"
    assert len(msgs) == 1 and msgs[0]["type"] == "cameras", f"expected one cameras line, got {msgs}"
    cams = msgs[0]["cameras"]
    out = []
    for c in cams:
        img = decode_jpeg(c["thumb"])
        assert img.shape[1] == 240, f"thumb width {img.shape[1]}"
        out.append({"index": c["index"], "w": c["w"], "h": c["h"], "backend": c.get("backend"),
                    "thumb": f"{img.shape[1]}x{img.shape[0]}"})
    return {"cameras": out, "engine_ms": msgs[0].get("ms"), "exit": rc}


def t_preview(o, close=False):
    e = Engine(o, "preview")
    times, hints, first = [], Counter(), None
    for m in e.messages(until=time.monotonic() + o.seconds + 15):
        if m["type"] == "error":
            raise AssertionError(f"engine error: {m}")
        if m["type"] == "frame":
            check_frame(m, decode=first is None)
            assert "hint" in m
            first = first or time.monotonic() - e.t0
            times.append(time.monotonic())
            hints[m["hint"]] += 1
            if times[-1] - times[0] >= o.seconds:
                break
    assert times, "no frames"
    tq = time.monotonic()
    e.quit(close=close)
    tail = list(e.messages())
    rc = e.wait(10)
    stop_ms = int((time.monotonic() - tq) * 1000)
    assert rc == 5, f"exit {rc} (want 5)"
    assert tail and tail[-1]["type"] == "done" and tail[-1]["result"] == "cancelled", f"tail {tail[-1:]}"
    assert stop_ms < 2000, f"took {stop_ms} ms to stop"
    # camera must be free again right away
    import cv2
    t = time.monotonic()
    cap = cv2.VideoCapture(o.camera or 0, cv2.CAP_MSMF)
    ok = cap.isOpened() and cap.read()[0]
    cap.release()
    reopen_ms = int((time.monotonic() - t) * 1000)
    assert ok, "camera could not be re-opened after preview"
    return {"frames": len(times), "fps": fps(times), "first_frame_s": round(first, 2), "hints": dict(hints),
            "stop_ms": stop_ms, "reopen_ms": reopen_ms, "exit": rc, "via": "eof" if close else "quit"}


def t_enroll(o):
    fp = Path(o.data_dir) / "faces" / f"{o.user}.npz"
    before = fp.stat().st_mtime if fp.exists() else None
    e = Engine(o, "enroll", "--user", o.user, "--stream")
    times, steps, statuses, hints, done = [], [], Counter(), Counter(), None
    last_progress = -1.0
    for m in e.messages(until=time.monotonic() + 180):
        if m["type"] == "frame":
            check_frame(m, decode=not times)
            for k in ("step", "steps", "prompt", "progress", "hint", "status"):
                assert k in m, f"frame missing {k}"
            assert m["progress"] >= last_progress, "progress went backwards"
            last_progress = m["progress"]
            times.append(time.monotonic())
            if not steps or steps[-1][0] != m["step"]:
                steps.append((m["step"], m["prompt"], round(times[-1] - e.t0, 1)))
            statuses[m["status"]] += 1
            hints[m["hint"]] += 1
        elif m["type"] in ("done", "error"):
            done = m
    rc = e.wait()
    assert done and done["type"] == "done" and done["result"] == "ok", f"final {done}"
    assert rc == 0, f"exit {rc}"
    assert fp.exists() and fp.stat().st_mtime != before, "faces file not (re)written"
    return {"exit": rc, "frames_streamed": len(times), "fps": fps(times), "steps": steps,
            "statuses": dict(statuses), "hints": dict(hints),
            "done": {k: v for k, v in done.items() if k != "type"}, "secs": round(time.monotonic() - e.t0, 1)}


def t_verify(o):
    e = Engine(o, "verify", "--user", o.user, "--stream", "--timeout", str(o.timeout))
    times, result, peak = [], None, 0.0
    for m in e.messages():
        if m["type"] == "frame":
            check_frame(m, decode=not times)
            for k in ("score", "live", "matched", "hint"):
                assert k in m, f"frame missing {k}"
            times.append(time.monotonic())
            peak = max(peak, m["score"])
        elif m["type"] in ("result", "error"):
            result = m
    rc = e.wait()
    assert result and result["type"] == "result", f"final {result}"
    assert result["result"] == "match" and rc == 0, f"result {result} exit {rc}"
    return {"exit": rc, "frames_streamed": len(times), "fps": fps(times), "peak_frame_score": peak,
            "result": {k: v for k, v in result.items() if k != "type"}}


def t_cancel_enroll(o):
    user = o.user + "CancelTest"
    faces = Path(o.data_dir) / "faces"
    fp = faces / f"{user}.npz"
    if fp.exists():
        fp.unlink()
    e = Engine(o, "enroll", "--user", user, "--stream")
    progress = 0.0
    for m in e.messages(until=time.monotonic() + 60):
        if m["type"] == "frame":
            progress = m["progress"]
            if time.monotonic() - e.t0 >= o.cancel_after:
                break
        elif m["type"] in ("done", "error"):
            raise AssertionError(f"ended before cancel: {m}")
    tq = time.monotonic()
    e.quit()
    tail = list(e.messages())
    rc = e.wait(10)
    stop_ms = int((time.monotonic() - tq) * 1000)
    assert rc == 5, f"exit {rc} (want 5)"
    assert tail and tail[-1] == {**tail[-1], "type": "done", "result": "cancelled"}, f"tail {tail[-1:]}"
    leftovers = [p.name for p in faces.glob(f"{user}*")] if faces.exists() else []
    assert not leftovers, f"partial files left: {leftovers}"
    return {"exit": rc, "progress_at_cancel": progress, "stop_ms": stop_ms, "done": tail[-1],
            "faces_files_for_user": leftovers}


def t_v1_verify(o):
    e = Engine(o, "verify", "--user", o.user, "--timeout", str(o.timeout), stdin=subprocess.DEVNULL)
    msgs = list(e.messages())
    rc = e.wait()
    assert len(msgs) == 1, f"v1 verify printed {len(msgs)} lines"
    m = msgs[0]
    assert set(m) == {"result", "score", "live", "ms"}, f"v1 keys changed: {sorted(m)}"
    assert (rc == 0) == (m["result"] == "match"), f"exit {rc} vs {m}"
    assert m["result"] == "match", f"no match: {m}"
    return {"exit": rc, "line": m}


TESTS = {"cameras": t_cameras, "preview": t_preview, "preview-eof": lambda o: t_preview(o, close=True),
         "enroll": t_enroll, "verify": t_verify, "cancel-enroll": t_cancel_enroll, "v1-verify": t_v1_verify}


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("tests", nargs="+", choices=[*TESTS, "all"])
    ap.add_argument("--python", default=sys.executable, help="interpreter to run the engine with")
    ap.add_argument("--engine", default=str(ENGINE))
    ap.add_argument("--data-dir", required=True)
    ap.add_argument("--models-dir")
    ap.add_argument("--camera", type=int)
    ap.add_argument("--user", default="StreamCheck")
    ap.add_argument("--seconds", type=float, default=3.0, help="preview duration")
    ap.add_argument("--cancel-after", type=float, default=4.0)
    ap.add_argument("--timeout", type=float, default=10.0, help="verify timeout")
    o = ap.parse_args()
    names = list(TESTS) if "all" in o.tests else o.tests
    failed = 0
    for name in names:
        t = time.monotonic()
        BAD.clear()
        try:
            info = TESTS[name](o)
            assert not BAD, f"malformed stdout lines: {BAD[:3]}"
            status = "PASS"
        except Exception as ex:  # report and carry on with the next test
            info, status = {"error": f"{type(ex).__name__}: {ex}"}, "FAIL"
            failed += 1
        print(json.dumps({"test": name, "status": status, "secs": round(time.monotonic() - t, 1), **info}),
              flush=True)
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
