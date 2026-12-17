#include "audio_util.h"

#include "wav_io.h"

#include <algorithm>
#include <cstdint>
#include <cmath>
#include <limits>
#include <stdexcept>

namespace swara::net {

std::vector<float> resample(const std::vector<float>& in, int inRate, int outRate)
{
    if (inRate <= 0 || outRate <= 0)
        throw std::invalid_argument("resample: bad rate");
    if (inRate == outRate || in.empty())
        return in;

    const double ratio = (double)inRate / outRate;       // input samples per output sample
    const double fc = std::min(1.0, (double)outRate / inRate); // cutoff, relative to input Nyquist
    const int zeros = 16;
    const int half = (int)std::ceil(zeros / fc);          // taps each side
    const size_t outLen = (size_t)((uint64_t)in.size() * (uint64_t)outRate / (uint64_t)inRate);
    std::vector<float> out(outLen);

    for (size_t n = 0; n < outLen; ++n) {
        const double t = n * ratio;
        const long c = (long)std::floor(t);
        double acc = 0.0;
        for (long k = c - half + 1; k <= c + half; ++k) {
            if (k < 0 || k >= (long)in.size())
                continue;
            const double x = t - (double)k;               // distance in input samples
            const double ax = std::fabs(x);
            if (ax >= half)
                continue;
            const double arg = M_PI * fc * x;
            const double sinc = (ax < 1e-12) ? 1.0 : std::sin(arg) / arg;
            const double w = 0.5 + 0.5 * std::cos(M_PI * x / half); // Hann
            acc += in[(size_t)k] * fc * sinc * w;
        }
        out[n] = (float)acc;
    }
    return out;
}

double snrDb(const std::vector<float>& ref, const std::vector<float>& test,
             size_t delay, size_t skip)
{
    double sig = 0.0, err = 0.0;
    for (size_t i = skip; i < ref.size() && i + delay < test.size(); ++i) {
        const double r = ref[i];
        const double e = r - (double)test[i + delay];
        sig += r * r;
        err += e * e;
    }
    if (err == 0.0)
        return std::numeric_limits<double>::infinity();
    if (sig == 0.0)
        return -std::numeric_limits<double>::infinity();
    return 10.0 * std::log10(sig / err);
}

std::vector<float> loadMono(const std::string& path, int* sampleRate)
{
    WavAudio w = readWav(path);
    if (w.channels.empty())
        throw std::runtime_error("no audio channels in " + path);
    if (sampleRate)
        *sampleRate = (int)w.sampleRate;
    return w.channels[0];
}

void saveMono(const std::string& path, const std::vector<float>& x, int sampleRate)
{
    WavAudio w;
    w.sampleRate = (uint32_t)sampleRate;
    w.numChannels = 1;
    w.channels.push_back(x);
    writeWav(path, w);
}

} // namespace swara::net
