#!/usr/bin/env bash

set -euo pipefail

realmmesh_root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd -P)"
source "${realmmesh_root}/scripts/lib/build-dir.sh"

realmmesh_preset="${realmmesh_default_preset}"
while [[ $# -gt 0 ]]; do
    case "$1" in
        --preset)
            [[ $# -ge 2 ]] || { echo "--preset requires a name." >&2; exit 2; }
            realmmesh_preset="$2"
            shift 2
            ;;
        --preset=*)
            realmmesh_preset="${1#--preset=}"
            shift
            ;;
        -h|--help)
            echo "Usage: $0 [--preset NAME]"
            exit 0
            ;;
        *)
            echo "Unknown argument: $1" >&2
            echo "Usage: $0 [--preset NAME]" >&2
            exit 2
            ;;
    esac
done

realmmesh_resolve_build_dir "${realmmesh_root}" "${realmmesh_preset}"
