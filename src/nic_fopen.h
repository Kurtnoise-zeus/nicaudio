// nic_fopen.h -- NicFopen(): fopen() that also opens files whose names contain non-ASCII characters (Unicode paths).
//
// AviSynth+ hands string arguments to plugins as char*, either in the ANSI code page (default) or in UTF-8
// (scripts loaded as UTF-8, AviSynth+ 3.7.3 and later). On Windows plain fopen() only understands the ANSI code page, so
// UTF-8 names with accents, CJK, emoji... fail. NicFopen() therefore:
//   1. if the name contains non-ASCII bytes and is valid UTF-8 -> converts it to UTF-16 and calls _wfopen();
//   2. otherwise (pure ASCII, or an ANSI-code-page name that is not valid UTF-8) -> plain fopen() as before.
// On other platforms (Linux test build) it is just fopen(), which is already byte transparent.
// Standalone header: no AviSynth dependency (also used by the nicdetect command line tool).
#pragma once

#include <cstdio>

#ifdef _WIN32
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <windows.h>
#  include <vector>
#endif

inline FILE* NicFopen(const char* name, const char* mode)
{
#ifdef _WIN32
	if (name && mode) {
		bool nonAscii = false;
		for (const unsigned char* p = (const unsigned char*)name; *p; ++p)
			if (*p & 0x80) { nonAscii = true; break; }
		if (nonAscii) {
			// MB_ERR_INVALID_CHARS: fails when the bytes are not valid UTF-8 (then the name is ANSI -> fall through)
			const int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, name, -1, NULL, 0);
			if (n > 0) {
				std::vector<wchar_t> wname((size_t)n);
				if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, name, -1, wname.data(), n) > 0) {
					wchar_t wmode[16] = { 0 };
					for (int i = 0; i < 15 && mode[i]; ++i) wmode[i] = (wchar_t)(unsigned char)mode[i];   // mode is ASCII ("rb", "r", "w")
					FILE* f = _wfopen(wname.data(), wmode);
					if (f) return f;
				}
			}
		}
	}
#endif
	return fopen(name, mode);
}
