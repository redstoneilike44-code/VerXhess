#!/bin/bash
# Build each optional feature of verxhess_new.c on its own and test it against the old engine.
#   tools/batch.sh ./verxhess_v7 SEE LMP QTT
OLD=${1:?need the old engine}; shift
for f in "$@"; do
  gcc -O2 -DUSE_$f -o verxhess_$f verxhess_new.c -lm -pthread || exit 1
  echo "=== $f"
  tools/compare.sh "$OLD" "./verxhess_$f"
done
