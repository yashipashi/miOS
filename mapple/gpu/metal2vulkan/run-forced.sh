#!/bin/bash
# mapple: run each of the runtime's device tests matching $1 in its own process (the validation log is per process)
# on lavapipe read as the PowerVR driver: METAL2VULKAN_FLOOR=vk11-force with the real capability dump.
# Prints one FAIL line per failure, then "pass N fail M".  FLOOR= / CAPS= override the floor and the dump.
here="$(cd "$(dirname "$0")" && pwd)"
. "$here/env.sh" gpu
cd "$here"
export METAL2VULKAN_FLOOR=${FLOOR:-vk11-force} METAL2VULKAN_FLOOR_ALLOW_PENDING=1
export METAL2VULKAN_FLOOR_CAPS=${CAPS:-$here/../android-compat/pvr-device-caps.txt}
BIN=$(cargo test -q -p metal2vulkan-runtime --lib --no-run --message-format=json 2>/dev/null | python3 -c 'import sys,json
for l in sys.stdin:
  try: j=json.loads(l)
  except: continue
  if j.get("executable") and j.get("target",{}).get("kind")==["lib"]: print(j["executable"])' | tail -1)
pass=0; fail=0
for t in $($BIN --list 2>/dev/null | sed -n 's/: test$//p' | grep -E "$1" | grep on_device); do
  out=$($BIN --exact "$t" 2>&1)
  if echo "$out" | grep -q 'test result: ok'; then pass=$((pass+1)); else fail=$((fail+1)); echo "FAIL $t: $(echo "$out" | grep -A1 panicked | tail -1 | cut -c1-220)"; fi
done
echo "pass $pass fail $fail"
