#pragma once

#include "nic_compat.h"
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

#include "avisynth.h"

/*-----------------------------------------------------------------------------
        m2AudioAC3Source: Input filter class
-----------------------------------------------------------------------------*/
extern "C"
{
#include "liba52/a52.h"
#include "liba52/a52_internal.h"
//#include "mm_accel.h"
}

class m2AudioAC3Source : public IClip
{
public:
        static AVSValue __cdecl Create(AVSValue args, void *, IScriptEnvironment *env);

        // Initialization
        m2AudioAC3Source(const char *FileName, int Downmix, int DRC, IScriptEnvironment *env);
        ~m2AudioAC3Source();

        // IClip interface
        const VideoInfo& __stdcall GetVideoInfo();
        PVideoFrame __stdcall GetFrame(int n, IScriptEnvironment *env);
        bool __stdcall GetParity(int n);
        void __stdcall GetAudio(void *buf, int64_t start, int64_t count, IScriptEnvironment *env);
        int __stdcall SetCacheHints(int cachehints, int frame_range);

private:
        // General information
        VideoInfo Info;                         // required by AviSynth

        // Stream
        FILE    *Stream;                        // stream handle
        char    *StreamName;                    // name of the stream
        int64_t  StreamOffset;                  // offset to start of the audio data
        int64_t  StreamLength;                  // total length of the stream

        // Audio information
        int     ChannelCount;                   // number of channels
        int64_t SampleCount;                    // number of samples per channel in the stream
        int     FrameCount;                     // number of entire frames in the stream
        int     Flags, Samplerate, Bitrate;     // bit stream information
        bool    LFE;                            // is the LFE channel present?
        int     DecFlags;                       // flags used for decoding
        float   Level;                          // level of output samples
        int     Accel;                          // decoder acceleration
        int     _drc;                           // DRC

        // Buffers
        a52_state_t   *State;                   // decoder state structure
        unsigned char *Frame;                   // raw buffer
        int FrameIndex, FrameLength;            // index and length of the current frame

        float   *Buffer;                        // samples from the current frame in interleaved order (framebuffer)
        int      BufferSize;                    // size of the framebuffer
        int64_t  BufferStart, BufferEnd;        // sample range of the framebuffer

        int      map[8];                        // remap channels

        // Operations
        int Synchronize(int& Length, int& Flags, int& Samplerate, int& Bitrate);
        bool ReadFrame();
        bool DecodeFrame();
        void EmptyFrame();
};

/*-----------------------------------------------------------------------------
        m2AudioDTSSource: Input filter class
-----------------------------------------------------------------------------*/
extern "C"
{
#include "libdts/dts.h"
#include "libdts/dts_internal.h"
//#include "mm_accel.h"
}

class m2AudioDTSSource : public IClip
{
public:
        static AVSValue __cdecl Create(AVSValue args, void *, IScriptEnvironment *env);

        // Initialization
        m2AudioDTSSource(const char *FileName, int Downmix, int DRC, IScriptEnvironment *env);
        ~m2AudioDTSSource();

        // IClip interface
        const VideoInfo& __stdcall GetVideoInfo();
        PVideoFrame __stdcall GetFrame(int n, IScriptEnvironment *env);
        bool __stdcall GetParity(int n);
        void __stdcall GetAudio(void *buf, int64_t start, int64_t count, IScriptEnvironment *env);
        int __stdcall SetCacheHints(int cachehints, int frame_range);

private:
        // General information
        VideoInfo Info;                         // required by AviSynth

        // Stream
        FILE    *Stream;                        // stream handle
        char    *StreamName;                    // name of the stream
        int64_t  StreamOffset;                  // offset to start of the audio data
        int64_t  StreamLength;                  // total length of the stream

        // Audio information
        int     ChannelCount;                   // number of channels
        int64_t SampleCount;                    // number of samples per channel in the stream
        int     FrameCount;                     // number of entire frames in the stream
        int     BlocksPerFrame;                 // number of blocks in a frame
        int     SamplesPerFrame;                // number of samples per channel in a frame
        int     Flags, Samplerate, Bitrate;     // bit stream information
        bool    LFE;                            // is the LFE channel present?
        int     DecFlags;                       // flags used for decoding
        float   Level;                          // level of output samples
        int     Accel;                          // decoder acceleration
        int     _drc;                           // DRC

