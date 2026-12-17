// swara_rtp_send - stream a WAV file as RTP over UDP, paced in real time.
//
//   swara_rtp_send --input in.wav [--codec pcmu|l16|opus[:bps]]
//                  [--host 127.0.0.1] [--port 5004] [--first-seq 1000]
//                  [--loss PCT] [--jitter-ms MS] [--reorder PCT] [--seed N]
//
// One 20 ms frame is sent every 20 ms (CLOCK_MONOTONIC, absolute sleeps so
// pacing does not drift). Optional sender-side impairment drops packets or
// holds them back before sendto(), so loss/jitter/reordering can be
// exercised on loopback without root or tc netem. Prints a JSON summary.
#include "audio_util.h"
#include "cli.h"
#include "stream.h"

#include <arpa/inet.h>
#include <netdb.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>
#include <iostream>
#include <random>
#include <vector>

using namespace swara::net;

namespace {
double nowSec()
{
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + ts.tv_nsec / 1e9;
}

void sleepUntil(double t)
{
    timespec ts;
    ts.tv_sec = (time_t)t;
    ts.tv_nsec = (long)((t - (double)ts.tv_sec) * 1e9);
    while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, nullptr) == EINTR) {
    }
}

struct Pending {
    double due;
    std::vector<uint8_t> d;
};
} // namespace

int main(int argc, char** argv)
{
    try {
        Cli cli(argc, argv);
        if (!cli.has("input")) {
            std::cerr << "usage: swara_rtp_send --input in.wav [--codec pcmu|l16|opus[:bps]] [--host H] [--port P]\n"
                         "       [--first-seq N] [--loss PCT] [--jitter-ms MS] [--reorder PCT] [--seed N]\n";
            return 2;
        }
        const std::string host = cli.str("host", "127.0.0.1");
        const std::string port = cli.str("port", "5004");
        const double lossPct = cli.num("loss", 0), jitterMs = cli.num("jitter-ms", 0);
        const double reorderPct = cli.num("reorder", 0);

        addrinfo hints{}, *res = nullptr;
        hints.ai_family = AF_UNSPEC;
        hints.ai_socktype = SOCK_DGRAM;
        int gai = getaddrinfo(host.c_str(), port.c_str(), &hints, &res);
        if (gai != 0) {
            std::cerr << "getaddrinfo: " << gai_strerror(gai) << "\n";
            return 1;
        }
        int fd = socket(res->ai_family, res->ai_socktype, res->ai_protocol);
        if (fd < 0 || connect(fd, res->ai_addr, res->ai_addrlen) != 0) {
            std::cerr << "socket/connect: " << std::strerror(errno) << "\n";
            return 1;
        }
        freeaddrinfo(res);

        int inRate = 0;
        std::vector<float> in = loadMono(cli.str("input"), &inRate);
        Sender tx(makeCodec(cli.str("codec", "pcmu")), 0x53574152u /* "SWAR" */,
                  (uint16_t)cli.num("first-seq", 1000), 0);
        const int rate = tx.codec().sampleRate();
        const size_t fs = (size_t)tx.codec().frameSamples();
        std::vector<float> pcm = resample(in, inRate, rate);
        const size_t frames = (pcm.size() + fs - 1) / fs;
        pcm.resize(frames * fs, 0.0f);
        const double frameSec = (double)fs / rate;

        std::mt19937_64 rng((uint64_t)cli.num("seed", 1));
        std::uniform_real_distribution<double> u(0.0, 1.0);
        std::vector<Pending> pending;
        uint64_t sent = 0, dropped = 0, reordered = 0, sendErrors = 0;
        std::vector<size_t> droppedIdx;
        long firstKept = -1, lastKept = -1;

        auto flushDue = [&](double t) {
            for (size_t i = 0; i < pending.size();) {
                if (pending[i].due <= t) {
                    if (send(fd, pending[i].d.data(), pending[i].d.size(), 0) < 0)
                        sendErrors++;
                    else
                        sent++;
                    pending.erase(pending.begin() + (long)i);
                } else {
                    ++i;
                }
            }
        };

        const double start = nowSec();
        for (size_t n = 0; n < frames; ++n) {
            const double captureDone = start + (double)(n + 1) * frameSec;
            // send anything held back that falls due before this frame is ready
            for (;;) {
                double next = captureDone;
                for (auto& p : pending) next = std::min(next, p.due);
                sleepUntil(next);
                flushDue(next);
                if (next >= captureDone) break;
            }
            std::vector<uint8_t> d = tx.packFrame(pcm.data() + n * fs);
            const double lossDraw = u(rng), jitDraw = u(rng), reoDraw = u(rng);
            if (lossDraw * 100.0 < lossPct) {
                dropped++;
                droppedIdx.push_back(n);
                continue;
            }
            if (firstKept < 0) firstKept = (long)n;
            lastKept = (long)n;
            double hold = jitDraw * jitterMs / 1000.0;
            if (reoDraw * 100.0 < reorderPct) {
                hold += 1.5 * frameSec;
                reordered++;
            }
            pending.push_back({captureDone + hold, std::move(d)});
            flushDue(nowSec());
        }
        while (!pending.empty()) {
            double next = pending.front().due;
            for (auto& p : pending) next = std::min(next, p.due);
            sleepUntil(next);
            flushDue(next);
        }
        const double elapsed = nowSec() - start;
        // a receiver can only detect gaps between packets it saw (no RTCP here)
        uint64_t interior = 0;
        for (size_t i : droppedIdx)
            interior += ((long)i > firstKept && (long)i < lastKept) ? 1 : 0;
        close(fd);

        std::cout.setf(std::ios::fixed);
        std::cout.precision(3);
        std::cout << "{\"codec\":\"" << tx.codec().name() << "\",\"frames\":" << frames
                  << ",\"sent\":" << sent << ",\"dropped\":" << dropped << ",\"dropped_detectable\":" << interior
                  << ",\"reordered_injected\":" << reordered << ",\"send_errors\":" << sendErrors
                  << ",\"payload_bytes\":" << tx.payloadBytes()
                  << ",\"datagram_bytes\":" << tx.datagramBytes()
                  << ",\"encode_us_mean\":" << tx.encodeTimes().mean()
                  << ",\"elapsed_s\":" << elapsed << ",\"audio_s\":" << frames * frameSec << "}\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "error: " << e.what() << "\n";
        return 1;
    }
}
