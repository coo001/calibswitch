#!/bin/sh
set -eu
repo_dir=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd -P)
exec python3 "$repo_dir/scripts/reproduce.py" "$@"