        // Buffers
        dts_state_t   *State;                   // decoder state structure
        unsigned char *Frame;                   // raw buffer
        int FrameIndex, FrameLength;            // index and length of the current frame
        int FrameExt;                           // Extension of frame (padd, HR, ...)

        float   *Buffer;                        // samples from the current frame in interleaved order (framebuffer)
        int      BufferSize;                    // size of the framebuffer
        int64_t  BufferStart, BufferEnd;        // sample range of the framebuffer

        int      map[8];                        // remap channels

        // Operations
        int  Synchronize(int& Length, int& Flags, int& Samplerate, int& Bitrate);
        int  ReadFrame();
        bool DecodeFrame();
        void EmptyFrame();
};

/*-----------------------------------------------------------------------------
        m2AudioLPCMSource: Input filter class
-----------------------------------------------------------------------------*/

class m2AudioLPCMSource : public IClip
{
public:
        static AVSValue __cdecl Create(AVSValue args, void *, IScriptEnvironment *env);

        // Initialization
        m2AudioLPCMSource(const char *FileName, int SampleRate, int SampleBits, int Channels, IScriptEnvironment *env);
        ~m2AudioLPCMSource();

        // IClip interface
        const VideoInfo& __stdcall GetVideoInfo();
        PVideoFrame __stdcall GetFrame(int n, IScriptEnvironment *env);
        bool __stdcall GetParity(int n);
        void __stdcall GetAudio(void *buf, int64_t start, int64_t count, IScriptEnvironment *env);
        int __stdcall SetCacheHints(int cachehints, int frame_range);

private:
        // General information
        VideoInfo Info;                                 // required by AviSynth

        // Stream
        FILE  *Stream;                                  // stream handle
        char   *StreamName;                             // name of the stream
        int64_t StreamLength;                           // total length of the stream

        // Audio information
        int     Quant, InQuant;                         // sample quantization (number of bits per sample)
        int     ChannelCount;                           // number of channels
        int64_t SampleCount;                            // number of samples per channel in the stream
        int     SamplesPerFrame;                        // number of samples per channel in a frame
        int     InBlock;                                // ChannelCount * InQuant / 8 (input bytes per sample)
        int     OutBlock;                               // ChannelCount * Quant / 8 (output bytes per sample)

        // Buffers
        unsigned char *Frame;                           // raw buffer
        int            FrameIndex, FrameLength;         // index and length of the current frame

        unsigned char *Buffer;                          // processed samples from the current frame (pointer to the real framebuffer)
        int64_t        BufferStart, BufferEnd;          // sample range of the framebuffer

        bool           bIsBluRay;                       // other lpcm order
        int            map[8];                          // remap channels

        // Operations
        bool ReadFrame();
};

/*-----------------------------------------------------------------------------
        m2RaWavSource: Input filter class
-----------------------------------------------------------------------------*/

class m2RaWavSource : public IClip
{
public:
        static AVSValue __cdecl Create(AVSValue args, void *, IScriptEnvironment *env);

        // Initialization
        m2RaWavSource(const char *FileName, int SampleRate, int SampleBits, int Channels, IScriptEnvironment *env);
        ~m2RaWavSource();

        // IClip interface
        const VideoInfo& __stdcall GetVideoInfo();
        PVideoFrame __stdcall GetFrame(int n, IScriptEnvironment *env);
        bool __stdcall GetParity(int n);
        void __stdcall GetAudio(void *buf, int64_t start, int64_t count, IScriptEnvironment *env);
        int __stdcall SetCacheHints(int cachehints, int frame_range);

private:
        // General information
        VideoInfo Info;                                // required by AviSynth

        // Stream
        FILE    *Stream;                               //@ stream handle
        char    *StreamName;                           // name of the stream
        int64_t StreamLength;                          // total length of the stream

        // Audio information
        int64_t BlockAlign;                            // number of channels x number of bytes per sample
        int64_t SampleCount;                           // number of samples per channel in the stream
        int64_t HeaderSize;                            //@ number of bytes of audio header
        int     SampleBytes;                           // v3: bytes per sample of one channel
        bool    SwapBytes;                             // v3: sample data is big endian
        bool    Signed8;                               // v3: 8-bit data is signed
};

/*-----------------------------------------------------------------------------
        m2AudioEAC3Source: E-AC-3 (Dolby Digital Plus) input filter class  [NicAudio 3.0]
-----------------------------------------------------------------------------*/
#include <vector>

struct eac3_dec_s;

