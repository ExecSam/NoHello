"""Fake nohello_engine.py for the testhost. Mimics the `verify` CLI contract.

Env: NOHELLO_FAKE_EXIT (default 0), NOHELLO_FAKE_DELAY seconds (default 1),
     NOHELLO_FAKE_ARGS_OUT (write argv as JSON), NOHELLO_FAKE_MARKER (append "done" on completion).
"""
import json
import os
import sys
import time


def main() -> int:
    args_out = os.environ.get("NOHELLO_FAKE_ARGS_OUT")
    if args_out:
        with open(args_out, "w", encoding="utf-8") as f:
            json.dump(sys.argv[1:], f)
    delay = float(os.environ.get("NOHELLO_FAKE_DELAY", "1"))
    time.sleep(delay)
    code = int(os.environ.get("NOHELLO_FAKE_EXIT", "0"))
    result = {0: "match", 1: "nomatch", 2: "nocamera"}.get(code, "error")
    line = {"result": result, "score": 0.91 if code == 0 else 0.12, "live": 0.97, "ms": int(delay * 1000)}
    if sys.stdout is not None:
        print(json.dumps(line), flush=True)
    marker = os.environ.get("NOHELLO_FAKE_MARKER")
    if marker:
        with open(marker, "a", encoding="utf-8") as f:
            f.write("done\n")
    return code


if __name__ == "__main__":
    sys.exit(main())
