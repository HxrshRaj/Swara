// stream.h - RTP sender and receiver built on the codec, packetizer and
// jitter buffer. Both are clock-agnostic: the caller supplies times in
// seconds, so the same code runs against a simulated network (netsim)
// and real UDP sockets (rtp_send / rtp_recv).
#pragma once

#include "codec.h"
#include "jitter_buffer.h"
#include "latency.h"

#include <memory>
#include <string>
#include <vector>

extern "C" {
#include "rtp.h"
}

namespace swara::net {

class Sender {
public:
    Sender(std::unique_ptr<AudioCodec> codec, uint32_t ssrc, uint16_t firstSeq = 0,
           uint32_t firstTs = 0);
    // Encode one frame (codec().frameSamples() samples) into an RTP datagram.
    std::vector<uint8_t> packFrame(const float* pcm);
    AudioCodec& codec() { return *codec_; }
    const LatencyStats& encodeTimes() const { return encodeUs_; }
    uint64_t packets() const { return packets_; }
    uint64_t payloadBytes() const { return payloadBytes_; }
    uint64_t datagramBytes() const { return datagramBytes_; }

private:
    std::unique_ptr<AudioCodec> codec_;
    rtp_packetizer pk_;
    LatencyStats encodeUs_;
    uint64_t packets_ = 0, payloadBytes_ = 0, datagramBytes_ = 0;
};

enum class PlcMode { Fade, Pitch, Codec, Zero };
PlcMode parsePlc(const std::string& s);
const char* plcName(PlcMode m);

struct ReceiverCounters {
    uint64_t datagrams = 0;
    uint64_t parseErrors = 0;   // rtp_parse rejected the datagram
    uint64_t wrongPayloadType = 0;
    uint64_t ssrcChanges = 0;
    uint64_t decodeErrors = 0;
    uint64_t concealed = 0;     // frames produced by PLC
};

class Receiver {
public:
    Receiver(std::unique_ptr<AudioCodec> codec, double playoutDelayMs, PlcMode plc,
             size_t jbCapacity = 256);

    // A datagram arrived at time t (seconds on the receiver's clock).
    void onDatagram(const uint8_t* buf, size_t len, double t);
    // Produce every frame whose playout time is <= t (at most maxFrames in total).
    void advanceTo(double t, size_t maxFrames = (size_t)-1);
    // Produce frames until `frames` have been output (end of stream).
    void playUntil(size_t frames);

    bool started() const { return started_; }
    double playStart() const { return playStart_; }
    double firstArrival() const { return firstArrival_; }
    uint16_t firstPlayedSeq() const { return firstPlayedSeq_; }
    size_t framesOut() const { return framesOut_; }
    const std::vector<float>& output() const { return out_; }
    const JitterBuffer& jitter() const { return jb_; }
    const ReceiverCounters& counters() const { return c_; }
    const LatencyStats& decodeTimes() const { return decodeUs_; }
    AudioCodec& codec() { return *codec_; }
    double playoutDelayMs() const { return playoutMs_; }
    PlcMode plc() const { return plc_; }

    // JSON object with jitter-buffer, loss and codec stats.
    std::string statsJson() const;

private:
    void playOne();
    void conceal(float* out);
    void concealPitch(float* out);
    int findPitch() const;
    void remember(const float* frame);

    std::unique_ptr<AudioCodec> codec_;
    JitterBuffer jb_;
    double playoutMs_;
    PlcMode plc_;
    ReceiverCounters c_;
    LatencyStats decodeUs_;
    bool started_ = false;
    bool haveSsrc_ = false;
    uint32_t ssrc_ = 0;
    double firstArrival_ = 0.0, playStart_ = 0.0;
    uint16_t firstPlayedSeq_ = 0;
    size_t framesOut_ = 0;
    std::vector<float> out_;
    std::vector<float> last_;   // last good frame, for fade PLC
    int lossRun_ = 0;
    // pitch PLC: recent output, the detected period and the read position
    std::vector<float> hist_;
    std::vector<float> period_;   // last pitch period before the loss
    int pitch_ = 0;
    size_t pitchPos_ = 0;
    std::vector<uint8_t> scratch_;
};

} // namespace swara::net
