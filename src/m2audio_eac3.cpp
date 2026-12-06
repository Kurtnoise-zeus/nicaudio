/*=============================================================================
        Module Name:
                        m2audio_eac3.cpp

        Abstract:
                        NicEAC3Source: E-AC-3 (Dolby Digital Plus) decoder for AviSynth+

        License:
            GNU General Public License (GPL)

        Notes:
                        New in NicAudio 3.0. Decodes an E-AC-3 elementary stream (.eac3 / .ec3 / raw):
                          - the independent substream 0 (up to 5.1 channels), E-AC-3 or plain AC-3;
                          - its dependent substreams, merged through the channel map (chanmap):
                            DD+ 7.1 = 5.1 core (AC-3 or E-AC-3) + dependent substream with the
                            extension / replacement channels.
                        The E-AC-3 decoder itself is in libeac3 (see libeac3/eac3dec.h); a plain AC-3
                        core is decoded with liba52.
                        Output: 32-bit float, WAV channel order (L R C LFE [Lrs Rrs] Ls Rs ...), the
                        same order as FFmpeg for the same stream.
                        Requesting a downmix (channels = 1, 2, 4 or 6 below the stream's channel
                        count) decodes the 5.1 core only, as a legacy decoder would.
=============================================================================*/

#include "nic_compat.h"
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <algorithm>
#include "avisynth.h"
#include "AudioHeader.h"
#include "audio_detect.h"

extern "C" {
#include "libeac3/eac3dec.h"
}

#define EAC3_MAX_DETECT_ERROR   1048576                 // search window for the first frame (1 MB)
#define EAC3_MAX_OUT            16                      // output channels
#define EAC3_TMP_FLOATS         (6 * 256 * 6)           // one decoded frame (6 blocks x 256 x 6 channels)
#define EAC3_MAX_AU_BYTES       (1 << 20)               // sanity limit for one access unit

/*-----------------------------------------------------------------------------
        channel positions (same numbering order as FFmpeg's AV_CH_* bit order)
-----------------------------------------------------------------------------*/
enum {
        P_FL = 0, P_FR = 1, P_FC = 2, P_LFE = 3, P_BL = 4, P_BR = 5, P_FLC = 6, P_FRC = 7, P_BC = 8,
        P_SL = 9, P_SR = 10, P_TC = 11, P_TFL = 12, P_TFC = 13, P_TFR = 14, P_TBL = 15, P_TBC = 16, P_TBR = 17,
        P_WL = 18, P_WR = 19, P_SDL = 20, P_SDR = 21, P_LFE2 = 22, P_COUNT = 24
};

// Positions of the channels of an independent frame in WAV order of its own acmod (the order produced by libeac3).
static int WavPositions(int acmod, int lfe, int *pos)
{
        int n = 0;
        switch (acmod)
        {
        case 0: case 2: pos[n++] = P_FL; pos[n++] = P_FR; break;
        case 1:         pos[n++] = P_FC; break;
        case 3: case 7: pos[n++] = P_FL; pos[n++] = P_FR; pos[n++] = P_FC; break;
        case 4: case 6: pos[n++] = P_FL; pos[n++] = P_FR; break;
        default:        pos[n++] = P_FL; pos[n++] = P_FR; pos[n++] = P_FC; break;       // 5
        }
        if (lfe) pos[n++] = P_LFE;
        if (acmod == 4 || acmod == 5) pos[n++] = P_BC;
        if (acmod >= 6) { pos[n++] = P_SL; pos[n++] = P_SR; }
        return n;
}

