#!/usr/bin/env python3
"""ps4_twin.py -- [3.5 PS4-IZLE, 3.7 Y-PS4IZLE] turn one station of a real-app gate into the PS4 program's Mac desk twin.

The twin (ps4/src/main_ps4.cpp built for this Mac, ps4/cmake/ps4_app.cmake without the PS4 toolchain) is started through
ps4/tools/ps4_desk_station.sh in place of the desktop app, exactly as ps4/tools/ps4_room_gate.py does for its rooms. The station
keeps every port, folder and environment variable of the gate's harness (app20/tools/u3_flow.py App); the station script maps
BLT2_CONFIG_DIR onto the twin's data folder and links the ROM and the BIOS there (outside git, never copied).

Used by tools/sey8_gate.py (--ps4-bin ... --twin-spect: the spectators / viewers are twins), tools/rejoin1_gate.py (--ps4-bin ...
--twin-station N: station N is the twin) and tools/bot1_gate.py (--ps4-bin ... --twin-newcomer: every newcomer is a twin). Written in
3.5 (branch w35/ps4-izle, parked by ruling 272) and taken into 3.7 by Y-PS4IZLE. Local only, like the gates themselves.
"""
import os

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, "..", ".."))
STATION = os.path.join(HERE, "ps4_desk_station.sh")


def twinize(app, ps4_bin, rom, bios_dir):
    """app: a u3_flow.App not yet started. The gate's later checks find the twin's save at <dir>/saves (its data folder)."""
    if not ps4_bin or not os.path.isfile(ps4_bin):
        raise SystemExit("--ps4-bin: no desk twin binary at %r" % ps4_bin)
    if not bios_dir:
        raise SystemExit("the desk twin needs --bios-dir (bios7.bin, bios9.bin)")
    app.bundle_exe = STATION   # u3_flow.App runs THIS instead of --bin
    app.extra_env.update({"PS4_DESK_BIN": os.path.abspath(ps4_bin), "PS4_DESK_ROM": os.path.abspath(rom),
                          "PS4_DESK_BIOS": os.path.abspath(bios_dir), "PS4_DESK_ASSETS": os.path.join(ROOT, "app20", "assets")})
    app.ps4_twin = True
    return app


def stations(apps):
    return {x.name: ("ps4 desk twin" if getattr(x, "ps4_twin", False) else "desktop app") for x in apps}
