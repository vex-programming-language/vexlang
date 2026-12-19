#!/usr/bin/env python3
"""
Vex Lang Diagnostic Verification Gate (modeled on OpenJDK MessageInfo + CheckExamples).

Checks:
  1. compiler.properties validity + generated file freshness (gen_compiler_properties.py --check).
  2. Zero raw fprintf(stderr, ...) / vfprintf(stderr, ...) / VexCheck_warnf in language/compiler/
     outside vex_diag_gen.c, and zero direct vex_crash_dump("...") in language/runtime/.
  3. Zero dead ENFORCED keys: every ENFORCED compiler.* key is called in language/compiler/,
     and every ENFORCED runtime.trap.* key is referenced in language/runtime/.
  4. Reproducer coverage: every ENFORCED key is either covered by tests/examples
     (language/corpus/err/, tools/test_vexc.py, core/**/test/, language/test/diags/examples/)
     or explicitly tracked in language/test/diags/examples.not-yet.txt, with zero stale entries.

Usage:
  python3 language/test/diags/check_diags.py
  python3 language/test/diags/check_diags.py --update-not-yet
"""

import argparse
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path("/Users/vexgraph/~vexlang")
COMP_DIR = ROOT / "language" / "compiler" / "c23"
RT_DIR = ROOT / "language" / "runtime"
PROPS_PATH = ROOT / "language" / "compiler" / "compiler.properties"
NOT_YET_PATH = ROOT / "language" / "test" / "diags" / "examples.not-yet.txt"
EXAMPLES_DIR = ROOT / "language" / "test" / "diags" / "examples"

sys.path.insert(0, str(ROOT / "tools"))
import gen_compiler_properties as gcp


def check_codegen_freshness():
    res = subprocess.run(
        [sys.executable, str(ROOT / "tools" / "gen_compiler_properties.py"), "--check"],
        capture_output=True,
        text=True,
        check=False,
    )
    if res.returncode != 0:
        raise RuntimeError(f"Codegen freshness check failed:\n{res.stderr.strip() or res.stdout.strip()}")


def check_zero_raw_diags():
    bad = []
    raw_re = re.compile(r"\b(?:fprintf|vfprintf)\s*\(\s*stderr\b|\bVexCheck_warnf\b")
    for p in sorted(COMP_DIR.rglob("*.[ch]")):
        if p.name in ("vex_diag_gen.c", "diag.c"):
            continue
        txt = p.read_text(encoding="utf-8")
        for lno, line in enumerate(txt.splitlines(), 1):
            if raw_re.search(line):
                bad.append(f"{p.relative_to(ROOT)}:{lno}: {line.strip()}")

    rt_raw_re = re.compile(r'\bvex_crash_dump\s*\(\s*"')
    for fname in ("vex_runtime.h", "vex_runtime.c"):
        p = RT_DIR / fname
        txt = p.read_text(encoding="utf-8")
        for lno, line in enumerate(txt.splitlines(), 1):
            if rt_raw_re.search(line):
                bad.append(f"{p.relative_to(ROOT)}:{lno}: {line.strip()}")

    if bad:
        details = "\n  ".join(bad[:20])
        raise RuntimeError(f"Found {len(bad)} raw uncodified diagnostic call(s):\n  {details}")


def check_zero_dead_enforced(entries: list):
    comp_src = "\n".join(
        p.read_text(encoding="utf-8")
        for p in sorted(COMP_DIR.rglob("*.[ch]"))
        if p.name not in ("vex_diag_gen.h", "vex_diag_gen.c", "diag.h", "diag.c")
    )
    rt_src = "\n".join(
        (RT_DIR / fname).read_text(encoding="utf-8")
        for fname in ("vex_runtime.h", "vex_runtime.c")
    )

    dead = []
    for e in entries:
        if e["status"] != "ENFORCED":
            continue
        if e["kind"] == "compiler":
            fn_name = gcp.key_to_fn_name(e["key"])
            if not re.search(rf"\b{re.escape(fn_name)}\s*\(", comp_src):
                dead.append(f"{e['key']} (expected call to {fn_name})")
        elif e["kind"] == "runtime":
            tid = gcp.key_to_trap_id(e["key"])
            if not re.search(rf"\b{re.escape(tid)}\b", rt_src):
                dead.append(f"{e['key']} (expected reference to {tid})")

    if dead:
        details = "\n  ".join(dead[:20])
        raise RuntimeError(f"Found {len(dead)} dead ENFORCED diagnostic key(s):\n  {details}")


