#include "codec.h"

#include <opus/opus.h>

#include <algorithm>
#include <cmath>
#include <stdexcept>

extern "C" {
#include "g711.h"
#include "rtp.h"
}

namespace swara::net {

void AudioCodec::concealNative(float* out)
{
    std::fill(out, out + frameSamples(), 0.0f);
}

// ---------------------------------------------------------------- L16
uint8_t L16Codec::payloadType() const { return RTP_PT_L16; }

std::vector<uint8_t> L16Codec::encode(const float* pcm)
{
    const int n = frameSamples();
    std::vector<uint8_t> out(2 * (size_t)n);
    for (int i = 0; i < n; ++i) {
        float v = std::isfinite(pcm[i]) ? std::clamp(pcm[i], -1.0f, 1.0f) : 0.0f;
        auto s = (int16_t)std::lrint(v * 32767.0f);
        out[2 * i] = (uint8_t)((uint16_t)s >> 8); // network byte order
        out[2 * i + 1] = (uint8_t)s;
    }
    return out;
}

bool L16Codec::decode(const uint8_t* data, size_t len, float* out)
{
    const int n = frameSamples();
    if (len != 2 * (size_t)n) {
        std::fill(out, out + n, 0.0f);
        return false;
    }
    for (int i = 0; i < n; ++i) {
        auto s = (int16_t)(uint16_t)((data[2 * i] << 8) | data[2 * i + 1]);
        out[i] = (float)s / 32768.0f;
    }
    return true;
}

// ---------------------------------------------------------------- PCMU
uint8_t PcmuCodec::payloadType() const { return RTP_PT_PCMU; }

std::vector<uint8_t> PcmuCodec::encode(const float* pcm)
{
    std::vector<uint8_t> out((size_t)frameSamples());
    g711_ulaw_encode_float(pcm, out.data(), out.size());
    return out;
}

bool PcmuCodec::decode(const uint8_t* data, size_t len, float* out)
{
    const int n = frameSamples();
    if (len != (size_t)n) {
        std::fill(out, out + n, 0.0f);
        return false;
    }
    g711_ulaw_decode_float(data, out, (size_t)n);
    return true;
}

// ---------------------------------------------------------------- Opus
OpusCodec::OpusCodec(int bitrate, int complexity) : bitrate_(bitrate)
{
    int err = 0;
    enc_ = opus_encoder_create(48000, 1, OPUS_APPLICATION_AUDIO, &err);
    if (err != OPUS_OK || !enc_)
        throw std::runtime_error(std::string("opus_encoder_create: ") + opus_strerror(err));
    dec_ = opus_decoder_create(48000, 1, &err);
    if (err != OPUS_OK || !dec_) {
        opus_encoder_destroy(enc_);
        throw std::runtime_error(std::string("opus_decoder_create: ") + opus_strerror(err));
    }
    opus_encoder_ctl(enc_, OPUS_SET_BITRATE(bitrate));
    opus_encoder_ctl(enc_, OPUS_SET_COMPLEXITY(complexity));
    opus_encoder_ctl(enc_, OPUS_GET_LOOKAHEAD(&lookahead_));
}

OpusCodec::~OpusCodec()
{
    opus_encoder_destroy(enc_);
    opus_decoder_destroy(dec_);
}

std::string OpusCodec::name() const
{
    return "Opus " + std::to_string(bitrate_ / 1000) + "k";
}

uint8_t OpusCodec::payloadType() const { return RTP_PT_OPUS; }

std::vector<uint8_t> OpusCodec::encode(const float* pcm)
{
    std::vector<uint8_t> out(1500);
    opus_int32 n = opus_encode_float(enc_, pcm, frameSamples(), out.data(), (opus_int32)out.size());
    if (n < 0)
        throw std::runtime_error(std::string("opus_encode_float: ") + opus_strerror(n));
    out.resize((size_t)n);
    return out;
}

bool OpusCodec::decode(const uint8_t* data, size_t len, float* out)
{
    int n = opus_decode_float(dec_, data, (opus_int32)len, out, frameSamples(), 0);
    if (n != frameSamples()) {
        std::fill(out, out + frameSamples(), 0.0f);
        return false;
    }
    return true;
}

void OpusCodec::concealNative(float* out)
{
    // NULL payload asks the decoder to extrapolate the missing frame.
    int n = opus_decode_float(dec_, nullptr, 0, out, frameSamples(), 0);
    if (n != frameSamples())
        std::fill(out, out + frameSamples(), 0.0f);
}

// ---------------------------------------------------------------- factory
std::unique_ptr<AudioCodec> makeCodec(const std::string& spec)
{
    if (spec == "pcmu")
        return std::make_unique<PcmuCodec>(8000);
    if (spec == "l16")
        return std::make_unique<L16Codec>(48000);
    if (spec == "opus")
        return std::make_unique<OpusCodec>(32000);
    if (spec.rfind("opus:", 0) == 0)
        return std::make_unique<OpusCodec>(std::stoi(spec.substr(5)));
    throw std::invalid_argument("unknown codec: " + spec + " (pcmu, l16, opus, opus:<bitrate>)");
}

} // namespace swara::net
