#!/usr/bin/env python3
"""
Runner for corpus/esoteric/ -- tests valid-but-surprising Vex idioms across
vexc check and native ARM64 execution (vexc run), reporting PASS vs GAP.
"""
import glob
import os
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
LANG_DIR = os.path.abspath(os.path.join(HERE, "..", ".."))
REPO_ROOT = os.path.abspath(os.path.join(LANG_DIR, ".."))
VEXC = os.path.join(LANG_DIR, "build", "vexc")


def main() -> int:
    files = sorted(glob.glob(os.path.join(HERE, "*.vex")))
    passed = 0
    failed = 0

    for path in files:
        name = os.path.basename(path)
        chk = subprocess.run(
            [VEXC, "check", "-L", REPO_ROOT, path],
            capture_output=True, text=True, check=False,
        )
        if chk.returncode != 0:
            failed += 1
            first_err = next((l for l in chk.stderr.splitlines() if "error" in l), chk.stderr.strip())
            print(f"[GAP  CHECK] {name}: {first_err}")
            continue

        run = subprocess.run(
            [VEXC, "run", "-L", REPO_ROOT, path],
            capture_output=True, text=True, check=False,
        )
        if run.returncode != 0:
            failed += 1
            detail = (run.stderr.strip() or run.stdout.strip() or f"exit={run.returncode}").splitlines()[0]
            print(f"[GAP  RUN  ] {name}: exit={run.returncode} ({detail})")
            continue

        passed += 1
        out_line = " | ".join(l.strip() for l in run.stdout.strip().splitlines() if l.strip())
        print(f"[PASS      ] {name}: {out_line}")

    print(f"\nEsoteric corpus summary: {passed}/{len(files)} PASS, {failed} GAP(s)")
    return 0 if failed == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
