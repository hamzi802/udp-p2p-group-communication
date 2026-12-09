#!/usr/bin/env bash
# Creates the demo files in ./fixtures (default) with a SHA256SUMS list.
# The content is pseudo-random but FIXED (same seed), so every computer that
# runs this script gets byte-identical files and the same checksums.
# Usage: scripts/make_fixtures.sh [output_dir]
set -euo pipefail
OUT="${1:-fixtures}"
mkdir -p "$OUT"

python3 - "$OUT" << 'PY'
import os, random, sys
out = sys.argv[1]
MiB = 1024 * 1024
CH = 16 * 1024          # chunk size used by the transfer code
# (name, size in bytes) -- all at least 2 MiB. Some end in a partial chunk
# on purpose, because that is where off-by-one bugs hide.
files = [
    ("demo01_2MiB_exact.bin",      2 * MiB),               # whole chunks only
    ("demo02_2MiB_plus_1byte.bin", 2 * MiB + 1),           # last chunk = 1 byte
    ("demo03_3MiB.bin",            3 * MiB),
    ("demo04_3MiB_odd.bin",        3 * MiB + 12345),       # partial last chunk
    ("demo05_4MiB.bin",            4 * MiB),
    ("demo06_5MiB_odd.bin",        5 * MiB + CH - 1),      # last chunk 1 byte short
    ("demo07_6MiB.bin",            6 * MiB),
    ("demo08_8MiB.bin",            8 * MiB),
]
for i, (name, size) in enumerate(files):
    rng = random.Random(1000 + i)        # fixed seed per file
    path = os.path.join(out, name)
    with open(path, "wb") as f:
        left = size
        while left > 0:
            n = min(left, 1 << 20)
            f.write(rng.randbytes(n))
            left -= n
    print("wrote", path, size, "bytes")
PY

( cd "$OUT" && sha256sum demo*.bin > SHA256SUMS )
echo
echo "Checksums in $OUT/SHA256SUMS:"
cat "$OUT/SHA256SUMS"
echo
echo "Verify any time with:  (cd $OUT && sha256sum -c SHA256SUMS)"
