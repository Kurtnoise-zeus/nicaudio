// Functional test for NicAudio v3: loads the plugin into a real AviSynth+ core, evaluates a script,
// decodes it sequentially, checks random seeks against the sequential decode and (optionally)
// compares with a reference decode (raw float32 little endian, interleaved) made by another decoder.
//
//   test_nicaudio <plugin> "<AviSynth expression>" [reference.f32 [max_allowed_diff [seek_tolerance]]]
//
// Prints one line; exit code 0 = pass.
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <random>
#include <string>
#include <vector>

#include "avisynth.h"

const AVS_Linkage* AVS_linkage = nullptr;   // host side of the AviSynth+ plugin interface

int main(int argc, char** argv) {
	if (argc < 3) { std::fprintf(stderr, "usage: %s plugin expr [ref.f32 [tol]]\n", argv[0]); return 2; }
	const std::string expr = argv[2];
	const char* refPath = (argc > 3 && argv[3][0]) ? argv[3] : nullptr;
	const double tol = (argc > 4 && argv[4][0]) ? std::atof(argv[4]) : 1e-3;
	const double seekTol = argc > 5 ? std::atof(argv[5]) : 0.0;   // liba52 re-seeds its dither noise after a seek (~1e-5)

	IScriptEnvironment* env = CreateScriptEnvironment(AVISYNTH_INTERFACE_VERSION);
	if (!env) { std::fprintf(stderr, "no AviSynth+ environment\n"); return 2; }
	AVS_linkage = env->GetAVSLinkage();

	try {
		env->Invoke("LoadPlugin", AVSValue(argv[1]));
		AVSValue result = env->Invoke("Eval", AVSValue(expr.c_str()));
		if (result.IsString()) {   // string result (NicDetectFormat): argv[3] is a substring that must be present
			const std::string text = result.AsString();
			const bool ok = !refPath || text.find(refPath) != std::string::npos;
			std::printf("%s %s\n", ok ? "PASS" : "FAIL", text.c_str());
			return ok ? 0 : 1;
		}
		PClip clip = result.AsClip();
		AVSValue arg(clip);
		PClip fclip = env->Invoke("ConvertAudioToFloat", AVSValue(&arg, 1)).AsClip();
		const VideoInfo& vi = fclip->GetVideoInfo();
		const int ch = vi.AudioChannels();
		const int64_t n = vi.num_audio_samples;
		if (!vi.HasAudio() || n <= 0) { std::printf("FAIL no audio\n"); return 1; }

		// sequential decode, odd block size on purpose (exercises block boundaries)
		std::vector<float> all((size_t)(n * ch));
		const int64_t blk = 3001;
		for (int64_t p = 0; p < n; p += blk)
			fclip->GetAudio(all.data() + (size_t)(p * ch), p, std::min(blk, n - p), env);

		if (const char* dump = std::getenv("NIC_DUMP")) { std::ofstream o(dump, std::ios::binary); o.write((const char*)all.data(), (std::streamsize)(all.size() * sizeof(float))); }

		// random seeks, forward and backward, must reproduce the sequential decode exactly
		std::mt19937_64 rng(7);
		int bad = 0;
		std::vector<float> tmp((size_t)(2048 * ch));
		for (int i = 0; i < 200; ++i) {
			const int64_t cnt = 1 + (int64_t)(rng() % 2048);
			const int64_t pos = (int64_t)(rng() % (uint64_t)(n - cnt));
			fclip->GetAudio(tmp.data(), pos, cnt, env);
			double md = 0;
			for (int64_t k = 0; k < cnt * ch; ++k) md = std::max(md, (double)std::fabs(tmp[(size_t)k] - all[(size_t)(pos * ch + k)]));
			if (md > seekTol) ++bad;
		}

		double peak = 0;
		for (float v : all) peak = std::max(peak, (double)std::fabs(v));

		double maxdiff = -1, rms = -1; int64_t lag = 0, refN = 0; bool refOK = true;
		if (refPath) {
			std::ifstream f(refPath, std::ios::binary);
			std::vector<float> ref; { f.seekg(0, std::ios::end); size_t sz = (size_t)f.tellg(); f.seekg(0); ref.resize(sz / 4); f.read((char*)ref.data(), sz); }
			refN = (int64_t)(ref.size() / ch);
			// find the alignment (decoders differ in start-up delay/priming): best lag in +-3000 samples on one window
			const int64_t w = std::min<int64_t>(4096, std::min(n, refN) / 4), mid = std::min(n, refN) / 2;
			double best = 1e300;
			for (int k = 0; k <= 6000; ++k) {
				const int64_t l = (k & 1) ? (k + 1) / 2 : -(k / 2);   // 0, +1, -1, +2 ...: exact lag 0 wins on periodic signals
				if (mid + l < 0 || mid + l + w > refN || mid + w > n) continue;
				double e = 0;
				for (int64_t i = 0; i < w; ++i) for (int c = 0; c < ch; ++c) {
					const double d = all[(size_t)((mid + i) * ch + c)] - ref[(size_t)((mid + i + l) * ch + c)];
					e += d * d;
				}
				if (e < best) { best = e; lag = l; if (e == 0) break; }
			}
			double s2 = 0; int64_t cnt = 0; maxdiff = 0;
			for (int64_t i = 0; i < n; ++i) {
				const int64_t j = i + lag; if (j < 0 || j >= refN) continue;
				for (int c = 0; c < ch; ++c) {
					const double d = std::fabs((double)all[(size_t)(i * ch + c)] - ref[(size_t)(j * ch + c)]);
					maxdiff = std::max(maxdiff, d); s2 += d * d; ++cnt;
				}
			}
			rms = std::sqrt(s2 / (double)cnt);
			refOK = maxdiff <= tol;
		}
		const bool ok = (bad == 0) && refOK && peak > 0;
		std::printf("%s samples=%lld ch=%d rate=%d peak=%.4f seek_mismatch=%d", ok ? "PASS" : "FAIL",
			(long long)n, ch, vi.SamplesPerSecond(), peak, bad);
		if (refPath) std::printf(" ref_samples=%lld lag=%lld maxdiff=%.2e rms=%.2e (tol %.1e)", (long long)refN, (long long)lag, maxdiff, rms, tol);
		std::printf("\n");
		return ok ? 0 : 1;
	}
	catch (AvisynthError& e) { std::printf("FAIL AviSynth error: %s\n", e.msg); return 1; }
}
