#!/usr/bin/env python3
"""[DPAD-0] builds the navigation-map documents from dpad0_map.py's output (test tooling; reads only OUT).

  dpad0_report.py --reps OUT_REPS [--md-main FILE.md] [--md-tables FILE.md] [--md-problems FILE.md] [--html-dir DIR]
                  [--screens FILE.json] [--problems FILE.json]   (default data: dpad0_data.py)

* --md-tables: one table per screen state (every representative state, 1280x720 as the main size; other sizes as a diff)
* --md-main:   the "navigation map" section of docs/v35/DPAD-0.md: one primary table per screen and the problem list
* --html-dir:  the illustrated page for the owner (index.html + img/*.jpg), Turkish, no paths or addresses

The problem list (dpad0_data.PROBLEMS) is written by hand from the findings (dpad0_analyze.py), so it can say things a pixel
or geometry check cannot; every entry names the states and sizes it was seen in.
"""
import argparse
import html
import json
import os
import shutil
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import dpad0_analyze as A  # noqa: E402

SIZES = ["1920x1080", "1280x720", "800x600"]
SIZE_TR = {"1920x1080": "Masaüstü geniş (1920×1080)", "1280x720": "Switch ve küçük pencere (1280×720)", "800x600": "Dar pencere (800×600)"}
SIZE_EN = {"1920x1080": "desktop wide", "1280x720": "Switch / compact", "800x600": "narrow compact"}


def cell(n, nodes, items, num, d):
    if n is None:
        return "-"
    e = n["edges"].get(d)
    if e is None:
        return "?"
    if e["to"] == n["id"]:
        return "~" if e["actions"] else "="
    return "#%d" % num.get(e["to"], 0) if e["to"] in items else "(none)" if e["to"] == 0 else "(other)"


def probe_cell(entry, node_id):
    for p in entry["probe"]:
        if p["key"] == "a" and p["node"] == node_id and p.get("focus_before") == p["name"]:
            moved = p["state_after"] and p.get("state_before") and p["state_after"] != p["state_before"]
            if p["actions"]:
                return ",".join(p["actions"]) + (" -> " + p["state_after"] if moved else "")
            if moved:
                return "-> " + p["state_after"]
            return "(none)"
    return ""


def rows(entry):
    g = entry["g"]
    items = {i["id"]: i for i in g["items"]}
    nodes = {n["id"]: n for n in g["nodes"]}
    num = A.reading_order(g["items"])
    out = []
    for it in sorted(g["items"], key=lambda i: num[i["id"]]):
        n = nodes.get(it["id"])
        ring = "-"
        if n is not None and n.get("ring_focused", -1) >= 0:
            ring = "yes" if n["ring_focused"] - max(0, n.get("ring_idle", 0)) >= 100 else "NO"
        out.append({"num": num[it["id"]], "id": it["id"], "name": it["name"], "label": it.get("label", ""), "enabled": it["enabled"],
                    "reached": it["reached"], "start": it["id"] == g["initial"],
                    "dirs": [cell(n, nodes, items, num, d) for d in A.DIRS], "a": probe_cell(entry, it["id"]), "ring": ring})
    return out


def sig(entry):
    """edges by item name: {name: {dir: target name}} (to compare one screen across sizes)"""
    g = entry["g"]
    items = {i["id"]: i["name"] for i in g["items"]}
    out = {}
    for n in g["nodes"]:
        if n["id"] in items:
            out[items[n["id"]]] = {d: (items.get(e["to"], "(none)") if e else None) for d, e in n["edges"].items()}
    return out, sorted(i["name"] for i in g["items"])


