// nicdetect: command line front end of the elementary stream format detector (src/audio_detect.cpp).
//   nicdetect file...      prints one "file: key=value;..." line per file (exit code 1 if one is not recognised)
#include <cstdio>
#include "audio_detect.h"

int main(int argc, char** argv) {
    if (argc < 2) { std::fprintf(stderr, "usage: %s stream...\n", argv[0]); return 2; }
    int rc = 0;
    for (int i = 1; i < argc; i++) {
        NicFormatInfo f;
        if (NicDetectFile(argv[i], f)) std::printf("%s: %s\n", argv[i], NicFormatToString(f).c_str());
        else { std::printf("%s: codec=unknown\n", argv[i]); rc = 1; }
    }
    return rc;
}