// Positions of the channels as liba52 delivers them (LFE first, then L C R Ls Rs in coded order).
static int A52Positions(int acmod, int lfe, int *pos)
{
        int n = 0;
        if (lfe) pos[n++] = P_LFE;
        switch (acmod)
        {
        case 0: case 2: pos[n++] = P_FL; pos[n++] = P_FR; break;
        case 1:         pos[n++] = P_FC; break;
        case 3:         pos[n++] = P_FL; pos[n++] = P_FC; pos[n++] = P_FR; break;
        case 4:         pos[n++] = P_FL; pos[n++] = P_FR; pos[n++] = P_BC; break;
        case 5:         pos[n++] = P_FL; pos[n++] = P_FC; pos[n++] = P_FR; pos[n++] = P_BC; break;
        case 6:         pos[n++] = P_FL; pos[n++] = P_FR; pos[n++] = P_SL; pos[n++] = P_SR; break;
        default:        pos[n++] = P_FL; pos[n++] = P_FC; pos[n++] = P_FR; pos[n++] = P_SL; pos[n++] = P_SR; break;
        }
        return n;
}

// Positions of a downmixed output (1: mono, 2: Lt/Rt, 4: L R Ls Rs).
static int DownmixPositions(int dm, int *pos)
{
        int n = 0;
        if (dm == 1) pos[n++] = P_FC;
        else if (dm == 2) { pos[n++] = P_FL; pos[n++] = P_FR; }
        else { pos[n++] = P_FL; pos[n++] = P_FR; pos[n++] = P_SL; pos[n++] = P_SR; }
        return n;
}

// Locations designated by the 16 bits of a dependent substream's chanmap, in bit order (bit 15 = first).
// Pairs list their two channels in ascending position order, as FFmpeg does. The dependent substream's coded
// channels (Ch1..ChN in coded order, LFE last) are assigned to these locations one after the other.
static int ChanmapPositions(int chanmap, int *pos)
{
        static const int tab[16][3] = {
                { 1, P_FL, 0 }, { 1, P_FC, 0 }, { 1, P_FR, 0 }, { 1, P_SL, 0 }, { 1, P_SR, 0 },
                { 2, P_FLC, P_FRC }, { 2, P_BL, P_BR }, { 1, P_BC, 0 }, { 1, P_TC, 0 }, { 2, P_SDL, P_SDR },
                { 2, P_WL, P_WR }, { 2, P_TFL, P_TFR }, { 1, P_TFC, 0 }, { 2, P_TBL, P_TBR }, { 1, P_LFE2, 0 }, { 1, P_LFE, 0 }
        };
        int n = 0;
        for (int b = 0; b < 16; b++)
                if (chanmap & (1 << (15 - b)))
                        for (int k = 0; k < tab[b][0]; k++)
                                pos[n++] = tab[b][1 + k];
        return n;
}

/*-----------------------------------------------------------------------------
        frame header helper (E-AC-3 or plain AC-3)
-----------------------------------------------------------------------------*/
struct FrInfo
{
        int kind;               // 0 invalid, 1 plain AC-3, 2 E-AC-3
        int size;               // bytes
        int samplerate;
        int acmod, lfe;
        int strmtyp, substreamid, chanmap;
        int blocks;
};

static bool ParseFrame(const unsigned char *b, int avail, FrInfo &f)
{
        eac3_info_t e;
        int r;

        memset(&f, 0, sizeof(f));
        if (avail < 8 || b[0] != 0x0B || b[1] != 0x77)
                return false;
        r = eac3_parse_syncinfo(b, avail, &e);
        if (r > 0)
        {
                f.kind = 2; f.size = r; f.samplerate = e.sample_rate; f.acmod = e.acmod; f.lfe = e.lfeon;
                f.strmtyp = e.strmtyp; f.substreamid = e.substreamid; f.chanmap = e.chanmap; f.blocks = e.num_blocks;
                return true;
        }
        if (r < 0)
        {
                int flags = 0, sr = 0, br = 0, n;
                n = a52_syncinfo((uint8_t *)b, &flags, &sr, &br);
                if (n > 0)
                {
                        f.kind = 1; f.size = n; f.samplerate = sr; f.acmod = flags & A52_CHANNEL_MASK;
                        f.lfe = (flags & A52_LFE) ? 1 : 0; f.blocks = 6;
                        if (f.acmod > 7) f.acmod = 2;           // A52_DOLBY and friends cannot occur in a stream header
                        return true;
                }
        }
        return false;
}