def size_diff_struct(entries):
    """how the sizes differ from the first one present: [(size, base, kind, data)] kind = items | edges | same"""
    ks = [z for z in SIZES if z in entries]
    if len(ks) < 2:
        return []
    base = ks[0]
    sb, nb = sig(entries[base])
    out = []
    for z in ks[1:]:
        sz, nz = sig(entries[z])
        if nz != nb:
            out.append((z, base, "items", (sorted(set(nb) - set(nz)), sorted(set(nz) - set(nb)))))
            continue
        diffs = []
        for nm in nb:
            for d in A.DIRS:
                if sb.get(nm, {}).get(d) != sz.get(nm, {}).get(d):
                    diffs.append((nm, d, sb.get(nm, {}).get(d), sz.get(nm, {}).get(d)))
        out.append((z, base, "edges" if diffs else "same", diffs))
    return out


def size_diff(entries):
    """short English text on how the sizes differ from the first one present"""
    msgs = []
    for z, base, kind, data in size_diff_struct(entries):
        if kind == "items":
            msgs.append("%s vs %s: items differ (only in %s: %s; only in %s: %s)" % (z, base, base, ", ".join(data[0]) or "-", z, ", ".join(data[1]) or "-"))
        elif kind == "same":
            msgs.append("%s vs %s: same graph" % (z, base))
        else:
            msgs.append("%s vs %s: %d edges differ: %s" % (z, base, len(data), "; ".join("%s %s: %s -> %s" % d for d in data[:6]) + (" ..." if len(data) > 6 else "")))
    return msgs


STATE_TR = {"home": "Ana ekran", "party": "Parti Modu", "lan": "LAN listesi", "internet": "İnternet listesi", "settings": "Ayarlar",
            "advanced": "Gelişmiş", "controls": "Kontroller", "room": "Oda", "booting": "Açılıyor", "match": "Maç", "match_menu": "Tab menüsü",
            "replays": "Tekrarlar", "setup": "Kurulum", "voice": "Sesli sohbet"}


def a_cell_tr(a):
    """the A column for the owner: where A leads, or what it does"""
    if a.startswith("-> "):
        return "→ " + STATE_TR.get(a[3:], a[3:])
    if " -> " in a:
        return "→ " + STATE_TR.get(a.split(" -> ")[1], a.split(" -> ")[1])
    if a == "(none)":
        return "hiçbir şey"
    return a


def md_table(entry):
    g = entry["g"]
    lines = ["| # | item (internal name) | label | up | down | left | right | A | ring |", "|---|---|---|---|---|---|---|---|---|"]
    for r in rows(entry):
        mark = "*" if r["start"] else ""
        state = "" if r["enabled"] else " (off)"
        if r["enabled"] and not r["reached"]:
            state = " (NOT REACHED)"
        lines.append("| %d%s | `%s`%s | %s | %s | %s | %s | %s | %s | %s |" % (
            r["num"], mark, r["name"], state, (r["label"] or "").replace("|", "/"), r["dirs"][0], r["dirs"][1], r["dirs"][2], r["dirs"][3],
            r["a"].replace("|", "/") if r["a"] else "", r["ring"]))
    return "\n".join(lines)


LEGEND = ("`#n` = the focus goes to item n; `=` = stays; `~` = stays and the key changes the item's own value (slider / switch); "
          "`?` = never reached; `*` = starting focus; ring = a yellow focus ring was found around the item when it had the focus.")


