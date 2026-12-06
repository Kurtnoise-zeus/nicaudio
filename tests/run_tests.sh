#!/bin/bash
# Reproducible functional tests (Linux/macOS or MSYS2). Needs: ffmpeg, a built NicAudio plugin, a built test_nicaudio,
# and the AviSynth+ core library. Test material is generated, nothing is downloaded.
#   tests/run_tests.sh <path/to/NicAudio.so|dll> <path/to/test_nicaudio>
set -u
HERE=$(dirname "$(realpath "${BASH_SOURCE[0]}")")
PLUGIN=$(realpath "$1"); TEST=$(realpath "$2"); W=$(mktemp -d); cd "$W"
F="ffmpeg -v error -y"; fail=0
IN=""; for f in 220 330 440 550 660 770; do IN="$IN -f lavfi -i sine=f=$f:r=48000:d=5"; done
$F $IN -filter_complex "amerge=inputs=6,volume=0.4" -channel_layout 5.1 -c:a pcm_f32le src.wav
ST='pan=stereo|c0=c0|c1=c1'
$F -i src.wav -c:a ac3 -b:a 448k t.ac3; $F -i src.wav -c:a eac3 -b:a 448k t.eac3; $F -i src.wav -af "$ST" -c:a eac3 -b:a 192k t2.eac3;
# DD+ with a dependent substream: AC-3 5.1 core + synthetic dependent frames (chanmap LFE2) interleaved like a real 7.1 stream
$F -i src.wav -c:a ac3 -b:a 640k core640.ac3
python3 "$HERE/eac3/gen_eac3.py" --frames 157 --seed 2 --chanmap 0x0002 dep.eac3 && python3 "$HERE/eac3/make_dd71.py" core640.ac3 dep.eac3 dd71.eac3 > /dev/null
for g in 000 100 010 110 001 111; do python3 "$HERE/eac3/gen_eac3.py" --aht ${g:0:1} --spx ${g:1:1} --blksw ${g:2:1} --frames 40 --seed 2 g_$g.eac3; done
  $F -i src.wav -c:a dca -strict -2 -b:a 756k t.dts
$F -i src.wav -af "$ST" -c:a mp2 -b:a 192k t.mp2; $F -i src.wav -af "$ST" -c:a libmp3lame -b:a 192k t.mp3
$F -i src.wav -c:a pcm_s16le w16.wav; $F -i src.wav -c:a pcm_s24le w24.wav; $F -i src.wav -c:a pcm_s32le w32.wav; $F -i src.wav -c:a pcm_f32le wf32.wav
$F -i src.wav -af "$ST" -c:a pcm_u8 w8.wav; $F -i src.wav -c:a pcm_s16le -f w64 w16.w64; $F -i src.wav -c:a pcm_s16le -rf64 always -f wav w16rf64.wav
$F -i src.wav -c:a pcm_s16be -f aiff w16.aiff; $F -i src.wav -af "$ST" -c:a pcm_s24be -f aiff w24.aiff; $F -i src.wav -af "$ST" -c:a pcm_s8 -f aiff w8.aiff
$F -i src.wav -af "$ST" -c:a pcm_s16be -f au w16.au; $F -i src.wav -af "$ST" -c:a pcm_s24be -f au w24.au; $F -i src.wav -af "$ST" -c:a pcm_f32be -f au wf32.au
$F -i src.wav -af "$ST" -c:a pcm_s16le -f caf w16le.caf; $F -i src.wav -af "$ST" -c:a pcm_s16be -f caf w16be.caf
$F -i src.wav -c:a pcm_s16le -f wav pipe:1 > wstream.wav                    # streamed WAV: chunk sizes 0xFFFFFFFF
$F -i src.wav -af "$ST" -c:a pcm_s16be -f s16be l16.lpcm; $F -i src.wav -af "$ST" -c:a pcm_s24be -f s24be l24.lpcm
ref(){ $F ${2:-} -i "$1" -f f32le -c:a pcm_f32le "ref_$1.f32"; }
for n in t.ac3:-drc_scale:0 dd71.eac3:-drc_scale:0 t.eac3:-drc_scale:0 t2.eac3:-drc_scale:0 g_000.eac3:-drc_scale:0 g_100.eac3:-drc_scale:0 g_010.eac3:-drc_scale:0 g_110.eac3:-drc_scale:0 g_001.eac3:-drc_scale:0 g_111.eac3:-drc_scale:0 t.dts: t.mp2: t.mp3: w16.wav w24.wav w32.wav wf32.wav w8.wav w16.w64 w16rf64.wav w16.aiff w24.aiff w8.aiff w16.au w24.au wf32.au w16le.caf w16be.caf wstream.wav; do
  f=${n%%:*}; o=$(echo "${n#*:}" | tr ':' ' '); [ "$n" = "$f" ] && o=""; ref "$f" "$o"; done
