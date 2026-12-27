#!/usr/bin/env bash
# Run inside the VM (MSYS2 MINGW64): builds the Windows relay blt2-server.exe (x86_64-pc-windows-gnu, cargo --offline --locked, the registry
# cache of C:\blt2\rust from the 1.0 W1 build; net/blt2-net staged to ~/Downloads/blt2_20_stage/net_src/blt2-net) into out_net/.
# [3.7 Y-WINDOWS] BLT2_VM_STAGE (the stage as the VM sees it) and BLT2_VM_WORK_DIR: a job's own folders; the defaults are the old ones.

set -euo pipefail
export MSYSTEM=MINGW64
export PATH="/mingw64/bin:/c/blt2/rust/cargo/bin:/usr/bin:$PATH"
export CARGO_HOME='C:\blt2\rust\cargo' RUSTUP_HOME='C:\blt2\rust\rustup'
M=${BLT2_VM_STAGE:-//Mac/Home/Downloads/blt2_20_stage}
W=${BLT2_VM_WORK_DIR:-/c/blt2_20}
rm -rf "${W:?}/net" && mkdir -p "$W/net"
cp -r $M/net_src/. $W/net/
cd $W/net/blt2-net
CARGO_TARGET_DIR=$(cygpath -w "$W/build-net")
export CARGO_TARGET_DIR
echo "== $(rustc +stable-x86_64-pc-windows-gnu --version)"
cargo +stable-x86_64-pc-windows-gnu build --release --locked --offline --bin blt2-server 2>&1 | tail -n 15
E=$W/build-net/release/blt2-server.exe
ls -l $E
objdump -f $E | sed -n 's/^architecture: //p'
objdump -p $E | sed -n 's/^\tDLL Name: //p'
cp -f $E $M/out_net/blt2-server.exe
sha256sum $E
