/*-----------------------------------------------------------------------------
    audio_detect.h - elementary stream format detection (no decoding)

    Recognises raw elementary streams (not containers) by their frame syntax, checking
    that several consecutive frames chain correctly so that a stray sync word in
    random data is not taken for a stream:

      AC-3, E-AC-3 (+ dependent substream, e.g. DD+ 7.1)
      DTS core, DTS-HD High Resolution Audio, DTS-HD Master Audio, DTS Express (LBR)
      Dolby TrueHD (+ Atmos flag, + embedded AC-3 core), MLP
      Dolby Atmos carried in E-AC-3 (JOC, ETSI TS 103 420): EMDF container with JOC / OAMD payloads
      MPEG audio layer I / II / III, and the magic numbers of the PCM containers

    Detection only: NicAudio cannot decode TrueHD / MLP / DTS-HD extensions; the
    information is used to give a precise error message and by NicDetectFormat().
-----------------------------------------------------------------------------*/
#ifndef NIC_AUDIO_DETECT_H
#define NIC_AUDIO_DETECT_H

#include <cstddef>
#include <cstdint>
#include <string>

enum NicFormat {
    NIC_FMT_UNKNOWN = 0,
    NIC_FMT_AC3,
    NIC_FMT_EAC3,
    NIC_FMT_DTS,          // DTS core only (also DTS 96/24, ES: see ext)
    NIC_FMT_DTSHD_HRA,    // core + extension substream without lossless component
    NIC_FMT_DTSHD_MA,     // extension substream with an XLL (lossless) component
    NIC_FMT_DTSHD_LBR,    // DTS Express (LBR)
    NIC_FMT_TRUEHD,
    NIC_FMT_MLP,
    NIC_FMT_MP1,          // MPEG audio layer I / II / III
    NIC_FMT_MP2,
    NIC_FMT_MP3,
    NIC_FMT_WAV           // PCM container with a header of its own: WAV, RF64, W64, AIFF, AU, CAF
};

struct NicFormatInfo {
    NicFormat   format = NIC_FMT_UNKNOWN;
    std::string codec;        // short key: ac3 eac3 dts dtshd_hra dtshd_ma dtshd_lbr truehd mlp mp1 mp2 mp3 wav
    std::string name;         // readable name
    int         samplerate = 0;   // Hz, of the richest presentation
    int         channels = 0;     // incl. LFE, of the richest presentation (0 = unknown)
    int         lfe = 0;          // number of LFE channels in it
    int         bits = 0;         // 0 = unknown
    int         bitrate = 0;      // bits/s, 0 = unknown / variable
    bool        atmos = false;    // TrueHD with a spatial (Atmos) substream, or E-AC-3 with JOC side information
    int         objects = 0;      // E-AC-3 + Atmos: number of JOC objects (ETSI TS 103 420), LFE not included
    int         joc_dmx = -1;     // E-AC-3 + Atmos: joc_dmx_config_idx (0 5.X, 1 7.X, 2 5.X+2, 3/4 same + 90 degrees phase)
    int         oamd_objects = 0; // E-AC-3 + Atmos: object_count of the object audio metadata (beds + ISF + dynamic)
    bool        ac3core = false;  // TrueHD / DD+ stream with an AC-3 core
    bool        dependent = false;// E-AC-3 dependent substream present
    int         core_channels = 0;   // DTS core / TrueHD stereo presentation, for information
    int         core_samplerate = 0;
    std::string ext;          // DTS extensions (XXCH X96 XBR XLL LBR XCH) / TrueHD presentations
    int         frames = 0;   // number of consecutive frames that were checked
    std::string layout() const;   // "5.1", "7.1", "2.0" ...
};

// Detects the format of an elementary stream held in memory (first frames are enough).
bool NicDetectFormat(const uint8_t* data, size_t size, NicFormatInfo& out);
// Same for a file (reads at most the first 4 MiB).
bool NicDetectFile(const char* path, NicFormatInfo& out);
// "codec=truehd;name=Dolby TrueHD;channels=6;..." (key=value;... , '-' never used)
std::string NicFormatToString(const NicFormatInfo& f);

// Short explanation to append to an error message when `path` is not a stream the calling source can open:
// " (the file is Dolby TrueHD, 5.1, 48000 Hz; NicAudio cannot decode TrueHD / MLP)" or "" if nothing is recognised.
// `self` is the codec key of the calling source (ac3, eac3, dts) so that no advice points back at itself.
std::string NicDetectHint(const char* path, const char* self);

// True when `path` is clearly a stream of another codec than the source `self` ("ac3", "eac3", "dts") decodes: a
// stray sync word in TrueHD / DTS-HD data must not be taken for a valid file. `why` receives the explanation.
// (A TrueHD stream that carries an AC-3 core stays acceptable for the AC-3 sources.)
bool NicDetectIncompatible(const char* path, const char* self, std::string& why);

#endif
