// swara_netsim - encode -> RTP -> impaired network -> jitter buffer -> decode,
// in virtual time.
//
//   swara_netsim --input in.wav [--codec pcmu|l16|opus|opus:BITRATE]
//                [--loss PCT] [--delay-ms MS] [--jitter-ms MS] [--reorder PCT]
//                [--playout-ms MS] [--plc fade|pitch|codec|zero] [--seed N] [--repeat N]
//                [--output out.wav] [--trace]
//   swara_netsim --input in.wav --sweep        loss-vs-quality table
//
// Prints one JSON object per run (one line each). --sweep also prints a
// Markdown table on stderr.
#include "audio_util.h"
#include "cli.h"
#include "netsim_core.h"

#include <cstdio>
#include <iostream>

using namespace swara::net;

int main(int argc, char** argv)
{
    try {
        Cli cli(argc, argv);
        if (!cli.has("input")) {
            std::cerr << "usage: swara_netsim --input in.wav [--codec pcmu|opus[:bps]|l16] [--loss PCT]\n"
                         "       [--delay-ms MS] [--jitter-ms MS] [--reorder PCT] [--playout-ms MS]\n"
                         "       [--plc fade|pitch|codec|zero] [--seed N] [--repeat N] [--output out.wav] [--trace] [--sweep]\n";
            return 2;
        }
        int rate = 0;
        std::vector<float> one = loadMono(cli.str("input"), &rate);
        // --repeat N loops the input N times (longer runs -> loss rates that mean something)
        std::vector<float> in;
        for (int i = 0; i < (int)cli.num("repeat", 1); ++i)
            in.insert(in.end(), one.begin(), one.end());

        SimConfig base;
        base.codec = cli.str("codec", base.codec);
        base.lossPct = cli.num("loss", base.lossPct);
        base.delayMs = cli.num("delay-ms", base.delayMs);
        base.jitterMs = cli.num("jitter-ms", base.jitterMs);
        base.reorderPct = cli.num("reorder", base.reorderPct);
        base.playoutMs = cli.num("playout-ms", base.playoutMs);
        base.plc = cli.str("plc", base.plc);
        base.seed = (uint64_t)cli.num("seed", 1);

        if (!cli.has("sweep")) {
            SimResult r = simulate(in, rate, base);
            std::cout << r.toJson(cli.has("trace")) << "\n";
            if (cli.has("output"))
                saveMono(cli.str("output"), r.output, r.clockRate);
            return 0;
        }

        struct Case { const char* codec; const char* plc; };
        const Case cases[] = {
            {"pcmu", "zero"}, {"pcmu", "fade"}, {"pcmu", "pitch"},
            {"opus:32000", "zero"}, {"opus:32000", "fade"}, {"opus:32000", "pitch"},
            {"opus:32000", "codec"},
        };
        const double losses[] = {0.0, 1.0, 5.0, 10.0};
        std::fprintf(stderr,
                     "| codec | PLC | loss set | frames lost | late | jitter mean (ms) | SNR (dB) | end-to-end (ms) |\n"
                     "|---|---|---:|---:|---:|---:|---:|---:|\n");
        for (const Case& c : cases) {
            for (double loss : losses) {
                SimConfig cfg = base;
                cfg.codec = c.codec;
                cfg.plc = c.plc;
                cfg.lossPct = loss;
                SimResult r = simulate(in, rate, cfg);
                std::cout << r.toJson(false) << "\n";
                std::fprintf(stderr, "| %s | %s | %.0f%% | %llu / %llu (%.2f%%) | %llu | %.2f | %.1f | %.1f |\n",
                             r.codec.c_str(), c.plc, loss, (unsigned long long)r.lost,
                             (unsigned long long)r.frames, 100.0 * (double)r.lost / (double)r.frames,
                             (unsigned long long)r.late, r.jitterMeanMs, r.snrDb, r.endToEndMs);
            }
        }
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "error: " << e.what() << "\n";
        return 1;
    }
}
