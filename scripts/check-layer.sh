#!/usr/bin/env bash
# check-layer.sh - Local syntax & integrity validator for meta-am62-lite-browser
# Validates BOTH the root Kirkstone/Scarthgap layer (colon overrides) AND the
# self-contained meta-am64-thud sub-layer (legacy Thud underscore overrides).
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
FAIL=0

echo "=== Validating meta-am62-lite-browser at ${ROOT_DIR} ==="

# 1. Root layer (Kirkstone + Scarthgap): must use colon overrides, zero legacy underscore overrides
echo "[1/5] Checking root layer (Kirkstone/Scarthgap) colon-override syntax..."
if grep -rnE '(IMAGE_INSTALL|PACKAGECONFIG|RDEPENDS|RRECOMMENDS|DEPENDS|SRC_URI|EXTRA_OECMAKE|EXTRA_OECONF|FILES|CONFFILES|SYSTEMD_SERVICE|FILESEXTRAPATHS)_(append|remove|prepend|\$\{PN\})' \
    "${ROOT_DIR}/conf" "${ROOT_DIR}/recipes-"* "${ROOT_DIR}/kas" 2>/dev/null; then
    echo "FAIL: Legacy underscore overrides found in root Kirkstone/Scarthgap layer!"
    FAIL=1
else
    echo "  OK: Root layer uses clean Kirkstone/Scarthgap colon syntax."
fi

# 2. Thud sub-layer (meta-am64-thud): must use legacy underscore overrides, zero colon overrides
echo "[2/5] Checking meta-am64-thud (Yocto 2.6 Thud) legacy underscore syntax..."
if [ -d "${ROOT_DIR}/meta-am64-thud" ]; then
    if grep -rnE '(IMAGE_INSTALL|PACKAGECONFIG|RDEPENDS|RRECOMMENDS|DEPENDS|SRC_URI|EXTRA_OECMAKE|EXTRA_OECONF|FILES|CONFFILES|SYSTEMD_SERVICE|SYSTEMD_AUTO_ENABLE|FILESEXTRAPATHS):(append|remove|prepend|\$\{PN\})' \
        "${ROOT_DIR}/meta-am64-thud/conf" "${ROOT_DIR}/meta-am64-thud/recipes-"* 2>/dev/null; then
        echo "FAIL: Colon overrides found inside meta-am64-thud (incompatible with BitBake 1.40/Thud)!"
        FAIL=1
    else
        echo "  OK: meta-am64-thud uses strict BitBake 1.40/Thud underscore syntax."
    fi
fi

# 3. Verify no known-invalid meta-webkit or cog flags
echo "[3/5] Checking for invalid/deprecated meta-webkit or cog flags..."
if grep -rnE 'WPE_MEMORY_PRESSURE|-P fdo|PACKAGECONFIG.*pn-wpewebkit.*\b(gstreamer|wayland|2dcanvas|fetchapi|soup2)\b' \
    "${ROOT_DIR}/conf" "${ROOT_DIR}/recipes-"* "${ROOT_DIR}/kas" 2>/dev/null; then
    echo "FAIL: Invalid/deprecated meta-webkit or cog setting detected!"
    FAIL=1
else
    echo "  OK: No deprecated/invalid meta-webkit or cog flags found."
fi

# 4. Validate shell scripts with bash -n / sh -n
echo "[4/5] Checking shell scripts..."
while IFS= read -r -d '' shfile; do
    if head -n 1 "${shfile}" | grep -q '/bin/sh'; then
        if ! sh -n "${shfile}"; then
            echo "FAIL: sh syntax error in ${shfile}"
            FAIL=1
        fi
    else
        if ! bash -n "${shfile}"; then
            echo "FAIL: bash syntax error in ${shfile}"
            FAIL=1
        fi
    fi
done < <(find "${ROOT_DIR}" -type f \( -name '*.sh' -o -name 'am62-browser-launch' -o -name 'am62-zram-setup' -o -name 'am62-video-bench' -o -name 'am62-irq-qos-tune' -o -name 'am64-r5f-load' -o -name 'am64-ppd-net-apply' \) -print0)
echo "  OK: Shell syntax checks complete."

# 5. Validate YAML files (if python3 + yaml available)
echo "[5/5] Checking kas & CI YAML files..."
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
