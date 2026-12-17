// swara_rtp_recv - receive an RTP/UDP stream into a jitter buffer and play
// it out in real time, with a TCP control channel.
//
//   swara_rtp_recv [--port 5004] [--ctl-port 5005] [--codec pcmu|l16|opus]
//                  [--playout-ms 60] [--plc pitch|fade|codec|zero]
//                  [--output out.wav] [--ref in.wav --first-seq 1000]
//                  [--wait-start] [--idle-exit SEC]
//
// Control protocol (TCP, one command per line, one JSON line back):
//   START   reset statistics and start accepting media
//   STOP    stop, drain the jitter buffer, write --output, return final stats
//   STATS   current jitter / loss / codec statistics
//   QUIT    STOP and exit
//
// Media is UDP because a late audio frame is worthless: retransmitting it
// (as TCP would) only delays every frame behind it. Control is TCP because
// a lost or reordered "STOP" must never happen and the traffic is tiny.
#include "audio_util.h"
#include "cli.h"
#include "stream.h"

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include <cerrno>
#include <cmath>
#include <cstring>
#include <iostream>
#include <map>
#include <memory>
#include <sstream>

using namespace swara::net;

namespace {
double nowSec()
{
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + ts.tv_nsec / 1e9;
}

int bindSocket(int type, int port)
{
    int fd = socket(AF_INET, type, 0);
    if (fd < 0)
        return -1;
    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons((uint16_t)port);
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(fd, (sockaddr*)&a, sizeof(a)) != 0) {
        close(fd);
        return -1;
    }
    if (type == SOCK_STREAM && listen(fd, 4) != 0) {
        close(fd);
        return -1;
    }
    return fd;
}

struct State {
    Cli* cli;
    std::unique_ptr<Receiver> rx;
    bool running = false;
    double lastPacket = 0.0;
    std::string finalStats;
};

std::unique_ptr<Receiver> newReceiver(const Cli& cli)
{
    return std::make_unique<Receiver>(makeCodec(cli.str("codec", "pcmu")), cli.num("playout-ms", 60),
                                      parsePlc(cli.str("plc", "pitch")));
}

std::string withSnr(State& s)
{
    std::string j = s.rx->statsJson();
    if (!s.cli->has("ref") || !s.rx->started())
        return j;
    int inRate = 0;
    std::vector<float> src = loadMono(s.cli->str("ref"), &inRate); // sets inRate first
    std::vector<float> ref = resample(src, inRate, s.rx->codec().sampleRate());
    const size_t fs = (size_t)s.rx->codec().frameSamples();
    const uint16_t first = (uint16_t)s.cli->num("first-seq", 1000);
    const size_t offset = (size_t)(uint16_t)(s.rx->firstPlayedSeq() - first) * fs;
    std::vector<float> aligned(offset, 0.0f);
    aligned.insert(aligned.end(), s.rx->output().begin(), s.rx->output().end());
    double snr = snrDb(ref, aligned, (size_t)s.rx->codec().algorithmicDelay(), 0);
    std::ostringstream o;
    o.setf(std::ios::fixed);
    o.precision(3);
    o << ",\"snr_db\":" << (std::isfinite(snr) ? snr : 999.0) << "}";
    j.pop_back();
    return j + o.str();
}

std::string stop(State& s)
{
    if (!s.running)
        return s.finalStats.empty() ? s.rx->statsJson() : s.finalStats;
    s.running = false;
    Receiver& rx = *s.rx;
    if (rx.started()) {
        // drain: play every frame up to the highest sequence number seen
        size_t total = (size_t)(uint16_t)(rx.jitter().highestSeq() -
                                          (rx.framesOut() ? rx.firstPlayedSeq() : rx.jitter().nextSeq())) + 1;
        rx.playUntil(total);
    }
    if (s.cli->has("output") && rx.started())
        saveMono(s.cli->str("output"), rx.output(), rx.codec().sampleRate());
    s.finalStats = withSnr(s);
    return s.finalStats;
}

