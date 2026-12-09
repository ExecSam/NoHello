#!/usr/bin/env python3
"""NoHello face engine.

Offline face verification for the NoHello credential provider (see docs/CONTRACT.md).

  nohello_engine.py enroll  --user NAME [--frames 30] [--auto | --stream] [--timeout 120]
  nohello_engine.py verify  --user NAME [--timeout 10] [--stream]
  nohello_engine.py selftest
  nohello_engine.py cameras
  nohello_engine.py preview
  nohello_engine.py fetch-models
Common options: [--data-dir DIR] [--models-dir DIR] [--camera N] [--verbose]

--stream / cameras / preview speak the JSON Lines protocol in engine/PROTOCOL.md
(docs/CONTRACT-v2.md). Stream commands stop on "quit" (or EOF) on stdin -> exit 5.

Pipeline per frame: YuNet detect -> SFace align+embed -> cosine vs enrolled
-> MiniFASNetV2 anti-spoof (RGB, single frame) -> temporal micro-motion check.

HONEST SECURITY NOTE: this is an RGB-only webcam. MiniFASNet + the temporal check
raise the bar against printed photos, phone/monitor replays and frozen/static
injected frames, but they are NOT equivalent to IR/depth liveness (Windows Hello).
A good video replay or a 3D mask may pass. Password/PIN always remain available.
"""
from __future__ import annotations

import os

# Opening a UVC camera through MSMF is ~3x slower with hardware transforms enabled.
os.environ.setdefault("OPENCV_VIDEOIO_MSMF_ENABLE_HW_TRANSFORMS", "0")
os.environ.setdefault("OPENCV_LOG_LEVEL", "ERROR")

import argparse
import base64
import collections
import hashlib
import json
import logging
import logging.handlers
import re
import sys
import tempfile
import threading
import time
import urllib.request
from pathlib import Path

import cv2
import numpy as np

# --------------------------------------------------------------------------------------
# Tunables. Calibrated on a UGREEN CM930 at 640x480 (see engine/README or final report).
# --------------------------------------------------------------------------------------
DEFAULT_DATA_DIR = r"C:\ProgramData\NoHello"
FRAME_W, FRAME_H = 640, 480          # requested capture size; detector runs at this size

DET_SCORE_THRESHOLD = 0.85           # YuNet face confidence to accept a detection
MIN_FACE_PX = 80                     # reject faces narrower than this (too far / too small to trust)

# SFace cosine similarity (embeddings L2-normalised). OpenCV's reference threshold is 0.363
# (LFW). We are stricter because a false accept unlocks the account.
MATCH_THRESHOLD = 0.45
MATCH_K, MATCH_N = 4, 6              # need K qualifying frames among the last N evaluated frames

# MiniFASNetV2 P(real) per frame (softmax class 1). A frame only qualifies if >= this.
LIVE_THRESHOLD = 0.60
FAS_SCALE = 2.7                      # crop context around the face box (model was trained with 2.7)
FAS_INPUT = 80

# Temporal evidence. Over the last MOTION_WINDOW face frames we compute the std-dev of the
# 5 YuNet landmarks after removing translation and normalising by inter-ocular distance
# (i.e. shape/pose change, not just sliding). A living head always shows some micro-motion
# (breathing, blinks, saccades, small pose drift); a frozen/injected still frame shows none
# beyond detector noise. Measured (UGREEN CM930, 640x480): repeated identical frame = 0.0;
# live person sitting normally min 0.0063 / p10 0.0098 / median 0.016 over 106 frames.
# NOT yet measured: a printed photo held still in front of the real sensor.
MOTION_WINDOW = 8
MOTION_MIN = 0.004
# Median (over the window) of mean absolute pixel difference between consecutive face crops.
# Live frames measured 3-9; exactly repeated frames (virtual-camera stills, replayed buffers)
# are 0. Median, not min, because MSMF occasionally returns a duplicate frame (seen live).
FROZEN_DIFF_MAX = 0.3

ENROLL_MIN_LIVE = 0.50               # enrollment frames must look live too (reject photo enrolment)
ENROLL_POSES = [
    ("straight", "Look straight at the camera"),
    ("left", "Turn slightly left"),
    ("right", "Turn slightly right"),
    ("up", "Tilt your head slightly up"),
    ("down", "Tilt your head slightly down"),
]
POSE_YAW = 0.12                      # |nose offset| / inter-ocular distance to count as turned
POSE_PITCH_DELTA = 0.08              # pitch proxy change vs. "straight" to count as up/down
ENROLL_AUTO_STEP_SEC = 2.5           # --auto: max seconds per pose before accepting any pose

LOG_MAX_BYTES = 512 * 1024           # engine.log rotates at 512 KB, 1 backup -> <1 MB each
CAMERA_WARMUP_FRAMES = 2

EXIT_MATCH, EXIT_NOMATCH, EXIT_NOCAMERA, EXIT_NOTENROLLED, EXIT_ERROR, EXIT_CANCELLED = 0, 1, 2, 3, 4, 5

