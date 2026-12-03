import json, sys, re
def fix(x):
    if "left" in x and x["left"] is None: x["left"] = []
    return x
def load(p): return [fix(json.loads(l)) for l in open(p, encoding="utf-8")]
og, orr = load("out-go.jsonl"), load("out-rust.jsonl")
rg, rr = load("rec-go.jsonl"), load("rec-rust.jsonl")
diffs = 0
for a, b in zip(og, orr):
    if a != b:
        diffs += 1
        print("RESULT", a["id"]); print("  go  ", json.dumps(a, ensure_ascii=False)); print("  rust", json.dumps(b, ensure_ascii=False))
def norm(r): return r
for a, b in zip(rg, rr):
    if a != b:
        diffs += 1
        print("REQUEST", a["uri"]); print("  go  ", json.dumps(a, ensure_ascii=False)); print("  rust", json.dumps(b, ensure_ascii=False))
ops = sum(len(x["errs"]) for x in og)
errs = sum(1 for x in og for e in x["errs"] if e != "<nil>")
print(f"{len(og)} scenarios, {ops} calls ({errs} errors in Go), {len(rg)} requests; {diffs} differences")
