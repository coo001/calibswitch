#!/usr/bin/env python3
"""Host checks for kalibr_to_profile.py: accepted inputs print a profile, bad inputs exit 2."""
import math
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
CONVERTER = HERE / "kalibr_to_profile.py"


def chain(yaw_deg=0.0, shift="0.001", last="[0.0, 0.0, 0.0, 1.0]", scale=1.0, rows=3, flip=1.0, key="cam0"):
    c, s = math.cos(math.radians(yaw_deg)), math.sin(math.radians(yaw_deg))
    body = [[c * scale, -s, 0.0, 0.01], [s, c * scale, 0.0, 0.0], [0.0, 0.0, flip, 0.0]][:rows]
    lines = [f"{key}:", "  T_cam_imu:"] + [f"  - {row}" for row in body] + [f"  - {last}"]
    if shift is not None:
        lines.append(f"  timeshift_cam_imu: {shift}")
    return "\n".join(lines) + "\n"


CASES = [
    # name, yaml text, extra args, expected exit, expected stdout fragment
    ("zero yaw", chain(), ["--base-gen", "1"], 0, "yaw_mdeg = 0\ntoff_us = 1000\nbase_gen = 1"),
    ("positive yaw", chain(1.5, "0.0056"), ["--base-gen", "7"], 0, "yaw_mdeg = 1500\ntoff_us = 5600\nbase_gen = 7"),
    ("negative yaw and negative offset", chain(-1.24, "-0.0021"), ["--base-gen", "1"], 0, "yaw_mdeg = -1240\ntoff_us = -2100"),
    ("second camera key", chain(key="cam1"), ["--base-gen", "1", "--camera", "cam1"], 0, "yaw_mdeg = 0"),
    ("yaw beyond device limits still converts (the device refuses it)", chain(15.0), ["--base-gen", "1"], 0, "yaw_mdeg = 15000"),
    ("missing timeshift", chain(shift=None), ["--base-gen", "1"], 2, ""),
    ("missing camera block", chain(key="cam1"), ["--base-gen", "1"], 2, ""),
    ("three-row matrix", chain(rows=2), ["--base-gen", "1"], 2, ""),
    ("bad homogeneous row", chain(last="[0.0, 0.0, 0.0, 2.0]"), ["--base-gen", "1"], 2, ""),
    ("scaled rotation", chain(scale=1.1), ["--base-gen", "1"], 2, ""),
    ("reflection instead of rotation", chain(flip=-1.0), ["--base-gen", "1"], 2, ""),
    ("non-numeric timeshift", chain(shift="soon"), ["--base-gen", "1"], 2, ""),
    ("infinite timeshift", chain(shift="inf"), ["--base-gen", "1"], 2, ""),
    ("timeshift outside the integer range", chain(shift="3000"), ["--base-gen", "1"], 2, ""),
    ("base generation zero", chain(), ["--base-gen", "0"], 2, ""),
    ("negative base generation", chain(), ["--base-gen", "-3"], 2, ""),
    ("malformed camera name", chain(), ["--base-gen", "1", "--camera", "left"], 2, ""),
]


def main():
    failed = 0
    with tempfile.TemporaryDirectory() as temp:
        for index, (name, text, extra, code, fragment) in enumerate(CASES, start=1):
            path = Path(temp) / f"case{index}.yaml"
            path.write_text(text, encoding="utf-8")
            result = subprocess.run([sys.executable, str(CONVERTER), str(path), *extra], capture_output=True, text=True)
            ok = result.returncode == code and fragment in result.stdout and (code == 0 or not result.stdout)
            failed += not ok
            reason = result.stderr.strip().splitlines()[-1] if result.stderr.strip() else ""
            print(f"{'PASS' if ok else 'FAIL'} {index:2} exit={result.returncode} {name}" + (f" :: {reason}" if code else ""))
    print(f"{len(CASES) - failed} / {len(CASES)} converter checks passed")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