std::string handle(State& s, const std::string& cmd, bool* quit)
{
    if (cmd == "START") {
        s.rx = newReceiver(*s.cli);
        s.running = true;
        s.finalStats.clear();
        return "{\"ok\":true,\"state\":\"running\"}";
    }
    if (cmd == "STOP")
        return stop(s);
    if (cmd == "STATS")
        return s.running ? s.rx->statsJson() : stop(s);
    if (cmd == "QUIT") {
        *quit = true;
        return stop(s);
    }
    return "{\"ok\":false,\"error\":\"unknown command\"}";
}
} // namespace

int main(int argc, char** argv)
{
    try {
        Cli cli(argc, argv);
        const int port = (int)cli.num("port", 5004), ctlPort = (int)cli.num("ctl-port", 5005);
        const double idleExit = cli.num("idle-exit", 0);

        int udp = bindSocket(SOCK_DGRAM, port);
        int tcp = bindSocket(SOCK_STREAM, ctlPort);
        if (udp < 0 || tcp < 0) {
            std::cerr << "bind: " << std::strerror(errno) << "\n";
            return 1;
        }
        int rcvbuf = 1 << 20;
        setsockopt(udp, SOL_SOCKET, SO_RCVBUF, &rcvbuf, sizeof(rcvbuf));

        State s;
        s.cli = &cli;
        s.rx = newReceiver(cli);
        s.running = !cli.has("wait-start");
        std::cerr << "swara_rtp_recv: media udp/" << port << ", control tcp/" << ctlPort
                  << (s.running ? " (running)" : " (waiting for START)") << "\n";

        std::map<int, std::string> clients; // fd -> partial line
        bool quit = false;
        std::vector<uint8_t> buf(65536);

        while (!quit) {
            std::vector<pollfd> pfds = {{udp, POLLIN, 0}, {tcp, POLLIN, 0}};
            for (auto& [fd, _] : clients)
                pfds.push_back({fd, POLLIN, 0});
            poll(pfds.data(), pfds.size(), 2); // 2 ms playout granularity

            const double t = nowSec();
            if (pfds[0].revents & POLLIN) {
                for (;;) {
                    ssize_t n = recv(udp, buf.data(), buf.size(), MSG_DONTWAIT);
                    if (n < 0)
                        break;
                    if (s.running) {
                        s.rx->advanceTo(t);
                        s.rx->onDatagram(buf.data(), (size_t)n, t);
                        s.lastPacket = t;
                    }
                }
            }
            if (s.running)
                s.rx->advanceTo(t);
            if (s.running && idleExit > 0 && s.rx->started() && t - s.lastPacket > idleExit) {
                std::cout << stop(s) << "\n";
                quit = true;
            }

            if (pfds[1].revents & POLLIN) {
                int c = accept(tcp, nullptr, nullptr);
                if (c >= 0)
                    clients[c] = "";
            }
            for (size_t i = 2; i < pfds.size(); ++i) {
                if (!(pfds[i].revents & (POLLIN | POLLHUP)))
                    continue;
                int fd = pfds[i].fd;
                char tmp[512];
                ssize_t n = recv(fd, tmp, sizeof(tmp), 0);
                if (n <= 0) {
                    close(fd);
                    clients.erase(fd);
                    continue;
                }
                std::string& line = clients[fd];
                line.append(tmp, (size_t)n);
                size_t nl;
                while ((nl = line.find('\n')) != std::string::npos) {
                    std::string cmd = line.substr(0, nl);
                    line.erase(0, nl + 1);
                    if (!cmd.empty() && cmd.back() == '\r')
                        cmd.pop_back();
                    std::string reply = handle(s, cmd, &quit) + "\n";
                    if (send(fd, reply.data(), reply.size(), MSG_NOSIGNAL) < 0)
                        break;
                }
            }
        }
        for (auto& [fd, _] : clients)
            close(fd);
        close(udp);
        close(tcp);
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "error: " << e.what() << "\n";
        return 1;
    }
}