# Streaming protocol (PROTOCOL.md)
STREAM_MAX_FPS = 15
STREAM_JPEG_W = 640
STREAM_JPEG_QUALITY = 70
THUMB_W = 240
CAMERA_PROBE_MAX = 5                 # `cameras` probes indices 0..5
HINT_DARK_MEAN = 40                  # mean grey level (0-255) below which the scene is "dark"
HINT_TOOFAR_PX = 100                 # face narrower than this (at 640 px) -> "toofar"
HINT_TOOCLOSE_FRAC = 0.55            # face wider than this fraction of the frame -> "tooclose"
ENROLL_STREAM_POSE_SEC = 6.0         # --stream: accept any live pose after this long on one step
ENROLL_STREAM_TIMEOUT = 120.0        # --stream: give up after this long overall

ENGINE_DIR = Path(__file__).resolve().parent
MANIFEST = ENGINE_DIR / "models.json"
log = logging.getLogger("nohello")


class EngineError(Exception):
    pass


# --------------------------------------------------------------------------------------
# Infrastructure
# --------------------------------------------------------------------------------------
def setup_logging(data_dir: Path, verbose: bool) -> None:
    log.setLevel(logging.DEBUG if verbose else logging.INFO)
    try:
        (data_dir / "logs").mkdir(parents=True, exist_ok=True)
        h = logging.handlers.RotatingFileHandler(
            data_dir / "logs" / "engine.log", maxBytes=LOG_MAX_BYTES, backupCount=1, encoding="utf-8")
        h.setFormatter(logging.Formatter("%(asctime)s %(levelname)s [%(process)d] %(message)s"))
        log.addHandler(h)
    except OSError:
        log.addHandler(logging.NullHandler())


_out = None                          # private binary handle for protocol output (see claim_stdout)
_out_lock = threading.Lock()


def claim_stdout() -> None:
    """Keep the real stdout for our JSON lines only.

    The original fd 1 is duplicated into a private handle and fd 1 / sys.stdout are pointed at
    the null device, so nothing else (a stray print, native OpenCV/MSMF chatter) can corrupt the
    protocol stream. Output is UTF-8 with bare "\n" regardless of locale or `python -I`.
    No-op when there is no stdout (pythonw without redirected handles)."""
    global _out
    if _out is not None or sys.stdout is None:
        return
    try:
        sys.stdout.flush()
        fd = os.dup(sys.stdout.fileno())
        _out = open(fd, "wb", buffering=1 << 16)
        devnull = os.open(os.devnull, os.O_WRONLY)
        os.dup2(devnull, 1)
        os.close(devnull)
        sys.stdout = open(os.devnull, "w", encoding="utf-8")
    except (OSError, ValueError, AttributeError):
        _out = None


def emit(obj: dict) -> None:
    """Write exactly one JSON line to stdout (stdout may be None under pythonw)."""
    line = (json.dumps(obj, separators=(",", ":")) + "\n").encode("utf-8")
    with _out_lock:
        try:
            if _out is not None:
                _out.write(line)
                _out.flush()
            elif sys.stdout is not None:
                sys.stdout.write(line.decode("utf-8"))
                sys.stdout.flush()
        except (OSError, ValueError):
            pass


_watchers: list[threading.Thread] = []


class QuitWatcher:
    """Background reader for stream commands: "quit" (or EOF / a broken stdin) sets `.cancel`.

    Other lines are ignored. When the process has no stdin at all it cannot be cancelled this way
    (the caller must kill it), so nothing is started."""

    def __init__(self):
        self.cancel = threading.Event()
        stdin = sys.stdin
        if stdin is None:
            return
        try:
            stream = stdin.buffer
        except AttributeError:
            return
        t = threading.Thread(target=self._run, args=(stream,), name="stdin-quit", daemon=True)
        _watchers.append(t)
        t.start()

    def _run(self, stream) -> None:
        try:
            while True:
                line = stream.readline()
                if not line:
                    log.info("stdin closed -> cancel")
                    break
                if line.strip().lower() in (b"quit", b"q", b"exit", b"cancel"):
                    log.info("quit received on stdin")
                    break
        except (OSError, ValueError) as e:
            log.info("stdin error -> cancel: %s", e)
        self.cancel.set()

    @property
    def cancelled(self) -> bool:
        return self.cancel.is_set()


class Throttle:
    """True at most `fps` times per second."""

    def __init__(self, fps: float):
        self.period, self.last = 1.0 / fps, 0.0

    def ready(self) -> bool:
        now = time.monotonic()
        if now - self.last >= self.period:
            self.last = now
            return True
        return False


def safe_username(name: str) -> str:
    # Windows account names cannot contain these; also blocks path traversal.
    if not name or len(name) > 104 or re.search(r'[\\/\[\]:;|=,+*?<>"\x00-\x1f]', name) or name.strip(". ") == "":
        raise EngineError(f"invalid user name: {name!r}")
    return name


