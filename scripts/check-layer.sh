#!/usr/bin/env bash
# check-layer.sh - Local syntax & integrity validator for meta-am62-lite-browser
# Validates BOTH the root Kirkstone/Scarthgap layer (colon overrides) AND the
# self-contained meta-am64-thud sub-layer (legacy Thud underscore overrides),
# including static BitBake metadata, SRC_URI file:// resolution, quote/line-
# continuation hygiene, shell scripts, JS shims, and kas/CI YAML files.
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
FAIL=0

echo "=== Validating meta-am62-lite-browser at ${ROOT_DIR} ==="

# 1. Root layer (Kirkstone + Scarthgap): must use colon overrides, zero legacy underscore overrides
echo "[1/7] Checking root layer (Kirkstone/Scarthgap) colon-override syntax..."
if grep -rnE '(IMAGE_INSTALL|PACKAGECONFIG|RDEPENDS|RRECOMMENDS|DEPENDS|SRC_URI|EXTRA_OECMAKE|EXTRA_OECONF|FILES|CONFFILES|SYSTEMD_SERVICE|SYSTEMD_AUTO_ENABLE|FILESEXTRAPATHS|INITSCRIPT_NAME|INITSCRIPT_PARAMS)_(append|remove|prepend|\$\{PN\})' \
    "${ROOT_DIR}/conf" "${ROOT_DIR}/recipes-"* "${ROOT_DIR}/kas" 2>/dev/null; then
    echo "FAIL: Legacy underscore overrides found in root Kirkstone/Scarthgap layer!"
    FAIL=1
else
    echo "  OK: Root layer uses clean Kirkstone/Scarthgap colon syntax."
fi

# 2. Thud sub-layer (meta-am64-thud): must use legacy underscore overrides, zero colon overrides
echo "[2/7] Checking meta-am64-thud (Yocto 2.6 Thud) legacy underscore syntax..."
if [ -d "${ROOT_DIR}/meta-am64-thud" ]; then
    if grep -rnE '(IMAGE_INSTALL|PACKAGECONFIG|RDEPENDS|RRECOMMENDS|DEPENDS|SRC_URI|EXTRA_OECMAKE|EXTRA_OECONF|FILES|CONFFILES|SYSTEMD_SERVICE|SYSTEMD_AUTO_ENABLE|FILESEXTRAPATHS|INITSCRIPT_NAME|INITSCRIPT_PARAMS):(append|remove|prepend|\$\{PN\})' \
        "${ROOT_DIR}/meta-am64-thud/conf" "${ROOT_DIR}/meta-am64-thud/recipes-"* 2>/dev/null; then
        echo "FAIL: Colon overrides found inside meta-am64-thud (incompatible with BitBake 1.40/Thud)!"
        FAIL=1
    else
        echo "  OK: meta-am64-thud uses strict BitBake 1.40/Thud underscore syntax."
    fi
fi

# 3. Verify no known-invalid meta-webkit or cog flags
echo "[3/7] Checking for invalid/deprecated meta-webkit or cog flags..."
if grep -rnE 'WPE_MEMORY_PRESSURE|-P fdo|PACKAGECONFIG.*pn-wpewebkit.*\b(gstreamer|wayland|2dcanvas|fetchapi|soup2)\b' \
    "${ROOT_DIR}/conf" "${ROOT_DIR}/recipes-"* "${ROOT_DIR}/kas" 2>/dev/null; then
    echo "FAIL: Invalid/deprecated meta-webkit or cog setting detected!"
    FAIL=1
else
    echo "  OK: No deprecated/invalid meta-webkit or cog flags found."
fi

# 4. Python static BitBake recipe, SRC_URI, override, quote & continuation audit
echo "[4/7] Running static BitBake recipe, SRC_URI & syntax audit (root + meta-am64-thud)..."
if command -v python3 >/dev/null 2>&1; then
    python3 - "${ROOT_DIR}" <<'PY' || FAIL=1
import pathlib
import re
import sys

root = pathlib.Path(sys.argv[1]).resolve()
errors = []