def load_all(path):
    return A.load(path) if os.path.isdir(os.path.join(path, "walk")) else {}


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--reps", required=True)
    ap.add_argument("--all", default="")
    ap.add_argument("--problems", default="", help="a JSON file replacing dpad0_data.PROBLEMS")
    ap.add_argument("--screens", default="", help="a JSON file replacing dpad0_data.SCREENS")
    ap.add_argument("--md-main")
    ap.add_argument("--md-tables")
    ap.add_argument("--md-problems")
    ap.add_argument("--html-dir")
    a = ap.parse_args()
    reps = A.load(a.reps)
    import dpad0_data
    screens = json.load(open(a.screens)) if a.screens else dpad0_data.SCREENS
    problems = json.load(open(a.problems)) if a.problems else dpad0_data.PROBLEMS

    def by_state(state):
        return {z: reps[(state, z)] for z in SIZES if (state, z) in reps}

    if a.md_tables:
        L = ["# DPAD-0: navigation tables (generated)", "", "Generated by `app20/tests/ui_host/dpad0_report.py` from `dpad0_map.py` output. " + LEGEND, "",
             "Main size 1280x720 (also the Switch handheld layout); other sizes are summarised as a diff.", ""]
        for sc in screens:
            L += ["## %s / %s" % (sc["title_en"], sc["title_tr"]), ""]
            for stt in sc["states"]:
                ent = by_state(stt["state"])
                if not ent:
                    continue
                main = ent.get("1280x720") or next(iter(ent.values()))
                g = main["g"]
                start = next((i["name"] for i in g["items"] if i["id"] == g["initial"]), "none")
                L += ["### `%s` (%s)" % (stt["state"], stt["en"]), "", "Start focus: `%s`, cursor visible: %s; walk: %d presses%s." % (
                    start, g["initial_cursor_visible"], g["presses"], ("; ABORTED: " + g["aborted"]) if g["aborted"] else ""), "", md_table(main), ""]
                for m in size_diff(ent):
                    L.append("- " + m)
                fnd = [x for x in A.analyze(main) if x["kind"] not in ("not_back",)]
                for x in fnd:
                    L.append("- **%s**: %s" % (x["kind"], x["text"]))
                L.append("")
        open(a.md_tables, "w").write("\n".join(L) + "\n")

    if a.md_problems:
        L = ["| id | screens | what happens | P | I | P x I | workaround | seen in |", "|---|---|---|---|---|---|---|---|"]
        for p in sorted(problems, key=lambda p: -p["O"] * p["E"]):
            L.append("| %s | %s | **%s.** %s | %d | %d | %d | %s | %s |" % (p["id"], p["screens_en"], p["title_en"], p["detail_en"], p["O"], p["E"], p["O"] * p["E"],
                                                                      p["workaround_en"], ", ".join("`%s`" % e for e in p["evidence"])))
        open(a.md_problems, "w").write("\n".join(L) + "\n")

    if a.md_main:
        L = ["| screen | state | start focus | cursor visible at start | B (probed from N items) |", "|---|---|---|---|---|"]
        for sc in screens:
            for stt in sc["states"]:
                ent = by_state(stt["state"])
                if not ent:
                    continue
                main = ent.get("1280x720") or next(iter(ent.values()))
                g = main["g"]
                start = next((i["name"] for i in g["items"] if i["id"] == g["initial"]), "none")
                bres = {}
                for p in main["probe"]:
                    if p["key"] == "b":
                        k = "%s -> %s" % ("+".join(p["actions"]) or "no action", p["state_after"])
                        bres[k] = bres.get(k, 0) + 1
                bs = "; ".join("%s (%d)" % (k, n) for k, n in bres.items()) or "-"
                L.append("| %s | `%s` | `%s` | %s | %s |" % (sc["title_en"], stt["state"], start, "yes" if g["initial_cursor_visible"] else "NO", bs))
        L.append("")
        for sc in screens:
            L += ["### %s / %s" % (sc["title_en"], sc["title_tr"]), ""]
            ent = by_state(sc["states"][0]["state"])
            if not ent:
                L += ["(no data)", ""]
                continue
            main = ent.get("1280x720") or next(iter(ent.values()))
            g = main["g"]
            start = next((i["name"] for i in g["items"] if i["id"] == g["initial"]), "none")
            L += ["Primary state `%s`, 1280x720. Start focus: `%s`. Variants and sizes: see DPAD-0-tables.md." % (sc["states"][0]["state"], start), "", md_table(main), ""]
        open(a.md_main, "w").write("\n".join(L) + "\n")

    if a.html_dir:
        build_html(a, reps, screens, problems)


def esc(s):
    return html.escape(str(s))


