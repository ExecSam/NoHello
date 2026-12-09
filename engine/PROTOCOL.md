# NoHello engine protocol

How the onboarding/settings app (and the credential provider) talk to `nohello_engine.py`.
Binding spec: `docs/CONTRACT-v2.md`. This file shows the exact messages.

## Invocation

```
"<PythonExe>" -I -B "<EnginePath>" <command> [options]
```

Common options (every command):

| option | default | meaning |
|---|---|---|
| `--data-dir DIR` | `C:\ProgramData\NoHello` | `faces\`, `logs\engine.log` |
| `--models-dir DIR` | see below | ONNX models (SHA256-checked against `models.json` on every load) |
| `--camera N` | `HKLM\SOFTWARE\NoHello\CameraIndex`, else 0 | camera index (MSMF first, then DSHOW) |
| `--verbose` | off | per-frame debug lines in engine.log |

Models directory: `--models-dir`, else `<engine dir>\..\models` if that folder exists (the installed layout
`C:\Program Files\NoHello\models`), else `<data-dir>\models`.

## Exit codes

| code | meaning |
|---|---|
| 0 | success (`verify`: match) |
| 1 | `verify`: nomatch / timeout |
| 2 | camera could not be opened |
| 3 | user not enrolled |
| 4 | any other error (including bad arguments) |
| 5 | cancelled (`quit` / EOF on stdin, or Ctrl+C) |

## Output rules

* stdout carries **only** JSON objects, one per line, UTF-8, `\n` terminated, flushed after every line. The engine
  points the process's own fd 1 at NUL, so stray native output cannot corrupt the stream. Logs go to `logs\engine.log`.
* Stream commands (`cameras`, `preview`, `enroll --stream`, `verify --stream`) always have a `"type"` field.
* Unknown fields may be added later; ignore what you do not use.
* A fatal problem in a stream command ends with one `error` line and a non-zero exit:
  ```json
  {"type":"error","code":"nocamera","message":"camera 7 could not be opened"}
  ```
  `code` is one of `nocamera` (exit 2), `notenrolled` (exit 3), `usage` (exit 4), `error` (exit 4), `cancelled` (exit 5, Ctrl+C only).

## Stopping a stream

Write `quit\n` to stdin (also accepted: `q`, `exit`, `cancel`), or close stdin. The engine notices within one frame
(~100 ms; measured 290-320 ms from `quit` to process exit including camera release), releases the camera, writes its final
line and exits 5. Other stdin lines are ignored. If the process is started with no stdin handle at all, it cannot be
cancelled this way - kill it.

> Starting a stream command with stdin attached to NUL / an already-closed pipe cancels it immediately.
> Keep stdin open as a pipe for as long as you want the stream.

## Frames

Shared by `preview`, `enroll --stream`, `verify --stream`. At most 15 per second (in practice the camera rate, ~11 fps on
a UGREEN 4K webcam at 640x480).

```json
{"type":"frame","jpeg":"/9j/4AAQSkZJRgABAQAAAQABAAD/2wBDAAoHBwgHBgoICAgLCgoLDhgQDg0N...","w":640,"h":480,
 "faces":[{"box":[221,143,162,208],"score":0.917}],"hint":"ok"}
```

* `jpeg`: base64 JPEG (quality 70), at most 640 px wide, **mirrored** (selfie view).
* `w`,`h`: size of that JPEG.
* `faces`: every detection, `box` = `[x,y,w,h]` in the JPEG's (mirrored) pixel space, so you can draw it directly over
  the image. `score` = detector confidence 0..1.
* `hint` (positioning advice, in priority order):

| hint | meaning | suggested text |
|---|---|---|
| `dark` | mean brightness < 40/255 | "It's too dark - add some light in front of you" |
| `noface` | no face found | "Look at the camera" |
| `multiple` | more than one face | "Only one person in view, please" |
| `tooclose` | face wider than 55 % of the frame | "Move back a little" |
| `toofar` | face narrower than 100 px (at 640) | "Come a little closer" |
| `ok` | good position | - |

## `cameras`

Probes indices 0..5 the same way verify opens them (MSMF, then DSHOW). One line, exit 0 (an empty list if none):

```json
{"type":"cameras","cameras":[{"index":0,"w":640,"h":480,"backend":"msmf","thumb":"/9j/4AAQSkZJRgABAQAAAQAB..."}],"ms":2962}
```

`w`,`h` = the capture size the engine uses (it requests 640x480). `thumb` = base64 JPEG 240 px wide, mirrored.
A camera that is busy in another app may be missing from the list. Takes ~1 s per present camera.

## `preview --camera N`

Frames (see above) until stopped, then:

```json
{"type":"done","result":"cancelled","frames":34,"message":"preview stopped"}
```

exit 5. Stopping is the normal end of a preview; treat exit 5 + this line as success.

## `enroll --user U --camera N --stream [--frames 30] [--timeout 120]`

Starts capturing immediately (no window, no keypress). Five steps; per step `ceil(frames/5)` live, pose-matching frames are
captured. If a pose is not reached within 6 s the step accepts any live frame, so onboarding never stalls.

Frame extras:

```json
{"type":"frame","jpeg":"...","w":640,"h":480,"faces":[{"box":[231,120,170,221],"score":0.93}],
 "step":1,"steps":5,"pose":"left","prompt":"Turn slightly left","progress":0.233,"captured":7,
 "hint":"ok","status":"pose","live":0.991}