def collect_bitbake_files(layer_root: pathlib.Path):
    files = []
    conf_dir = layer_root / "conf"
    if conf_dir.is_dir():
        for ext in ("*.conf", "*.inc"):
            files.extend(sorted(conf_dir.rglob(ext)))
    for rdir in sorted(layer_root.glob("recipes-*")):
        if not rdir.is_dir():
            continue
        for ext in ("*.bb", "*.bbappend", "*.inc"):
            files.extend(sorted(rdir.rglob(ext)))
    return sorted(set(files))

layers = [("root (Kirkstone/Scarthgap)", root, False)]
thud_root = root / "meta-am64-thud"
if thud_root.is_dir():
    layers.append(("meta-am64-thud (Thud 2.6)", thud_root, True))

override_vars = (
    r"(?:IMAGE_INSTALL|PACKAGECONFIG|RDEPENDS|RRECOMMENDS|DEPENDS|SRC_URI|"
    r"EXTRA_OECMAKE|EXTRA_OECONF|FILES|CONFFILES|SYSTEMD_SERVICE|"
    r"SYSTEMD_AUTO_ENABLE|FILESEXTRAPATHS|INITSCRIPT_NAME|INITSCRIPT_PARAMS|"
    r"do_install|do_compile|do_configure)"
)
re_legacy_override = re.compile(rf"\b{override_vars}_(?:append|remove|prepend|\$\{{PN\}})\b")
re_colon_override = re.compile(rf"\b{override_vars}:(?:append|remove|prepend|\$\{{PN\}})\b")

def strip_comments_outside_quotes(line: str) -> str:
    in_dq = False
    in_sq = False
    escaped = False
    out = []
    for ch in line:
        if escaped:
            out.append(ch)
            escaped = False
            continue
        if ch == "\\":
            out.append(ch)
            escaped = True
            continue
        if ch == '"' and not in_sq:
            in_dq = not in_dq
        elif ch == "'" and not in_dq:
            in_sq = not in_sq
        elif ch == "#" and not in_dq and not in_sq:
            break
        out.append(ch)
    return "".join(out)

def check_quotes_and_continuations(path: pathlib.Path, rel: str):
    raw_lines = path.read_text(encoding="utf-8").splitlines()
    # 1. Detect trailing whitespace after backslash line-continuation
    for idx, line in enumerate(raw_lines, start=1):
        stripped = line.rstrip(" \t")
        if stripped.endswith("\\") and line != stripped:
            errors.append(f"{rel}:{idx}: trailing whitespace after line continuation '\\'")

    # 2. Check balanced quotes on BitBake variable assignments (skipping shell/python func bodies)
    in_func = False
    brace_depth = 0
    in_dq = False
    dq_start_line = 0
    in_cont = False

    func_header_re = re.compile(r"^\s*(?:python\s+|fakeroot\s+)*[A-Za-z0-9_:${}-]+\s*\(\s*\)\s*\{")

    for idx, raw in enumerate(raw_lines, start=1):
        line = raw
        if not in_func and not in_dq:
            stripped = line.strip()
            if not stripped or stripped.startswith("#"):
                if in_cont:
                    errors.append(f"{rel}:{idx}: blank or comment line immediately follows '\\' continuation")
                    in_cont = False
                continue
            if func_header_re.match(line):
                in_func = True
                brace_depth = line.count("{") - line.count("}")
                if brace_depth <= 0:
                    in_func = False
                    brace_depth = 0
                in_cont = False
                continue
        elif in_func:
            # Track brace depth in shell/python function body (simple heuristic ignoring comments)
            code = line.split("#", 1)[0] if not line.lstrip().startswith("#") else ""
            brace_depth += code.count("{") - code.count("}")
            if brace_depth <= 0:
                in_func = False
                brace_depth = 0
            continue

        # Outside function bodies: check double-quote balance across logical lines
        code = strip_comments_outside_quotes(line) if not in_dq else line
        escaped = False
        for ch in code:
            if escaped:
                escaped = False
                continue
            if ch == "\\":
                escaped = True
                continue
            if ch == '"':
                if not in_dq:
                    in_dq = True
                    dq_start_line = idx
                else:
                    in_dq = False
                    dq_start_line = 0

        in_cont = code.rstrip().endswith("\\")

    if in_dq:
        errors.append(f"{rel}:{dq_start_line}: unclosed double quote '\"'")
    if in_func or brace_depth != 0:
        errors.append(f"{rel}: unbalanced '{{'/'}}' in task/function block (depth={brace_depth})")

