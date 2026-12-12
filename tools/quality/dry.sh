#!/usr/bin/env bash

set -euo pipefail

project_root="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd -P)"
cd "${project_root}"
command -v jscpd >/dev/null || { echo "jscpd not found (npm install -g jscpd@5.4.2)." >&2; exit 1; }

paths=(framework game apps tools)
if [[ $# -gt 0 && "$1" != -* ]]; then
    paths=()
    while [[ $# -gt 0 && "$1" != -* ]]; do
        paths+=("$1")
        shift
    done
fi

jscpd --format cpp --formats-exts 'cpp:cpp,cc,hpp,h' --min-tokens 70 \
    --ignore '**/third_party/**,**/build/**,**/*.pb.*' \
    --reporters console,html --output build/quality/jscpd \
    "$@" "${paths[@]}"