```

| field | meaning |
|---|---|
| `step` / `steps` | 0-based step index / 5 |
| `pose` | `straight`, `left`, `right`, `up`, `down` |
| `prompt` | "Look straight at the camera", "Turn slightly left", "Turn slightly right", "Tilt your head slightly up", "Tilt your head slightly down" |
| `progress` | 0..1 over all steps (monotonic) |
| `captured` | frames captured so far |
| `status` | `searching` (no single usable face), `pose` (waiting for the prompted pose), `lowlive` (liveness < 0.50: usually bad light or a photo/screen), `capturing` |
| `live` | anti-spoof P(real) for this frame, or `null` when no usable face |

End - success (exit 0; `faces\U.npz` written atomically):

```json
{"type":"done","result":"ok","message":"enrolled 30 frames","user":"Sam","frames":30,
 "poses":{"straight":6,"left":6,"right":6,"up":6,"down":6},"backend":"msmf","min_self_sim":0.644,"mean_live":0.991}
```

Cancelled (exit 5; an existing enrolment is left untouched, nothing partial is written):

```json
{"type":"done","result":"cancelled","frames":9,"message":"cancelled by user"}
```

Failed (exit 4), e.g. nobody in front of the camera for `--timeout` seconds:

```json
{"type":"done","result":"error","frames":0,"message":"timed out after 120s - not enough usable frames"}
```

`min_self_sim` below ~0.5 suggests the captures are not all the same person; the app may offer to re-enrol.

## `verify --user U --camera N --stream [--timeout 10]`

Same decision logic, thresholds and exit codes as the v1 `verify`. Frame extras:

```json
{"type":"frame","jpeg":"...","w":640,"h":480,"faces":[{"box":[228,131,166,214],"score":0.92}],"hint":"ok",
 "score":0.9064,"live":0.9727,"matched":true,"qualified":3,"need":4,"remaining":8.7}
```

| field | meaning |
|---|---|
| `score` | cosine similarity to the enrolment (match threshold 0.45); 0 when no usable face |
| `live` | anti-spoof P(real) (threshold 0.60); 0 when no usable face |
| `matched` | `score` >= match threshold for this frame |
| `qualified` / `need` | qualifying (match + live) frames among the last 6 / required (4) |
| `remaining` | seconds left before timeout |

A match also needs landmark micro-motion over 8 frames and non-frozen frames, so `qualified >= need` alone does not end it.

End (always exactly one):

```json
{"type":"result","result":"match","score":0.908,"live":0.9727,"ms":1383,"frames":8,"faces":8,"motion":0.0113}
```

`result`: `match` (exit 0), `nomatch` / `timeout` (exit 1), `cancelled` (exit 5).
Not enrolled -> `{"type":"error","code":"notenrolled",...}` exit 3; no camera -> `{"type":"error","code":"nocamera",...}` exit 2.

## v1 commands (unchanged, used by the credential provider)

No `type` field; exactly one JSON line.

```
verify --user U [--timeout 10]
{"result":"match","score":0.7998,"live":0.9996,"ms":1350}          exit 0
{"result":"nomatch"|"timeout","score":...,"live":...,"ms":...}    exit 1
{"result":"nocamera","score":0.0,"live":0.0,"ms":...}              exit 2
{"result":"error","score":0.0,"live":0.0,"ms":...}                 exit 3 (not enrolled) / 4 (error)

selftest
{"result":"ok","camera_index":0,"backend":"msmf","frame":[640,480],"faces":1,"models_ms":95,"ms":1080,"face_score":0.917,"live":0.991}

enroll --user U [--auto]      (interactive OpenCV window; SPACE to start, ESC to cancel)
fetch-models                  (downloads into the resolved models dir)
```

## Testing

`engine\tools\stream_check.py` drives all of the above against a real camera:

```
python engine\tools\stream_check.py all --python "<PythonExe>" --data-dir <scratch dir> --models-dir <models> --user Sam
```
