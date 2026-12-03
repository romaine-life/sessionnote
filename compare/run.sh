#!/bin/bash
# run.sh <name> <harness.exe>: one side of the comparison, its recorder's log and its results.
cd "$(dirname "$0")"
rm -rf "work-$1"; mkdir "work-$1"
./recorder.exe "addr-$1" > "rec-$1.jsonl" 2>/dev/null &
pid=$!
while [ ! -s "addr-$1" ]; do sleep 0.1; done
"$2" scenarios.json "addr-$1" "$(cygpath -w "$PWD/work-$1")" > "out-$1.jsonl"
kill $pid