class m2AudioEAC3Source : public IClip
{
public:
        static AVSValue __cdecl Create(AVSValue args, void *, IScriptEnvironment *env);

        // Returns true when the file holds E-AC-3 (Dolby Digital Plus): a first E-AC-3 frame (bsid 11..16),
        // or an AC-3 core followed by a dependent E-AC-3 substream (DD+ 7.1 layout).
        static bool IsEAC3File(const char *FileName);

        // Initialization
        m2AudioEAC3Source(const char *FileName, int Downmix, int DRC, IScriptEnvironment *env);
        ~m2AudioEAC3Source();

        // IClip interface
        const VideoInfo& __stdcall GetVideoInfo();
        PVideoFrame __stdcall GetFrame(int n, IScriptEnvironment *env);
        bool __stdcall GetParity(int n);
        void __stdcall GetAudio(void *buf, int64_t start, int64_t count, IScriptEnvironment *env);
        int __stdcall SetCacheHints(int cachehints, int frame_range);

private:
        VideoInfo Info;                         // required by AviSynth

        FILE    *Stream;
        char    *StreamName;
        int64_t  StreamLength;

        int      ChannelCount;                  // output channels
        int      Samplerate;
        int      Downmix, DRC;
        int64_t  SampleCount;
        int      CoreAcmod, CoreLfe;            // layout of the independent substream (first access unit)
        bool     CoreIsAc3;                     // the independent substream is a plain AC-3 core (DD+ 7.1)
        bool     UseDep;                        // dependent substreams are decoded and merged
        int      DownmixN;                      // effective downmix of the core: 0, 1, 2 or 4
        int      PosIndex[40];                  // channel position -> output index (-1: not output)

        // access units (independent frame of substream 0 + its dependent frames)
        std::vector<int64_t> AuOffset;          // file offset of every access unit
        std::vector<int64_t> AuLen;             // size in bytes of every access unit
        std::vector<int64_t> AuSample;          // first sample of every access unit (+1 entry: total)
        std::vector<int>     AuBlocks;          // audio blocks of every access unit

        eac3_dec_s    *CoreDec;                 // independent E-AC-3 substream 0
        eac3_dec_s    *DepDec[8];               // dependent substreams (one decoder per substream id)
        a52_state_t   *A52;                     // plain AC-3 core
        std::vector<unsigned char> AuBuf;       // raw bytes of the current access unit
        float         *Buffer;                  // decoded access unit, interleaved
        float         *Tmp;                     // one decoded frame
        int            CurAu;                   // index of the decoded access unit (-1: none)
        int            CurLen;                  // samples in Buffer

        void  ScanStream(IScriptEnvironment *env);
        bool  DecodeAu(int index);
        void  ResetDecoders();
};


/*------------------------------------------------------------------------------
        m2AudioMLPSource: Dolby TrueHD / MLP lossless decoder class  [NicAudio 3.0]
------------------------------------------------------------------------------*/
extern "C" {
#include "libmlp/mlpdec.h"
}

class m2AudioMLPSource : public IClip
{
public:
        static AVSValue __cdecl Create(AVSValue args, void *, IScriptEnvironment *env);

        m2AudioMLPSource(const char *FileName, int Channels, IScriptEnvironment *env);
        ~m2AudioMLPSource();

        const VideoInfo& __stdcall GetVideoInfo();
        PVideoFrame __stdcall GetFrame(int n, IScriptEnvironment *env);
        bool __stdcall GetParity(int n);
        void __stdcall GetAudio(void *buf, int64_t start, int64_t count, IScriptEnvironment *env);
        int __stdcall SetCacheHints(int cachehints, int frame_range);

private:
        VideoInfo Info;
        FILE    *Stream;
        char    *StreamName;
        int      ChannelCount, Samplerate, Presentation;
        int64_t  SampleCount;
        int      AuSize;                        // nominal samples per access unit

        std::vector<int64_t> AuOffset;          // file offset of every access unit (first one holds a major sync)
        std::vector<int>     AuLen;             // size in bytes
        std::vector<char>    AuMajor;           // access unit starts with a major sync (random access point)
        int      LastLen;                       // samples of the last access unit

        mlp_dec_t *Dec;
        std::vector<unsigned char> AuBuf;
        std::vector<int32_t> Pcm;
        float   *Buffer;                        // current decoded access unit, interleaved
        int      CurAu, CurLen;

        void  ScanStream(IScriptEnvironment *env);
        int   DecodeAu(int index);              // returns samples, -1 on error
};
