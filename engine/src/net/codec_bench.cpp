// swara_codec_bench - compression ratio, per-frame encode/decode time and
// SNR for L16, G.711 mu-law and Opus on the engine's test signals.
//
//   swara_codec_bench test_audio/two_tone.wav test_audio/music_like.wav ...
//
// For each file and codec: the input is resampled to the codec's rate
// (that resampled signal is the reference), cut into 20 ms frames,
// encoded and decoded frame by frame. Opus output is compared after
// removing its encoder lookahead. Compression ratio is against 16-bit PCM
// at the source rate (44.1 kHz mono = 705.6 kbit/s). JSON lines on stdout,
// a Markdown table on stderr.
#include "audio_util.h"
#include "codec.h"
#include "latency.h"

#include <cstdio>
#include <iostream>
#include <sstream>

using namespace swara;
using namespace swara::net;

int main(int argc, char** argv)
{
    if (argc < 2) {
        std::cerr << "usage: swara_codec_bench file.wav [file.wav ...]\n";
        return 2;
    }
    const char* specs[] = {"l16", "pcmu", "opus:16000", "opus:32000", "opus:64000", "opus:128000"};
    std::fprintf(stderr,
                 "| signal | codec | rate (Hz) | bytes/frame | kbit/s | ratio vs 44.1k PCM16 | encode µs/frame (mean / p99) | decode µs/frame (mean / p99) | SNR (dB) |\n"
                 "|---|---|---:|---:|---:|---:|---:|---:|---:|\n");
    try {
        for (int f = 1; f < argc; ++f) {
            int inRate = 0;
            std::vector<float> in = loadMono(argv[f], &inRate);
            std::string name = argv[f];
            name = name.substr(name.find_last_of("/\\") + 1);
            const double srcKbps = inRate * 16.0 / 1000.0;

            for (const char* spec : specs) {
                auto codec = makeCodec(spec);
                const int rate = codec->sampleRate();
                const size_t fs = (size_t)codec->frameSamples();
                std::vector<float> ref = resample(in, inRate, rate);
                const size_t frames = ref.size() / fs;
                ref.resize(frames * fs);
                std::vector<float> out(frames * fs);

                LatencyStats enc, dec;
                uint64_t bytes = 0;
                for (size_t n = 0; n < frames; ++n) {
                    Stopwatch se;
                    std::vector<uint8_t> p = codec->encode(ref.data() + n * fs);
                    enc.record(se.elapsedMicroseconds());
                    bytes += p.size();
                    Stopwatch sd;
                    codec->decode(p.data(), p.size(), out.data() + n * fs);
                    dec.record(sd.elapsedMicroseconds());
                }
                const double dur = (double)(frames * fs) / rate;
                const double kbps = 8.0 * (double)bytes / dur / 1000.0;
                const double snr = snrDb(ref, out, (size_t)codec->algorithmicDelay(), 0);

                std::ostringstream o;
                o.setf(std::ios::fixed);
                o.precision(3);
                o << "{\"signal\":\"" << name << "\",\"codec\":\"" << codec->name()
                  << "\",\"rate\":" << rate << ",\"frames\":" << frames
                  << ",\"bytes_per_frame\":" << (double)bytes / frames << ",\"kbps\":" << kbps
                  << ",\"ratio_vs_pcm16_source\":" << srcKbps / kbps
                  << ",\"encode_us_mean\":" << enc.mean() << ",\"encode_us_p99\":" << enc.percentile(99)
                  << ",\"decode_us_mean\":" << dec.mean() << ",\"decode_us_p99\":" << dec.percentile(99)
                  << ",\"snr_db\":" << snr << ",\"lookahead_samples\":" << codec->algorithmicDelay() << "}";
                std::cout << o.str() << "\n";
                std::fprintf(stderr, "| %s | %s | %d | %.1f | %.1f | %.1f:1 | %.2f / %.2f | %.2f / %.2f | %.1f |\n",
                             name.c_str(), codec->name().c_str(), rate, (double)bytes / frames, kbps,
                             srcKbps / kbps, enc.mean(), enc.percentile(99), dec.mean(),
                             dec.percentile(99), snr);
            }
        }
    } catch (const std::exception& e) {
        std::cerr << "error: " << e.what() << "\n";
        return 1;
    }
    return 0;
}
