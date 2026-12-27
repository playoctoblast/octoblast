#!/usr/bin/env bash
# build_server_kit.sh [--channel test|live] OUT -- the v3 ("Octoblast") server kit (docs/V3_PKG.md §5).
#
#   OUT/octoblast-server-kit/            kur.sh guncelle.sh durum.sh provision_vps.sh octoblast-server.service
#                                        SUNUCU_KURULUM.md kit/{lib.sh, BUILDINFO, octoblast-server.x86_64-linux-musl}
#                                        LICENSES/*.txt ([3.7 V-LISANS] AGPL text, notices, Rust crates, source address)
#   OUT/octoblast-server-kit.tar.gz      the same folder (keeps the exec bits; unpack with tar -xzf)
#   OUT/SHA256SUMS.txt
#
# The server program is net/blt2-net's blt2-server (this branch: the v3 relay with the public-server limits and the
# voice relay), built static for x86_64-unknown-linux-musl on this Mac: cargo --offline --locked (no download), the
# rustup toolchain (~/.cargo/bin first: Homebrew's cargo has no musl std), rust-lld, and --remap-path-prefix so no local
# path is inside. --channel picks the kit's default game port (BUILDINFO default_port): test 26790 (the TEST apps),
# live 26700 (the public apps). The public server and port are still the owner's open decision (docs/V3_PKG.md §8).
# The kit names no server: the address is always kur.sh's parameter. The v3 content audit runs on the folder and the
# tar before they are kept.
#   BLT2_PKG_BUILD_ROOT=<dir>    the cargo target folder goes to <dir>/build-v3-kit-cargo (default: this checkout)
#   BLT2_V3_AUDIT_REPORT=<file>  the audit's report (default OUT/v3_audit_server_kit.txt)
set -euo pipefail
D=$(cd "$(dirname "$0")/../.." && pwd)
CHANNEL=test
OUT=
while [ $# -gt 0 ]; do
  case "$1" in
    --channel) shift; CHANNEL=${1:-}; [ "$CHANNEL" = test ] || [ "$CHANNEL" = live ] || { echo "--channel test|live" >&2; exit 2; } ;;
    -*) echo "build_server_kit: unknown option $1" >&2; exit 2 ;;
    *) OUT=$1 ;;
  esac
  shift
done
[ -n "$OUT" ] || { echo "usage: build_server_kit.sh [--channel test|live] OUT" >&2; exit 2; }
NET="$D/net/blt2-net"
SRC="$D/tools/pkg/server-kit"
BR=${BLT2_PKG_BUILD_ROOT:-$D}
CT="$BR/build-v3-kit-cargo"
TARGET=x86_64-unknown-linux-musl
KIT=octoblast-server-kit
AUD_REPORT=${BLT2_V3_AUDIT_REPORT:-"$OUT/v3_audit_server_kit.txt"}
if [ "$CHANNEL" = live ]; then PORT=26700; REL="Octoblast"; else PORT=26790; REL="Octoblast TEST"; fi
export PATH="$HOME/.cargo/bin:$PATH"
fail() { echo "build_server_kit: $*" >&2; exit 3; }

for f in kur.sh guncelle.sh durum.sh provision_vps.sh octoblast-server.service SUNUCU_KURULUM.md kit/lib.sh; do
  [ -f "$SRC/$f" ] || fail "kit source missing: $SRC/$f"
done
rustup target list --installed 2>/dev/null | grep -qx "$TARGET" || fail "the rustup target $TARGET is not installed (no download here)"

# ── 1. the static server program ────────────────────────────────────────────────────────────────────────────────────
echo "=== blt2-server for $TARGET (cargo --offline --locked, -j4) ==="
RF="--remap-path-prefix=$NET=/src/blt2-net --remap-path-prefix=$HOME/.cargo=/cargo --remap-path-prefix=$HOME/.rustup=/rustup"
(cd "$NET" && CARGO_TARGET_DIR="$CT" RUSTFLAGS="$RF" CARGO_TARGET_X86_64_UNKNOWN_LINUX_MUSL_LINKER=rust-lld \
   cargo build --release --offline --locked -j 4 --target "$TARGET" --bin blt2-server)
BIN="$CT/$TARGET/release/blt2-server"
[ -f "$BIN" ] || fail "$BIN was not produced"
desc=$(file -b "$BIN")
echo "$desc" | grep -q 'ELF 64-bit LSB.*x86-64' || fail "not an x86-64 ELF: $desc"
echo "$desc" | grep -qE 'statically linked|static-pie linked' || fail "not static: $desc"
LC_ALL=C grep -q -a "/Users/" "$BIN" && echo "build_server_kit: note: a /Users/ path is still inside the program (see the audit's BUILD-PATH)"

