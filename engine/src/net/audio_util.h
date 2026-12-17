// audio_util.h - resampling and quality metrics for the net module.
#pragma once

#include <cstddef>
#include <string>
#include <vector>

namespace swara::net {

// Band-limited resampling with a Hann-windowed sinc kernel (16 zero
// crossings each side at the narrower of the two Nyquist limits).
std::vector<float> resample(const std::vector<float>& in, int inRate, int outRate);

// SNR in dB of `test` against `ref`, comparing ref[i] with test[i + delay]
// for i in [skip, n). Returns +inf for identical signals.
double snrDb(const std::vector<float>& ref, const std::vector<float>& test,
             size_t delay = 0, size_t skip = 0);

// Load channel 0 of a WAV file (uses the engine's wav_io).
std::vector<float> loadMono(const std::string& path, int* sampleRate);

void saveMono(const std::string& path, const std::vector<float>& x, int sampleRate);

} // namespace swara::net
