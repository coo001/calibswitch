#!/usr/bin/env python3
"""Convert Kalibr's camchain-imucam block format to a planar CalibSwitch profile."""

import argparse
import ast
import math
import re
import sys
from pathlib import Path

CAMERA = re.compile(r"(cam\d+):")
ROW = re.compile(r"\s*-\s+(\[.*\])\s*")


def read_camera(contents, camera):
    """Read the documented block form with four flow-style matrix rows."""
    lines = [line.partition("#")[0].rstrip() for line in contents.splitlines()]
    starts = [i for i, line in enumerate(lines) if line == f"{camera}:"]
    if len(starts) != 1:
        raise ValueError(f"expected one top-level {camera}: block")
    block = []
    for line in lines[starts[0] + 1:]:
        if line and not line[0].isspace():
            break
        if line:
            block.append(line)
    if not block:
        raise ValueError(f"{camera} is empty")

    indent = min(len(line) - len(line.lstrip()) for line in block)
    matrix = shift = None
    for index, line in enumerate(block):
        if not line.startswith(" " * indent) or line[indent].isspace():
            continue
        key, _, value = line.strip().partition(":")
        if key == "T_cam_imu":
            if matrix is not None or value.strip():
                raise ValueError("expected a single T_cam_imu block")
            matrix = []
            for row in block[index + 1:]:
                match = ROW.fullmatch(row)
                if not match or len(row) - len(row.lstrip()) < indent:
                    break
                matrix.append(ast.literal_eval(match[1]))
        elif key == "timeshift_cam_imu":
            if shift is not None:
                raise ValueError("duplicate timeshift_cam_imu")
            shift = float(value)
    if matrix is None or shift is None:
        raise ValueError("T_cam_imu and timeshift_cam_imu are required")
    return matrix, shift


def convert(matrix, shift):
    if len(matrix) != 4 or any(len(row) != 4 for row in matrix):
        raise ValueError("T_cam_imu must be 4×4")
    if not all(type(value) in (int, float) and math.isfinite(value)
               for row in matrix for value in row):
        raise ValueError("T_cam_imu must contain finite numbers")
    if matrix[3] != [0, 0, 0, 1]:
        raise ValueError("T_cam_imu must have homogeneous last row [0, 0, 0, 1]")

    x, y, z = [row[:3] for row in matrix[:3]]
    cross = [x[1]*y[2] - x[2]*y[1], x[2]*y[0] - x[0]*y[2], x[0]*y[1] - x[1]*y[0]]
    if (any(abs(math.hypot(*row) - 1) > 1e-5 for row in (x, y, z))
            or any(abs(a - b) > 1e-5 for a, b in zip(cross, z))):
        raise ValueError("T_cam_imu must contain a proper rotation")
    if math.hypot(x[0], y[0]) < 1e-6:
        raise ValueError("yaw is undefined at this pitch")

    yaw = math.degrees(math.atan2(y[0], x[0])) * 1_000
    offset = shift * 1_000_000
    if not math.isfinite(offset) or not -(2**31) <= round(offset) < 2**31:
        raise ValueError("timeshift_cam_imu is outside the profile's integer range")
    # ZYX angles of the same matrix: only yaw is published; the rest is reported as dropped.
    pitch = math.degrees(-math.asin(max(-1.0, min(1.0, z[0]))))
    roll = math.degrees(math.atan2(z[1], z[2]))
    lever_mm = math.hypot(*(row[3] for row in matrix[:3])) * 1_000
    return round(yaw), round(offset), (roll, pitch, lever_mm)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("input", type=Path)
    parser.add_argument("--camera", default="cam0", help="camera key (default cam0)")
    parser.add_argument("--base-gen", type=int, required=True, help="observed target generation")
    args = parser.parse_args()
    if not CAMERA.fullmatch(f"{args.camera}:") or not 1 <= args.base_gen < 2**32:
        parser.error("expected a camN camera and base generation in 1..4294967295")
    try:
        matrix, shift = read_camera(args.input.read_text(encoding="utf-8"), args.camera)
        yaw, offset, (roll, pitch, lever_mm) = convert(matrix, shift)
    except (OSError, ValueError, SyntaxError, TypeError, OverflowError) as error:
        parser.error(str(error))
    print(f"note: planar profile keeps yaw and time offset only; dropped roll={roll:+.3f} deg "
          f"pitch={pitch:+.3f} deg translation={lever_mm:.1f} mm", file=sys.stderr)
    print(f"yaw_mdeg = {yaw}\ntoff_us = {offset}\nbase_gen = {args.base_gen}")


if __name__ == "__main__":
    main()
