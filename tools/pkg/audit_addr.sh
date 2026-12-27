# audit_addr.sh -- the ONE rule for a checkout that knows no server address (3.7 V-SABIT VEKSIK-2, S-PAKET). Sourced, bash 3.2.
#
# The ADDR rule of tools/pkg/v3_audit.py needs a server address to look for: BLT2_VPS_ADDR, or the local list of the owner's
# checkout (<git common dir>/info/forbidden, never in a tree). A checkout with neither (the public source, a source archive: no
# server is named anywhere in it) skips that one rule with a note; every other rule runs. Where the list exists the full check
# stays: an empty or broken list still fails (ADDR-SOURCE).
#
# audit_addr_args CHECKOUT CALLER -> sets the array AUD_ADDR: (--no-addr) in a checkout with neither, else empty. Use it as
#   python3 -I .../v3_audit.py ${AUD_ADDR[@]+"${AUD_ADDR[@]}"} ...
audit_addr_args() {
  local gc
  AUD_ADDR=()
  [ -z "${BLT2_VPS_ADDR:-}" ] || return 0
  gc=$(git -C "$1" rev-parse --path-format=absolute --git-common-dir 2>/dev/null || true)
  if [ -n "$gc" ] && [ -e "$gc/info/forbidden" ]; then return 0; fi
  AUD_ADDR=(--no-addr)
  echo "$2: note: no server address to check the package against (no BLT2_VPS_ADDR, no local forbidden list):"
  echo "$2: note: the audit's ADDR check is skipped (set BLT2_VPS_ADDR=<your server's IPv4> to run it)"
}
