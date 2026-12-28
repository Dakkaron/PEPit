"""GCC-15 / IDF 6.x / Arduino 4.0 compat patches for build artifacts.

The 61.04.00 upgrade (IDF 6.1.1, GCC 15.2, gnu23 default) breaks three
dependency layers whose sources are downloaded, not committed:

1. libdeps: several libraries call malloc/free without <stdlib.h>; GCC 15
   stopped including it transitively.
2. managed_components: tinycbor redefines unreachable(), which GCC 15's
   stddef.h now defines in C23 mode (IDF 6.0 defaults to gnu23).
3. Arduino core 4.0.0 BLE lib: GCC 15.2 false-positives -Wstringop-overflow
   on inlined std::atomic<bool>::operator bool() in
   BLERemoteGatt.bluedroid.cpp (no 4.0.x patch release exists).

All patches are idempotent and scan-based; safe to re-run after any
dependency refresh (`pio pkg update`, cleared .pio, fresh machine).

Usage: python3 scripts/patch_gcc15_compat.py <project-dir>
"""
import os
import re
import sys

USE_RE = re.compile(r"\b(malloc|calloc|realloc|free|abort|getenv|qsort|bsearch)\s*\(")
STDLIB_INC_RE = re.compile(r"#\s*include\s*[<\"](stdlib\.h|cstdlib)[\">]")
INCLUDE_LINE_RE = re.compile(r"^\s*#\s*include\b")
UNREACHABLE_DEF_RE = re.compile(r"^(\s*)#\s*define\s+unreachable\(\)\s+__builtin_unreachable\(\)\s*$")
UNREACHABLE_GUARD_RE = re.compile(r"#\s*ifndef\s+unreachable\b")
PRAGMA = '#pragma GCC diagnostic ignored "-Wstringop-overflow"\n'
BLE_FILE_RELPATH = os.path.join(
    "libraries", "BLE", "src", "remote", "BLERemoteGatt.bluedroid.cpp"
)


def read(path):
    with open(path, "r", encoding="utf-8", errors="ignore") as f:
        return f.readlines()


def write(path, lines):
    with open(path, "w", encoding="utf-8") as f:
        f.writelines(lines)


def patch_stdlib(lines):
    content = "".join(lines)
    if not USE_RE.search(content) or STDLIB_INC_RE.search(content):
        return None
    insert_at = 0
    for i, line in enumerate(lines):
        if INCLUDE_LINE_RE.match(line):
            insert_at = i + 1
            break
    lines.insert(insert_at, "#include <stdlib.h>\n")
    return lines


def patch_unreachable_guard(lines):
    content = "".join(lines)
    if UNREACHABLE_GUARD_RE.search(content):
        return None
    for i, line in enumerate(lines):
        m = UNREACHABLE_DEF_RE.match(line)
        if m:
            indent = m.group(1)
            lines[i:i + 1] = [
                f"{indent}#ifndef unreachable\n",
                line,
                f"{indent}#endif\n",
            ]
            return lines
    return None


def patch_ble_pragma(lines):
    if any(PRAGMA.strip() in ln for ln in lines):
        return None
    insert_at = 0
    for i, line in enumerate(lines):
        if line.startswith("#"):
            insert_at = i
            break
    lines.insert(insert_at, PRAGMA)
    return lines


def apply(path, fn, label):
    try:
        lines = read(path)
    except OSError:
        return False
    patched = fn(lines)
    if patched is None:
        return False
    write(path, patched)
    print(f"patched ({label}): {path}")
    return True


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    project = os.path.abspath(sys.argv[1])
    n = 0

    libdeps_root = os.path.join(project, ".pio", "libdeps")
    if os.path.isdir(libdeps_root):
        for env in sorted(os.listdir(libdeps_root)):
            for root, _dirs, files in os.walk(os.path.join(libdeps_root, env)):
                for fn in files:
                    if fn.endswith((".cpp", ".cc", ".cxx", ".h", ".hpp")):
                        n += apply(os.path.join(root, fn), patch_stdlib, "stdlib")

    mc_root = os.path.join(project, "managed_components")
    if os.path.isdir(mc_root):
        for root, _dirs, files in os.walk(mc_root):
            for fn in files:
                if fn.endswith((".h", ".hpp")):
                    n += apply(os.path.join(root, fn), patch_unreachable_guard, "unreachable")

    core = os.environ.get("PLATFORMIO_CORE_DIR") or os.path.expanduser("~/.platformio")
    ble_file = os.path.join(core, "packages", "framework-arduinoespressif32", BLE_FILE_RELPATH)
    if os.path.isfile(ble_file):
        n += apply(ble_file, patch_ble_pragma, "stringop-overflow")

    print(f"done: {n} file(s) patched")


if __name__ == "__main__":
    main()