def extract_logical_assignments(text: str):
    """Join backslash-continued lines and yield (lhs, rhs) for BitBake assignments."""
    logical_lines = []
    buf = ""
    for raw in text.splitlines():
        s = raw.strip()
        if not buf and (not s or s.startswith("#")):
            continue
        if raw.rstrip().endswith("\\"):
            buf += raw.rstrip()[:-1] + " "
        else:
            buf += raw
            logical_lines.append(buf)
            buf = ""
    if buf:
        logical_lines.append(buf)

    assign_re = re.compile(r"^\s*([A-Za-z0-9_:${}.+-]+)\s*(?:\?=|\?\?=|:=|\+=|=\+|\.=|=\.|=)\s*(.*)$")
    result = []
    for lline in logical_lines:
        m = assign_re.match(lline)
        if m:
            result.append((m.group(1), m.group(2).strip()))
    return result

def resolve_search_paths(recipe_path: pathlib.Path, combined_text: str):
    recipe_dir = recipe_path.parent
    bpn = recipe_path.stem.split("_")[0]
    paths = []

    for lhs, rhs in extract_logical_assignments(combined_text):
        if lhs.startswith("FILESEXTRAPATHS"):
            # Strip surrounding quotes
            val = rhs.strip().strip('"').strip("'")
            for entry in val.split(":"):
                entry = entry.strip()
                if not entry:
                    continue
                expanded = entry.replace("${THISDIR}", str(recipe_dir))
                if "${" not in expanded:
                    paths.append(pathlib.Path(expanded).resolve())

    # Standard BitBake default file search paths
    for default_p in (recipe_dir / "files", recipe_dir / bpn, recipe_dir):
        rp = default_p.resolve()
        if rp not in paths:
            paths.append(rp)
    return paths

def check_src_uri(recipe_path: pathlib.Path, rel: str, combined_text: str):
    search_paths = resolve_search_paths(recipe_path, combined_text)
    file_uris = []
    for lhs, rhs in extract_logical_assignments(combined_text):
        if lhs == "SRC_URI" or lhs.startswith("SRC_URI:") or lhs.startswith("SRC_URI_"):
            # Extract all file:// tokens (including inside inline Python expressions)
            for m in re.finditer(r"file://([^\s'\"\\}]+)", rhs):
                uri = m.group(1).split(";", 1)[0]
                if not uri or "${" in uri:
                    continue
                file_uris.append(uri)

    for uri in file_uris:
        found = any((sp / uri).exists() for sp in search_paths)
        if not found:
            sp_str = ", ".join(str(p.relative_to(root)) if root in p.parents or p == root else str(p) for p in search_paths)
            errors.append(f"{rel}: SRC_URI entry 'file://{uri}' not found in [{sp_str}]")

total_files = 0
total_bb = 0
total_src_uris = 0

