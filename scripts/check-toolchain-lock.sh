#!/bin/sh
# Keep the checked-in extraction tied to CI's F* release and the reviewed C inventory.
set -eu
cd "$(dirname "$0")/.."
lock=verification/toolchain.lock
version=$(sed -n 's/^FSTAR_VERSION=//p' "$lock")
commit=$(sed -n 's/^KARAMEL_COMMIT=//p' "$lock")
grep -Eq '^v[0-9]{4}\.[0-9]{2}\.[0-9]{2}$' <<END
$version
END
grep -Eq '^[0-9a-f]{40}$' <<END
$commit
END
grep -Fq "FSTAR_VERSION: $version" .github/workflows/ci.yml
for file in src/generated/Custard.c src/generated/Custard.h; do
  grep -Fq "KaRaMeL version: $commit" "$file"
done
for file in src/generated/Custard.c src/generated/Custard.h verification/unproved-c-legacy.txt; do
  grep -Fxq "$(shasum -a 256 "$file")" "$lock" || {
    echo "toolchain.lock mismatch for $file. Verify the extraction and review the recorded hashes." >&2
    exit 1
  }
done
sed -n 's/.*--custard_entry \([^ ]*\).*/\1/p' scripts/verify-fstar.sh | tr . _ |
while read -r symbol; do
  grep -Eq "(^|[^A-Za-z0-9_])${symbol}([^A-Za-z0-9_]|$)" src/generated/Custard.h
done
python3 scripts/check-proved-c.py
echo "Verified F* release, KaRaMeL revision, extraction and C inventory."
