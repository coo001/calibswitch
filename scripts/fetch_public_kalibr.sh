#!/bin/sh
# Download one published Kalibr camera-IMU chain for the adapter example.
# Source: OpenVINS (RPNG, University of Delaware), config/rs_d455/kalibr_imucam_chain.yaml,
# an Intel RealSense D455 calibration in Kalibr's camchain-imucam format.
# OpenVINS is GPL-3.0, so the file is fetched at a pinned commit and is not
# redistributed in this Apache-2.0 repository.
set -eu
COMMIT=4ed7927c7fea4bdc92987f2c66e77b7837034f85
SHA256=48d27994105a8fcfaab4073cb94b8ea62247549355761ac2c43dd77e4bd1ae2b
OUT=${1:-examples/third_party/openvins_rs_d455_kalibr_imucam_chain.yaml}
mkdir -p "$(dirname "$OUT")"
curl -fsSL "https://raw.githubusercontent.com/rpng/open_vins/$COMMIT/config/rs_d455/kalibr_imucam_chain.yaml" -o "$OUT"
if command -v sha256sum >/dev/null 2>&1; then SUM=$(sha256sum "$OUT" | cut -d' ' -f1); else SUM=$(shasum -a 256 "$OUT" | cut -d' ' -f1); fi
[ "$SUM" = "$SHA256" ] || { echo "checksum mismatch for $OUT: $SUM" >&2; exit 1; }
echo "$OUT"
