#!/usr/bin/env python3
"""room_run.py -- 3.7 Y-WINDOWS: a LAN room of two apps inside the Windows VM, without LAN discovery.

  python3 room_run.py GATES_TREE MP_TEST_DIR short --secs S | room | play  + v22_replay_gate's other arguments
                                                                               (no -I: the gates find each other by path)

Two apps and the LAN room's own blt2-server.exe on 127.0.0.1.
  short       lobby, S seconds of battle, both leave the room; both recordings are finished; the two stations and the «Analiz» playback of
              each recording are equal on rng, scene, recs, objs, set by set (ruling 133)
  room, play  app20/tools/v22_replay_gate.py's own gates (a whole match to The Result). They count seconds, and the emulated x86-64 of the VM runs two
              apps at about a quarter of the game's speed: there the match does not end before --cap. For a real PC.
The gates themselves are the Mac's, unchanged; only the way into the room is another one: the second app joins by the address 127.0.0.1 and nobody opens
the LAN list, so no app sends a discovery broadcast into the network the machine is on.
"""
import os
import shutil
import sys
import time
import traceback


def main():
    tree, mp = os.path.abspath(sys.argv[1]), os.path.abspath(sys.argv[2])
    os.environ.setdefault("BLT2_PORT_BLOCK", "1")   # the VM has ports of its own
    for p in (mp, os.path.join(tree, "y1", "tools"), os.path.join(tree, "tools"), os.path.join(tree, "app20", "tools")):
        sys.path.insert(0, p)
    import v22_replay_gate as R   # noqa: E402
    UG, U = R.UG, R.U

    def lan_room(a, b, lan_port, extra=()):
        a.cmd("action host_lan_room")
        st = a.wait_state("room", 40)
        ok = U.check("%s: room created (LAN child blt2-server)" % a.name, st is not None, st and st["app"]["room"])
        for x in ([b] if b is not None else []) + list(extra):
            x.cmd("ip_connect 127.0.0.1:%d" % lan_port)
            ok = U.check("%s: joined the room at 127.0.0.1" % x.name, x.wait_state("room", 20) is not None) and ok
        n = 1 + (1 if b is not None else 0) + len(extra)
        return U.check("%s: room has %d players" % (a.name, n), a.wait("%d players" % n, lambda s: U.room_players(s) == n, 15) is not None) and ok
    UG.lan_room = lan_room

    def short(args):
        g = UG.Gate("room_short", args)
        hp, cp = UG.RUN_PORTS[0], UG.RUN_PORTS[1]
        apps = [g.app(nm, k, runner_env=["BLT2_REPLAY_DIGEST=" + os.path.join(g.dir, "dig_%s_{kind}_{seq}.log" % nm)]) for k, nm in enumerate("ab")]
        a, b = apps
        R.M6.T0 = time.time()
        try:
            U.check("both apps started", a.start() and b.start())
            if not lan_room(a, b, args.lan_port):
                raise RuntimeError("room not formed")
            a.cmd("action start_match")
            for x in apps:
                U.check("%s: match state" % x.name, x.wait_state("match", 200) is not None)
            U.check("host: Recruiting", R.G.wait_for(hp, "recruit", 300)[0] == "recruit")
            U.check("client in the host's list", R.S1.wait_members(hp, cp, 2))
            ok, steps = UG.Borrow(g.dir).lobby_to_match(hp, "room", cp=cp)
            U.check("in-game lobby -> battle", ok, steps)
            t0 = time.time()
            while time.time() - t0 < secs:
                R.G.play_round(lambda *_: None, hp, killers=[hp], timeout=min(60, secs))
            U.check("both still in the battle, relay connected", all(x.state()["state"] == "match" for x in apps))
            for x in (b, a):   # the client first: the host's leaving ends the room
                x.cmd("input key Tab tap")
                x.wait_state("match_menu", 10)
                x.cmd("action leave_room")
            files = {}
            for x in apps:
                ev = R.wait_event(x, "replay_recorded", 60)
                U.check("%s: recorded" % x.name, bool(ev) and ev.get("ok") and ev.get("seeded"), ev)
                files[x.name] = (ev or {}).get("path")
            live = {x.name: R.parse_digest(os.path.join(g.dir, "dig_%s_room_0.log" % x.name))[0] for x in apps}

            def same(tag, p, q, least):
                both = set(p) & set(q)
                bad = [k for k in both if any(p[k].get(f) != q[k].get(f) for f in ("rng", "scene", "recs", "objs"))]
                U.check("ruling 133, %s: %d sets, %d differ" % (tag, len(both), len(bad)), len(both) >= least and not bad, sorted(bad)[:3])
            same("the two stations", live["a"], live["b"], 1000)
            for x in apps:
                if not files[x.name] or not x.wait("the menus", lambda s: s["state"] not in ("match", "match_menu", "booting"), 30):
                    continue
                if x.state()["app"].get("room"):   # out of the match, still in the lobby room: no analysis there
                    x.cmd("leave")
                    x.wait("no room", lambda s: not s["app"].get("room"), 20)
                seen = set(os.listdir(g.dir))
                n0 = len(R.app_events(x, "replay_analysis_end"))
                x.cmd("replays")
                x.wait_state("replays", 10)
                x.cmd("replay_analyse " + files[x.name])
                t0 = time.time()
                while len(R.app_events(x, "replay_analysis_end")) <= n0 and not R.app_events(x, "replay_analysis_failed") and time.time() - t0 < 1800:
                    time.sleep(1.0)
                new = [f for f in os.listdir(g.dir) if f.startswith("dig_%s_replay" % x.name) and f not in seen]
                U.check("%s: «Analiz» played the recording" % x.name, len(new) == 1, new)
                if new:
                    rep = R.parse_digest(os.path.join(g.dir, new[0]))[0]
                    same("%s's recording" % x.name, rep, live[x.name], max(1000, len(rep)))
                shutil.copyfile(files[x.name], os.path.join(g.dir, "station_%s.blt2rep" % x.name))
            for x in apps:
                U.check("%s: quit cleanly" % x.name, x.quit() == 0)
        except Exception as e:   # noqa: BLE001
            U.check("no exception", False, repr(e))
            traceback.print_exc()
        return g.finish()

    argv = sys.argv[3:]
    secs = 120.0
    if "--secs" in argv:
        k = argv.index("--secs")
        secs = float(argv[k + 1])
        del argv[k:k + 2]
    if argv[0] == "short":   # the gate's own argument parser and set-up, with this in the place of its `room`
        R.gate_room = short
        argv[0] = "room"
    sys.argv = [R.__file__] + argv
    return R.main()


if __name__ == "__main__":
    sys.exit(main())
