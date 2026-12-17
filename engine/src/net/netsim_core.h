// netsim_core.h - in-process network impairment simulation.
//
// Frames are encoded and packetized every 20 ms of virtual time, pass
// through a simulated network that drops, delays and reorders them, and
// are fed to a Receiver at their arrival times. Because the clock is
// virtual the run is deterministic for a given seed and finishes in a
// fraction of the audio's duration.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace swara::net {

struct SimConfig {
    std::string codec = "pcmu";   // pcmu, l16, opus, opus:<bitrate>
    double lossPct = 0.0;         // independent (Bernoulli) loss
    double delayMs = 20.0;        // fixed one-way delay
    double jitterMs = 10.0;       // extra delay, uniform in [0, jitterMs)
    double reorderPct = 0.0;      // packets held back 1.5 frames (overtaken)
    double playoutMs = 60.0;      // jitter-buffer playout delay
    std::string plc = "pitch";    // pitch, fade, codec, zero
    uint64_t seed = 1;
};

struct SimResult {
    std::string codec, plc;
    int clockRate = 0;
    uint64_t frames = 0, sent = 0, droppedByNetwork = 0, reorderInjected = 0;
    uint64_t received = 0, late = 0, lost = 0, concealed = 0, reordered = 0, duplicates = 0;
    uint64_t overflow = 0, startFrame = 0; // startFrame: frames before the first one played
    double jitterMs = 0.0;             // RFC 3550 estimate at end of run
    double jitterMeanMs = 0.0;         // mean of the estimate over the run
    double netDelayMeanMs = 0.0, netDelayMaxMs = 0.0;
    double endToEndMs = 0.0;           // capture of a sample -> its playout
    double snrDb = 0.0;                // decoded output vs. codec-rate reference
    double payloadKbps = 0.0, wireKbps = 0.0; // RTP payload / RTP datagram rate
    double encodeUsMean = 0.0, decodeUsMean = 0.0;
    // per received packet, in arrival order (for plots)
    std::vector<double> arrivalSec, jitterTrace, depthTrace;
    std::vector<float> output;         // decoded audio at clockRate, aligned to the reference
    std::string toJson(bool withTrace) const;
};

// `input` is mono audio at `inputRate`; it is resampled to the codec rate.
SimResult simulate(const std::vector<float>& input, int inputRate, const SimConfig& cfg);

} // namespace swara::net
