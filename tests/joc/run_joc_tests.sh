#!/bin/sh
# Tests of the Atmos (JOC) metadata parser (src/libjoc) against the reference model tests/joc/joc_ref.py.
#
#   sh tests/joc/run_joc_tests.sh path/to/jocdump [path/to/real_atmos.eac3 ...]
#
# 1. selftest of the reference model: Huffman tables complete, table 54 consistent, QMF round trip
#    (corrected synthesis: delay 577, gain 1, SNR > 75 dB; the synthesis as printed in the standard fails)
# 2. round trip: synthetic E-AC-3 streams with EMDF/JOC/OAMD of known content (every OAMD reading x both codecdatae
#    readings x 3 seeds, with frames without container and corrupted containers) must dump identically
# 3. calibration: jocdump --calibrate must recover the reading each stream was written with
# 4. robustness: 200 corrupted variants (bit flips, truncation, random / constant runs) must never crash
# 5. real streams given on the command line: summary + calibration (no expected values: report only)
# Needs python3 (numpy for the QMF check). Exit code 0 when 1-4 pass.
set -u
JOCDUMP=${1:?usage: run_joc_tests.sh path/to/jocdump [real.eac3 ...]}; shift
HERE=$(cd "$(dirname "$0")" && pwd)
REF="$HERE/joc_ref.py"
TMP=${TMPDIR:-/tmp}/joc_tests.$$
mkdir -p "$TMP"; trap 'rm -rf "$TMP"' EXIT
fail=0

echo "== 1. reference model selftest"
python3 "$REF" selftest || fail=1

echo "== 2. round trip (C parser vs reference writer)"
for opts in 0 1 2 3; do for cd in spec varbits; do for seed in 1 2 3; do
  python3 "$REF" gen "$TMP/s.eac3" "$TMP/s.exp" --frames 80 --seed $((opts * 100 + seed * 7 + ${#cd})) \
      --oamd-opts $opts --codecdata $cd >/dev/null
  "$JOCDUMP" --dump --oamd-opts $opts "$TMP/s.eac3" > "$TMP/s.out"; rc=$?
  grep -v '^#' "$TMP/s.exp" > "$TMP/s.exp2"
  if [ $rc = 0 ] && cmp -s "$TMP/s.exp2" "$TMP/s.out"; then echo "PASS  opts=$opts codecdata=$cd seed=$seed ($(wc -l < "$TMP/s.out") lines)"
  else echo "FAIL  opts=$opts codecdata=$cd seed=$seed (exit $rc)"; diff "$TMP/s.exp2" "$TMP/s.out" | head -6; fail=1; fi
done; done; done

echo "== 3. calibration"
for opts in 0 1 2 3; do for cd in spec varbits; do
  python3 "$REF" gen "$TMP/c.eac3" "$TMP/c.exp" --frames 80 --seed $((opts + 50)) --oamd-opts $opts --codecdata $cd >/dev/null
  out=$("$JOCDUMP" --calibrate "$TMP/c.eac3")
  best=$(echo "$out" | sed -n 's/^calibration: best oamd-opts = \([0-3]\).*/\1/p')
  modes=$(echo "$out" | sed -n 's/.*spec 8 bits \([0-9]*\), variable_bits(8) \([0-9]*\).*/\1 \2/p')
  want=$([ $cd = spec ] && echo "69 0" || echo "0 69")
  if [ "$best" = "$opts" ] && [ "$modes" = "$want" ]; then echo "PASS  written opts=$opts codecdata=$cd -> found opts=$best, codecdata $modes"
  else echo "FAIL  written opts=$opts codecdata=$cd -> found opts=$best, codecdata $modes"; fail=1; fi
done; done

echo "== 4. robustness on corrupted streams"
python3 "$REF" gen "$TMP/f.eac3" "$TMP/f.exp" --frames 120 --seed 9 --oamd-opts 1 >/dev/null
python3 - "$JOCDUMP" "$TMP" <<'EOF' || fail=1
import random, subprocess, sys
exe, tmp = sys.argv[1], sys.argv[2]
src = open(tmp + '/f.eac3', 'rb').read(); rng = random.Random(5); bad = runs = 0
for it in range(200):
    d = bytearray(src); mode = it % 4
    if mode == 0:
        for _ in range(rng.randint(1, 50)): i = rng.randrange(len(d)); d[i] ^= 1 << rng.randrange(8)
    elif mode == 1: d = d[:rng.randrange(len(d))]
    elif mode == 2:
        for _ in range(rng.randint(1, 10)):
            i = rng.randrange(len(d)); n = rng.randint(1, 64); d[i:i + n] = bytes(rng.getrandbits(8) for _ in range(n))
    else:
        for _ in range(rng.randint(1, 10)):
            i = rng.randrange(len(d)); n = rng.randint(1, 64); d[i:i + n] = bytes([rng.choice([0, 255])]) * n
    open(tmp + '/fz.eac3', 'wb').write(d)
    for args in (['--dump', '--oamd-opts', str(rng.randint(0, 3))], ['--calibrate']):
        r = subprocess.run([exe] + args + [tmp + '/fz.eac3'], capture_output=True); runs += 1
        if r.returncode not in (0, 1) or b'Sanitizer' in r.stderr or b'runtime error' in r.stderr:
            bad += 1; print('PROBLEM', it, args, r.returncode, r.stderr[:300])
print(f'{"PASS" if not bad else "FAIL"}  {runs} runs on corrupted streams, {bad} crashes / sanitizer reports')
sys.exit(1 if bad else 0)
EOF

if [ $# -gt 0 ]; then
  echo "== 5. real streams (report only)"
  for f in "$@"; do echo "--- $f"; "$JOCDUMP" --calibrate "$f"; done
fi
echo "== result: $([ $fail = 0 ] && echo PASS || echo FAIL)"
exit $fail
