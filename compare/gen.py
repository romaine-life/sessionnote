import json, random, base64
# No backslashes in this file: the tools that wrote it unescape them. BS is one.
BS = chr(92); NL = chr(10); TAB = chr(9); Q = chr(34)
random.seed(84)
def u(h): return chr(int(h, 16))
STR = ["nelsonpc/tmux/2026-11-09.log", "a<b>&c", "q" + Q + "uote" + BS + "back", "line" + NL + "break" + TAB + "tab", u("2028") + u("2029"),
       "é" + u("6f22") + u("5b57") + u("1f389"), "", " ", chr(1) + chr(31) + chr(127),
       "nas/ntfy/2026-11-09.log", "x/../y", "C:" + BS + "win" + BS + "path", "dup", "dup", u("feff") + "bom"]
def b(s): return s.encode("utf-8")
FILES_OK = [b('{"logs":["a.log"]}'), b('{"transcripts":["t.jsonl"],"logs":["b.log"]}'), b('{"LOGS":["up.log"]}'), b('{"Transcripts":null,"logs":["n.log"]}'),
            b('null'), b('{}'), b('  {"logs":["sp.log"]}  ' + NL), b('{"tran' + u("17f") + 'cripts":["longs"]}'),
            b('{"logs":["' + BS + 'ud800x","' + BS + 'ud83c' + BS + 'udf89"]}'),
            b('{"logs":[null,"after-null"]}'), b('{"other":{"deep":[[[[1]]]]},"logs":["o.log"]}'), b('{"logs":["bad') + bytes([0xff, 0xfe]) + b('utf8"]}'),
            b('{"logs":["first"],"logs":["second"]}'), b('{"logs":["x"],"Logs":null}'),
            b('{"x":' + '[' * 300 + ']' * 300 + ',"logs":["deep.log"]}'),
            b('{"logs":["esc' + BS + 'n' + BS + 'u003c' + BS + '/"]}')]
FILES_BAD = [b(''), b('{'), b('{"logs":[1]}'), b('{"logs":"x"}'), b('[1]'), b('5'), b('"s"'), b('{"logs":["a"],}'), bytes([0xef, 0xbb, 0xbf]) + b('{"logs":["bom"]}'),
             b('{"logs":["a"]} x'), b('{logs:["a"]}'), b('{"logs":[tru]}'), b('{"logs":["a' + BS + 'q"]}'), b('{"logs":["') + bytes([1]) + b('"]}'), b('nul'),
             b('{"logs":[1e]}'), b('{"logs":[01]}'), b('{"logs":[{"a":1}],"transcripts":[2]}'), b('{"logs":{}}'), b('{"logs":true}'),
             b('{"x":' + '[' * 10001 + ']' * 10001 + '}'), b('{"logs":["a"]}') + bytes([0])]
STATUS = [204, 204, 204, 200, 400, 400, 401, 404, 500, 502, 503]
BODIES = [b(""), b("  bad note " + NL), b("x" * 1000), bytes([0xff, 0xfe]) + b(" broken"), b(u("a0") + "nbsp" + u("3000")), b("line1" + NL + "line2"), b('{"error":"no"}')]
def note():
    t = random.sample(STR, random.randint(0, 3)); l = random.sample(STR, random.randint(0, 3))
    d = {}
    if t or random.random() < .3: d["transcripts"] = t
    if l or random.random() < .3: d["logs"] = l
    return d
def enc(data): return base64.b64encode(data).decode()
scs = []
for i in range(220):
    sc = {"id": f"c{i:03d}", "files": [], "ops": [], "status": random.choice(STATUS), "body_hex": random.choice(BODIES).hex()}
    for j in range(random.choice([0, 0, 1, 2, 4])):
        r = random.random()
        name = f"{random.randint(1, 9)}{j}-seed" + random.choice([".json"] * 6 + [".JSON", ".tmp", ".txt", ""])
        if r < .55: data = random.choice(FILES_OK)
        elif r < .9: data = random.choice(FILES_BAD)
        else:
            sc["files"].append({"name": f"{j}-folder.json", "dir": True}); continue
        sc["files"].append({"name": name, "b64": enc(data)})
    for k in range(random.choice([1, 1, 2, 3])):
        o = {"op": random.choice(["send", "send", "later", "flush"])}; o.update(note()); sc["ops"].append(o)
    scs.append(sc)
fixed = [
    {"id": "tokerr", "ops": [{"op": "send", "logs": ["a"]}], "token_err": "device_not_registered: no key"},
    {"id": "badurl", "ops": [{"op": "send", "logs": ["a"]}], "url": "::bad"},
    {"id": "nohost", "ops": [{"op": "send", "logs": ["a"]}], "url": "http:///x"},
    {"id": "refused", "ops": [{"op": "send", "logs": ["a"]}, {"op": "flush"}], "url": "http://127.0.0.1:1/changed"},
    {"id": "nodir", "no_dir": True, "ops": [{"op": "flush"}, {"op": "later", "logs": ["made.log"]}]},
    {"id": "nodir2", "no_dir": True, "ops": [{"op": "send"}]},
    {"id": "only-dir", "files": [{"name": "d.json", "dir": True}], "ops": [{"op": "flush"}]},
    {"id": "dotjson", "files": [{"name": ".json", "b64": enc(b('{"logs":["dot"]}'))}], "ops": [{"op": "flush"}]},
    {"id": "emptybad", "files": [{"name": "a.json", "b64": ""}, {"name": "b.json", "b64": enc(b('{"logs":[]}'))}], "ops": [{"op": "flush"}]},
]
for f in fixed:
    f.setdefault("status", 204); f.setdefault("body_hex", ""); scs.append(f)
json.dump(scs, open("scenarios.json", "w", encoding="utf-8"), ensure_ascii=False)
print(len(scs))
