# NicAudio 3.0 (based on NicAudio 2.0.6)

AviSynth+ audio source filters: AC-3, E-AC-3 (Dolby Digital Plus), DTS, Dolby TrueHD / MLP, MPEG audio (MP1/2/3), LPCM, WAV/W64/RF64/BWF/AIFF/AU/CAF/RAW.
Bundled libraries: liba52, libdts, mpg123, libeac3 (native E-AC-3 decoder, see below), libmlp (native TrueHD/MLP decoder, see below).

## Architecture
| Item | Role |
|---|---|
| `src/mpasource.cpp` | Entry point, `NicMPG123Source`, `NicBufferAudio`, `.d2a` file (MPA normalization) |
| `src/m2audio_ac3.cpp` / `m2audio_dts.cpp` | `NicAC3Source`, `NicDTSSource` (channel matrices, DRC, downmix) |
| `src/audio_detect.cpp` | Elementary stream format detection (AC-3, E-AC-3, DTS, DTS-HD HRA/MA/LBR, Dolby TrueHD, MLP): `NicDetectFormat` |
| `src/m2audio_eac3.cpp` | `NicEAC3Source` (E-AC-3 / DD+ incl. 7.1): access units, substream merging, seek, downmix, DRC |
| `src/m2audio_mlp.cpp` | `NicTrueHDSource` / `NicMLPSource` (same class) |
| `src/libeac3` | Native C E-AC-3 decoder (ETSI TS 102 366 annex E), uses the liba52 IMDCT |
| `src/libmlp` | Native C Dolby TrueHD / MLP lossless decoder |
| `src/m2audio_lpcm.cpp` | `NicLPCMSource` (DVD/Blu-ray) |
| `src/m2audio_rawav.cpp`, `AudioHeader.h` | `RaWavSource` (PCM containers) |
| `src/nic_compat.h` | Portability layer (MSVC/GCC/Clang, x86/x64) |
| `src/liba52`, `src/libdts`, `src/mpg123`, `src/libeac3`, `src/libmlp` | C codecs |

Functions: **`NicSource(f, channels, drc, normalize, samplerate, samplebits, format)`** (single entry point, see below), `NicDetectFormat(f)`, `NicAC3Source(f, channels, drc)`, `NicEAC3Source(f, channels, drc)`, **`NicTrueHDSource(f, channels)`** / `NicMLPSource` (same class), `NicDTSSource(f, channels, drc)`, `NicMPG123Source(f, normalize)`,
`NicLPCMSource(f, samplerate, samplebits, channels)`, `RaWavSource(f, samplerate, samplebits, channels)`, `NicBufferAudio(clip, buffer)`.
Names and parameters are unchanged from 2.0.6; `NicEAC3Source` is new (same parameters as `NicAC3Source`).
`NicAC3Source` automatically redirects to the E-AC-3 decoder when the file is E-AC-3 (liba52 does not handle bsid >= 12).