# ── 2. the kit folder ───────────────────────────────────────────────────────────────────────────────────────────────
tree_hash() {   # sha256 over the sorted "<sha256>  <path>" lines of the server's build inputs (as the 2.x kit)
  (cd "$NET" && find Cargo.toml Cargo.lock src -type f | LC_ALL=C sort | while IFS= read -r f; do
     printf '%s  %s\n' "$(shasum -a 256 "$f" | cut -d' ' -f1)" "$f"; done | shasum -a 256 | cut -d' ' -f1)
}
K="$OUT/$KIT"
rm -rf "${K:?}" "${OUT:?}/$KIT.tar.gz" "${OUT:?}/SHA256SUMS.txt"
mkdir -p "$K/kit"
for f in kur.sh guncelle.sh durum.sh provision_vps.sh; do install -m 0755 "$SRC/$f" "$K/$f"; done
install -m 0644 "$SRC/octoblast-server.service" "$K/octoblast-server.service"
install -m 0644 "$SRC/SUNUCU_KURULUM.md" "$K/SUNUCU_KURULUM.md"
install -m 0644 "$SRC/kit/lib.sh" "$K/kit/lib.sh"
install -m 0755 "$BIN" "$K/kit/octoblast-server.x86_64-linux-musl"
# [3.7 V-LISANS] LICENSES/: the AGPL text, the notices, the Rust crates and the source address (tools/licences/licences.py)
python3 -I "$D/tools/licences/licences.py" check || fail "the licence list needs attention (tools/licences/components.json)"
python3 -I "$D/tools/licences/licences.py" crates check --target "$TARGET" || fail "a Rust crate of the server has no licence entry"
python3 -I "$D/tools/licences/licences.py" stage server "$K/LICENSES" --name "$REL" --version "$(sed -n 's/^version = "\(.*\)"/\1/p' "$NET/Cargo.toml" | head -1)" --strict \
  || fail "the licence folder could not be made"
SHA=$(shasum -a 256 "$K/kit/octoblast-server.x86_64-linux-musl" | cut -d' ' -f1)
COMMIT=$(git -C "$D" rev-parse --short=12 HEAD 2>/dev/null || echo unknown)
DIRTY=$(grep -q . <<< "$(git -C "$D" status --porcelain -- net/blt2-net tools/pkg 2>/dev/null)" && echo "+local changes" || true)
cat > "$K/kit/BUILDINFO" <<INFO
octoblast_server_sha256=$SHA
source_tree_sha256=$(tree_hash)
cargo_lock_sha256=$(shasum -a 256 "$NET/Cargo.lock" | cut -d' ' -f1)
target=$TARGET static=yes
rustc=$(rustc --version)
built_at_utc=$(date -u +%Y-%m-%dT%H:%M:%SZ)
build_cmd=cargo build --release --offline --locked --target $TARGET --bin blt2-server (rust-lld, RUSTFLAGS remap-path-prefix; net/blt2-net, K1, party and voice on)
crate_version=$(sed -n 's/^version = "\(.*\)"/\1/p' "$NET/Cargo.toml" | head -1)
default_port=$PORT
channel=$CHANNEL
release=$REL ($COMMIT$DIRTY)
INFO
find "$K" -exec xattr -c {} + 2>/dev/null || true
for f in "$K"/*.sh "$K/kit/lib.sh"; do bash -n "$f" || fail "syntax error in $f"; done
grep -q '@PORT@' "$K/octoblast-server.service" || fail "the unit has no @PORT@ placeholder"

# ── 3. the tar, its check, the sums ─────────────────────────────────────────────────────────────────────────────────
(cd "$OUT" && COPYFILE_DISABLE=1 tar --no-xattrs -czf "$KIT.tar.gz" --uid 0 --gid 0 --uname root --gname root "$KIT" 2>/dev/null \
   || COPYFILE_DISABLE=1 tar -czf "$KIT.tar.gz" "$KIT")
X="$OUT/.verify"
rm -rf "${X:?}"; mkdir -p "$X"
tar -xzf "$OUT/$KIT.tar.gz" -C "$X"
diff -r "$K" "$X/$KIT" >/dev/null || fail "the tar differs from the folder"
[ -x "$X/$KIT/kur.sh" ] && [ -x "$X/$KIT/kit/octoblast-server.x86_64-linux-musl" ] || fail "exec bits lost in the tar"
rm -rf "${X:?}"
. "$D/tools/pkg/audit_addr.sh"
audit_addr_args "$D" build_server_kit   # [3.7 V-SABIT, VEKSIK-2] the public source has no server address to look for
if ! python3 -I "$D/tools/pkg/v3_audit.py" ${AUD_ADDR[@]+"${AUD_ADDR[@]}"} "$K" "$OUT/$KIT.tar.gz" > "$AUD_REPORT" 2>&1; then
  grep -E '^(FAIL|v3_audit)' "$AUD_REPORT" >&2 || tail -20 "$AUD_REPORT" >&2
  rm -rf "${K:?}" "${OUT:?}/$KIT.tar.gz"
  fail "v3 content audit failed (report: $AUD_REPORT)"
fi
echo "v3 content audit: $(tail -1 "$AUD_REPORT")"
(cd "$OUT" && { shasum -a 256 "$KIT.tar.gz"; find "$KIT" -type f | LC_ALL=C sort | while IFS= read -r f; do shasum -a 256 "$f"; done; } > SHA256SUMS.txt)
cat "$K/kit/BUILDINFO"
cat "$OUT/SHA256SUMS.txt"
