#!/usr/bin/env bash
# check-layer.sh - Local syntax & integrity validator for meta-am62-lite-browser
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
FAIL=0

echo "=== Validating meta-am62-lite-browser at ${ROOT_DIR} ==="

# 1. Verify no deprecated legacy Yocto underscore overrides in .bb/.bbappend/.inc/.conf
echo "[1/4] Checking Yocto Scarthgap colon-override syntax..."
if grep -rnE '(IMAGE_INSTALL|PACKAGECONFIG|RDEPENDS|DEPENDS|SRC_URI|EXTRA_OECMAKE)_(append|remove|prepend)' \
    "${ROOT_DIR}/conf" "${ROOT_DIR}/recipes-"* "${ROOT_DIR}/kas" 2>/dev/null; then
    echo "FAIL: Legacy underscore overrides found (Scarthgap requires colon syntax!)"
    FAIL=1
else
    echo "  OK: All Yocto overrides use Scarthgap colon syntax."
fi

# 2. Verify no known-invalid meta-webkit / cog flags
echo "[2/4] Checking for invalid/deprecated meta-webkit or cog flags..."
if grep -rnE 'WPE_MEMORY_PRESSURE|-P fdo|PACKAGECONFIG.*pn-wpewebkit.*\b(gstreamer|wayland|2dcanvas|fetchapi|soup2)\b' \
    "${ROOT_DIR}/conf" "${ROOT_DIR}/recipes-"* "${ROOT_DIR}/kas" 2>/dev/null; then
    echo "FAIL: Invalid/deprecated meta-webkit or cog setting detected!"
    FAIL=1
else
    echo "  OK: No deprecated/invalid meta-webkit or cog flags found."
fi

# 3. Validate shell scripts with bash -n
echo "[3/4] Checking shell scripts with bash -n..."
while IFS= read -r -d '' shfile; do
    if ! bash -n "${shfile}"; then
        echo "FAIL: bash syntax error in ${shfile}"
        FAIL=1
    fi
done < <(find "${ROOT_DIR}" -type f \( -name '*.sh' -o -name 'am62-browser-launch' -o -name 'am62-zram-setup' -o -name 'am62-video-bench' \) -print0)
echo "  OK: Shell syntax checks complete."

# 4. Validate YAML files (if python3 + yaml available)
echo "[4/4] Checking kas & CI YAML files..."
if command -v python3 >/dev/null 2>&1; then
    python3 - "${ROOT_DIR}" <<'PY' || FAIL=1
import sys, pathlib
root = pathlib.Path(sys.argv[1])
try:
    import yaml
except ImportError:
    print("  SKIP: PyYAML not installed")
    sys.exit(0)
for p in list(root.glob("kas/*.yml")) + list(root.glob(".github/workflows/*.yml")):
    with open(p, "r") as f:
        yaml.safe_load(f)
    print(f"  OK: {p.relative_to(root)}")
PY
fi

if [ "${FAIL}" -ne 0 ]; then
    echo "=== LAYER VALIDATION FAILED ==="
    exit 1
fi
echo "=== LAYER VALIDATION PASSED ==="
