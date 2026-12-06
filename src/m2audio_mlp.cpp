/*=============================================================================
        Module Name:
                        m2audio_mlp.cpp

        Abstract:
                        NicTrueHDSource / NicMLPSource: Dolby TrueHD and MLP lossless decoder for AviSynth+

        License:
            GNU General Public License (GPL)

        Notes:
                        New in NicAudio 3.0. Decodes a raw TrueHD / MLP elementary stream (.thd / .mlp / .truehd), also
                        when AC-3 core frames are interleaved with the access units (they are skipped). The decoder
                        (libmlp/mlpdec.c) is bit exact with FFmpeg. The Atmos object substream is not decoded: the
                        7.1 bed (or the 2.0 / 5.1 presentation) is output.
=============================================================================*/
#include "AudioHeader.h"
#include "audio_detect.h"
#include <algorithm>
#include <string>

AVSValue __cdecl m2AudioMLPSource::Create(AVSValue args, void *, IScriptEnvironment *env)
{
        { std::string why;
          if (NicDetectIncompatible(args[0].AsString(), "mlp", why))
                env->ThrowError("NicTrueHDSource: \"%s\" is not a TrueHD / MLP stream%s", args[0].AsString(), why.c_str()); }
        return new m2AudioMLPSource(args[0].AsString(), args[1].AsInt(0), env);
}

// size in bytes of an AC-3 frame from the 5 first header bytes, 0 when invalid
static int Ac3FrameBytes(const unsigned char *h)
{
        static const int w48[19] = { 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 384, 448, 512, 640, 768, 896, 1024, 1152, 1280 };
        static const int w44[19] = { 69, 87, 104, 121, 139, 174, 208, 243, 278, 348, 417, 487, 557, 696, 835, 975, 1114, 1253, 1393 };
        static const int w32[19] = { 96, 120, 144, 168, 192, 240, 288, 336, 384, 480, 576, 672, 768, 960, 1152, 1344, 1536, 1728, 1920 };
        int fscod = h[4] >> 6, fr = h[4] & 0x3f;
        if (h[0] != 0x0B || h[1] != 0x77 || fscod == 3 || fr > 37) return 0;
        int w = fscod == 0 ? w48[fr >> 1] : fscod == 1 ? w44[fr >> 1] + (fr & 1) : w32[fr >> 1];
        return w * 2;
}

m2AudioMLPSource::m2AudioMLPSource(const char *FileName, int Channels, IScriptEnvironment *env)
{
        Stream = NULL; Dec = NULL; Buffer = NULL;
        CurAu = -1; CurLen = 0; LastLen = 0; AuSize = 40;
        SampleCount = 0; ChannelCount = 2; Samplerate = 48000; Presentation = Channels;

        StreamName = new char[strlen(FileName) + 1];
        strcpy(StreamName, FileName);

        if (Channels != 0 && Channels != 2 && Channels != 6)
                env->ThrowError("NicTrueHDSource: invalid number of channels requested (0 = all, 2 or 6)");
        if (!(Stream = NicFopen(StreamName, "rb")))
                env->ThrowError("NicTrueHDSource: unable to open file \"%s\"", StreamName);

        memset(&Info, 0, sizeof(VideoInfo));
        Info.sample_type = SAMPLE_FLOAT;

        Dec = mlp_create();
        if (!Dec) env->ThrowError("NicTrueHDSource: out of memory");
        mlp_set_presentation(Dec, Presentation);

        ScanStream(env);
        if (AuOffset.empty())
                env->ThrowError("NicTrueHDSource: \"%s\" without a valid TrueHD / MLP major sync%s", StreamName, NicDetectHint(StreamName, "mlp").c_str());

        // first access unit: stream parameters
        {
                mlp_info_t pi;
                AuBuf.resize(AuLen[0] + 16);
                _fseeki64(Stream, AuOffset[0], SEEK_SET);
                if (fread(&AuBuf[0], 1, AuLen[0], Stream) != (size_t)AuLen[0] || mlp_parse_major_sync(&AuBuf[4], AuLen[0] - 4, &pi) < 0)
                        env->ThrowError("NicTrueHDSource: error in file \"%s\"", StreamName);
                AuSize = pi.access_unit_size;
                Samplerate = pi.sample_rate;
        }
        Pcm.resize((size_t)MLP_MAX_BLOCKSIZE * MLP_MAX_OUT_CHANNELS);
        mlp_flush(Dec);
        if (DecodeAu(0) < 0)
                env->ThrowError("NicTrueHDSource: unable to decode the first access unit of \"%s\"", StreamName);
        ChannelCount = mlp_get_info(Dec)->channels;
        if (ChannelCount < 1) env->ThrowError("NicTrueHDSource: no audio channels found in \"%s\"", StreamName);
        Buffer = new float[(size_t)MLP_MAX_BLOCKSIZE * ChannelCount];

        // length of the last access unit (a stream can end with a shortened one): decode from its last random access point
        {
                int n = (int)AuOffset.size(), m = n - 1;
                while (m > 0 && !AuMajor[m]) m--;
                mlp_flush(Dec);
                CurAu = -1;
                for (int i = m; i < n; i++)
                {
                        int r = DecodeAu(i);
                        if (i == n - 1) LastLen = r > 0 ? r : AuSize;
                }
                CurAu = -1; CurLen = 0;
                mlp_flush(Dec);
                SampleCount = (int64_t)(n - 1) * AuSize + LastLen;
        }

        Info.nchannels = ChannelCount;
        Info.audio_samples_per_second = Samplerate;
        Info.num_audio_samples = SampleCount;
}

m2AudioMLPSource::~m2AudioMLPSource()
{
        if (Stream) fclose(Stream);
        if (Dec) mlp_destroy(Dec);
        delete[] Buffer;
        delete[] StreamName;
}

