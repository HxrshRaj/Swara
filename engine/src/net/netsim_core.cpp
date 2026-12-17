#include "netsim_core.h"

#include "audio_util.h"
#include "codec.h"
#include "stream.h"

#include <algorithm>
#include <cmath>
#include <random>
#include <sstream>

namespace swara::net {

namespace {
struct Arrival {
    double t;
    uint64_t order; // send order, keeps the sort stable
    std::vector<uint8_t> dgram;
};

void jsonArray(std::ostringstream& o, const char* key, const std::vector<double>& v)
{
    o << ",\"" << key << "\":[";
    for (size_t i = 0; i < v.size(); ++i)
        o << (i ? "," : "") << v[i];
    o << "]";
}
} // namespace

SimResult simulate(const std::vector<float>& input, int inputRate, const SimConfig& cfg)
{
    Sender tx(makeCodec(cfg.codec), 0x5357u /* "SW" */, 1000, 160000);
    Receiver rx(makeCodec(cfg.codec), cfg.playoutMs, parsePlc(cfg.plc));
    const int rate = tx.codec().sampleRate();
    const int fs = tx.codec().frameSamples();
    const double frameSec = (double)fs / rate;

    std::vector<float> ref = resample(input, inputRate, rate);
    const size_t frames = (ref.size() + (size_t)fs - 1) / (size_t)fs;
    ref.resize(frames * (size_t)fs, 0.0f);

    SimResult r;
    r.codec = tx.codec().name();
    r.plc = cfg.plc;
    r.clockRate = rate;
    r.frames = frames;

    std::mt19937_64 rng(cfg.seed);
    std::uniform_real_distribution<double> u(0.0, 1.0);
    std::vector<Arrival> arrivals;
    double delaySum = 0.0;

    for (size_t n = 0; n < frames; ++n) {
        std::vector<uint8_t> d = tx.packFrame(ref.data() + n * (size_t)fs);
        r.sent++;
        const double sendT = (double)(n + 1) * frameSec; // frame fully captured
        // draw every random number every time so runs with different loss
        // rates see the same delay sequence
        const double lossDraw = u(rng), jitDraw = u(rng), reoDraw = u(rng);
        if (lossDraw * 100.0 < cfg.lossPct) {
            r.droppedByNetwork++;
            continue;
        }
        double delay = cfg.delayMs / 1000.0 + jitDraw * cfg.jitterMs / 1000.0;
        if (reoDraw * 100.0 < cfg.reorderPct) {
            delay += 1.5 * frameSec;
            r.reorderInjected++;
        }
        delaySum += delay;
        r.netDelayMaxMs = std::max(r.netDelayMaxMs, delay * 1000.0);
        arrivals.push_back({sendT + delay, n, std::move(d)});
    }
    std::stable_sort(arrivals.begin(), arrivals.end(),
                     [](const Arrival& a, const Arrival& b) { return a.t < b.t; });
    if (!arrivals.empty())
        r.netDelayMeanMs = 1000.0 * delaySum / (double)arrivals.size();

    for (const Arrival& a : arrivals) {
        // never play past the last frame of the stream
        size_t limit = (size_t)-1;
        if (rx.started()) {
            const uint16_t s0 = rx.framesOut() ? rx.firstPlayedSeq() : rx.jitter().nextSeq();
            limit = frames - std::min(frames, (size_t)(uint16_t)(s0 - 1000u));
        }
        rx.advanceTo(a.t, limit);
        rx.onDatagram(a.dgram.data(), a.dgram.size(), a.t);
        r.arrivalSec.push_back(a.t);
        r.jitterTrace.push_back(rx.jitter().jitterMs());
        r.depthTrace.push_back((double)rx.jitter().depth());
    }

    // play out to the end of the stream
    const uint16_t startSeq = rx.framesOut() ? rx.firstPlayedSeq() : rx.jitter().nextSeq();
    const size_t startFrame = (size_t)(uint16_t)(startSeq - 1000u);
    if (rx.started() && startFrame < frames)
        rx.playUntil(frames - startFrame);

    const JitterStats& js = rx.jitter().stats();
    r.received = js.received;
    r.late = js.late;
    r.lost = js.missing + (rx.started() ? startFrame : frames); // frames never played count too
    r.concealed = rx.counters().concealed;
    r.reordered = js.reordered;
    r.duplicates = js.duplicates;
    r.overflow = js.overflow;
    r.startFrame = startFrame;
    r.jitterMs = rx.jitter().jitterMs();
    if (!r.jitterTrace.empty()) {
        double sum = 0.0;
        for (double j : r.jitterTrace) sum += j;
        r.jitterMeanMs = sum / (double)r.jitterTrace.size();
    }

    // output aligned to the reference: frames before the first played one are silent
    r.output.assign(startFrame * (size_t)fs, 0.0f);
    r.output.insert(r.output.end(), rx.output().begin(), rx.output().end());

    const size_t delay = (size_t)tx.codec().algorithmicDelay();
    r.snrDb = snrDb(ref, r.output, delay, 0);
    if (rx.started())
        r.endToEndMs = 1000.0 * (rx.playStart() - (double)startFrame * frameSec) +
                       1000.0 * (double)delay / rate;

    const double dur = (double)frames * frameSec;
    r.payloadKbps = 8.0 * (double)tx.payloadBytes() / dur / 1000.0;
    r.wireKbps = 8.0 * (double)tx.datagramBytes() / dur / 1000.0;
    r.encodeUsMean = tx.encodeTimes().mean();
    r.decodeUsMean = rx.decodeTimes().mean();
    return r;
}

std::string SimResult::toJson(bool withTrace) const
{
    std::ostringstream o;
    o.setf(std::ios::fixed);
    o.precision(3);
    o << "{\"codec\":\"" << codec << "\",\"plc\":\"" << plc << "\""
      << ",\"clock_rate\":" << clockRate << ",\"frames\":" << frames << ",\"sent\":" << sent
      << ",\"dropped_by_network\":" << droppedByNetwork
      << ",\"reorder_injected\":" << reorderInjected << ",\"received\":" << received
      << ",\"late\":" << late << ",\"start_frame\":" << startFrame << ",\"lost\":" << lost << ",\"concealed\":" << concealed
      << ",\"overflow\":" << overflow << ",\"reordered\":" << reordered << ",\"duplicates\":" << duplicates
      << ",\"loss_pct\":" << (frames ? 100.0 * (double)lost / (double)frames : 0.0)
      << ",\"jitter_ms\":" << jitterMs << ",\"jitter_mean_ms\":" << jitterMeanMs << ",\"net_delay_mean_ms\":" << netDelayMeanMs
      << ",\"net_delay_max_ms\":" << netDelayMaxMs << ",\"end_to_end_ms\":" << endToEndMs
      << ",\"snr_db\":" << snrDb << ",\"payload_kbps\":" << payloadKbps
      << ",\"wire_kbps\":" << wireKbps << ",\"encode_us_mean\":" << encodeUsMean
      << ",\"decode_us_mean\":" << decodeUsMean;
    if (withTrace) {
        jsonArray(o, "arrival_s", arrivalSec);
        jsonArray(o, "jitter_trace_ms", jitterTrace);
        jsonArray(o, "depth_trace", depthTrace);
    }
    o << "}";
    return o.str();
}

} // namespace swara::net