// Is this frame the start of an access unit (independent substream 0)?
static bool IsAuStart(const FrInfo &f)
{
        return f.kind == 1 || (f.kind == 2 && f.strmtyp == 0 && f.substreamid == 0);
}

// Finds the first valid frame in the first MB of the file.
// Kind: 1 = E-AC-3, 2 = AC-3 core followed by a dependent E-AC-3 substream, 0 = plain AC-3, -1 = nothing.
static int64_t FindFirstFrame(FILE *f, int64_t length, int &Kind)
{
        static unsigned char buf[EAC3_MAX_DETECT_ERROR / 16 + 16];
        int64_t base = 0;
        int64_t limit = std::min<int64_t>(length, EAC3_MAX_DETECT_ERROR);

        Kind = -1;
        while (base < limit)
        {
                size_t got;
                _fseeki64(f, base, SEEK_SET);
                got = fread(buf, 1, sizeof(buf), f);
                if (got < 8)
                        return -1;

                for (size_t i = 0; i + 8 <= got && base + (int64_t)i < limit; i++)
                {
                        FrInfo fr, nx;
                        unsigned char nb[16];
                        int64_t next;
                        bool haveNext = false;

                        if (buf[i] != 0x0B || buf[i + 1] != 0x77)
                                continue;
                        if (!ParseFrame(buf + i, (int)(got - i), fr))
                                continue;

                        // confirm with the following frame header when it is available
                        memset(&nx, 0, sizeof(nx));
                        next = base + (int64_t)i + fr.size;
                        if (next + 8 <= length)
                        {
                                _fseeki64(f, next, SEEK_SET);
                                if (fread(nb, 1, 16, f) >= 8)
                                {
                                        if (!ParseFrame(nb, 16, nx))
                                                continue;
                                        haveNext = true;
                                }
                        }
                        if (fr.kind == 2)
                                Kind = 1;
                        else
                                Kind = (haveNext && nx.kind == 2 && nx.strmtyp == 1) ? 2 : 0;
                        return base + (int64_t)i;
                }
                if (got < sizeof(buf))
                        break;
                base += (int64_t)(got - 8);
        }
        return -1;
}

bool m2AudioEAC3Source::IsEAC3File(const char *FileName)
{
        FILE *f = NicFopen(FileName, "rb");
        int Kind = -1;
        int64_t len;
        if (!f)
                return false;
        _fseeki64(f, 0, SEEK_END);
        len = _ftelli64(f);
        FindFirstFrame(f, len, Kind);
        fclose(f);
        return Kind == 1 || Kind == 2;
}

/*-----------------------------------------------------------------------------
        m2AudioEAC3Source >> Implementation
-----------------------------------------------------------------------------*/

AVSValue __cdecl m2AudioEAC3Source::Create(AVSValue args, void *, IScriptEnvironment *env)
{
        { std::string why;
          if (NicDetectIncompatible(args[0].AsString(), "eac3", why))
                env->ThrowError("NicEAC3Source: \"%s\" is not an E-AC-3 stream%s", args[0].AsString(), why.c_str()); }
        return new m2AudioEAC3Source(args[0].AsString(), args[1].AsInt(0), args[2].AsInt(0), env);
}

