# SPDX-License-Identifier: AGPL-3.0-or-later
"""Turn OpenHC's hisight-vectors.json (copied unchanged next to this script) into
hisight-vectors.txt, a line format that ../test_hisight.c reads without a JSON parser.

    python3 make_hisight_vectors.py hisight-vectors.json > hisight-vectors.txt

Every binary value is lowercase hex; "-" stands for an empty value or JSON null.
"""
import json
import sys

CFG_KEYS = ("screenWidth", "screenHeight", "videoWidth", "videoHeight", "fps", "dpi", "gop", "bitrate",
            "touchInput", "keyInput", "textInput", "deviceType")


def h(s):
    return s if s else "-"


def txt(s):
    return s.encode("ascii").hex() if s else "-"


def cfg(c):
    out = []
    for k in CFG_KEYS:
        v = c.get(k)
        if v is None or v is False:
            v = 0
        elif v is True:
            v = 1
        out.append(str(v))
    return " ".join(out)


def main():
    v = json.load(open(sys.argv[1], encoding="utf-8"))
    sys.stdout.reconfigure(newline="\n")   # LF line ends on Windows too
    w = sys.stdout.write
    w("key %s\n" % v["key"])
    caps = v["capabilities"]
    for name, c in caps["configs"].items():
        w("cfg %s %s\n" % (name, cfg(c)))
    for g in caps["get"]:
        for name, r in g["results"].items():
            w("get %s %s %s\n" % (name, h(g["query"]), "!" if r is None else txt(r)))
    for s in caps["set"]:
        for name, r in s["results"].items():
            if isinstance(r, str):
                res = r
            else:
                sel = r.get("selected")
                res = "sel %d %d %d" % (sel["width"], sel["height"], sel["fps"]) if isinstance(sel, dict) else "nosel"
            w("set %s %s %s\n" % (name, h(s["body"]), res))
    for t in caps["transport"]:
        w("tp %d %d %d %s\n" % (1 if t["ok"] else 0, t.get("server", 0) or 0, t.get("remote", -1) if t["ok"] else -1,
                               txt(t["value"])))
    for d in v["dates"]:
        w("date %d %s\n" % (d["utcMillis"] // 1000, txt(d["text"])))
    for r in v["requestLines"]:
        w("rl %s %s\n" % (r["method"] or "-", txt(r["line"])))
    for e in v["parser"]["entries"]:
        if e["ok"]:
            hd = " ".join("%s=%s" % (k, txt(val)) for k, val in e["headers"].items())
            w("prs 1 %d %d %s %s %d %s %s\n" % (e["bodyStart"], e["cseq"], txt(e["first"]), h(e["body"]),
                                               len(e["headers"]), hd, e["hex"]))
        else:
            w("prs 0 %d 0 - - 0 %s\n" % (e.get("bodyStart", 0) or 0, e["hex"]))
    for c in v["control"]:
        w("ctl %s %s %d %d %d\n" % (c["name"], cfg(c["config"]), c["wallMillis"] // 1000, c["ivsUsed"], len(c["setup"])))
        for s in c["setup"]:
            w("csetup %d %d %d %d %d\n" % (s["width"], s["height"], s["fps"], s["serverPort"], s["remotePort"]))
        for iv in c["ivs"]:
            w("civ %s\n" % iv)
        for st in c["steps"]:
            op = st["op"]
            if op == "feed":
                w("cstep feed %s %d\n" % (h(st["in"]), 1 if st.get("error") else 0))
            else:
                w("cstep %s\n" % {"start": "start", "media_connected": "media", "shutdown": "shutdown"}[op])
            for o in st["out"]:
                w("cout %s\n" % o)
        w("cend\n")
    for c in v["video"]:
        fe = c.get("finishError")
        w("vid %s %s %d %s\n" % (c["name"], "-" if fe is None else ("1" if fe else "0"), c["packets"], c["stream"]))
        for s in c["splits"]:
            sp = s["split"]
            w("vsplit %s %d\n" % ("bytes" if isinstance(sp, str) else ",".join(str(n) for n in sp), s["errorAt"]))
        for f in c["frames"]:
            w("vframe %d %s %s %d %d %d %d %s\n" % (f["esLength"], h(f.get("es")), f["esSha256"], f["ts"], f["seqStart"],
                                                    f["seqEnd"], f["pts"], ",".join(str(n) for n in f["nal"]) or "-"))
        w("vend\n")
    # probe 11: the single key events of the input ("remote") cases. The IV is the packet's bytes
    # 4..19; a code out of range must be refused. (Key-state rules and touch are not used.)
    for r in v["remote"]:
        for st in r["steps"]:
            e = st["event"]
            if not isinstance(e, dict) or e.get("kind") != "key" or not (0 <= e["meta"] <= 0xffffffff):
                continue
            if st["ok"] and len(st["packets"]) == 1:
                w("keyev %s %d %d %s\n" % (e["action"], e["code"], e["meta"], st["packets"][0]))
            elif not st["ok"] and e["code"] > 65535:
                w("keyev %s %d %d -\n" % (e["action"], e["code"], e["meta"]))


if __name__ == "__main__":
    main()