## NicEAC3Source (new)
Decoder written for this project, dependency-free, structured after the FFmpeg reference decoder (LGPL, GPL-compatible; tables and algorithms follow `ac3dec.c`/`eac3dec.c`).
- **Supported**: independent substream 0 (E-AC-3 or a plain AC-3 core), **dependent substreams** (DD+ 7.1 and other extended layouts, merged through the `chanmap`), 1/2/3/6 blocks per frame, all `acmod` values + LFE, coupling, rematrixing, bit allocation and delta allocation, block switching, AHT (VQ + GAQ), SPX (spectral extension), dither, DRC, 32/44.1/48 kHz.
- **Output**: 32-bit float, WAV/FFmpeg channel order. 5.1: L R C LFE Ls Rs; 7.1: L R C LFE Lrs Rrs Ls Rs. Up to 16 channels.
- **7.1 (DD+)**: a 7.1 stream is a sequence of [AC-3 5.1 core (liba52) + dependent E-AC-3 frame (libeac3)]. The channels of the dependent frame, taken in coded order, are assigned to the locations named by its `chanmap` and replace those of the core (the core's Ls/Rs are a downmix). Detected automatically, including by `NicAC3Source`.
- **Downmix** (`channels` = 1, 2, 4, 6 lower than the channel count): only the 5.1 core is decoded, like a legacy decoder; the core downmix is the same as `NicAC3Source`'s.
- **Not supported**: Atmos / JOC rendering (objects: only the 5.1/7.1 bed is decoded; the object structure can be inspected with `tests/eac3/atmos_info.py`), additional independent substreams, enhanced coupling (error), reduced sample rates.
- Build option `EAC3_CONSISTENT_NOISE`: deterministic per-frame noise (not identical to FFmpeg's `-cons_noisegen`).

## Modernization
- Unicode file names: all files are opened through `NicFopen()` (`src/nic_fopen.h`). On Windows a name containing non-ASCII bytes that is valid UTF-8 (AviSynth+ UTF-8 scripts, 3.7.3+) is opened with `_wfopen`; any other name (ASCII, or ANSI code page) goes through plain `fopen` as before, so existing scripts keep working. This covers every source filter, `NicDetectFormat`, `NicSource` and the `.d2a` tag file. The `.d2a` path buffer (255 bytes) is now 4096 bytes with a length check.
- AviSynth+ API: `AvisynthPluginInit3` + `AVS_linkage` (official AviSynthPlus headers, no more bundled `avisynth.h`).
- `SetCacheHints` returns `int`; `CACHE_GET_MTMODE` -> `MT_SERIALIZED` (stateful sources, safe under MT).
- x86 **and** x64: 64-bit types (`int64_t`, `_fseeki64`), pointer-to-long casts removed, codec `inttypes.h` fixed, 64-bit `.d2a` file, support for files > 4 GB.
- Build: `CMakeLists.txt` (MSVC/MinGW/GCC/Clang) and `NicAudio.sln/.vcxproj` (Win32 + x64, C++17, static CRT).
- Version resource with no MFC dependency.

## Bug fixes (RaWavSource)
AIFF/AU (big-endian) produced noise; little-endian CAF was not handled and had one extra sample; signed 8-bit PCM (AIFF/AU/CAF);
sign extension when reading chunk sizes (files > 2 GB).

## Building
```
cmake -S . -B build -DAVISYNTH_INCLUDE_DIR=<AviSynthPlus>/avs_core/include
cmake --build build --config Release
```
Visual Studio: `msbuild NicAudio.sln /p:Configuration=Release /p:Platform=x64 /p:AviSynthPlusInclude=<...>\avs_core\include`
(`Platform=x86` for 32-bit).
ARM64 (Windows on ARM): `msbuild NicAudio.sln /p:Configuration=Release /p:Platform=ARM64 /p:AviSynthPlusInclude=<...>\avs_core\include`, or `cmake -S . -B build-arm64 -A ARM64 -DAVISYNTH_INCLUDE_DIR=...` with Visual Studio (ARM64 build tools installed). The code has no x86 intrinsics or assembly (`liba52`'s `__asm__` byte-swap is disabled with `#if 0`), so it builds as plain C/C++. An ARM64 DLL only loads in a native ARM64 AviSynth+; the x64 DLL keeps working in x64 hosts under emulation.

## Tests (actually run)
`tests/run_tests.sh` generates its samples with ffmpeg and compares against ffmpeg through a real AviSynth+ 3.7.6 core (Linux x64):
96/96 PASS (see `tests/RESULTS-linux-x64.txt`). PCM/LPCM/containers: bit-identical; AC-3 max difference 1.2e-4; MP2 3.2e-5; MP3 exact (after encoder delay); random access consistent.
E-AC-3: max difference 1.4e-5 vs ffmpeg (5.1, stereo, downmix 1/2/4, DRC, auto-detection via `NicAC3Source`); synthetic streams (`tests/eac3/gen_eac3.py`) exercising AHT, SPX and block switching: max difference 1.8e-4; AC-3 core + dependent substream (`tests/eac3/make_dd71.py`): max difference 1.1e-4.
Real DD+ samples (not in the repository): 2 "Dolby Digital Plus + Atmos" 5.1 streams and 1 "channel check" 7.1 stream (AC-3 core + dependent substream): 8 channels in the right order, same sample count as ffmpeg, >98% of frames identical to within 1e-3. The remaining frames differ where FFmpeg itself is discontinuous (one channel in isolated short blocks) while NicEAC3Source is continuous; `liba52` (AC-3 core) and `libeac3` (E-AC-3) give the same result independently.
Also verified: sparse files of 3 GB (streamed WAV) and 5 GB (RAW).

## Known limitations
- ARM64: configurations added (`Debug|ARM64`, `Release|ARM64`) but not yet built or tested here. Float decoders (AC-3, E-AC-3, DTS, MPEG audio) may differ from x64 in the last bits (fused multiply-add); TrueHD/MLP is integer and should stay bit-exact.
- DTS: tested only on a stream encoded by ffmpeg (experimental encoder); amplitude differences observed depending on the stream. Needs validation with real DTS.
- AC-3: after a seek, the output differs by about 2e-5 (liba52 dither LFSR); not bit-exact.
- E-AC-3: AHT/SPX validated only on synthetic streams; it was not checked whether the real samples provided (5.1 Atmos, 7.1) use either. FFmpeg is not a perfect oracle (see above), so a 100% comparison is not possible. When the 7.1 core is AC-3, its dither (liba52) and that of the dependent channels do not follow the same sequence as FFmpeg (noise only). After a seek, the noise component (dither/SPX) differs from a sequential decode (as in FFmpeg).
- The upstream `UnicAudio` variant (`AudioSource.cpp`, filter `UnicAudioSource(file, param1, channels, samplebits)`) is not ported. It is not about Unicode: it is a single "unified" filter that picks the decoder from the file extension (and, for `.wav`, from the header). It targets AviSynth 2.0x only (`AvisynthPluginInit2`, `avisynth.h`), based on NicAudio 2.0.2. `NicSource` supersedes it, detecting the format from the stream content rather than the extension.
- Behavior under AviSynth+'s MT runtime has not been exercised.
- A dummy 8x8 YUY2 video is kept (original behavior).


## Atmos / JOC inspection (level B, structure only)

`python3 tests/eac3/atmos_info.py stream.eac3 [--frames N]` reads a raw E-AC-3 stream and reports, without producing audio: the `addbsi` (JOC flag + complexity index), the EMDF container of each frame (ETSI TS 102 366 annex H), the payloads (id 11 = OAMD, id 14 = JOC, ETSI TS 103 420 table 55), the JOC header/info (downmix configuration, number of objects, bands, sparse mode, data points, sequence counter) and the OAMD header. The JOC matrices (Huffman codes) and object positions are not decoded: Atmos rendering remains out of scope.

Example on the supplied JOC sample (1518 frames): EMDF present in 100% of frames, JOC 15 objects, 5.1 downmix, 12 bands, 1 data point, consecutive sequence counter (1515/1517), constant 65-byte OAMD payload.


## Format detection (`NicDetectFormat`, TrueHD / MLP / DTS-HD)

`NicDetectFormat("stream")` returns a `key=value;...` string without decoding: `codec`, `name`, `channels`, `layout`, `samplerate`, `bits`, `bitrate`, `atmos`, `ac3core`, `dependent`, `ext`, `core_channels`, `core_samplerate`, `frames`. Recognized codecs (`codec=`): `ac3`, `eac3`, `dts`, `dtshd_hra`, `dtshd_ma`, `dtshd_lbr`, `truehd`, `mlp` (`unknown` otherwise). Detection works on raw elementary streams (not containers), searches the first 4 MiB and requires several consecutive frames to chain, so an isolated sync word in arbitrary data is not mistaken for a stream (tested on 3 MiB of random bytes).

- **TrueHD / MLP**: access unit (length; the following word is an "input timing", not a sample counter), major sync `0xF8726FBA` / `0xF8726FBB` validated by its CRC-16 (polynomial 0x002D); sample rate, channels (2/6/8-channel presentations), depth (24 bits for TrueHD, declared value for MLP), peak bitrate, Atmos flag (4 substreams + the most significant bit of `substream_info`, as FFmpeg does) and presence of an interleaved AC-3 core (`ac3core=1`).
- **DTS**: 16-bit BE/LE core frame (14-bit forms are recognized without chaining); DTS-HD extension substream (`0x64582025`): asset descriptor (maximum sample rate, channels, resolution, component mask) -> HRA (XBR/XXCH/X96, no XLL), MA (XLL), LBR.
- **E-AC-3**: the channel count of a DD+ stream with a dependent substream is the union of the core positions and the `chanmap`s (real 7.1 -> 8 channels).
- The `NicAC3Source`, `NicEAC3Source` and `NicDTSSource` sources now reject a stream of another codec with an explicit message (e.g. "is not an AC-3 stream (the file is Dolby TrueHD, 5.1, 48000 Hz; use NicTrueHDSource or NicSource)") instead of decoding a false sync word. A TrueHD stream with an AC-3 core is still accepted by the AC-3 sources.
- Command-line tool: `cmake -DNICAUDIO_BUILD_TOOLS=ON` builds `nicdetect file...` (no AviSynth needed).

Validation: real DTS-HD HRA 7.1 96 kHz (48 KB excerpt in `tests/data/dtshra_7.1_excerpt.dts`, result identical to ffprobe: 8 channels, 96 kHz, 24 bits, XXCH+X96); TrueHD 5.1 48 kHz, TrueHD stereo 96 kHz and MLP 5.1 produced by FFmpeg's encoders (identical to ffprobe); TrueHD with interleaved AC-3 core, stray bytes before the stream, stream cut mid-unit, little-endian DTS; real DD+ 7.1. A real TrueHD 7.1 (Blu-ray m2ts, 24,000 access units) is now detected and decoded. **Not validated**: the TrueHD Atmos flag follows FFmpeg's rule but has not been seen on a real stream; Atmos/JOC detection of an E-AC-3 stream is done with `tests/eac3/atmos_info.py`, not with `NicDetectFormat`.


## NicSource: single entry point

`NicSource("file")` identifies the stream from its content (`NicDetectFormat`) and hands it to the right parser / decoder: AC-3 -> `NicAC3Source`, E-AC-3 / DD+ -> `NicEAC3Source`, DTS and DTS-HD (core) -> `NicDTSSource`, TrueHD / MLP -> `NicTrueHDSource`, MPEG audio layer I/II/III -> `NicMPG123Source`, WAV / W64 / RF64 / AIFF / AU / CAF -> `RaWavSource`. Parameters: `channels` (AC-3/E-AC-3/DTS downmix; channel count for `raw`/`lpcm`), `drc`, `normalize` (MPEG audio), `samplerate`, `samplebits`, `format` (`"auto"` by default, or `ac3 eac3 dts truehd mlp mpa wav lpcm raw` to force; `lpcm`/`raw` for headerless data, which require `samplerate`, `samplebits`, `channels`). The old functions remain available and unchanged.

Transport containers (m2ts, mkv, mp4) are not read by the plugin: extract the elementary stream first (for example `ffmpeg -i x.m2ts -map 0:a:0 -c copy x.thd`).


## Dolby TrueHD / MLP decoder (`NicTrueHDSource`, `NicMLPSource`)

Native lossless decoder (`src/libmlp/mlpdec.c`, class `m2AudioMLPSource`), with no FFmpeg dependency. It follows the syntax of `libavcodec/mlpdec.c` (LGPL): major sync + restart header, decoding parameters, 3 Huffman codebooks, FIR/IIR filters, primitive matrices with noise channels, LSB bypass, output shift, up to 3 decoded substreams (2 / 6 / 8-channel presentations).

- `NicTrueHDSource("f.thd", channels=0)`: `channels` = 0 (richest presentation, 8 channels for 7.1), 2 or 6 (selects the stream's 2.0 / 5.1 presentation when it exists; otherwise the full stream). Float output (24-bit integer sample / 2^23), WAV channel order (FL FR FC LFE BL BR SL SR).
- Accepts raw `.thd` / `.mlp` streams, a stream with an interleaved AC-3 core (the AC-3 frames are skipped), stray bytes before the stream, and a stream cut mid-unit (decoding starts at the first major sync). Random access restarts from the previous major sync (filter state reset at restart, as the encoder intends); the last access unit may be shortened.
- **The Atmos object is not decoded**: a TrueHD Atmos stream yields its 7.1 bed (the 4th substream is ignored).
- Validation: **bit-exact** comparison with FFmpeg on a real Blu-ray TrueHD 7.1 (960,000 samples x 8 channels, 92 KB excerpt in `tests/data/truehd_7.1_excerpt.thd`), TrueHD 5.1, TrueHD 2.0 96 kHz, MLP 5.1 / 2.0 96 kHz (FFmpeg encoder), with AC-3 core, after stray bytes and a cut stream. The `channels=2` / `6` presentations have no FFmpeg reference (it does not extract them): only internal consistency is checked. Run on Linux x64 only; the MSVC x64 build has not been run against these tests.