def collect_covered_keys(entries: list) -> set:
    corpus_text_parts = [(ROOT / "tools" / "test_vexc.py").read_text(encoding="utf-8")]
    for p in (ROOT / "core").rglob("*.vex"):
        if "test" in p.parts:
            corpus_text_parts.append(p.read_text(encoding="utf-8"))
    if EXAMPLES_DIR.exists():
        for p in EXAMPLES_DIR.rglob("*"):
            if p.is_file():
                corpus_text_parts.append(p.read_text(encoding="utf-8", errors="ignore"))
    all_tests = "\n".join(corpus_text_parts)

    covered = set()
    for e in entries:
        if e["status"] != "ENFORCED":
            continue
        key = e["key"]
        code = e["code"]
        if (
            key in all_tests
            or f"[{code}]" in all_tests
            or f'"{code}"' in all_tests
            or (code == "PARSE" and "parse error" in all_tests)
        ):
            covered.add(key)
    return covered


def load_not_yet() -> list:
    if not NOT_YET_PATH.exists():
        return []
    keys = []
    for line in NOT_YET_PATH.read_text(encoding="utf-8").splitlines():
        s = line.strip()
        if not s or s.startswith("#"):
            continue
        keys.append(s)
    return keys


def write_not_yet(uncovered: list):
    NOT_YET_PATH.parent.mkdir(parents=True, exist_ok=True)
    header = [
        "# SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception",
        "#",
        "# Modeled on OpenJDK javac's test/langtools/tools/javac/diags/examples.not-yet.txt.",
        "# Lists ENFORCED keys in language/compiler/compiler.properties that do not yet",
        "# have a dedicated reproducer assertion in tools/test_vexc.py, core/**/test/,",
        "# or language/test/diags/examples/.",
        "#",
        "# When adding a reproducer for a key, remove it from this file.",
        "",
    ]
    NOT_YET_PATH.write_text("\n".join(header + sorted(uncovered)) + "\n", encoding="ascii")


def main():
    ap = argparse.ArgumentParser(description="Verify compiler.properties catalog and diagnostic wiring")
    ap.add_argument("--update-not-yet", action="store_true", help="Regenerate examples.not-yet.txt")
    args = ap.parse_args()

    check_codegen_freshness()
    entries = gcp.parse_properties(PROPS_PATH)
    check_zero_raw_diags()
    check_zero_dead_enforced(entries)

    enforced_keys = {e["key"] for e in entries if e["status"] == "ENFORCED"}
    covered = collect_covered_keys(entries)
    uncovered = sorted(enforced_keys - covered)

    if args.update_not_yet:
        write_not_yet(uncovered)
        print(f"Updated {NOT_YET_PATH.relative_to(ROOT)} ({len(uncovered)} uncovered ENFORCED keys)")
        return 0

    not_yet = set(load_not_yet())
    stale_not_yet = sorted(not_yet - enforced_keys)
    if stale_not_yet:
        details = "\n  ".join(stale_not_yet[:20])
        raise RuntimeError(f"Stale key(s) in examples.not-yet.txt (not ENFORCED in compiler.properties):\n  {details}")

    untracked = sorted((enforced_keys - covered) - not_yet)
    if untracked:
        details = "\n  ".join(untracked[:20])
        raise RuntimeError(
            f"Found {len(untracked)} ENFORCED key(s) with no reproducer and not in examples.not-yet.txt:\n  {details}"
        )

    enforced_comp = sum(1 for e in entries if e["kind"] == "compiler" and e["status"] == "ENFORCED")
    enforced_rt = sum(1 for e in entries if e["kind"] == "runtime" and e["status"] == "ENFORCED")
    enforced_lint = sum(1 for e in entries if e["kind"] == "lint" and e["status"] == "ENFORCED")
    planned_total = sum(1 for e in entries if e["status"] == "PLANNED")
    print(
        f"OK: {len(entries)} catalog entries "
        f"(ENFORCED: {enforced_comp} compiler + {enforced_rt} runtime + {enforced_lint} lint; "
        f"PLANNED: {planned_total}; 0 raw stderr/crash calls; 0 dead keys; "
        f"reproducers: {len(covered)}/{len(enforced_keys)} covered, {len(not_yet)} in examples.not-yet.txt)"
    )
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except Exception as exc:
        print(f"DIAG CHECK FAILED: {exc}", file=sys.stderr)
        sys.exit(1)