m2AudioEAC3Source::m2AudioEAC3Source(const char *FileName, int _Downmix, int _DRC, IScriptEnvironment *env)
{
        int Kind = -1;
        int64_t First;
        unsigned char hdr[64];
        FrInfo core;
        int i;

        Stream = NULL; CoreDec = NULL; A52 = NULL; Buffer = NULL; Tmp = NULL;
        for (i = 0; i < 8; i++) DepDec[i] = NULL;
        for (i = 0; i < 40; i++) PosIndex[i] = -1;
        CurAu = -1; CurLen = 0;
        Downmix = _Downmix; DRC = _DRC;
        SampleCount = 0; ChannelCount = 2; Samplerate = 48000;
        CoreAcmod = 2; CoreLfe = 0; CoreIsAc3 = false; UseDep = false; DownmixN = 0;

        StreamName = new char[strlen(FileName) + 1];
        strcpy(StreamName, FileName);

        if (Downmix != 0 && Downmix != 1 && Downmix != 2 && Downmix != 4 && Downmix != 6)
                env->ThrowError("NicEAC3Source: invalid number of channels requested");

        if (!(Stream = NicFopen(StreamName, "rb")))
                env->ThrowError("NicEAC3Source: unable to open file \"%s\"", StreamName);

        _fseeki64(Stream, 0, SEEK_END);
        StreamLength = _ftelli64(Stream);
        _fseeki64(Stream, 0, SEEK_SET);

        memset(&Info, 0, sizeof(VideoInfo));
        Info.sample_type = SAMPLE_FLOAT;

        if (!StreamLength)
        {
                Info.nchannels = Downmix && Downmix != 6 ? Downmix : 2;
                Info.audio_samples_per_second = 48000;
                Info.num_audio_samples = 0;
                return;
        }

        First = FindFirstFrame(Stream, StreamLength, Kind);
        if (First < 0)
                env->ThrowError("NicEAC3Source: \"%s\" without a valid E-AC-3 header in first 1MB%s", StreamName, NicDetectHint(StreamName, "eac3").c_str());
        if (Kind == 0)
                env->ThrowError("NicEAC3Source: \"%s\" is a plain AC-3 stream, use NicAC3Source", StreamName);

        _fseeki64(Stream, First, SEEK_SET);
        if (fread(hdr, 1, sizeof(hdr), Stream) < 8 || !ParseFrame(hdr, sizeof(hdr), core))
                env->ThrowError("NicEAC3Source: error in file \"%s\"", StreamName);
        Samplerate = core.samplerate;
        CoreAcmod = core.acmod;
        CoreLfe = core.lfe;
        CoreIsAc3 = (core.kind == 1);

        AuOffset.push_back(First);                      // start marker for ScanStream
        ScanStream(env);

        if (AuBlocks.empty())
                env->ThrowError("NicEAC3Source: no decodable E-AC-3 frame in \"%s\"", StreamName);

        // ---- output layout, from the frames of the first access unit
        {
                int corePos[EAC3_MAX_OUT], nCore;
                bool have[P_COUNT];
                int unionCount = 0, natural;
                bool anyDep = false;
                int64_t p = 0;
                int64_t auLen = AuLen[0];

                memset(have, 0, sizeof(have));
                nCore = WavPositions(CoreAcmod, CoreLfe, corePos);
                natural = nCore;

                // read the first access unit and look at its dependent frames
                AuBuf.resize((size_t)auLen + 16);
                _fseeki64(Stream, AuOffset[0], SEEK_SET);
                if (fread(&AuBuf[0], 1, (size_t)auLen, Stream) == (size_t)auLen)
                {
                        while (p + 8 <= auLen)
                        {
                                FrInfo f;
                                if (!ParseFrame(&AuBuf[(size_t)p], (int)(auLen - p), f) || p + f.size > auLen)
                                        break;
                                if (f.kind == 2 && f.strmtyp == 1 && f.chanmap)
                                {
                                        int dpos[EAC3_MAX_OUT], wp[EAC3_MAX_OUT];
                                        int dn = ChanmapPositions(f.chanmap, dpos);
                                        int nc = WavPositions(f.acmod, f.lfe, wp);
                                        for (i = 0; i < dn && i < nc; i++) have[dpos[i]] = true;
                                        anyDep = true;
                                }
                                p += f.size;
                        }
                }
                for (i = 0; i < nCore; i++) have[corePos[i]] = true;
                for (i = 0; i < P_COUNT; i++) unionCount += have[i] ? 1 : 0;
                if (unionCount > EAC3_MAX_OUT)
                        env->ThrowError("NicEAC3Source: too many channels in \"%s\"", StreamName);

                UseDep = anyDep && (Downmix == 0 || Downmix >= unionCount);
                if (UseDep)
                {
                        int idx = 0;
                        for (i = 0; i < P_COUNT; i++) if (have[i]) PosIndex[i] = idx++;
                        ChannelCount = idx;
                }
                else if ((Downmix == 1 || Downmix == 2 || Downmix == 4) && Downmix < natural)
                {
                        // core only, downmixed (applied only when it reduces the channel count)
                        int dpos[8], n;
                        DownmixN = Downmix;
                        n = DownmixPositions(DownmixN, dpos);
                        for (i = 0; i < n; i++) PosIndex[dpos[i]] = i;
                        ChannelCount = n;
                }
                else
                {
                        // core only, natural layout
                        bool isCore[P_COUNT];
                        int idx = 0;
                        memset(isCore, 0, sizeof(isCore));
                        for (i = 0; i < nCore; i++) isCore[corePos[i]] = true;
                        for (i = 0; i < P_COUNT; i++) if (isCore[i]) PosIndex[i] = idx++;
                        ChannelCount = idx;
                }
        }

        Info.nchannels = ChannelCount;
        Info.audio_samples_per_second = Samplerate;
        Info.num_audio_samples = SampleCount;

        CoreDec = eac3_create();
        if (!CoreDec)
                env->ThrowError("NicEAC3Source: out of memory");
        eac3_set_options(CoreDec, DownmixN, DRC);
        A52 = a52_init(0);

        Buffer = new float[(size_t)6 * 256 * ChannelCount];
        Tmp = new float[EAC3_TMP_FLOATS];
}

