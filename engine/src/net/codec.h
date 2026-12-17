// codec.h - frame-based audio codecs carried over RTP.
//
// Every codec works on fixed 20 ms mono frames of float samples in
// [-1, 1] at its own clock rate:
//   L16   raw 16-bit big-endian PCM (RFC 3551), the uncompressed baseline
//   PCMU  G.711 mu-law (g711.c, written from scratch), 8 bits/sample
//   Opus  libopus, variable bitrate, 48 kHz
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

// libopus handles (opaque; defined in <opus/opus.h>)
struct OpusEncoder;
struct OpusDecoder;

namespace swara::net {

class AudioCodec {
public:
    virtual ~AudioCodec() = default;
    virtual std::string name() const = 0;
    virtual int sampleRate() const = 0;      // codec / RTP clock rate
    virtual int frameSamples() const = 0;    // samples per 20 ms frame
    virtual uint8_t payloadType() const = 0;
    // Encode exactly frameSamples() samples.
    virtual std::vector<uint8_t> encode(const float* pcm) = 0;
    // Decode one payload into frameSamples() samples. Returns false if the
    // payload is malformed (out is then zero-filled).
    virtual bool decode(const uint8_t* data, size_t len, float* out) = 0;
    // Codec-internal packet loss concealment, if the codec has one.
    virtual bool hasNativePlc() const { return false; }
    virtual void concealNative(float* out);
    // Encoder lookahead in samples: decoded output lags input by this much.
    virtual int algorithmicDelay() const { return 0; }
};

class L16Codec : public AudioCodec {
public:
    explicit L16Codec(int rate) : rate_(rate) {}
    std::string name() const override { return "L16"; }
    int sampleRate() const override { return rate_; }
    int frameSamples() const override { return rate_ / 50; }
    uint8_t payloadType() const override;
    std::vector<uint8_t> encode(const float* pcm) override;
    bool decode(const uint8_t* data, size_t len, float* out) override;
private:
    int rate_;
};

class PcmuCodec : public AudioCodec {
public:
    explicit PcmuCodec(int rate = 8000) : rate_(rate) {}
    std::string name() const override { return "PCMU"; }
    int sampleRate() const override { return rate_; }
    int frameSamples() const override { return rate_ / 50; }
    uint8_t payloadType() const override;
    std::vector<uint8_t> encode(const float* pcm) override;
    bool decode(const uint8_t* data, size_t len, float* out) override;
private:
    int rate_;
};

class OpusCodec : public AudioCodec {
public:
    // bitrate in bit/s; complexity 0..10
    explicit OpusCodec(int bitrate = 32000, int complexity = 10);
    ~OpusCodec() override;
    OpusCodec(const OpusCodec&) = delete;
    OpusCodec& operator=(const OpusCodec&) = delete;
    std::string name() const override;
    int sampleRate() const override { return 48000; }
    int frameSamples() const override { return 960; }
    uint8_t payloadType() const override;
    std::vector<uint8_t> encode(const float* pcm) override;
    bool decode(const uint8_t* data, size_t len, float* out) override;
    bool hasNativePlc() const override { return true; }
    void concealNative(float* out) override;
    int algorithmicDelay() const override { return lookahead_; }
    int bitrate() const { return bitrate_; }
private:
    ::OpusEncoder* enc_ = nullptr;
    ::OpusDecoder* dec_ = nullptr;
    int bitrate_;
    int lookahead_ = 0;
};

// "pcmu", "l16", "opus" or "opus:<bitrate>". Throws std::invalid_argument.
std::unique_ptr<AudioCodec> makeCodec(const std::string& spec);

} // namespace swara::net
