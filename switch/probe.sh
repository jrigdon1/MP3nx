cd /d/mp3recomp; python switch/probe_runtime.py >/dev/null && timeout 280 tools/ninja/ninja.exe -C tmp/nxrt -k 0 -j 20 > tmp/nxrt.log 2>&1
echo "failed files: $(grep -c '^FAILED' tmp/nxrt.log)"; grep -E "error: " tmp/nxrt.log | grep -v "clang.*\.exe" | sed 's/.*[\/]\([^\/]*:[0-9]*\):[0-9]*: /\1 /' | sort | uniq -c | sort -rn | cut -c1-190 | head -${1:-40}