m2AudioEAC3Source::~m2AudioEAC3Source()
{
        if (Stream) fclose(Stream);
        if (CoreDec) eac3_free(CoreDec);
        for (int i = 0; i < 8; i++) if (DepDec[i]) eac3_free(DepDec[i]);
        if (A52) a52_free(A52);
        delete[] Tmp;
        delete[] Buffer;
        delete[] StreamName;
}

// Walks through the whole file, recording the access units: an independent substream-0 frame (E-AC-3 or
// AC-3) followed by its dependent frames.
void m2AudioEAC3Source::ScanStream(IScriptEnvironment *env)
{
        int64_t pos = AuOffset[0];
        unsigned char h[64];
        std::vector<int64_t> offs;

        while (pos + 8 <= StreamLength)
        {
                FrInfo f;
                size_t got;

                _fseeki64(Stream, pos, SEEK_SET);
                got = fread(h, 1, sizeof(h), Stream);
                if (got >= 8 && ParseFrame(h, (int)got, f) && pos + f.size <= StreamLength)
                {
                        if (IsAuStart(f) && f.samplerate == Samplerate && f.acmod == CoreAcmod &&
                            f.lfe == CoreLfe && (f.kind == 1) == CoreIsAc3)
                        {
                                offs.push_back(pos);
                                AuBlocks.push_back(f.blocks);
                        }
                        pos += f.size;
                        continue;
                }

                // lost synchronization (or truncated last frame): search the next frame
                {
                        int64_t scan = pos + 1;
                        bool found = false;
                        static unsigned char sb[4096 + 64];
                        while (scan + 8 <= StreamLength && !found)
                        {
                                size_t n;
                                _fseeki64(Stream, scan, SEEK_SET);
                                n = fread(sb, 1, sizeof(sb), Stream);
                                if (n < 8) break;
                                for (size_t i = 0; i + 8 <= n; i++)
                                {
                                        FrInfo f2, f3;
                                        if (sb[i] != 0x0B || sb[i + 1] != 0x77) continue;
                                        if (ParseFrame(sb + i, (int)(n - i), f2) && scan + (int64_t)i + f2.size <= StreamLength)
                                        {
                                                unsigned char nb[16];
                                                int64_t next = scan + (int64_t)i + f2.size;
                                                if (next + 8 > StreamLength ||
                                                    (_fseeki64(Stream, next, SEEK_SET), fread(nb, 1, 16, Stream) >= 8 && ParseFrame(nb, 16, f3)))
                                                {
                                                        pos = scan + (int64_t)i;
                                                        found = true;
                                                        break;
                                                }
                                        }
                                }
                                if (!found) scan += (int64_t)(n - 8);
                        }
                        if (!found) break;
                }
        }

        // access unit lengths: from its start to the next one (the last one ends where the frames end)
        AuOffset.swap(offs);
        AuLen.resize(AuOffset.size());
        for (size_t i = 0; i < AuOffset.size(); i++)
        {
                int64_t end = (i + 1 < AuOffset.size()) ? AuOffset[i + 1] : pos;
                if (end > StreamLength) end = StreamLength;
                AuLen[i] = end - AuOffset[i];
                if (AuLen[i] > (int64_t)EAC3_MAX_AU_BYTES) AuLen[i] = (int64_t)EAC3_MAX_AU_BYTES;
        }
        AuSample.resize(AuBlocks.size() + 1);
        {
                int64_t s = 0;
                for (size_t i = 0; i < AuBlocks.size(); i++)
                {
                        AuSample[i] = s;
                        s += (int64_t)AuBlocks[i] * 256;
                }
                AuSample[AuBlocks.size()] = s;
                SampleCount = s;
        }
        (void)env;
}

