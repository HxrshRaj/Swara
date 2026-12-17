#include "stream.h"

#include <algorithm>
#include <cmath>
#include <sstream>
#include <stdexcept>

namespace swara::net {

// ---------------------------------------------------------------- Sender
Sender::Sender(std::unique_ptr<AudioCodec> codec, uint32_t ssrc, uint16_t firstSeq,
               uint32_t firstTs)
    : codec_(std::move(codec))
{
    rtp_packetizer_init(&pk_, codec_->payloadType(), ssrc, firstSeq, firstTs);
}

std::vector<uint8_t> Sender::packFrame(const float* pcm)
{
    Stopwatch sw;
    std::vector<uint8_t> payload = codec_->encode(pcm);
    encodeUs_.record(sw.elapsedMicroseconds());

    std::vector<uint8_t> dgram(RTP_HEADER_MIN + payload.size());
    int n = rtp_packetize(&pk_, payload.data(), payload.size(),
                          (uint32_t)codec_->frameSamples(), dgram.data(), dgram.size());
    if (n < 0)
        throw std::runtime_error("rtp_packetize failed");
    dgram.resize((size_t)n);
    packets_++;
    payloadBytes_ += payload.size();
    datagramBytes_ += dgram.size();
    return dgram;
}

// ---------------------------------------------------------------- PLC
PlcMode parsePlc(const std::string& s)
{
    if (s == "fade") return PlcMode::Fade;
    if (s == "pitch") return PlcMode::Pitch;
    if (s == "codec") return PlcMode::Codec;
    if (s == "zero") return PlcMode::Zero;
    throw std::invalid_argument("unknown PLC mode: " + s + " (fade, codec, zero)");
}

const char* plcName(PlcMode m)
{
    switch (m) {
    case PlcMode::Fade: return "fade";
    case PlcMode::Pitch: return "pitch";
    case PlcMode::Codec: return "codec";
    default: return "zero";
    }
}

// ---------------------------------------------------------------- Receiver
Receiver::Receiver(std::unique_ptr<AudioCodec> codec, double playoutDelayMs, PlcMode plc,
                   size_t jbCapacity)
    : codec_(std::move(codec)), jb_(jbCapacity, codec_->sampleRate()),
      playoutMs_(playoutDelayMs), plc_(plc),
      last_((size_t)codec_->frameSamples(), 0.0f),
      hist_(3 * (size_t)codec_->frameSamples(), 0.0f)
{
}

void Receiver::onDatagram(const uint8_t* buf, size_t len, double t)
{
    c_.datagrams++;
    rtp_header h;
    const uint8_t* payload = nullptr;
    size_t plen = 0;
    if (rtp_parse(buf, len, &h, &payload, &plen) != RTP_OK) {
        c_.parseErrors++;
        return;
    }
    if (h.payload_type != codec_->payloadType()) {
        c_.wrongPayloadType++;
        return;
    }
    if (!haveSsrc_) {
        haveSsrc_ = true;
        ssrc_ = h.ssrc;
    } else if (h.ssrc != ssrc_) {
        c_.ssrcChanges++; // a second source: ignored, one stream per receiver
        return;
    }
    if (!started_) {
        started_ = true;
        firstArrival_ = t;
        playStart_ = t + playoutMs_ / 1000.0;
    }
    jb_.insert(h.sequence, h.timestamp, t, payload, plen);
}

void Receiver::conceal(float* out)
{
    const int n = codec_->frameSamples();
    c_.concealed++;
    lossRun_++;
    if (plc_ == PlcMode::Codec && codec_->hasNativePlc()) {
        codec_->concealNative(out);
        return;
    }
    if (plc_ == PlcMode::Zero) {
        std::fill(out, out + n, 0.0f);
        return;
    }
    if (plc_ == PlcMode::Pitch) {
        concealPitch(out);
        return;
    }
    // Fade: repeat the last good frame at half the level per consecutive
    // lost frame, a ramp within each frame so there is no step, silence
    // after 5 frames (100 ms) of loss.
    if (lossRun_ > 5) {
        std::fill(out, out + n, 0.0f);
        return;
    }
    const float g0 = std::pow(0.5f, (float)(lossRun_ - 1));
    const float g1 = g0 * 0.5f;
    for (int i = 0; i < n; ++i) {
        float g = g0 + (g1 - g0) * (float)i / (float)n;
        out[i] = last_[(size_t)i] * g;
    }
}

// Pitch-synchronous waveform substitution, in the spirit of G.711
// Appendix I: estimate the pitch period of the recent output by normalized
// autocorrelation, then continue the last period periodically so the
// waveform stays in phase, attenuating after the first 10 ms of a loss
// run (-20 % per 10 ms, silent after 60 ms).
int Receiver::findPitch() const
{
    const int rate = codec_->sampleRate();
    const int n = codec_->frameSamples();
    const int minP = std::max(2, rate / 400);             // 2.5 ms (400 Hz)
    const int maxP = std::min(n, rate * 15 / 1000);       // 15 ms (~67 Hz)
    const int w = maxP;                                    // correlation window
    const float* end = hist_.data() + hist_.size();
    double best = -1.0;
    int bestP = maxP;
    for (int p = minP; p <= maxP; ++p) {
        double xy = 0, yy = 0;
        for (int i = 1; i <= w; ++i) {
            const double x = end[-i], y = end[-i - p];
            xy += x * y;
            yy += y * y;
        }
        const double c = yy > 0 ? xy / std::sqrt(yy) : 0.0;
        if (c > best) {
            best = c;
            bestP = p;
        }
    }
    return bestP;
}

void Receiver::concealPitch(float* out)
{
    const int n = codec_->frameSamples();
    const int rate = codec_->sampleRate();
    if (lossRun_ == 1) {
        pitch_ = findPitch();
        pitchPos_ = 0;
        period_.assign(hist_.end() - pitch_, hist_.end());
    }
    const size_t ten = (size_t)rate / 100; // samples in 10 ms
    const float* period = period_.data();
    for (int i = 0; i < n; ++i) {
        const size_t k = (size_t)(lossRun_ - 1) * (size_t)n + (size_t)i; // samples into the loss
        float g = 1.0f;
        if (k > ten)
            g = std::max(0.0f, 1.0f - 0.2f * (float)(k - ten) / (float)ten);
        out[i] = period[(pitchPos_ + (size_t)i) % (size_t)pitch_] * g;
    }
    pitchPos_ += (size_t)n;
}

void Receiver::remember(const float* frame)
{
    const size_t n = (size_t)codec_->frameSamples();
    std::move(hist_.begin() + (long)n, hist_.end(), hist_.begin());
    std::copy(frame, frame + n, hist_.end() - (long)n);
}

void Receiver::playOne()
{
    const int n = codec_->frameSamples();
    const size_t base = out_.size();
    out_.resize(base + (size_t)n);
    float* dst = out_.data() + base;

    uint16_t seq = 0;
    bool good = false;
    if (jb_.pop(scratch_, &seq)) {
        Stopwatch sw;
        good = codec_->decode(scratch_.data(), scratch_.size(), dst);
        decodeUs_.record(sw.elapsedMicroseconds());
        if (!good)
            c_.decodeErrors++;
    }
    if (good) {
        if (plc_ == PlcMode::Pitch && lossRun_ > 0 && pitch_ > 0) {
            // recovering from a loss: cross-fade from the continued period
            // into the real frame over 2.5 ms to avoid a click
            const int len = std::min(n, codec_->sampleRate() / 400);
            const float* period = period_.data();
            const size_t k0 = (size_t)lossRun_ * (size_t)n;
            const size_t ten = (size_t)codec_->sampleRate() / 100;
            for (int i = 0; i < len; ++i) {
                const size_t k = k0 + (size_t)i;
                const float g = k > ten ? std::max(0.0f, 1.0f - 0.2f * (float)(k - ten) / (float)ten) : 1.0f;
                const float cont = period[(pitchPos_ + (size_t)i) % (size_t)pitch_] * g;
                const float w = (float)(i + 1) / (float)(len + 1);
                dst[i] = w * dst[i] + (1.0f - w) * cont;
            }
        }
        std::copy(dst, dst + n, last_.begin());
        lossRun_ = 0;
    } else {
        conceal(dst);
    }
    remember(dst);
    if (framesOut_ == 0)
        firstPlayedSeq_ = seq;
    framesOut_++;
}

void Receiver::advanceTo(double t, size_t maxFrames)
{
    if (!started_)
        return;
    const double frameSec = (double)codec_->frameSamples() / codec_->sampleRate();
    while (framesOut_ < maxFrames && playStart_ + (double)framesOut_ * frameSec <= t + 1e-12)
        playOne();
}

void Receiver::playUntil(size_t frames)
{
    if (!started_)
        return;
    while (framesOut_ < frames)
        playOne();
}

std::string Receiver::statsJson() const
{
    const JitterStats& s = jb_.stats();
    std::ostringstream o;
    o.setf(std::ios::fixed);
    o.precision(3);
    const double expected = (double)(s.played + s.missing);
    o << "{"
      << "\"codec\":\"" << codec_->name() << "\","
      << "\"clock_rate\":" << codec_->sampleRate() << ","
      << "\"frame_ms\":" << 1000.0 * codec_->frameSamples() / codec_->sampleRate() << ","
      << "\"plc\":\"" << plcName(plc_) << "\","
      << "\"playout_delay_ms\":" << playoutMs_ << ","
      << "\"datagrams\":" << c_.datagrams << ","
      << "\"parse_errors\":" << c_.parseErrors << ","
      << "\"wrong_payload_type\":" << c_.wrongPayloadType << ","
      << "\"ssrc_changes\":" << c_.ssrcChanges << ","
      << "\"decode_errors\":" << c_.decodeErrors << ","
      << "\"received\":" << s.received << ","
      << "\"played\":" << s.played << ","
      << "\"lost\":" << jb_.lostInStream() << ","
      << "\"loss_pct\":" << (expected > 0 ? 100.0 * (double)jb_.lostInStream() / expected : 0.0) << ","
      << "\"late\":" << s.late << ","
      << "\"duplicates\":" << s.duplicates << ","
      << "\"reordered\":" << s.reordered << ","
      << "\"overflow\":" << s.overflow << ","
      << "\"concealed\":" << c_.concealed << ","
      << "\"jitter_ms\":" << jb_.jitterMs() << ","
      << "\"jitter_ts\":" << jb_.jitterTimestampUnits() << ","
      << "\"buffer_depth\":" << jb_.depth() << ","
      << "\"max_buffer_depth\":" << s.maxDepth << ","
      << "\"frames_out\":" << framesOut_ << ","
      << "\"decode_us_mean\":" << decodeUs_.mean() << ","
      << "\"decode_us_p99\":" << decodeUs_.percentile(99)
      << "}";
    return o.str();
}

} // namespace swara::net