// Sequential walk: records every access unit from the first major sync; AC-3 core frames are skipped.
void m2AudioMLPSource::ScanStream(IScriptEnvironment *env)
{
        unsigned char h[8];
        int64_t pos = 0;
        (void)env;

        _fseeki64(Stream, 0, SEEK_END);
        const int64_t total = _ftelli64(Stream);
        _fseeki64(Stream, 0, SEEK_SET);

        // first access unit: search the first major sync (stream cut anywhere, junk, ID3 tag...) in the first 4 MiB
        {
                const size_t lim = (size_t)std::min<int64_t>(total, 4 << 20);
                std::vector<unsigned char> head(lim + 16, 0);
                size_t got = fread(&head[0], 1, lim, Stream);
                int64_t first = -1;
                for (size_t i = 4; i + 8 <= got && first < 0; i++)
                {
                        if (head[i] != 0xF8 || head[i + 1] != 0x72 || head[i + 2] != 0x6F || (head[i + 3] != 0xBA && head[i + 3] != 0xBB)) continue;
                        size_t p0 = i - 4;
                        int len = ((head[p0] << 8 | head[p0 + 1]) & 0xfff) * 2;
                        mlp_info_t pi;
                        if (len < 32 || p0 + len > (size_t)total || mlp_parse_major_sync(&head[i], (int)(got - i), &pi) < 0) continue;
                        // the next access unit (or an AC-3 core frame, or the end) must follow
                        size_t q = p0 + len;
                        if (q + 8 <= got && !(head[q] == 0x0B && head[q + 1] == 0x77))
                        {
                                int l2 = ((head[q] << 8 | head[q + 1]) & 0xfff) * 2;
                                if (l2 < 8 || (int64_t)q + l2 > total) continue;
                        }
                        first = (int64_t)p0;
                }
                if (first < 0) return;
                pos = first;
                _fseeki64(Stream, pos, SEEK_SET);
        }

        while (pos + 8 <= total)
        {
                if (fread(h, 1, 8, Stream) != 8) break;
                if (h[0] == 0x0B && h[1] == 0x77)
                {
                        int n = Ac3FrameBytes(h);
                        if (!n || pos + n > total) break;
                        _fseeki64(Stream, pos + n, SEEK_SET);
                        pos += n;
                        continue;
                }
                int len = ((h[0] << 8 | h[1]) & 0xfff) * 2;
                bool major = h[4] == 0xF8 && h[5] == 0x72 && h[6] == 0x6F && (h[7] == 0xBA || h[7] == 0xBB);
                if (len < 8 || pos + len > total) break;
                AuOffset.push_back(pos); AuLen.push_back(len); AuMajor.push_back(major ? 1 : 0);
                pos += len;
                _fseeki64(Stream, pos, SEEK_SET);
        }
}

int m2AudioMLPSource::DecodeAu(int index)
{
        AuBuf.resize((size_t)AuLen[index] + 16);
        _fseeki64(Stream, AuOffset[index], SEEK_SET);
        if (fread(&AuBuf[0], 1, (size_t)AuLen[index], Stream) != (size_t)AuLen[index]) return -1;
        int n = mlp_decode_au(Dec, &AuBuf[0], AuLen[index], &Pcm[0], MLP_MAX_BLOCKSIZE);
        CurAu = index;
        if (!Buffer) { CurLen = n > 0 ? n : 0; return n; }       // before the output buffer exists (header probe)
        if (n <= 0)
        {
                // damaged access unit: keep the timeline with silence
                CurLen = index == (int)AuOffset.size() - 1 ? LastLen : AuSize;
                if (!CurLen) CurLen = AuSize;
                memset(Buffer, 0, (size_t)CurLen * ChannelCount * sizeof(float));
                return n;
        }
        CurLen = n;
        for (int i = 0; i < n * ChannelCount; i++) Buffer[i] = (float)Pcm[i] * (1.0f / 8388608.0f);
        return n;
}

void __stdcall m2AudioMLPSource::GetAudio(void *buf, int64_t start, int64_t count, IScriptEnvironment *env)
{
        float *Output = (float *)buf;
        (void)env;

        if (!SampleCount || start < 0 || count < 1) return;
        if (start + count > SampleCount) count = SampleCount - start;

        while (count > 0)
        {
                int au = (int)(start / AuSize);
                if (au >= (int)AuOffset.size()) au = (int)AuOffset.size() - 1;

                if (au != CurAu)
                {
                        if (au != CurAu + 1 || CurAu < 0)
                        {
                                // random access: restart from the previous major sync and discard
                                int m = au;
                                while (m > 0 && !AuMajor[m]) m--;
                                mlp_flush(Dec);
                                for (int i = m; i < au; i++) DecodeAu(i);
                        }
                        DecodeAu(au);
                }

                int64_t offset = start - (int64_t)au * AuSize;
                int64_t n = CurLen - offset;
                if (n <= 0) break;
                if (n > count) n = count;
                memcpy(Output, Buffer + offset * ChannelCount, (size_t)(n * ChannelCount) * sizeof(float));
                Output += n * ChannelCount;
                start += n;
                count -= n;
        }
        if (count > 0) memset(Output, 0, (size_t)(count * ChannelCount) * sizeof(float));
}

const VideoInfo& __stdcall m2AudioMLPSource::GetVideoInfo() { return Info; }
PVideoFrame __stdcall m2AudioMLPSource::GetFrame(int, IScriptEnvironment *) { return NULL; }
bool __stdcall m2AudioMLPSource::GetParity(int) { return false; }
int __stdcall m2AudioMLPSource::SetCacheHints(int cachehints, int) { return NicCacheHints(cachehints); }