void m2AudioEAC3Source::ResetDecoders()
{
        eac3_flush(CoreDec);
        for (int i = 0; i < 8; i++) if (DepDec[i]) eac3_flush(DepDec[i]);
        if (A52) { a52_free(A52); A52 = a52_init(0); }
}

// Decodes access unit `index` into Buffer (interleaved, ChannelCount channels). Damaged frames stay silent.
bool m2AudioEAC3Source::DecodeAu(int index)
{
        int len = AuBlocks[index] * 256;
        int64_t auLen = AuLen[index], p = 0;
        bool ok = true, gotCore = false;

        CurAu = index;
        CurLen = len;
        memset(Buffer, 0, sizeof(float) * (size_t)len * ChannelCount);

        AuBuf.resize((size_t)auLen + 16);
        _fseeki64(Stream, AuOffset[index], SEEK_SET);
        if (fread(&AuBuf[0], 1, (size_t)auLen, Stream) != (size_t)auLen)
                return false;

        while (p + 8 <= auLen)
        {
                FrInfo f;
                int pos[EAC3_MAX_OUT], nch = 0, nb = 0;
                unsigned char *fb;

                if (!ParseFrame(&AuBuf[(size_t)p], (int)(auLen - p), f) || p + f.size > auLen)
                {
                        p++;                                    // resynchronize inside the access unit
                        continue;
                }
                fb = &AuBuf[(size_t)p];
                p += f.size;

                if (IsAuStart(f) && !gotCore)
                {
                        bool decoded = false;
                        gotCore = true;

                        if (f.kind == 1)
                        {
                                // plain AC-3 core through liba52
                                int outFlags = f.acmod | (f.lfe ? A52_LFE : 0);
                                sample_t level = 1;

                                if (DownmixN == 1) outFlags = A52_MONO;
                                else if (DownmixN == 2) outFlags = A52_DOLBY;
                                else if (DownmixN == 4) outFlags = A52_2F2R;
                                outFlags |= A52_ADJUST_LEVEL;

                                if (a52_frame(A52, fb, &outFlags, &level, 0) == 0)
                                {
                                        int oac = outFlags & A52_CHANNEL_MASK;
                                        int na;
                                        if (oac == A52_DOLBY) oac = 2;
                                        na = A52Positions(oac, (outFlags & A52_LFE) ? 1 : 0, pos);
                                        if (!DRC) a52_dynrng(A52, 0, 0);
                                        decoded = true;
                                        for (int blk = 0; blk < f.blocks; blk++)
                                        {
                                                const sample_t *s;
                                                if (a52_block(A52)) { decoded = false; break; }
                                                s = a52_samples(A52);
                                                for (int c = 0; c < na; c++)
                                                {
                                                        int idx = PosIndex[pos[c]];
                                                        if (idx < 0) continue;
                                                        for (int i = 0; i < 256; i++)
                                                                Buffer[((size_t)blk * 256 + i) * ChannelCount + idx] = s[c * 256 + i];
                                                }
                                        }
                                }
                        }
                        else if (eac3_decode_frame(CoreDec, fb, f.size, Tmp, &nch, &nb) == 0 && nb * 256 == len)
                        {
                                // E-AC-3 independent substream
                                int np = DownmixN ? DownmixPositions(DownmixN, pos) : WavPositions(f.acmod, f.lfe, pos);
                                if (np == nch)
                                {
                                        decoded = true;
                                        for (int c = 0; c < nch; c++)
                                        {
                                                int idx = PosIndex[pos[c]];
                                                if (idx < 0) continue;
                                                for (int i = 0; i < len; i++)
                                                        Buffer[(size_t)i * ChannelCount + idx] = Tmp[(size_t)i * nch + c];
                                        }
                                }
                        }
                        if (!decoded) ok = false;
                        continue;
                }

                // dependent substream: merge its channels at the positions given by its channel map
                if (UseDep && f.kind == 2 && f.strmtyp == 1 && f.chanmap && f.substreamid < 8)
                {
                        int dpos[EAC3_MAX_OUT], dn = ChanmapPositions(f.chanmap, dpos);
                        if (!DepDec[f.substreamid])
                        {
                                DepDec[f.substreamid] = eac3_create();
                                if (!DepDec[f.substreamid]) { ok = false; continue; }
                                eac3_set_options(DepDec[f.substreamid], 0, DRC);
                        }
                        if (eac3_decode_frame_ex(DepDec[f.substreamid], fb, f.size, Tmp, &nch, &nb) == 0 && nb * 256 == len)
                        {
                                for (int c = 0; c < nch && c < dn; c++)
                                {
                                        int idx = PosIndex[dpos[c]];
                                        if (idx < 0) continue;
                                        for (int i = 0; i < len; i++)
                                                Buffer[(size_t)i * ChannelCount + idx] = Tmp[(size_t)i * nch + c];
                                }
                        }
                        else
                                ok = false;
                }
        }
        return ok;
}

