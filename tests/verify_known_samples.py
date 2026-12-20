#!/usr/bin/env python3
"""Re-run the oracle-derived regression hashes when the licensed samples are
available locally.  Samples are not distributed with OpenFSDB.

Set VERDI_HOME, VCS_HOME, FSDB_WORK and ANALOG_FSDB as needed.  Missing files
are reported as SKIP; any mismatch exits non-zero.
"""
import argparse
import hashlib
import os
import subprocess
import sys
from pathlib import Path


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--fsdbdump", default=str(Path(__file__).resolve().parents[1] / "build" / "fsdbdump"))
    parser.add_argument("--manifest", default=str(Path(__file__).resolve().parent / "expected_hashes.tsv"))
    args = parser.parse_args()

    checked = skipped = failed = 0
    for line in Path(args.manifest).read_text().splitlines():
        if not line or line.startswith("#"):
            continue
        name, mode, template, expected = line.split("\t")
        path = os.path.expandvars(template)
        if "$" in path or not Path(path).is_file():
            print(f"SKIP {name}: sample not available ({path})")
            skipped += 1
            continue
        result = subprocess.run([args.fsdbdump, mode, path], stdout=subprocess.PIPE,
                                stderr=subprocess.PIPE)
        actual = hashlib.sha256(result.stdout).hexdigest()
        if result.returncode != 0 or actual != expected:
            print(f"FAIL {name}: rc={result.returncode} sha256={actual} expected={expected}")
            print(result.stderr.decode("utf-8", "replace")[:2000])
            failed += 1
        else:
            print(f"PASS {name}")
            checked += 1
    print(f"{checked} passed, {skipped} skipped, {failed} failed")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