for layer_name, layer_root, is_thud in layers:
    bb_files = collect_bitbake_files(layer_root)
    for fpath in bb_files:
        total_files += 1
        rel = str(fpath.relative_to(root))
        text = fpath.read_text(encoding="utf-8")

        # 1. Quotes & continuations
        check_quotes_and_continuations(fpath, rel)

        # 2. Override syntax isolation between root and meta-am64-thud
        for idx, line in enumerate(text.splitlines(), start=1):
            stripped = line.lstrip()
            if stripped.startswith("#"):
                continue
            code = strip_comments_outside_quotes(line)
            if is_thud:
                if re_colon_override.search(code):
                    errors.append(f"{rel}:{idx}: colon override forbidden in {layer_name}: {line.strip()}")
            else:
                if re_legacy_override.search(code):
                    errors.append(f"{rel}:{idx}: legacy underscore override forbidden in {layer_name}: {line.strip()}")

        # Expand local `require` / `include` for metadata & FILESEXTRAPATHS checks
        combined_text = text
        for inc_m in re.finditer(r"^\s*(?:require|include)\s+([^\s]+)", text, re.MULTILINE):
            inc_rel = inc_m.group(1).strip()
            inc_candidate = fpath.parent / inc_rel
            if inc_candidate.is_file():
                combined_text += "\n" + inc_candidate.read_text(encoding="utf-8")

        # 3. Required metadata on .bb recipes
        if fpath.suffix == ".bb":
            total_bb += 1
            name = fpath.stem
            is_pkg_or_img = name.startswith("packagegroup-") or name.endswith("-image")
            assigned_vars = {lhs.split(":")[0].split("_")[0] for lhs, _ in extract_logical_assignments(combined_text)}
            # Exact match check for SUMMARY, LICENSE, LIC_FILES_CHKSUM
            exact_vars = {lhs for lhs, _ in extract_logical_assignments(combined_text)}
            if "SUMMARY" not in exact_vars:
                errors.append(f"{rel}: missing required SUMMARY metadata")
            if "LICENSE" not in exact_vars:
                errors.append(f"{rel}: missing required LICENSE metadata")
            if not is_pkg_or_img and "LIC_FILES_CHKSUM" not in exact_vars:
                errors.append(f"{rel}: missing required LIC_FILES_CHKSUM metadata")

        # 4. SRC_URI file:// existence check on .bb and .bbappend
        if fpath.suffix in (".bb", ".bbappend"):
            before = len(errors)
            check_src_uri(fpath, rel, combined_text)
            if len(errors) == before:
                for lhs, rhs in extract_logical_assignments(combined_text):
                    if lhs == "SRC_URI" or lhs.startswith("SRC_URI:") or lhs.startswith("SRC_URI_"):
                        total_src_uris += len(re.findall(r"file://([^\s'\"\\}]+)", rhs))

if errors:
    for err in errors:
        print(f"  FAIL: {err}")
    sys.exit(1)

print(f"  OK: Audited {total_files} BitBake files ({total_bb} .bb recipes, {total_src_uris} SRC_URI file:// entries) across root + meta-am64-thud.")
PY
else
    echo "FAIL: python3 is required for static BitBake recipe auditing!"
    FAIL=1
fi

# 5. Validate shell scripts with bash -n / sh -n
echo "[5/7] Checking shell scripts..."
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
done < <(find "${ROOT_DIR}" -type f \( -name '*.sh' -o -name '*.init' -o -name 'am62-browser-launch' -o -name 'am62-device-probe' -o -name 'am62-zram-setup' -o -name 'am62-video-bench' -o -name 'am62-irq-qos-tune' -o -name 'am64-r5f-load' -o -name 'am64-ppd-net-apply' \) -print0)
echo "  OK: Shell syntax checks complete."

# 6. Validate JS shims with node --check (if node is available)
echo "[6/7] Checking JavaScript shims..."
if command -v node >/dev/null 2>&1; then
    while IFS= read -r -d '' jsfile; do
        if ! node --check "${jsfile}"; then
            echo "FAIL: JavaScript syntax error in ${jsfile}"
            FAIL=1
        else
            echo "  OK: ${jsfile#${ROOT_DIR}/}"
        fi
    done < <(find "${ROOT_DIR}/recipes-graphics" -type f -name '*.js' -print0)
else
    echo "  SKIP: node not installed locally (enforced in CI)"
fi

# 7. Validate YAML files (if python3 + yaml available)
echo "[7/7] Checking kas & CI YAML files..."
if command -v python3 >/dev/null 2>&1; then
    python3 - "${ROOT_DIR}" <<'PY' || FAIL=1
import sys, pathlib
root = pathlib.Path(sys.argv[1])
try:
    import yaml
except ImportError:
    print("  SKIP: PyYAML not installed")
    sys.exit(0)
for p in sorted(list(root.glob("kas/*.yml")) + list(root.glob(".github/workflows/*.yml"))):
    with open(p, "r", encoding="utf-8") as f:
        yaml.safe_load(f)
    print(f"  OK: {p.relative_to(root)}")
PY
fi

if [ "${FAIL}" -ne 0 ]; then
    echo "=== LAYER VALIDATION FAILED ==="
    exit 1
fi
echo "=== LAYER VALIDATION PASSED ==="
