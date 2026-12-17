#include "jitter_buffer.h"

#include <cmath>
#include <stdexcept>

extern "C" {
#include "rtp.h"
}

namespace swara::net {

JitterBuffer::JitterBuffer(size_t capacity, int clockRate)
    : slots_(capacity), history_(65536, kUnknown), clockRate_(clockRate)
{
    if (capacity == 0 || capacity > 32768 || clockRate <= 0)
        throw std::invalid_argument("JitterBuffer: capacity must be 1..32768, clockRate > 0");
}

void JitterBuffer::markPopped(uint16_t seq, uint8_t state)
{
    history_[seq] = state;
    history_[(uint16_t)(seq + 32768u)] = kUnknown; // forget the far half
}

InsertResult JitterBuffer::insert(uint16_t seq, uint32_t rtpTimestamp, double arrivalSec,
                                  const uint8_t* payload, size_t len)
{
    // RFC 3550 interarrival jitter, over every packet in arrival order.
    const double transit = arrivalSec * clockRate_ - (double)rtpTimestamp;
    if (haveTransit_) {
        // timestamps wrap mod 2^32: take the difference in that ring
        double d = transit - lastTransit_;
        if (d > 2147483648.0) d -= 4294967296.0;
        if (d < -2147483648.0) d += 4294967296.0;
        jitter_ += (std::fabs(d) - jitter_) / 16.0;
    }
    lastTransit_ = transit;
    haveTransit_ = true;

    if (!started_) {
        started_ = true;
        nextSeq_ = seq;
        highestSeq_ = seq;
    } else if (rtp_seq_diff(seq, highestSeq_) < 0) {
        stats_.reordered++;
    } else {
        highestSeq_ = seq;
    }

    int16_t ahead = rtp_seq_diff(seq, nextSeq_);
    if (ahead < 0) {
        if (!popped_ && (size_t)(-ahead) + (size_t)rtp_seq_diff(highestSeq_, seq) < slots_.size()) {
            nextSeq_ = seq; // reordered before playout began: move the start back
            ahead = 0;
        } else if (history_[seq] == kPlayed) {
            stats_.duplicates++;
            return InsertResult::Duplicate;
        } else {
            stats_.late++;
            return InsertResult::Late;
        }
    }
    if ((size_t)ahead >= slots_.size()) {
        stats_.overflow++;
        return InsertResult::Overflow;
    }

    Slot& s = slots_[seq % slots_.size()];
    if (s.used && s.seq == seq) {
        stats_.duplicates++;
        return InsertResult::Duplicate;
    }
    s.used = true;
    s.seq = seq;
    s.data.assign(payload, payload + len);
    depth_++;
    if (depth_ > stats_.maxDepth)
        stats_.maxDepth = depth_;
    stats_.received++;
    return InsertResult::Accepted;
}

uint64_t JitterBuffer::lostInStream() const
{
    const int16_t trailing = rtp_seq_diff((uint16_t)(nextSeq_ - 1u), highestSeq_);
    const uint64_t t = (started_ && popped_ && trailing > 0) ? (uint64_t)trailing : 0;
    return stats_.missing > t ? stats_.missing - t : 0;
}

bool JitterBuffer::pop(std::vector<uint8_t>& payload, uint16_t* seq)
{
    popped_ = true;
    const uint16_t want = nextSeq_;
    nextSeq_ = (uint16_t)(nextSeq_ + 1u);
    if (seq)
        *seq = want;

    Slot& s = slots_[want % slots_.size()];
    if (s.used && s.seq == want) {
        payload.swap(s.data);
        s.data.clear();
        s.used = false;
        depth_--;
        stats_.played++;
        markPopped(want, kPlayed);
        return true;
    }
    payload.clear();
    stats_.missing++;
    markPopped(want, kMissed);
    return false;
}

} // namespace swara::net
