# Tests

## Smoke test (always runs)

`ctest --test-dir build` runs `openfsdb_smoke.cpp`, which checks public error
handling without requiring any FSDB sample.

## Licensed-sample hash verification (optional)

`verify_known_samples.py` re-runs the exact comparisons recorded in
`docs/VERIFICATION.md`.  FSDB files from Synopsys Verdi/VCS are not
redistributed here.  Set any missing variables for paths you have:

```bash
export VERDI_HOME=/path/to/verdi/V-2023.12-SP2
export VCS_HOME=/path/to/vcs/V-2023.12-SP2
export FSDB_WORK=/path/to/fsdb_work
export ANALOG_FSDB=/path/to/hspice/analog.fsdb

python3 tests/verify_known_samples.py \
    --fsdbdump "$(pwd)/build/fsdbdump"
```

The script hashes stdout only (stderr may contain the partial-coverage note),
reports missing samples as `SKIP`, and exits non-zero for any mismatch.
`expected_hashes.tsv` is the canonical manifest; each line is an independent
regression check for metadata or value-change JSONL.