const VideoInfo& __stdcall m2AudioEAC3Source::GetVideoInfo() { return Info; }
PVideoFrame __stdcall m2AudioEAC3Source::GetFrame(int n, IScriptEnvironment *env) { return NULL; }
bool __stdcall m2AudioEAC3Source::GetParity(int n) { return false; }
int __stdcall m2AudioEAC3Source::SetCacheHints(int cachehints, int frame_range) { return NicCacheHints(cachehints); }

void __stdcall m2AudioEAC3Source::GetAudio(void *buf, int64_t start, int64_t count, IScriptEnvironment *env)
{
        float *Output = (float *)buf;

        if (!SampleCount || start < 0 || count < 1)
                return;
        if (start + count > SampleCount)
                count = SampleCount - start;

        while (count > 0)
        {
                // locate the access unit holding `start`
                int au;
                int64_t offset, n;

                if (CurAu >= 0 && start >= AuSample[CurAu] && start < AuSample[CurAu + 1])
                        au = CurAu;
                else
                {
                        au = (int)(std::upper_bound(AuSample.begin(), AuSample.end(), start) - AuSample.begin()) - 1;
                        if (au < 0) au = 0;
                        if (au >= (int)AuBlocks.size()) au = (int)AuBlocks.size() - 1;

                        if (au != CurAu + 1)
                        {
                                // random access: restart the decoders and prime the overlap with the previous frame
                                ResetDecoders();
                                if (au > 0)
                                        DecodeAu(au - 1);
                        }
                        DecodeAu(au);
                }

                offset = start - AuSample[au];
                n = CurLen - offset;
                if (n > count) n = count;
                memcpy(Output, Buffer + offset * ChannelCount, (size_t)(n * ChannelCount) * sizeof(float));
                Output += n * ChannelCount;
                start += n;
                count -= n;
        }
}
