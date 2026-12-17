// jitter_buffer.h - fixed playout-order buffer for one RTP stream.
//
// Packets are inserted in whatever order the network delivers them and
// popped strictly in sequence-number order by the playout clock:
//   - out-of-order packets are slotted by sequence number (reordering);
//   - a sequence number that has not arrived when its turn comes is a
//     loss: pop() reports it missing and the caller conceals it;
//   - a packet that arrives after its turn was played/concealed is "late"
//     and dropped; one whose turn was played is a duplicate;
//   - interarrival jitter is estimated as in RFC 3550 section 6.4.1:
//       D(i-1,i) = (R_i - R_{i-1}) - (S_i - S_{i-1})
//       J = J + (|D(i-1,i)| - J) / 16
//     with R in RTP timestamp units derived from the local arrival clock.
#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace swara::net {

struct JitterStats {
    uint64_t received = 0;    // inserted packets that were accepted
    uint64_t duplicates = 0;
    uint64_t late = 0;        // arrived after their playout slot
    uint64_t overflow = 0;    // too far ahead of the playout point
    uint64_t reordered = 0;   // arrived with a lower seq than one already seen
    uint64_t played = 0;      // popped with data
    uint64_t missing = 0;     // popped without data (loss -> concealment)
    size_t maxDepth = 0;
};

enum class InsertResult { Accepted, Duplicate, Late, Overflow };

class JitterBuffer {
public:
    JitterBuffer(size_t capacity, int clockRate);

    InsertResult insert(uint16_t seq, uint32_t rtpTimestamp, double arrivalSec,
                        const uint8_t* payload, size_t len);

    // Next frame in sequence order. Returns true and fills `payload` if it
    // arrived in time, false if it is missing. *seq receives its number.
    bool pop(std::vector<uint8_t>& payload, uint16_t* seq);

    bool hasPackets() const { return started_; }
    size_t depth() const { return depth_; }
    uint16_t nextSeq() const { return nextSeq_; }
    uint16_t highestSeq() const { return highestSeq_; }
    const JitterStats& stats() const { return stats_; }
    // Frames lost inside the stream as seen so far: missing slots up to the
    // highest sequence number received. Slots popped after the highest
    // packet (playout running past the end of the stream) are not counted,
    // since nothing shows a packet was ever sent for them (RFC 3550 counts
    // expected packets up to the highest sequence number the same way).
    uint64_t lostInStream() const;
    double jitterTimestampUnits() const { return jitter_; }
    double jitterMs() const { return jitter_ * 1000.0 / clockRate_; }

private:
    struct Slot {
        bool used = false;
        uint16_t seq = 0;
        std::vector<uint8_t> data;
    };
    enum : uint8_t { kUnknown = 0, kPlayed = 1, kMissed = 2 };

    void markPopped(uint16_t seq, uint8_t state);

    std::vector<Slot> slots_;
    std::vector<uint8_t> history_; // per-seq state of popped slots
    int clockRate_;
    bool started_ = false;
    bool popped_ = false;
    uint16_t nextSeq_ = 0;
    uint16_t highestSeq_ = 0;
    size_t depth_ = 0;
    bool haveTransit_ = false;
    double lastTransit_ = 0.0;
    double jitter_ = 0.0;
    JitterStats stats_;
};

} // namespace swara::net