def base_name(ent):
    return next((z for z in SIZES if z in ent), "")


def kind_tr(k):
    return {"orphan": "Öğeye yön tuşlarıyla gidilemiyor", "stuck": "Tuş hiçbir şey yapmıyor", "wrong_way": "Ters yöne gidiyor", "sideways": "Yan satıra/sütuna gidiyor",
            "no_ring": "Sarı çerçeve görünmüyor", "start_none": "Odak yok", "dead_end": "Çıkış yok", "a_nothing": "A hiçbir şey yapmıyor",
            "focus_disabled": "Kapalı öğeye odaklanıyor", "b_differs": "B farklı şeyler yapıyor", "aborted": "Tarama yarıda kaldı"}.get(k, k)


def build_html(a, reps, screens, problems):
    hd = a.html_dir
    os.makedirs(os.path.join(hd, "img"), exist_ok=True)
    walkdir = os.path.join(a.reps, "walk")

    def img(state, size, kind):
        src = os.path.join(walkdir, "%s_%s.%s.jpg" % (state, size, kind))
        if not os.path.exists(src):
            return None
        dst = "%s_%s_%s.jpg" % (state, size, kind)
        shutil.copyfile(src, os.path.join(hd, "img", dst))
        return "img/" + dst

    P = []
    P.append("""<!doctype html>
<html lang="tr"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width, initial-scale=1">
<title>Kumanda Gezinme Haritası</title>
<style>
:root{--bg:#f6f7fb;--fg:#1b2140;--mute:#5b6485;--card:#fff;--line:#d9ddec;--acc:#3a56d4;--bad:#c62f2f;--ok:#1f8f4a;--warn:#b86e00}
@media (prefers-color-scheme: dark){:root:not([data-theme="light"]){--bg:#0e1226;--fg:#e8ebfa;--mute:#9aa3c7;--card:#171d3a;--line:#2b3361;--acc:#8ea2ff;--bad:#ff7a7a;--ok:#5fd48a;--warn:#ffb74d}}
:root[data-theme="dark"]{--bg:#0e1226;--fg:#e8ebfa;--mute:#9aa3c7;--card:#171d3a;--line:#2b3361;--acc:#8ea2ff;--bad:#ff7a7a;--ok:#5fd48a;--warn:#ffb74d}
*{box-sizing:border-box}body{margin:0;background:var(--bg);color:var(--fg);font:16px/1.5 system-ui,-apple-system,Segoe UI,Roboto,sans-serif}
main{max-width:1100px;margin:0 auto;padding:24px 16px 80px}h1{font-size:28px;margin:0 0 8px}h2{font-size:22px;margin:40px 0 8px;border-top:1px solid var(--line);padding-top:24px}
h3{font-size:18px;margin:24px 0 6px}p,li{max-width:70ch}.mute{color:var(--mute)}
table{border-collapse:collapse;width:100%;font-size:14px;background:var(--card)}th,td{border:1px solid var(--line);padding:5px 8px;text-align:left;vertical-align:top}
th{background:color-mix(in srgb,var(--acc) 12%,var(--card))}td.c{text-align:center;font-variant-numeric:tabular-nums}
.wrap{overflow-x:auto}figure{margin:10px 0}figure img{max-width:100%;height:auto;border:1px solid var(--line);border-radius:8px;display:block}
figcaption{font-size:13px;color:var(--mute);margin-top:4px}details{background:var(--card);border:1px solid var(--line);border-radius:10px;padding:8px 12px;margin:10px 0}
summary{cursor:pointer;font-weight:600}.pill{display:inline-block;border-radius:999px;padding:1px 10px;font-size:13px;font-weight:600;border:1px solid var(--line)}
.p-hi{color:var(--bad);border-color:var(--bad)}.p-mid{color:var(--warn);border-color:var(--warn)}.p-lo{color:var(--ok);border-color:var(--ok)}
.key span{display:inline-block;width:14px;height:14px;border-radius:3px;vertical-align:-2px;margin-right:6px}
.off{color:var(--mute)}.bad{color:var(--bad);font-weight:600}.sizes{display:grid;grid-template-columns:repeat(auto-fit,minmax(300px,1fr));gap:12px}
nav a{margin-right:12px}.prob td:first-child{white-space:nowrap}.prob td:nth-child(3){min-width:280px}.prob td:nth-child(7){min-width:160px}
</style></head><body><main>
<h1>Kumandayla gezinme haritası</h1>
<p class="mute">Yön tuşları, A ve B her ekranda nereye gidiyor? Bu sayfa uygulamanın bütün ekranlarını otomatik olarak gezip yazdığı bir tablodur. Hiçbir şey düzeltilmedi; sen öncelik ver, sonra düzeltelim.</p>
<nav><a href="#nasil">Nasıl okunur</a><a href="#sorunlar">Sorun listesi</a><a href="#ekranlar">Ekranlar</a></nav>
<h2 id="nasil">Nasıl okunur</h2>
<ul class="key">
<li>Resimde her tıklanabilir yerin üstünde <b>numaralı bir kutu</b> var. Yeşil kutu: yön tuşlarıyla gidilebiliyor. <span style="background:#ff3c3c"></span>Kırmızı kutu: hiçbir yön tuşu yolu oraya varmıyor. <span style="background:#969696"></span>Gri kutu: o an kapalı (üstte bir kart var).</li>
<li>Sarı numara: ekran açılınca odağın başladığı yer.</li>
<li>Tabloda her satır bir kutudur. "↑ ↓ ← →" sütunları, o tuşa basınca odağın hangi numaraya gittiğini söyler. <b>=</b> hiçbir şey olmuyor demek. <b>~</b> tuş o kutunun kendi değerini değiştiriyor (ses çubuğu gibi).</li>
<li>"A" sütunu o kutuda A'ya basınca ne olduğunu, "Çerçeve" sütunu sarı odak çerçevesinin görünüp görünmediğini gösterir.</li>
<li>Her ekran üç boyutta denendi: geniş masaüstü penceresi, Switch'in 1280×720 ekranı (küçük pencere de böyle), dar 800×600 pencere.</li>
<li>Resimdeki ekran görüntüsü uygulamanın kendi ürettiği yapay DS çerçevesiyle çizilir; oyundan görüntü yok. İsimler örnek isimlerdir.</li>
</ul>
""")

    # problems
    P.append('<h2 id="sorunlar">Sorun listesi</h2><p>Puan = Olasılık × Etki (her biri 1–5). Olasılık: oyuncu bu durumla ne sıklıkla karşılaşır. Etki: karşılaşınca ne kadar zor (1 sadece göze batar, 3 işi bozar ama aşılır, 5 aşılamaz). Sıralamayı sen yap; son sütun senin içindir.</p>')
    P.append('<div class="wrap"><table class="prob"><tr><th>No</th><th>Ekran</th><th>Ne oluyor</th><th>Olasılık</th><th>Etki</th><th>Puan</th><th>Şimdilik nasıl aşılır</th><th>Senin sıran</th></tr>')
    for p in sorted(problems, key=lambda p: -p["O"] * p["E"]):
        sc = p["O"] * p["E"]
        cls = "p-hi" if sc >= 12 else "p-mid" if sc >= 6 else "p-lo"
        P.append('<tr><td><b>%s</b></td><td>%s</td><td><b>%s</b><br>%s</td><td class="c">%d</td><td class="c">%d</td><td class="c"><span class="pill %s">%d</span></td><td>%s</td><td></td></tr>' % (
            esc(p["id"]), esc(p["screens_tr"]), esc(p["title_tr"]), esc(p["detail_tr"]), p["O"], p["E"], cls, sc, esc(p["workaround_tr"])))
    P.append("</table></div>")

    # screens
    P.append('<h2 id="ekranlar">Ekranlar</h2>')
    for sc in screens:
        P.append('<h3 id="%s">%s <span class="mute">/ %s</span></h3>' % (esc(sc["id"]), esc(sc["title_tr"]), esc(sc["title_en"])))
        sprobs = [p for p in problems if sc["id"] in p.get("screen_ids", [])]
        if sprobs:
            P.append("<p>Bu ekranla ilgili sorunlar: " + ", ".join("<b>%s</b>" % esc(p["id"]) for p in sprobs) + ".</p>")
        for si, stt in enumerate(sc["states"]):
            ent = {z: reps[(stt["state"], z)] for z in SIZES if (stt["state"], z) in reps}
            if not ent:
                continue
            main = ent.get("1280x720") or next(iter(ent.values()))
            g = main["g"]
            start = next((i for i in g["items"] if i["id"] == g["initial"]), None)
            P.append("<details%s><summary>%s</summary>" % (" open" if si == 0 else "", esc(stt["tr"])))
            P.append("<p>Odak şuradan başlıyor: <b>%s</b>%s. %s</p>" % (
                esc((start.get("label") or start["name"]) if start else "hiçbir yer"), "" if g["initial_cursor_visible"] else " (çerçevesiz)",
                "Tarama yarıda kaldı: " + esc(g["aborted"]) if g["aborted"] else ""))
            P.append('<div class="sizes">')
            for z in SIZES:
                if z not in ent:
                    continue
                m = img(stt["state"], z, "map")
                ar = img(stt["state"], z, "arrows") if z == "1280x720" else None
                if m:
                    P.append('<figure><a href="%s"><img src="%s" alt="%s" loading="lazy"></a><figcaption>%s' % (m, m, esc(stt["tr"] + " " + z), esc(SIZE_TR[z])))
                    if ar:
                        P.append(' · <a href="%s">oklu resim</a>' % ar)
                    P.append("</figcaption></figure>")
            P.append("</div>")
            P.append('<div class="wrap"><table><tr><th>#</th><th>Kutu</th><th>↑</th><th>↓</th><th>←</th><th>→</th><th>A</th><th>Çerçeve</th></tr>')
            for r in rows(main):
                nm = esc(r["label"] or r["name"])
                cls = ' class="off"' if not r["enabled"] else (' class="bad"' if not r["reached"] else "")
                note = " (kapalı)" if not r["enabled"] else (" (hiçbir yoldan gidilemiyor)" if not r["reached"] else "")
                ring = {"yes": "var", "NO": "YOK", "-": "-"}[r["ring"]]
                a_tr = a_cell_tr(r["a"])
                P.append("<tr%s><td class=\"c\">%d%s</td><td>%s%s</td>%s<td>%s</td><td class=\"c\">%s</td></tr>" % (
                    cls, r["num"], "▶" if r["start"] else "", nm, note, "".join('<td class="c">%s</td>' % esc(c) for c in r["dirs"]), esc(a_tr), ring))
            P.append("</table></div>")
            tr = []
            for z, base, kind, data in size_diff_struct(ent):
                if kind == "items":
                    tr.append("%s: kutular farklı (%s'de olup bunda olmayan: %s; bunda olup %s'de olmayan: %s)" % (z, base, ", ".join(data[0]) or "yok", base, ", ".join(data[1]) or "yok"))
                elif kind == "same":
                    tr.append("%s: yön tuşu yolları aynı" % z)
                else:
                    tr.append("%s: %d yön tuşu yolu farklı" % (z, len(data)))
            if tr:
                P.append('<p class="mute">%s karşılaştırması: ' % base_name(ent) + esc(" | ".join(tr)) + "</p>")
            P.append("</details>")
    P.append("</main></body></html>\n")
    open(os.path.join(hd, "index.html"), "w").write("\n".join(P))


if __name__ == "__main__":
    main()