def sha256_file(p: Path) -> str:
    h = hashlib.sha256()
    with open(p, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def load_manifest() -> dict:
    with open(MANIFEST, "r", encoding="utf-8") as f:
        return json.load(f)["models"]


def resolve_models_dir(models_dir: str | None, data_dir: Path) -> Path:
    """--models-dir, else <engine dir>\\..\\models if it exists (bundled install), else <data-dir>\\models."""
    if models_dir:
        return Path(models_dir)
    bundled = ENGINE_DIR.parent / "models"
    if bundled.is_dir():
        return bundled
    return data_dir / "models"


def fetch_models(mdir: Path) -> int:
    mdir.mkdir(parents=True, exist_ok=True)
    out = {}
    for key, m in load_manifest().items():
        dst = mdir / m["file"]
        if dst.exists() and sha256_file(dst) == m["sha256"]:
            out[key] = "ok"
            continue
        log.info("downloading %s", m["url"])
        fd, tmp = tempfile.mkstemp(dir=mdir, suffix=".part")
        try:
            h = hashlib.sha256()
            req = urllib.request.Request(m["url"], headers={"User-Agent": "NoHello-engine"})
            with os.fdopen(fd, "wb") as f, urllib.request.urlopen(req, timeout=60) as r:
                while chunk := r.read(1 << 20):
                    h.update(chunk)
                    f.write(chunk)
            if h.hexdigest() != m["sha256"]:
                raise EngineError(f"SHA256 mismatch for {m['file']}: got {h.hexdigest()}")
            os.replace(tmp, dst)
            out[key] = "downloaded"
        finally:
            if os.path.exists(tmp):
                os.remove(tmp)
    log.info("fetch-models: %s", out)
    emit({"result": "ok", "models": out})
    return 0


def read_camera_index_from_registry() -> int:
    try:
        import winreg
        with winreg.OpenKey(winreg.HKEY_LOCAL_MACHINE, r"SOFTWARE\NoHello") as k:
            return int(winreg.QueryValueEx(k, "CameraIndex")[0])
    except (OSError, ImportError, ValueError):
        return 0


def open_camera(index: int):
    """MSMF first, then DSHOW (per contract). Returns (cap, backend_name) or (None, None)."""
    for backend, name in ((cv2.CAP_MSMF, "msmf"), (cv2.CAP_DSHOW, "dshow")):
        cap = cv2.VideoCapture(index, backend)
        if cap.isOpened():
            cap.set(cv2.CAP_PROP_FRAME_WIDTH, FRAME_W)
            cap.set(cv2.CAP_PROP_FRAME_HEIGHT, FRAME_H)
            ok = False
            for _ in range(CAMERA_WARMUP_FRAMES + 3):
                ok, frame = cap.read()
                if ok and frame is not None:
                    break
            if ok:
                return cap, name
        cap.release()
    return None, None


# --------------------------------------------------------------------------------------
# Models
# --------------------------------------------------------------------------------------
class FaceModels:
    def __init__(self, mdir: Path):
        manifest = load_manifest()
        paths = {}
        for key, m in manifest.items():
            p = mdir / m["file"]
            if not p.exists():
                raise EngineError(f"model missing: {p} (run fetch-models)")
            if sha256_file(p) != m["sha256"]:
                raise EngineError(f"model SHA256 mismatch: {p}")
            paths[key] = str(p)
        self.det = cv2.FaceDetectorYN.create(paths["detector"], "", (FRAME_W, FRAME_H),
                                             DET_SCORE_THRESHOLD, 0.3, 5000)
        self.rec = cv2.FaceRecognizerSF.create(paths["recognizer"], "")
        self.fas = cv2.dnn.readNetFromONNX(paths["antispoof"])
        self._det_size = (FRAME_W, FRAME_H)
        self.last_faces = []             # every detection from the last detect() call

    def detect(self, frame):
        """Return the largest face row (15 floats: box xywh, 5 landmarks, score) or None, and count."""
        h, w = frame.shape[:2]
        if self._det_size != (w, h):
            self.det.setInputSize((w, h))
            self._det_size = (w, h)
        _, faces = self.det.detect(frame)
        if faces is None or len(faces) == 0:
            self.last_faces = []
            return None, 0
        self.last_faces = list(faces)
        best = max(faces, key=lambda f: f[2] * f[3])
        return best, len(faces)

    def embed(self, frame, face) -> np.ndarray:
        crop = self.rec.alignCrop(frame, face)
        feat = self.rec.feature(crop).flatten().astype(np.float32)
        return feat / (np.linalg.norm(feat) + 1e-9)

    def liveness(self, frame, face) -> tuple[float, np.ndarray]:
        """MiniFASNetV2 P(real) on a 2.7x context crop (BGR, raw 0-255, 80x80)."""
        H, W = frame.shape[:2]
        x, y, bw, bh = [float(v) for v in face[:4]]
        scale = min((H - 1) / bh, (W - 1) / bw, FAS_SCALE)
        cx, cy, nw, nh = x + bw / 2, y + bh / 2, bw * scale, bh * scale
        x1, y1 = max(0, int(cx - nw / 2)), max(0, int(cy - nh / 2))
        x2, y2 = min(W - 1, int(cx + nw / 2)), min(H - 1, int(cy + nh / 2))
        crop = cv2.resize(frame[y1:y2 + 1, x1:x2 + 1], (FAS_INPUT, FAS_INPUT))
        blob = crop.astype(np.float32).transpose(2, 0, 1)[None]
        self.fas.setInput(blob)
        logits = self.fas.forward()[0].astype(np.float64)
        p = np.exp(logits - logits.max())
        p /= p.sum()
        return float(p[1]), crop


def norm_landmarks(face) -> np.ndarray:
    """5 landmarks, translation removed, scaled by inter-ocular distance."""
    lm = np.asarray(face[4:14], dtype=np.float64).reshape(5, 2)
    iod = np.linalg.norm(lm[0] - lm[1]) + 1e-6
    return (lm - lm.mean(axis=0)) / iod


def pose_proxy(face) -> tuple[float, float]:
    """(yaw, pitch) proxies from landmarks: nose offset from eye midpoint / inter-ocular distance.
    yaw is in image coordinates (camera is not mirrored)."""
    lm = np.asarray(face[4:14], dtype=np.float64).reshape(5, 2)
    re_, le, nose = lm[0], lm[1], lm[2]
    mid = (re_ + le) / 2
    iod = np.linalg.norm(le - re_) + 1e-6
    return float((nose[0] - mid[0]) / iod), float((nose[1] - mid[1]) / iod)


def face_ok(face, frame) -> bool:
    return face is not None and face[2] >= MIN_FACE_PX and face[14] >= DET_SCORE_THRESHOLD


def faces_path(data_dir: Path, user: str) -> Path:
    return data_dir / "faces" / f"{user}.npz"


# --------------------------------------------------------------------------------------
# Streaming helpers (PROTOCOL.md)
# --------------------------------------------------------------------------------------
def jpeg_b64(img, width: int) -> tuple[str, int, int]:
    """Resize to `width` (keeping aspect) and return (base64 JPEG, w, h)."""
    h, w = img.shape[:2]
    if w != width:
        img = cv2.resize(img, (width, max(1, round(h * width / w))), interpolation=cv2.INTER_AREA)
    ok, buf = cv2.imencode(".jpg", img, [cv2.IMWRITE_JPEG_QUALITY, STREAM_JPEG_QUALITY])
    if not ok:
        raise EngineError("JPEG encode failed")
    return base64.b64encode(buf.tobytes()).decode("ascii"), int(img.shape[1]), int(img.shape[0])


def frame_hint(frame, face, nfaces: int) -> str:
    """One user-facing positioning hint: ok | noface | multiple | tooclose | toofar | dark."""
    W = frame.shape[1]
    if float(cv2.cvtColor(frame, cv2.COLOR_BGR2GRAY).mean()) < HINT_DARK_MEAN:
        return "dark"
    if face is None:
        return "noface"
    if nfaces > 1:
        return "multiple"
    fw = float(face[2])
    if fw > HINT_TOOCLOSE_FRAC * W:
        return "tooclose"
    if fw < max(MIN_FACE_PX, HINT_TOOFAR_PX * W / FRAME_W):
        return "toofar"
    return "ok"


def frame_message(frame, faces, **extra) -> dict:
    """Protocol frame: mirrored JPEG for display; face boxes in the JPEG's (mirrored) pixel space."""
    W = frame.shape[1]
    b64, jw, jh = jpeg_b64(cv2.flip(frame, 1), min(STREAM_JPEG_W, W))
    k = jw / W
    out = []
    for f in faces:
        x, y, bw, bh = (float(v) for v in f[:4])
        out.append({"box": [round((W - x - bw) * k), round(y * k), round(bw * k), round(bh * k)],
                    "score": round(float(f[14]), 3)})
    msg = {"type": "frame", "jpeg": b64, "w": jw, "h": jh, "faces": out}
    msg.update(extra)
    return msg


def stream_error(message: str, code: str, exit_code: int) -> int:
    emit({"type": "error", "code": code, "message": message})
    return exit_code


# --------------------------------------------------------------------------------------
# Commands
# --------------------------------------------------------------------------------------
def cmd_selftest(args, data_dir: Path) -> int:
    t0 = time.perf_counter()
    models = FaceModels(args.models_path)
    t_models = time.perf_counter()
    idx = args.camera if args.camera is not None else read_camera_index_from_registry()
    cap, backend = open_camera(idx)
    if cap is None:
        emit({"result": "nocamera", "camera_index": idx, "ms": int((time.perf_counter() - t0) * 1000)})
        return EXIT_NOCAMERA
    try:
        ok, frame = cap.read()
    finally:
        cap.release()
    if not ok or frame is None:
        emit({"result": "nocamera", "camera_index": idx, "ms": int((time.perf_counter() - t0) * 1000)})
        return EXIT_NOCAMERA
    face, n = models.detect(frame)
    res = {"result": "ok", "camera_index": idx, "backend": backend,
           "frame": [int(frame.shape[1]), int(frame.shape[0])], "faces": n,
           "models_ms": int((t_models - t0) * 1000), "ms": int((time.perf_counter() - t0) * 1000)}
    if face is not None:
        res["face_score"] = round(float(face[14]), 3)
        res["live"] = round(models.liveness(frame, face)[0], 3)
    log.info("selftest %s", res)
    emit(res)
    return 0


def pose_matches(pose: str, face, base_pitch) -> tuple[bool, float]:
    """Is the face in the requested enrolment pose? Returns (good, pitch)."""
    yaw, pitch = pose_proxy(face)
    if pose == "straight":
        return abs(yaw) < POSE_YAW, pitch
    if pose in ("left", "right"):
        # User turns left -> nose moves to image-right in unmirrored frame (+yaw).
        return (yaw > POSE_YAW if pose == "left" else yaw < -POSE_YAW), pitch
    bp = base_pitch if base_pitch is not None else pitch
    return ((pitch < bp - POSE_PITCH_DELTA) if pose == "up" else (pitch > bp + POSE_PITCH_DELTA)), pitch


def save_enrollment(data_dir: Path, user: str, embeds, lives, captured: dict, backend) -> dict:
    """Atomically write faces\\<user>.npz (temp file + os.replace) and return the summary."""
    E = np.stack(embeds).astype(np.float32)
    # consistency check: every capture should resemble the centroid (catches a second person)
    centroid = E.mean(axis=0)
    centroid /= np.linalg.norm(centroid)
    sims = E @ centroid
    fdir = data_dir / "faces"
    fdir.mkdir(parents=True, exist_ok=True)
    dst = faces_path(data_dir, user)
    tmp = dst.with_suffix(".tmp.npz")
    try:
        np.savez(tmp, embeddings=E, version=np.int32(1), created=np.float64(time.time()),
                 recognizer_sha256=load_manifest()["recognizer"]["sha256"])
        os.replace(tmp, dst)
    finally:
        if tmp.exists():
            tmp.unlink()
    res = {"result": "ok", "user": user, "frames": int(len(E)), "poses": captured, "backend": backend,
           "min_self_sim": round(float(sims.min()), 3), "mean_live": round(float(np.mean(lives)), 3)}
    log.info("enroll %s", res)
    return res


def cmd_enroll(args, data_dir: Path) -> int:
    if args.stream:
        return cmd_enroll_stream(args, data_dir)
    user = safe_username(args.user)
    models = FaceModels(args.models_path)
    idx = args.camera if args.camera is not None else read_camera_index_from_registry()
    cap, backend = open_camera(idx)
    if cap is None:
        emit({"result": "nocamera"})
        return EXIT_NOCAMERA
    per_pose = max(1, int(np.ceil(args.frames / len(ENROLL_POSES))))
    win = "NoHello enrolment"
    embeds, lives, captured = [], [], {}
    base_pitch = None
    cancelled = False
    try:
        cv2.namedWindow(win, cv2.WINDOW_AUTOSIZE)
        started = args.auto
        for pose, prompt in ENROLL_POSES:
            got, last_t, step_t0 = 0, 0.0, time.monotonic()
            while got < per_pose:
                ok, frame = cap.read()
                if not ok or frame is None:
                    raise EngineError("camera read failed")
                face, nfaces = models.detect(frame)
                view = cv2.flip(frame, 1)  # mirror for the user only
                status, colour = "No face", (0, 0, 255)
                if nfaces > 1:
                    status = "More than one face - only you please"
                elif face_ok(face, frame):
                    pose_good, pitch = pose_matches(pose, face, base_pitch)
                    if args.auto and time.monotonic() - step_t0 > ENROLL_AUTO_STEP_SEC:
                        pose_good = True
                    live, _ = models.liveness(frame, face)
                    if not started:
                        status, colour = "Press SPACE to start", (0, 255, 255)
                    elif live < ENROLL_MIN_LIVE:
                        status, colour = f"Liveness low ({live:.2f}) - improve lighting", (0, 128, 255)
                    elif not pose_good:
                        status, colour = "Adjust pose...", (0, 200, 255)
                    elif time.monotonic() - last_t > 0.12:
                        embeds.append(models.embed(frame, face))
                        lives.append(live)
                        got += 1
                        last_t = time.monotonic()
                        if pose == "straight":
                            base_pitch = pitch if base_pitch is None else 0.8 * base_pitch + 0.2 * pitch
                        status, colour = f"Captured {got}/{per_pose}", (0, 255, 0)
                    x, y, w, h = [int(v) for v in face[:4]]
                    fx = frame.shape[1] - x - w
                    cv2.rectangle(view, (fx, y), (fx + w, y + h), colour, 2)
                cv2.putText(view, prompt, (12, 32), cv2.FONT_HERSHEY_SIMPLEX, 0.8, (255, 255, 255), 2)
                cv2.putText(view, status, (12, 64), cv2.FONT_HERSHEY_SIMPLEX, 0.7, colour, 2)
                cv2.putText(view, f"{len(embeds)}/{per_pose * len(ENROLL_POSES)}  ESC=cancel",
                            (12, view.shape[0] - 14), cv2.FONT_HERSHEY_SIMPLEX, 0.6, (200, 200, 200), 1)
                cv2.imshow(win, view)
                key = cv2.waitKey(1) & 0xFF
                if key == 27:
                    cancelled = True
                    break
                if key == 32:
                    started = True
                if not started:
                    step_t0 = time.monotonic()
            captured[pose] = got
            if cancelled:
                break
    finally:
        cap.release()
        cv2.destroyAllWindows()
    if cancelled or len(embeds) < len(ENROLL_POSES):
        emit({"result": "error", "reason": "cancelled" if cancelled else "too few frames"})
        return EXIT_ERROR
    emit(save_enrollment(data_dir, user, embeds, lives, captured, backend))
    return 0


def cmd_enroll_stream(args, data_dir: Path) -> int:
    """Headless enrolment for the onboarding app: starts at once, streams frames + pose prompts."""
    user = safe_username(args.user)
    quit_ = QuitWatcher()
    models = FaceModels(args.models_path)
    idx = args.camera if args.camera is not None else read_camera_index_from_registry()
    cap, backend = open_camera(idx)
    if cap is None:
        return stream_error(f"camera {idx} could not be opened", "nocamera", EXIT_NOCAMERA)
    steps = len(ENROLL_POSES)
    per_pose = max(1, int(np.ceil(args.frames / steps)))
    total = per_pose * steps
    timeout = args.timeout if args.timeout is not None else ENROLL_STREAM_TIMEOUT
    deadline = time.monotonic() + timeout
    throttle = Throttle(STREAM_MAX_FPS)
    embeds, lives, captured = [], [], {}
    base_pitch = None
    outcome, message = "ok", ""
    try:
        for step, (pose, prompt) in enumerate(ENROLL_POSES):
            got, last_t, step_t0 = 0, 0.0, time.monotonic()
            while got < per_pose:
                if quit_.cancelled:
                    outcome, message = "cancelled", "cancelled by user"
                    break
                if time.monotonic() > deadline:
                    outcome, message = "error", f"timed out after {timeout:g}s - not enough usable frames"
                    break
                ok, frame = cap.read()
                if not ok or frame is None:
                    raise EngineError("camera read failed")
                face, nfaces = models.detect(frame)
                hint = frame_hint(frame, face, nfaces)
                live, status = None, "searching"
                if nfaces == 1 and face_ok(face, frame):
                    pose_good, pitch = pose_matches(pose, face, base_pitch)
                    # Never stall onboarding on a pose the user cannot hit: after a while accept any.
                    if time.monotonic() - step_t0 > ENROLL_STREAM_POSE_SEC:
                        pose_good = True
                    live, _ = models.liveness(frame, face)
                    if live < ENROLL_MIN_LIVE:
                        status = "lowlive"
                    elif not pose_good:
                        status = "pose"
                    else:
                        status = "capturing"
                    if status == "capturing" and time.monotonic() - last_t > 0.12:
                        embeds.append(models.embed(frame, face))
                        lives.append(live)
                        got += 1
                        last_t = time.monotonic()
                        if pose == "straight":
                            base_pitch = pitch if base_pitch is None else 0.8 * base_pitch + 0.2 * pitch
                if throttle.ready():
                    emit(frame_message(frame, models.last_faces, step=step, steps=steps, pose=pose,
                                       prompt=prompt, progress=round(len(embeds) / total, 3),
                                       captured=len(embeds), hint=hint, status=status,
                                       live=None if live is None else round(live, 3)))
            captured[pose] = got
            if outcome != "ok":
                break
    finally:
        cap.release()
    if outcome == "cancelled":
        log.info("enroll --stream cancelled user=%s frames=%d", user, len(embeds))
        emit({"type": "done", "result": "cancelled", "frames": len(embeds), "message": message})
        return EXIT_CANCELLED
    if outcome != "ok" or len(embeds) < steps:
        log.warning("enroll --stream failed user=%s: %s", user, message)
        emit({"type": "done", "result": "error", "frames": len(embeds), "message": message or "too few frames"})
        return EXIT_ERROR
    res = save_enrollment(data_dir, user, embeds, lives, captured, backend)
    res.pop("result")
    emit({"type": "done", "result": "ok", "message": f"enrolled {res['frames']} frames", **res})
    return 0


def probe_camera(index: int):
    """Open camera `index` the same way verify does; return its info dict or None."""
    cap, backend = open_camera(index)
    if cap is None:
        return None
    try:
        frame = None
        for _ in range(3):  # a couple of frames so auto-exposure settles a little
            ok, f = cap.read()
            if ok and f is not None:
                frame = f
    finally:
        cap.release()
    if frame is None:
        return None
    thumb, _, _ = jpeg_b64(cv2.flip(frame, 1), THUMB_W)
    return {"index": index, "w": int(frame.shape[1]), "h": int(frame.shape[0]), "backend": backend,
            "thumb": thumb}


def cmd_cameras(args, data_dir: Path) -> int:
    t0 = time.perf_counter()
    cams = []
    for i in range(CAMERA_PROBE_MAX + 1):
        info = probe_camera(i)
        log.info("cameras: index %d -> %s", i, "ok" if info else "none")
        if info:
            cams.append(info)
    emit({"type": "cameras", "cameras": cams, "ms": int((time.perf_counter() - t0) * 1000)})
    return 0


def cmd_preview(args, data_dir: Path) -> int:
    quit_ = QuitWatcher()
    models = FaceModels(args.models_path)
    idx = args.camera if args.camera is not None else read_camera_index_from_registry()
    cap, backend = open_camera(idx)
    if cap is None:
        return stream_error(f"camera {idx} could not be opened", "nocamera", EXIT_NOCAMERA)
    throttle = Throttle(STREAM_MAX_FPS)
    frames, misses = 0, 0
    log.info("preview camera=%d backend=%s", idx, backend)
    try:
        while not quit_.cancelled:
            ok, frame = cap.read()
            if not ok or frame is None:
                misses += 1
                if misses > 50:
                    raise EngineError("camera stopped delivering frames")
                continue
            misses = 0
            if not throttle.ready():
                continue
            face, nfaces = models.detect(frame)
            emit(frame_message(frame, models.last_faces, hint=frame_hint(frame, face, nfaces)))
            frames += 1
    finally:
        cap.release()
    log.info("preview stopped after %d frames", frames)
    emit({"type": "done", "result": "cancelled", "frames": frames, "message": "preview stopped"})
    return EXIT_CANCELLED


def cmd_verify(args, data_dir: Path) -> int:
    t0 = time.perf_counter()
    stream = args.stream
    quit_ = QuitWatcher() if stream else None
    user = safe_username(args.user)
    fp = faces_path(data_dir, user)
    if not fp.exists():
        log.info("verify user=%s not enrolled", user)
        if stream:
            return stream_error(f"user {user} is not enrolled", "notenrolled", EXIT_NOTENROLLED)
        emit({"result": "error", "score": 0.0, "live": 0.0, "ms": int((time.perf_counter() - t0) * 1000)})
        return EXIT_NOTENROLLED
    with np.load(fp, allow_pickle=False) as z:
        enrolled = z["embeddings"].astype(np.float32)
    # Reject malformed/tampered enrolments: every stored vector must be finite and unit length,
    # otherwise inf/huge values could push the cosine score past the threshold for any face.
    if (enrolled.ndim != 2 or enrolled.shape[0] < 1 or enrolled.shape[1] < 1
            or not np.all(np.isfinite(enrolled))
            or not np.allclose(np.linalg.norm(enrolled, axis=1), 1.0, atol=1e-3)):
        raise ValueError("enrolled embeddings are malformed (not finite unit vectors)")
    models = FaceModels(args.models_path)
    t_models = time.perf_counter()
    idx = args.camera if args.camera is not None else read_camera_index_from_registry()
    cap, backend = open_camera(idx)
    t_cam = time.perf_counter()
    if cap is None:
        log.warning("verify: no camera (index %d)", idx)
        if stream:
            return stream_error(f"camera {idx} could not be opened", "nocamera", EXIT_NOCAMERA)
        emit({"result": "nocamera", "score": 0.0, "live": 0.0, "ms": int((t_cam - t0) * 1000)})
        return EXIT_NOCAMERA

    recent = collections.deque(maxlen=MATCH_N)        # (score, live, qualifies)
    shapes = collections.deque(maxlen=MOTION_WINDOW)  # normalised landmarks
    diffs = collections.deque(maxlen=MOTION_WINDOW)
    prev_crop = None
    best_score, best_live, faces_seen, frames = 0.0, 0.0, 0, 0
    result, motion = "timeout", 0.0
    deadline = t0 + args.timeout
    throttle = Throttle(STREAM_MAX_FPS)

    def send_frame(frame, face, nfaces, score=0.0, live=0.0, matched=False):
        if stream and throttle.ready():
            emit(frame_message(frame, models.last_faces, hint=frame_hint(frame, face, nfaces),
                               score=round(score, 4), live=round(live, 4), matched=matched,
                               qualified=int(sum(q for *_, q in recent)), need=MATCH_K,
                               remaining=round(max(0.0, deadline - time.perf_counter()), 1)))

    try:
        while time.perf_counter() < deadline:
            if quit_ is not None and quit_.cancelled:
                result = "cancelled"
                break
            ok, frame = cap.read()
            if not ok or frame is None:
                continue
            frames += 1
            face, nfaces = models.detect(frame)
            if not face_ok(face, frame):
                send_frame(frame, face, nfaces)
                continue
            faces_seen += 1
            score = float(np.max(enrolled @ models.embed(frame, face)))
            live, crop = models.liveness(frame, face)
            gray = cv2.cvtColor(crop, cv2.COLOR_BGR2GRAY).astype(np.float32)
            if prev_crop is not None:
                diffs.append(float(np.mean(np.abs(gray - prev_crop))))
            prev_crop = gray
            shapes.append(norm_landmarks(face))
            qualifies = score >= MATCH_THRESHOLD and live >= LIVE_THRESHOLD
            recent.append((score, live, qualifies))
            best_score, best_live = max(best_score, score), max(best_live, live)
            motion = float(np.mean(np.std(np.stack(shapes), axis=0))) if len(shapes) >= 3 else 0.0
            frozen = len(diffs) >= 2 and float(np.median(diffs)) < FROZEN_DIFF_MAX
            log.debug("f=%d score=%.3f live=%.3f motion=%.4f diff=%.2f n=%d",
                      frames, score, live, motion, diffs[-1] if diffs else -1, nfaces)
            send_frame(frame, face, nfaces, score, live, score >= MATCH_THRESHOLD)
            if (sum(q for *_, q in recent) >= MATCH_K and len(shapes) >= MOTION_WINDOW
                    and motion >= MOTION_MIN and not frozen):
                result = "match"
                break
    finally:
        cap.release()
    if result not in ("match", "cancelled") and faces_seen > 0:
        result = "nomatch"
    q = [r for r in recent if r[2]] or list(recent)
    out_score = float(np.mean([r[0] for r in q])) if q else best_score
    out_live = float(np.mean([r[1] for r in q])) if q else best_live
    ms = int((time.perf_counter() - t0) * 1000)
    log.info("verify user=%s result=%s score=%.3f live=%.3f motion=%.4f frames=%d faces=%d backend=%s "
             "models_ms=%d camera_ms=%d total_ms=%d", user, result, out_score, out_live, motion, frames,
             faces_seen, backend, int((t_models - t0) * 1000), int((t_cam - t_models) * 1000), ms)
    out = {"result": result, "score": round(out_score, 4), "live": round(out_live, 4), "ms": ms}
    if stream:
        out = {"type": "result", **out, "frames": frames, "faces": faces_seen, "motion": round(motion, 4)}
    emit(out)
    if result == "cancelled":
        return EXIT_CANCELLED
    return EXIT_MATCH if result == "match" else EXIT_NOMATCH


class _Parser(argparse.ArgumentParser):
    """Usage errors exit 4 with a JSON line (argparse's default exit 2 would read as "no camera")."""

    def error(self, message):
        emit({"type": "error", "code": "usage", "result": "error", "message": message})
        sys.exit(EXIT_ERROR)


def main(argv=None) -> int:
    ap = _Parser(prog="nohello_engine")
    sub = ap.add_subparsers(dest="cmd", required=True)
    common = _Parser(add_help=False)
    common.add_argument("--data-dir", default=DEFAULT_DATA_DIR)
    common.add_argument("--models-dir", default=None,
                        help="default: <engine>\\..\\models if present, else <data-dir>\\models")
    common.add_argument("--camera", type=int, default=None, help="override HKLM CameraIndex")
    common.add_argument("--verbose", action="store_true", help="per-frame debug lines in engine.log")
    p = sub.add_parser("enroll", parents=[common])
    p.add_argument("--user", required=True)
    p.add_argument("--frames", type=int, default=30)
    p.add_argument("--auto", action="store_true", help="no keypress needed; relaxes pose gating (testing)")
    p.add_argument("--stream", action="store_true", help="headless JSON Lines enrolment (PROTOCOL.md)")
    p.add_argument("--timeout", type=float, default=None,
                   help=f"--stream only: overall limit in seconds (default {ENROLL_STREAM_TIMEOUT:g})")
    p = sub.add_parser("verify", parents=[common])
    p.add_argument("--user", required=True)
    p.add_argument("--timeout", type=float, default=10)
    p.add_argument("--stream", action="store_true", help="JSON Lines frames + final result (PROTOCOL.md)")
    sub.add_parser("selftest", parents=[common])
    sub.add_parser("fetch-models", parents=[common])
    sub.add_parser("cameras", parents=[common])
    sub.add_parser("preview", parents=[common])
    args = ap.parse_args(argv)

    stream = args.cmd in ("cameras", "preview") or getattr(args, "stream", False)
    claim_stdout()
    data_dir = Path(args.data_dir)
    setup_logging(data_dir, args.verbose)
    args.models_path = resolve_models_dir(args.models_dir, data_dir)
    log.info("start cmd=%s user=%s stream=%s models=%s python=%s", args.cmd, getattr(args, "user", "-"),
             stream, args.models_path, sys.version.split()[0])
    commands = {"fetch-models": lambda a, d: fetch_models(a.models_path), "selftest": cmd_selftest,
                "enroll": cmd_enroll, "verify": cmd_verify, "cameras": cmd_cameras, "preview": cmd_preview}
    try:
        return commands[args.cmd](args, data_dir)
    except KeyboardInterrupt:
        log.info("interrupted")
        if stream:
            emit({"type": "error", "code": "cancelled", "message": "interrupted"})
        return EXIT_CANCELLED
    except Exception as e:  # never crash without the JSON line the CP / app expects
        log.exception("fatal: %s", e)
        if stream:
            emit({"type": "error", "code": "error", "message": str(e) or type(e).__name__})
        else:
            emit({"result": "error", "score": 0.0, "live": 0.0, "ms": 0})
        return EXIT_ERROR


def run() -> None:
    rc = main()
    if any(t.is_alive() for t in _watchers):
        # A daemon thread still blocked in a stdin read makes CPython 3.14 finalization crash on
        # Windows (0xC0000005 instead of our exit code). Everything is flushed; leave directly.
        with _out_lock:
            try:
                if _out is not None:
                    _out.flush()
            except (OSError, ValueError):
                pass
        logging.shutdown()
        os._exit(rc)
    sys.exit(rc)


if __name__ == "__main__":
    run()
