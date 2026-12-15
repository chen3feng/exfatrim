#!/bin/sh
# Integration test: real exFAT image, real DKIOCUNMAP, fsck check.
set -e
BIN="$(cd "$(dirname "$0")/.." && pwd)/exfatrim"
[ -x "$BIN" ] || { echo "build exfatrim first (make)"; exit 1; }

WORK="$(mktemp -d /tmp/exfatrim.XXXXXX)"
MNT="$WORK/mnt"
IMG="$WORK/test.dmg"
cleanup() {
    diskutil unmount "$MNT" >/dev/null 2>&1 || true
    hdiutil detach "$DEV" >/dev/null 2>&1 || true
    rm -rf "$WORK"
}
trap cleanup EXIT

hdiutil create -size 64m -fs exFAT -volname RIMTEST -type UDIF "$IMG" >/dev/null
hdiutil attach -nobrowse -mountpoint "$MNT" "$IMG" >/dev/null
DEV="$(diskutil info "$MNT" | awk '/Part of Whole/{print "/dev/" $NF}')"
SLICE="$(diskutil info "$MNT" | awk '/Device Node/{print $NF}')"

# Populate, then create free holes in the middle of the cluster heap.
dd if=/dev/zero of="$MNT/keep1" bs=1m count=4 2>/dev/null
dd if=/dev/zero of="$MNT/hole1" bs=1m count=6 2>/dev/null
dd if=/dev/zero of="$MNT/keep2" bs=1m count=3 2>/dev/null
dd if=/dev/zero of="$MNT/hole2" bs=1m count=8 2>/dev/null
dd if=/dev/zero of="$MNT/keep3" bs=1m count=2 2>/dev/null
sync
rm -f "$MNT/hole1" "$MNT/hole2"
rm -rf "$MNT/.Trashes"
sync

# Expected free bytes as reported by the OS before unmount.
EXPECT_BYTES="$(diskutil info "$SLICE" | sed -n 's/.*Volume Free Space:.*(\([0-9]*\) Bytes).*/\1/p')"
[ -n "$EXPECT_BYTES" ] || { echo "FAIL: cannot read free space"; exit 1; }

# Dry-run is also offline; it parses the bitmap and prints the total.
OUT="$("$BIN" --dry-run "$SLICE")"
echo "$OUT"
GOT_BYTES="$(echo "$OUT" | sed -n 's/^free: \([0-9]*\) bytes.*/\1/p')"
[ "$GOT_BYTES" = "$EXPECT_BYTES" ] || {
    echo "FAIL: bitmap free=$GOT_BYTES, OS free=$EXPECT_BYTES"; exit 1; }
echo "ok: bitmap free bytes match OS free bytes ($EXPECT_BYTES)"

# --min-len: with a huge threshold, nothing is sent (dry-run reports 0 ranges).
OUT_MIN="$("$BIN" --dry-run --min-len 1G "$SLICE")"
echo "$OUT_MIN"
GOT_MIN="$(echo "$OUT_MIN" | sed -n 's/^free: \([0-9]*\) bytes.*/\1/p')"
[ "$GOT_MIN" = "0" ] || { echo "FAIL: --min-len 1G kept $GOT_MIN bytes"; exit 1; }
echo "ok: --min-len 1G filters out all free ranges"

# A mid-range threshold keeps only the larger ranges. Derive the expected
# count and bytes from the unfiltered extents so the test does not depend on
# the exact metadata size written by a particular macOS version.
EXPECT_MIN2="$(echo "$OUT" | sed -n 's/^  extent [0-9]*: offset=[0-9]* length=\([0-9]*\)$/\1/p' | awk '
    { total += $1; if ($1 >= 8388608) { kept += $1; count++ } }
    END { print kept " " count }')"
OUT_MIN2="$("$BIN" --dry-run --min-len 8M "$SLICE")"
echo "$OUT_MIN2"
GOT_MIN2="$(echo "$OUT_MIN2" | sed -n 's/^free: \([0-9]*\) bytes in \([0-9]*\) ranges.*/\1 \2/p')"
[ "$GOT_MIN2" = "$EXPECT_MIN2" ] || {
    echo "FAIL: --min-len 8M expected '$EXPECT_MIN2', got '$GOT_MIN2'"; exit 1; }
echo "ok: --min-len 8M keeps $EXPECT_MIN2 (bytes ranges)"

# An invalid value must be rejected with exit code 2.
if "$BIN" --dry-run --min-len bogus "$SLICE" >/dev/null 2>&1; then
    echo "FAIL: bad --min-len accepted"; exit 1
fi
echo "ok: bad --min-len rejected"

# Real unmap must succeed and leave the filesystem intact.
"$BIN" "$SLICE" >/dev/null
fsck_exfat -n "$SLICE" >/dev/null
echo "ok: fsck_exfat clean after unmap"
hdiutil attach -nobrowse -mountpoint "$MNT" "$IMG" >/dev/null
[ -f "$MNT/keep1" ] && [ -f "$MNT/keep2" ] && [ -f "$MNT/keep3" ]
echo "ok: kept files still present"
echo "all integration checks passed"