$F -f s16be -ar 48000 -ac 2 -i l16.lpcm -f f32le ref_l16.lpcm.f32; $F -f s24be -ar 48000 -ac 2 -i l24.lpcm -f f32le ref_l24.lpcm.f32

# --- format detection material: TrueHD / MLP (FFmpeg's experimental encoders), DTS-HD HRA excerpt of a real stream ---
$F -i src.wav -c:a truehd -strict -2 -f truehd t.thd; $F -i src.wav -af "$ST" -ar 96000 -c:a truehd -strict -2 -f truehd t96.thd
$F -i src.wav -c:a mlp -strict -2 -f mlp t.mlp
python3 - <<'PY'
import os, random
d = open('t.thd', 'rb').read(); ac3 = open('t.ac3', 'rb').read()
aus = []; p = 0
while p < len(d):
    n = (int.from_bytes(d[p:p+2], 'big') & 0xFFF) * 2; aus.append(d[p:p+n]); p += n
fr = 1792; cores = [ac3[i:i+fr] for i in range(0, len(ac3) - fr + 1, fr)]
out = bytearray()
for i, a in enumerate(aus):                                 # TrueHD with an interleaved AC-3 core, as on Blu-ray
    if i % 38 == 0: out += cores[(i // 38) % len(cores)]
    out += a
open('thd_ac3core.bin', 'wb').write(out)
random.seed(7); open('junk_thd.bin', 'wb').write(bytes(random.getrandbits(8) for _ in range(5000)) + d)   # junk before the stream
open('cut_thd.bin', 'wb').write(d[333:])                    # starts in the middle of an access unit
open('random.bin', 'wb').write(bytes(random.getrandbits(8) for _ in range(3 << 20)))
dts = bytearray(open('t.dts', 'rb').read())
for i in range(0, len(dts) - 1, 2): dts[i], dts[i+1] = dts[i+1], dts[i]
open('t_le.dts', 'wb').write(dts)                           # 16 bit little endian DTS
PY
cp "$HERE/data/dtshra_7.1_excerpt.dts" hra.dts

t(){ printf "%-34s " "$1"; if out=$("$TEST" "$PLUGIN" "$2" "${3:-}" "${4:-}" "${5:-}" 2>&1 | tail -1); then :; fi; echo "$out" | cut -c1-170; echo "$out" | grep -q '^PASS' || fail=$((fail+1)); }
t "AC3 5.1 vs ffmpeg"        'NicAC3Source("t.ac3")'        ref_t.ac3.f32 2e-3 1e-4
t "AC3 DRC=1"                'NicAC3Source("t.ac3", DRC=1)' "" "" 1e-4
t "AC3 downmix 2 / 4"        'NicAC3Source("t.ac3", 2)'     "" "" 1e-4
t "AC3 downmix 4"            'NicAC3Source("t.ac3", 4)'     "" "" 1e-4
t "E-AC-3 5.1 vs ffmpeg"     'NicEAC3Source("t.eac3")'      ref_t.eac3.f32 2e-3 1e-4
t "E-AC-3 stereo vs ffmpeg"  'NicEAC3Source("t2.eac3")'     ref_t2.eac3.f32 2e-3 1e-4
t "E-AC-3 via NicAC3Source"  'NicAC3Source("t.eac3")'       ref_t.eac3.f32 2e-3 1e-4
t "E-AC-3 DRC=1"             'NicEAC3Source("t.eac3", DRC=1)' "" "" 1e-4
t "E-AC-3 downmix 1"         'NicEAC3Source("t.eac3", 1)'   "" "" 1e-4
t "E-AC-3 downmix 2"         'NicEAC3Source("t.eac3", 2)'   "" "" 1e-4
t "E-AC-3 downmix 4"         'NicEAC3Source("t.eac3", 4)'   "" "" 1e-4
t "DD+ AC-3 core + dependent"  'NicEAC3Source("dd71.eac3")'   ref_dd71.eac3.f32 2e-3 1e-4
t "DD+ via NicAC3Source"      'NicAC3Source("dd71.eac3")'    ref_dd71.eac3.f32 2e-3 1e-4
t "DD+ core only, downmix 2"  'NicEAC3Source("dd71.eac3", 2)' "" "" 1e-4
t "DD+ core only, downmix 6"  'NicEAC3Source("dd71.eac3", 6)' "" "" 1e-4
# synthetic streams (tests/eac3/gen_eac3.py): AHT / SPX / block switching. Seek tolerance is loose here because the
# dither / SPX noise (as in FFmpeg) is a free-running sequence, so the noise component differs after a random access.
for g in 000 100 010 110 001 111; do
  t "E-AC-3 synth aht/spx/blk=$g" "NicEAC3Source(\"g_$g.eac3\")" ref_g_$g.eac3.f32 1e-3 1000; done
t "DTS 5.1 (see README note)" 'NicDTSSource("t.dts")'       ref_t.dts.f32 1e-2 1e-4
t "DTS downmix 2"            'NicDTSSource("t.dts", 2)'     "" "" 1e-4
t "MP2 vs ffmpeg"            'NicMPG123Source("t.mp2")'     ref_t.mp2.f32 2e-3
t "MP3 vs ffmpeg (aligned)"  'NicMPG123Source("t.mp3")'     ref_t.mp3.f32 2e-3
t "MP3 normalize"            'NicMPG123Source("t.mp3", normalize=true)'
t "NicBufferAudio"           'NicBufferAudio(NicMPG123Source("t.mp3"), 2)'
t "LPCM BluRay 16 (-16)"     'NicLPCMSource("l16.lpcm", 48000, -16, 2)' ref_l16.lpcm.f32 2e-4
t "LPCM BluRay 24 (-24)"     'NicLPCMSource("l24.lpcm", 48000, -24, 2)' ref_l24.lpcm.f32 2e-4
for n in w16.wav w24.wav w32.wav wf32.wav w8.wav w16.w64 w16rf64.wav w16.aiff w24.aiff w8.aiff w16.au w24.au wf32.au w16le.caf w16be.caf wstream.wav; do
  t "RaWavSource $n" "RaWavSource(\"$n\")" "ref_$n.f32" 2e-4; done

# --- format detection (NicDetectFormat) ---
terr(){ printf "%-34s " "$1"; out=$("$TEST" "$PLUGIN" "$2" 2>&1 | tail -1); if echo "$out" | grep -q "$3"; then echo "PASS ($3)"; else echo "FAIL $out" | cut -c1-170; fail=$((fail+1)); fi; }
echo; echo "format detection:"
t "Detect AC-3 5.1"           'NicDetectFormat("t.ac3")'     "codec=ac3;name=Dolby Digital (AC-3);channels=6;layout=5.1;samplerate=48000"
t "Detect E-AC-3 5.1"         'NicDetectFormat("t.eac3")'    "codec=eac3;name=Dolby Digital Plus (E-AC-3);channels=6;layout=5.1"
t "Detect E-AC-3 stereo"      'NicDetectFormat("t2.eac3")'   "codec=eac3;name=Dolby Digital Plus (E-AC-3);channels=2;layout=2.0"
t "Detect DD+ core+dependent" 'NicDetectFormat("dd71.eac3")' "dependent=1"
t "Detect DTS core 5.1"       'NicDetectFormat("t.dts")'     "codec=dts;name=DTS;channels=6;layout=5.1;samplerate=48000"
t "Detect DTS little endian"  'NicDetectFormat("t_le.dts")'  "codec=dts;name=DTS;channels=6;layout=5.1;samplerate=48000"
t "Detect DTS-HD HRA 7.1 96k" 'NicDetectFormat("hra.dts")'   "codec=dtshd_hra;name=DTS-HD High Resolution Audio;channels=8;layout=7.1;samplerate=96000;bits=24"
t "Detect DTS-HD HRA ext"     'NicDetectFormat("hra.dts")'   "ext=XXCH+X96;core_channels=6;core_samplerate=48000"
if ffmpeg -hide_banner -encoders 2>/dev/null | grep -q truehd; then
t "Detect TrueHD 5.1 48k"     'NicDetectFormat("t.thd")'     "codec=truehd;name=Dolby TrueHD;channels=6;layout=5.1;samplerate=48000;bits=24"
t "Detect TrueHD 2.0 96k"     'NicDetectFormat("t96.thd")'   "codec=truehd;name=Dolby TrueHD;channels=2;layout=2.0;samplerate=96000;bits=24"
t "Detect MLP 5.1 16 bit"     'NicDetectFormat("t.mlp")'     "codec=mlp;name=MLP (Meridian Lossless Packing);channels=6;layout=5.1;samplerate=48000;bits=24"
t "Detect TrueHD + AC-3 core" 'NicDetectFormat("thd_ac3core.bin")' "codec=truehd;name=Dolby TrueHD;channels=6;layout=5.1;samplerate=48000;bits=24;bitrate=9597000;atmos=0;ac3core=1"
t "Detect TrueHD after junk"  'NicDetectFormat("junk_thd.bin")' "codec=truehd"
t "Detect TrueHD cut start"   'NicDetectFormat("cut_thd.bin")'  "codec=truehd"
terr "NicDTSSource on TrueHD"  'NicDTSSource("t.thd")'    "use NicTrueHDSource or NicSource"
terr "NicAC3Source on TrueHD"  'NicAC3Source("t.thd")'    "is not an AC-3 stream (the file is Dolby TrueHD"
terr "NicDTSSource on DD+"     'NicDTSSource("t.eac3")'  "is not a DTS stream (the file is Dolby Digital Plus"
terr "NicEAC3Source on MLP"    'NicEAC3Source("t.mlp")'   "is not an E-AC-3 stream (the file is MLP"
fi
t "Detect random data"        'NicDetectFormat("random.bin")' "codec=unknown"
terr "NicAC3Source on DTS"     'NicAC3Source("t.dts")'    "use NicDTSSource"
terr "NicDTSSource on AC-3"    'NicDTSSource("t.ac3")'    "use NicAC3Source"

# --- NicSource: automatic detection + dispatch (same references as the dedicated sources) ---
echo; echo "NicSource (auto):"
t "NicSource AC-3"            'NicSource("t.ac3")'           ref_t.ac3.f32 2e-3 1e-4
t "NicSource E-AC-3"          'NicSource("t.eac3")'          ref_t.eac3.f32 2e-3 1e-4
t "NicSource DD+ 7.1 layout"  'NicSource("dd71.eac3")'       ref_dd71.eac3.f32 2e-3 1e-4
t "NicSource DTS"             'NicSource("t.dts")'           ref_t.dts.f32 1e-2 1e-4
t "NicSource DTS-HD HRA (core)" 'NicSource("hra.dts")'         "" "" 1000
t "NicSource MP2"             'NicSource("t.mp2")'           ref_t.mp2.f32 2e-3
t "NicSource MP3"             'NicSource("t.mp3")'           ref_t.mp3.f32 2e-3
t "NicSource WAV"             'NicSource("w16.wav")'         ref_w16.wav.f32 2e-4
t "NicSource AIFF"            'NicSource("w24.aiff")'        ref_w24.aiff.f32 2e-4
t "NicSource CAF"             'NicSource("w16be.caf")'       ref_w16be.caf.f32 2e-4
t "NicSource downmix 2"       'NicSource("t.ac3", channels=2)' "" "" 1e-4
t "NicSource forced lpcm"     'NicSource("l16.lpcm", format="lpcm", samplerate=48000, samplebits=-16, channels=2)' ref_l16.lpcm.f32 2e-4
t "Detect MP3"                'NicDetectFormat("t.mp3")'     "codec=mp3;name=MPEG audio layer III;channels=2;layout=2.0;samplerate=48000"
t "Detect MP2"                'NicDetectFormat("t.mp2")'     "codec=mp2;name=MPEG audio layer II;channels=2;layout=2.0;samplerate=48000"
t "Detect WAV"                'NicDetectFormat("w16.wav")'   "codec=wav"
terr "NicSource random data"   'NicSource("random.bin")'     "not a recognised audio stream"
terr "NicAC3Source on MP3"     'NicAC3Source("t.mp3")'       "use NicMPG123Source or NicSource"
if ffmpeg -hide_banner -encoders 2>/dev/null | grep -q truehd; then
echo; echo "TrueHD / MLP decoder (bit exact against FFmpeg):"
D="$HERE/data/truehd_7.1_excerpt.thd"
$F -i "$D" -f f32le ref_real71.f32; $F -i t.thd -f f32le ref_t.thd.f32; $F -i t96.thd -f f32le ref_t96.thd.f32; $F -i t.mlp -f f32le ref_t.mlp.f32
t "TrueHD real 7.1 sample (8 ch)" "NicTrueHDSource(\"$D\")" ref_real71.f32 1e-9 1e-9
t "TrueHD 5.1"                'NicTrueHDSource("t.thd")'     ref_t.thd.f32 1e-9 1e-9
t "TrueHD 2.0 96 kHz"         'NicTrueHDSource("t96.thd")'   ref_t96.thd.f32 1e-9 1e-9
t "MLP 5.1"                   'NicMLPSource("t.mlp")'        ref_t.mlp.f32 1e-9 1e-9
t "NicSource TrueHD 7.1"      "NicSource(\"$D\")"           ref_real71.f32 1e-9 1e-9
t "NicSource MLP"             'NicSource("t.mlp")'           ref_t.mlp.f32 1e-9 1e-9
t "NicSource forced truehd"   'NicSource("t.thd", format="truehd")' ref_t.thd.f32 1e-9 1e-9
t "TrueHD with AC-3 core"     'NicSource("thd_ac3core.bin")' ref_t.thd.f32 1e-9 1e-9
t "TrueHD after junk"         'NicSource("junk_thd.bin")'    ref_t.thd.f32 1e-9 1e-9
t "TrueHD cut start"          'NicSource("cut_thd.bin")'     ref_t.thd.f32 1e-9 1e-9
t "TrueHD 7.1 stereo presentation" "NicTrueHDSource(\"$D\", channels=2)" "" "" 1e-9
terr "NicTrueHDSource bad channels" 'NicTrueHDSource("t.thd", channels=3)' "invalid number of channels"
terr "NicTrueHDSource on AC-3"  'NicTrueHDSource("t.ac3")'    "is not a TrueHD / MLP stream"
fi
echo; [ $fail -eq 0 ] && echo "ALL TESTS PASSED" || echo "$fail TEST(S) FAILED"; rm -rf "$W"; exit $fail
