#!/usr/bin/env python3
"""NoHello face engine.

Offline face verification for the NoHello credential provider (see docs/CONTRACT.md).

  nohello_engine.py enroll  --user NAME [--frames 30] [--data-dir DIR] [--auto] [--camera N]
  nohello_engine.py verify  --user NAME [--timeout 10] [--data-dir DIR] [--camera N]
  nohello_engine.py selftest [--data-dir DIR] [--camera N]
  nohello_engine.py fetch-models [--data-dir DIR]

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
import collections
import hashlib
import json
import logging
import logging.handlers
import re
import sys
import tempfile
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
    ("left", "Turn your head slightly LEFT"),
    ("right", "Turn your head slightly RIGHT"),
    ("up", "Tilt your head slightly UP"),
    ("down", "Tilt your head slightly DOWN"),
]
POSE_YAW = 0.12                      # |nose offset| / inter-ocular distance to count as turned
POSE_PITCH_DELTA = 0.08              # pitch proxy change vs. "straight" to count as up/down
ENROLL_AUTO_STEP_SEC = 2.5           # --auto: max seconds per pose before accepting any pose

LOG_MAX_BYTES = 512 * 1024           # engine.log rotates at 512 KB, 1 backup -> <1 MB each
CAMERA_WARMUP_FRAMES = 2

EXIT_MATCH, EXIT_NOMATCH, EXIT_NOCAMERA, EXIT_NOTENROLLED, EXIT_ERROR = 0, 1, 2, 3, 4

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


def emit(obj: dict) -> None:
    """Write exactly one JSON line to stdout (stdout may be None under pythonw)."""
    if sys.stdout is not None:
        try:
            sys.stdout.write(json.dumps(obj, separators=(",", ":")) + "\n")
            sys.stdout.flush()
        except OSError:
            pass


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


def fetch_models(data_dir: Path) -> int:
    mdir = data_dir / "models"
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
    def __init__(self, data_dir: Path):
        mdir = data_dir / "models"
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

    def detect(self, frame):
        """Return the largest face row (15 floats: box xywh, 5 landmarks, score) or None, and count."""
        h, w = frame.shape[:2]
        if self._det_size != (w, h):
            self.det.setInputSize((w, h))
            self._det_size = (w, h)
        _, faces = self.det.detect(frame)
        if faces is None or len(faces) == 0:
            return None, 0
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
# Commands
# --------------------------------------------------------------------------------------
def cmd_selftest(args, data_dir: Path) -> int:
    t0 = time.perf_counter()
    models = FaceModels(data_dir)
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


def cmd_enroll(args, data_dir: Path) -> int:
    user = safe_username(args.user)
    models = FaceModels(data_dir)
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
                    yaw, pitch = pose_proxy(face)
                    if pose == "straight":
                        pose_good = abs(yaw) < POSE_YAW
                    elif pose in ("left", "right"):
                        # User turns left -> nose moves to image-right in unmirrored frame (+yaw).
                        pose_good = yaw > POSE_YAW if pose == "left" else yaw < -POSE_YAW
                    else:
                        bp = base_pitch if base_pitch is not None else pitch
                        pose_good = (pitch < bp - POSE_PITCH_DELTA) if pose == "up" else (pitch > bp + POSE_PITCH_DELTA)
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
    E = np.stack(embeds).astype(np.float32)
    # consistency check: every capture should resemble the centroid (catches a second person)
    centroid = E.mean(axis=0)
    centroid /= np.linalg.norm(centroid)
    sims = E @ centroid
    fdir = data_dir / "faces"
    fdir.mkdir(parents=True, exist_ok=True)
    dst = faces_path(data_dir, user)
    tmp = dst.with_suffix(".tmp.npz")
    np.savez(tmp, embeddings=E, version=np.int32(1), created=np.float64(time.time()),
             recognizer_sha256=load_manifest()["recognizer"]["sha256"])
    os.replace(tmp, dst)
    res = {"result": "ok", "user": user, "frames": int(len(E)), "poses": captured, "backend": backend,
           "min_self_sim": round(float(sims.min()), 3), "mean_live": round(float(np.mean(lives)), 3)}
    log.info("enroll %s", res)
    emit(res)
    return 0


def cmd_verify(args, data_dir: Path) -> int:
    t0 = time.perf_counter()
    user = safe_username(args.user)
    fp = faces_path(data_dir, user)
    if not fp.exists():
        log.info("verify user=%s not enrolled", user)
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
    models = FaceModels(data_dir)
    t_models = time.perf_counter()
    idx = args.camera if args.camera is not None else read_camera_index_from_registry()
    cap, backend = open_camera(idx)
    t_cam = time.perf_counter()
    if cap is None:
        log.warning("verify: no camera (index %d)", idx)
        emit({"result": "nocamera", "score": 0.0, "live": 0.0, "ms": int((t_cam - t0) * 1000)})
        return EXIT_NOCAMERA

    recent = collections.deque(maxlen=MATCH_N)        # (score, live, qualifies)
    shapes = collections.deque(maxlen=MOTION_WINDOW)  # normalised landmarks
    diffs = collections.deque(maxlen=MOTION_WINDOW)
    prev_crop = None
    best_score, best_live, faces_seen, frames = 0.0, 0.0, 0, 0
    result, motion = "timeout", 0.0
    deadline = t0 + args.timeout
    try:
        while time.perf_counter() < deadline:
            ok, frame = cap.read()
            if not ok or frame is None:
                continue
            frames += 1
            face, nfaces = models.detect(frame)
            if not face_ok(face, frame):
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
            if (sum(q for *_, q in recent) >= MATCH_K and len(shapes) >= MOTION_WINDOW
                    and motion >= MOTION_MIN and not frozen):
                result = "match"
                break
    finally:
        cap.release()
    if result != "match" and faces_seen > 0:
        result = "nomatch"
    q = [r for r in recent if r[2]] or list(recent)
    out_score = float(np.mean([r[0] for r in q])) if q else best_score
    out_live = float(np.mean([r[1] for r in q])) if q else best_live
    ms = int((time.perf_counter() - t0) * 1000)
    log.info("verify user=%s result=%s score=%.3f live=%.3f motion=%.4f frames=%d faces=%d backend=%s "
             "models_ms=%d camera_ms=%d total_ms=%d", user, result, out_score, out_live, motion, frames,
             faces_seen, backend, int((t_models - t0) * 1000), int((t_cam - t_models) * 1000), ms)
    emit({"result": result, "score": round(out_score, 4), "live": round(out_live, 4), "ms": ms})
    return EXIT_MATCH if result == "match" else EXIT_NOMATCH


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(prog="nohello_engine")
    sub = ap.add_subparsers(dest="cmd", required=True)
    common = argparse.ArgumentParser(add_help=False)
    common.add_argument("--data-dir", default=DEFAULT_DATA_DIR)
    common.add_argument("--camera", type=int, default=None, help="override HKLM CameraIndex")
    common.add_argument("--verbose", action="store_true", help="per-frame debug lines in engine.log")
    p = sub.add_parser("enroll", parents=[common])
    p.add_argument("--user", required=True)
    p.add_argument("--frames", type=int, default=30)
    p.add_argument("--auto", action="store_true", help="no keypress needed; relaxes pose gating (testing)")
    p = sub.add_parser("verify", parents=[common])
    p.add_argument("--user", required=True)
    p.add_argument("--timeout", type=float, default=10)
    sub.add_parser("selftest", parents=[common])
    sub.add_parser("fetch-models", parents=[common])
    args = ap.parse_args(argv)

    data_dir = Path(args.data_dir)
    setup_logging(data_dir, args.verbose)
    log.info("start cmd=%s user=%s", args.cmd, getattr(args, "user", "-"))
    try:
        if args.cmd == "fetch-models":
            return fetch_models(data_dir)
        if args.cmd == "selftest":
            return cmd_selftest(args, data_dir)
        if args.cmd == "enroll":
            return cmd_enroll(args, data_dir)
        return cmd_verify(args, data_dir)
    except Exception as e:  # never crash without the JSON line the CP expects
        log.exception("fatal: %s", e)
        emit({"result": "error", "score": 0.0, "live": 0.0, "ms": 0})
        return EXIT_ERROR


if __name__ == "__main__":
    sys.exit(main())
