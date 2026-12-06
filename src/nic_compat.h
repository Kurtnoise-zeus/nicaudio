// nic_compat.h -- small portability layer shared by the AviSynth+ source filters (v3)
//   * 64-bit file offsets and fixed-width types on Windows (x86/x64) and POSIX (used for the Linux test build)
//   * AviSynth+ multithreading hint: these clips keep a file position and decoder state => MT_SERIALIZED
#pragma once

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cmath>

#ifdef _WIN32
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <windows.h>
#  define strnicmp _strnicmp
#else
#  include <sys/types.h>
#  define _fseeki64(f, o, w) fseeko((f), (off_t)(o), (w))
#  define _ftelli64(f)       ((int64_t)ftello(f))
#  define fscanf_s           fscanf
#  define strnicmp           strncasecmp
#  define OutputDebugString(s) ((void)(s))
#  include <strings.h>
typedef uint8_t  BYTE;
typedef uint16_t WORD;
typedef uint32_t DWORD;
#endif

#include "nic_fopen.h"   // NicFopen(): UTF-8 / Unicode file names on Windows
#include "avisynth.h"

// Answer of IClip::SetCacheHints for every NicAudio source clip.
inline int NicCacheHints(int cachehints)
{
	return (cachehints == CACHE_GET_MTMODE) ? MT_SERIALIZED : 0;
}
