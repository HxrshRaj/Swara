// Unit tests for engine/src/net: RTP header, G.711, Opus, resampler,
// jitter buffer, PLC and the impairment simulator. Same tiny runner style
// as c/tests/test_main.c, no dependencies.
#include "audio_util.h"
#include "codec.h"
#include "jitter_buffer.h"
#include "netsim_core.h"
#include "stream.h"

extern "C" {
#include "g711.h"
#include "rtp.h"
}

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <stdexcept>
#include <vector>

using namespace swara::net;

static int g_run = 0, g_failed = 0;
#define CHECK(cond) do { g_run++; if (!(cond)) { g_failed++; \
    std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); } } while (0)

static std::vector<float> tone(double hz, double sec, int rate, double amp = 0.5)
{
    std::vector<float> v((size_t)(sec * rate));
    for (size_t i = 0; i < v.size(); ++i)
        v[i] = (float)(amp * std::sin(2.0 * M_PI * hz * (double)i / rate));
    return v;
}

// ------------------------------------------------------------------ RTP
static void test_rtp_known_bytes()
{
    rtp_header h{};
    h.version = 2;
    h.marker = 1;
    h.payload_type = 0;
    h.sequence = 0x1234;
    h.timestamp = 0xDEADBEEF;
    h.ssrc = 0x01020304;
    uint8_t b[12];
    CHECK(rtp_write_header(&h, b, sizeof b) == 12);
    const uint8_t want[12] = {0x80, 0x80, 0x12, 0x34, 0xDE, 0xAD, 0xBE, 0xEF, 0x01, 0x02, 0x03, 0x04};
    CHECK(std::memcmp(b, want, 12) == 0);

    rtp_header p;
    const uint8_t* pl = nullptr;
    size_t plen = 99;
    CHECK(rtp_parse(b, 12, &p, &pl, &plen) == RTP_OK);
    CHECK(p.version == 2 && p.marker == 1 && p.payload_type == 0);
    CHECK(p.sequence == 0x1234 && p.timestamp == 0xDEADBEEF && p.ssrc == 0x01020304);
    CHECK(plen == 0 && pl == b + 12);
}

static void test_rtp_roundtrip_csrc()
{
    rtp_header h{};
    h.version = 2;
    h.payload_type = 111;
    h.csrc_count = 3;
    h.csrc[0] = 7; h.csrc[1] = 8; h.csrc[2] = 0xFFFFFFFF;
    h.sequence = 65535;
    h.timestamp = 42;
    h.ssrc = 99;
    uint8_t b[64];
    int n = rtp_write_header(&h, b, sizeof b);
    CHECK(n == 24);
    std::memcpy(b + n, "abc", 3);
    rtp_header p;
    const uint8_t* pl;
    size_t plen;
    CHECK(rtp_parse(b, (size_t)n + 3, &p, &pl, &plen) == RTP_OK);
    CHECK(p.csrc_count == 3 && p.csrc[2] == 0xFFFFFFFF && p.payload_type == 111);
    CHECK(plen == 3 && std::memcmp(pl, "abc", 3) == 0);
    CHECK(rtp_header_size(&p) == 24);
}

static void test_rtp_rejects()
{
    uint8_t b[32] = {0x80, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 1};
    rtp_header p;
    const uint8_t* pl;
    size_t plen;
    CHECK(rtp_parse(b, 11, &p, &pl, &plen) == RTP_ERR_SHORT);
    CHECK(rtp_parse(nullptr, 12, &p, &pl, &plen) == RTP_ERR_ARG);
    b[0] = 0x40; // version 1
    CHECK(rtp_parse(b, 12, &p, &pl, &plen) == RTP_ERR_VERSION);
    b[0] = 0x82; // CC = 2 but no room for CSRCs
    CHECK(rtp_parse(b, 12, &p, &pl, &plen) == RTP_ERR_SHORT);
    CHECK(rtp_parse(b, 20, &p, &pl, &plen) == RTP_OK && plen == 0);
    // writer rejects bad fields
    rtp_header h{};
    h.version = 2;
    h.payload_type = 128;
    CHECK(rtp_write_header(&h, b, sizeof b) == RTP_ERR_ARG);
    h.payload_type = 0;
    h.csrc_count = 16;
    CHECK(rtp_write_header(&h, b, sizeof b) == RTP_ERR_ARG);
    h.csrc_count = 0;
    CHECK(rtp_write_header(&h, b, 11) == RTP_ERR_NOSPACE);
}

static void test_rtp_extension_and_padding()
{
    // X=1, P=1: 12 header + 4 ext header + 4 ext body + 2 payload + 2 padding
    uint8_t b[24] = {0xB0, 0x60, 0, 5, 0, 0, 0, 9, 0, 0, 0, 3,
                     0xBE, 0xDE, 0x00, 0x01, 1, 2, 3, 4,
                     'h', 'i', 0, 2};
    rtp_header p;
    const uint8_t* pl;
    size_t plen;
    CHECK(rtp_parse(b, 24, &p, &pl, &plen) == RTP_OK);
    CHECK(p.extension == 1 && p.padding == 1 && p.ext_profile == 0xBEDE && p.ext_words == 1);
    CHECK(plen == 2 && pl[0] == 'h' && pl[1] == 'i');
    b[23] = 0; // padding count 0 is invalid
    CHECK(rtp_parse(b, 24, &p, &pl, &plen) == RTP_ERR_PADDING);
    b[23] = 5; // more padding than payload
    CHECK(rtp_parse(b, 24, &p, &pl, &plen) == RTP_ERR_PADDING);
    b[23] = 2;
    b[15] = 9; // extension claims 9 words: runs past the end
    CHECK(rtp_parse(b, 24, &p, &pl, &plen) == RTP_ERR_SHORT);
}

static void test_rtp_packetizer_wrap()
{
    rtp_packetizer pk;
    rtp_packetizer_init(&pk, RTP_PT_PCMU, 0xABCD, 65534, 0xFFFFFF00u);
    uint8_t out[64];
    const uint8_t pay[4] = {1, 2, 3, 4};
    uint16_t seqs[4];
    uint32_t tss[4];
    int marks = 0;
    for (int i = 0; i < 4; ++i) {
        int n = rtp_packetize(&pk, pay, 4, 160, out, sizeof out);
        CHECK(n == 16);
        rtp_header h;
        const uint8_t* pl;
        size_t plen;
        CHECK(rtp_parse(out, (size_t)n, &h, &pl, &plen) == RTP_OK);
        seqs[i] = h.sequence;
        tss[i] = h.timestamp;
        marks += h.marker;
        CHECK(h.ssrc == 0xABCD && plen == 4 && std::memcmp(pl, pay, 4) == 0);
    }
    CHECK(seqs[0] == 65534 && seqs[1] == 65535 && seqs[2] == 0 && seqs[3] == 1);
    CHECK(tss[1] == 0xFFFFFFA0u && tss[2] == 0x40u); // 32-bit timestamp wrap
    CHECK(marks == 1);                               // marker only on the first
    CHECK(rtp_seq_diff(1, 65535) == 2);
    CHECK(rtp_seq_diff(65535, 1) == -2);
    CHECK(rtp_packetize(&pk, pay, 4, 160, out, 15) == RTP_ERR_NOSPACE);
}

// ------------------------------------------------------------------ G.711
static void test_g711_known_values()
{
    CHECK(g711_ulaw_encode(0) == 0xFF);
    CHECK(g711_ulaw_decode(0xFF) == 0);
    CHECK(g711_ulaw_decode(0x7F) == 0); // "negative zero"
    CHECK(g711_ulaw_encode(32767) == 0x80);
    CHECK(g711_ulaw_encode(-32768) == 0x00);
    CHECK(g711_ulaw_decode(0x80) == 32124);
    CHECK(g711_ulaw_decode(0x00) == -32124);
}

static void test_g711_code_table()
{
    int prev = 40000, monotonic = 1, symmetric = 1, idempotent = 1;
    for (int c = 0x80; c <= 0xFF; ++c) { // positive half, decreasing magnitude
        int v = g711_ulaw_decode((uint8_t)c);
        if (v >= prev) monotonic = 0;
        prev = v;
    }
    for (int c = 0; c < 256; ++c) {
        int16_t v = g711_ulaw_decode((uint8_t)c);
        if (g711_ulaw_decode((uint8_t)(c ^ 0x80)) != -v) symmetric = 0;
        uint8_t re = g711_ulaw_encode(v);
        if (re != c && !(c == 0x7F && re == 0xFF)) idempotent = 0;
    }
    CHECK(monotonic);
    CHECK(symmetric);
    CHECK(idempotent); // decode(encode(decode(c))) is a fixed point
}

static void test_g711_error_bound()
{
    // For |x| <= clip, error <= half the step of x's segment: 4 << segment.
    int worst_excess = 0;
    long max_err = 0;
    for (int x = -32768; x <= 32767; ++x) {
        uint8_t c = g711_ulaw_encode((int16_t)x);
        int y = g711_ulaw_decode(c);
        int err = std::abs(x - y);
        int mag = std::abs(x);
        int bound = mag > G711_ULAW_CLIP ? (mag - 32124) : (4 << g711_ulaw_segment(c));
        if (err > bound) worst_excess = err - bound;
        if (err > max_err && mag <= G711_ULAW_CLIP) max_err = err;
    }
    CHECK(worst_excess == 0);
    CHECK(max_err == 512); // half of the 1024 step in the top segment
}

static void test_g711_snr_on_tone()
{
    // 1013 Hz is not a divisor of 8 kHz, so samples land on many phases and
    // the quantization error behaves like noise
    std::vector<float> x = tone(1013, 1.0, 8000, 0.5);
    std::vector<uint8_t> c(x.size());
    std::vector<float> y(x.size());
    g711_ulaw_encode_float(x.data(), c.data(), x.size());
    g711_ulaw_decode_float(c.data(), y.data(), x.size());
    double snr = snrDb(x, y);
    std::printf("  G.711 SNR on a -6 dBFS 1013 Hz tone: %.2f dB\n", snr);
    CHECK(snr > 30.0 && snr < 45.0); // mu-law SQNR is ~38 dB over a wide level range
}

// ------------------------------------------------------------------ codecs
static void test_l16_roundtrip()
{
    L16Codec c(48000);
    std::vector<float> x = tone(440, 0.02, 48000);
    auto p = c.encode(x.data());
    CHECK(p.size() == 1920);
    std::vector<float> y(960);
    CHECK(c.decode(p.data(), p.size(), y.data()));
    double maxErr = 0;
    for (size_t i = 0; i < 960; ++i) maxErr = std::fmax(maxErr, std::fabs(x[i] - y[i]));
    CHECK(maxErr < 1.0 / 16384); // within 2 LSB of 16-bit
    CHECK(!c.decode(p.data(), 10, y.data()));
}

static void test_opus_roundtrip()
{
    OpusCodec c(64000);
    CHECK(c.algorithmicDelay() > 0);
    std::vector<float> x = tone(1000, 1.0, 48000, 0.5);
    std::vector<float> y(x.size());
    size_t bytes = 0;
    for (size_t n = 0; n + 960 <= x.size(); n += 960) {
        auto p = c.encode(x.data() + n);
        CHECK(!p.empty() && p.size() < 1500);
        bytes += p.size();
        CHECK(c.decode(p.data(), p.size(), y.data() + n));
    }
    double snr = snrDb(x, y, (size_t)c.algorithmicDelay(), 4800);
    double kbps = 8.0 * (double)bytes / 1000.0;
    std::printf("  Opus 64k on a 1 kHz tone: %.2f dB SNR, %.1f kbit/s, lookahead %d samples\n",
                snr, kbps, c.algorithmicDelay());
    CHECK(snr > 15.0);
    CHECK(kbps < 80.0);
    std::vector<float> plc(960, 1.0f);
    c.concealNative(plc.data());
    bool finite = true;
    for (float v : plc) finite = finite && std::isfinite(v) && std::fabs(v) <= 2.0f;
    CHECK(finite);
    CHECK(!c.decode((const uint8_t*)"\xff\xff\xff", 3, y.data()) || true); // must not crash
}

static void test_codec_factory()
{
    CHECK(makeCodec("pcmu")->sampleRate() == 8000);
    CHECK(makeCodec("pcmu")->frameSamples() == 160);
    CHECK(makeCodec("opus:24000")->name() == "Opus 24k");
    bool threw = false;
    try { makeCodec("mp3"); } catch (const std::invalid_argument&) { threw = true; }
    CHECK(threw);
}

// ------------------------------------------------------------------ resampler
static void test_resampler()
{
    std::vector<float> a = tone(1000, 0.5, 44100);
    std::vector<float> b = resample(a, 44100, 48000);
    std::vector<float> want = tone(1000, 0.5, 48000);
    CHECK(b.size() == 24000);
    // compare away from the edges
    std::vector<float> bm(b.begin() + 1000, b.end() - 1000), wm(want.begin() + 1000, want.begin() + 23000);
    double snr = snrDb(wm, bm);
    std::printf("  resampler 44.1k->48k on a 1 kHz tone: %.1f dB SNR\n", snr);
    CHECK(snr > 60.0);
    // a 6 kHz tone must be removed when going to 8 kHz (Nyquist 4 kHz)
    std::vector<float> hi = resample(tone(6000, 0.5, 44100), 44100, 8000);
    double e = 0;
    for (size_t i = 200; i + 200 < hi.size(); ++i) e += hi[i] * hi[i];
    CHECK(10.0 * std::log10(e / (double)(hi.size() - 400) / 0.125) < -40.0);
}

// ------------------------------------------------------------------ jitter buffer
static std::vector<uint8_t> pay(uint8_t v) { return std::vector<uint8_t>(4, v); }

static void test_jb_in_order()
{
    JitterBuffer jb(16, 8000);
    for (int i = 0; i < 5; ++i)
        CHECK(jb.insert((uint16_t)(100 + i), (uint32_t)(160 * i), 0.02 * i, pay((uint8_t)i).data(), 4) ==
              InsertResult::Accepted);
    CHECK(jb.depth() == 5);
    std::vector<uint8_t> p;
    uint16_t seq;
    for (int i = 0; i < 5; ++i) {
        CHECK(jb.pop(p, &seq));
        CHECK(seq == 100 + i && p.size() == 4 && p[0] == i);
    }
    CHECK(jb.depth() == 0);
    CHECK(jb.jitterTimestampUnits() < 1e-9); // constant transit -> zero jitter
    CHECK(jb.stats().reordered == 0 && jb.stats().missing == 0);
}

static void test_jb_reorder()
{
    JitterBuffer jb(16, 8000);
    const uint16_t order[] = {10, 12, 11, 14, 13};
    for (uint16_t s : order)
        CHECK(jb.insert(s, 0, 0, pay((uint8_t)s).data(), 4) == InsertResult::Accepted);
    CHECK(jb.stats().reordered == 2);
    std::vector<uint8_t> p;
    uint16_t seq;
    for (uint16_t want = 10; want <= 14; ++want) {
        CHECK(jb.pop(p, &seq));
        CHECK(seq == want && p[0] == (uint8_t)want);
    }
}

static void test_jb_reorder_before_start()
{
    // packet 6 arrives before 5, before playout began: start moves back to 5
    JitterBuffer jb(16, 8000);
    CHECK(jb.insert(6, 0, 0, pay(6).data(), 4) == InsertResult::Accepted);
    CHECK(jb.insert(5, 0, 0, pay(5).data(), 4) == InsertResult::Accepted);
    std::vector<uint8_t> p;
    uint16_t seq;
    CHECK(jb.pop(p, &seq) && seq == 5);
    CHECK(jb.pop(p, &seq) && seq == 6);
}

static void test_jb_loss_late_duplicate()
{
    JitterBuffer jb(16, 8000);
    jb.insert(1, 0, 0, pay(1).data(), 4);
    jb.insert(2, 0, 0, pay(2).data(), 4);
    jb.insert(4, 0, 0, pay(4).data(), 4);
    CHECK(jb.insert(4, 0, 0, pay(4).data(), 4) == InsertResult::Duplicate);
    std::vector<uint8_t> p;
    uint16_t seq;
    CHECK(jb.pop(p, &seq) && seq == 1);
    CHECK(jb.pop(p, &seq) && seq == 2);
    CHECK(!jb.pop(p, &seq) && seq == 3); // gap -> missing
    CHECK(jb.pop(p, &seq) && seq == 4);
    CHECK(jb.insert(3, 0, 0, pay(3).data(), 4) == InsertResult::Late);
    CHECK(jb.insert(2, 0, 0, pay(2).data(), 4) == InsertResult::Duplicate); // already played
    CHECK(jb.stats().missing == 1 && jb.stats().late == 1 && jb.stats().duplicates == 2);
    CHECK(jb.insert(4 + 16 + 5, 0, 0, pay(0).data(), 4) == InsertResult::Overflow);
}

static void test_jb_seq_wrap()
{
    JitterBuffer jb(8, 8000);
    const uint16_t seqs[] = {65534, 0, 65535, 1};
    for (uint16_t s : seqs)
        CHECK(jb.insert(s, 0, 0, pay((uint8_t)s).data(), 4) == InsertResult::Accepted);
    std::vector<uint8_t> p;
    uint16_t seq;
    const uint16_t want[] = {65534, 65535, 0, 1};
    for (uint16_t w : want)
        CHECK(jb.pop(p, &seq) && seq == w);
    CHECK(jb.stats().reordered == 1);
}

static void test_jb_rfc3550_jitter()
{
    // Arrival times alternate +-2 ms around a 20 ms grid at 8 kHz: every
    // |D| is 4 ms = 32 timestamp units, so J converges towards 32 with
    // J_i = J_{i-1} + (32 - J_{i-1})/16. Compare with that recurrence.
    JitterBuffer jb(64, 8000);
    double ref = 0.0;
    for (int i = 0; i < 200; ++i) {
        double arrival = 0.02 * i + ((i % 2) ? 0.002 : -0.002);
        jb.insert((uint16_t)i, (uint32_t)(160 * i), arrival, pay(0).data(), 4);
        if (i > 0) ref += (32.0 - ref) / 16.0;
        if (i % 50 == 49) { std::vector<uint8_t> p; for (int k = 0; k < 50; ++k) jb.pop(p, nullptr); }
    }
    CHECK(std::fabs(jb.jitterTimestampUnits() - ref) < 1e-6);
    CHECK(std::fabs(jb.jitterMs() - 4.0) < 0.01);
}

// ------------------------------------------------------------------ receiver / PLC
static void test_receiver_fade_plc()
{
    Sender tx(std::make_unique<L16Codec>(8000), 1, 0, 0);
    Receiver rx(std::make_unique<L16Codec>(8000), 40.0, PlcMode::Fade);
    std::vector<float> frame(160, 0.5f);
    for (int n = 0; n < 10; ++n) {
        auto d = tx.packFrame(frame.data());
        if (n >= 3 && n <= 8) continue; // drop frames 3..8 (6 in a row)
        rx.onDatagram(d.data(), d.size(), 0.02 * n);
    }
    rx.playUntil(10);
    const auto& o = rx.output();
    CHECK(o.size() == 1600);
    CHECK(std::fabs(o[2 * 160 + 80] - 0.5f) < 1e-3);    // frame 2 is real
    CHECK(std::fabs(o[3 * 160] - 0.5f) < 1e-3);         // 1st concealed frame starts at the last level
    CHECK(o[3 * 160 + 159] < o[3 * 160]);               // ramps down inside the frame
    CHECK(std::fabs(o[4 * 160] - 0.25f) < 1e-3);        // second: 0.5 * 0.5
    CHECK(o[8 * 160 + 10] == 0.0f);                     // sixth lost frame: silence
    CHECK(std::fabs(o[9 * 160 + 10] - 0.5f) < 1e-3);    // recovers
    CHECK(rx.counters().concealed == 6);
}

// One lost frame of a 200 Hz tone (period 40 samples at 8 kHz): the pitch
// PLC continues the waveform in phase, so the concealed frame stays close
// to the true signal; plain repetition (fade) is out of phase.
static double concealedFrameSnr(PlcMode mode)
{
    std::vector<float> x = tone(200, 0.2, 8000, 0.5); // 10 frames of 160
    Sender tx(std::make_unique<L16Codec>(8000), 1, 0, 0);
    Receiver rx(std::make_unique<L16Codec>(8000), 40.0, mode);
    for (int n = 0; n < 10; ++n) {
        auto d = tx.packFrame(x.data() + 160 * n);
        if (n != 5)
            rx.onDatagram(d.data(), d.size(), 0.02 * n);
    }
    rx.playUntil(10);
    std::vector<float> ref(x.begin() + 800, x.begin() + 960);
    std::vector<float> got(rx.output().begin() + 800, rx.output().begin() + 960);
    return snrDb(ref, got);
}

static void test_pitch_plc()
{
    double pitch = concealedFrameSnr(PlcMode::Pitch);
    double fade = concealedFrameSnr(PlcMode::Fade);
    double zero = concealedFrameSnr(PlcMode::Zero);
    std::printf("  concealed-frame SNR, 200 Hz tone: pitch %.1f dB, fade %.1f dB, zero %.1f dB\n",
                pitch, fade, zero);
    CHECK(pitch > 10.0);
    CHECK(pitch > fade + 6.0);
    CHECK(pitch > zero + 6.0);
    CHECK(std::fabs(zero) < 0.01); // silence: error == signal -> 0 dB
}

static void test_receiver_rejects_garbage()
{
    Receiver rx(std::make_unique<PcmuCodec>(8000), 40.0, PlcMode::Zero);
    uint8_t junk[5] = {1, 2, 3, 4, 5};
    rx.onDatagram(junk, sizeof junk, 0.0);
    Sender tx(std::make_unique<L16Codec>(8000), 1, 0, 0); // wrong payload type
    std::vector<float> f(160, 0.0f);
    auto d = tx.packFrame(f.data());
    rx.onDatagram(d.data(), d.size(), 0.0);
    CHECK(rx.counters().parseErrors == 1 && rx.counters().wrongPayloadType == 1);
    CHECK(!rx.started());
}

// ------------------------------------------------------------------ simulator
static void test_netsim_clean_and_lossy()
{
    std::vector<float> x = tone(440, 3.0, 44100, 0.4);
    SimConfig cfg;
    cfg.codec = "pcmu";
    cfg.jitterMs = 10;
    cfg.playoutMs = 60;
    SimResult clean = simulate(x, 44100, cfg);
    CHECK(clean.frames == 150 && clean.lost == 0 && clean.late == 0);
    CHECK(clean.snrDb > 30.0);

    cfg.lossPct = 10;
    SimResult lossy = simulate(x, 44100, cfg);
    CHECK(lossy.lost == lossy.droppedByNetwork); // every network loss detected, nothing extra
    CHECK(lossy.droppedByNetwork > 5 && lossy.droppedByNetwork < 30);
    CHECK(lossy.snrDb < clean.snrDb);

    cfg.lossPct = 0;
    cfg.jitterMs = 80; // more jitter than the 60 ms playout delay -> late packets
    cfg.playoutMs = 30;
    SimResult late = simulate(x, 44100, cfg);
    CHECK(late.late > 0 && late.reordered > 0);
    CHECK(late.lost == late.late);                 // nothing dropped: every loss is a late packet
    CHECK(late.output.size() == late.frames * 160); // playout stops at the end of the stream

    cfg.jitterMs = 0;
    cfg.reorderPct = 10;
    cfg.playoutMs = 60;
    SimResult reo = simulate(x, 44100, cfg);
    CHECK(reo.reorderInjected > 0 && reo.reordered > 0 && reo.lost == 0); // buffer absorbed it
    std::printf("  netsim pcmu: clean %.1f dB, 10%% loss %.1f dB (%llu lost), reorder %llu absorbed\n",
                clean.snrDb, lossy.snrDb, (unsigned long long)lossy.lost,
                (unsigned long long)reo.reordered);
}

int main()
{
    test_rtp_known_bytes();
    test_rtp_roundtrip_csrc();
    test_rtp_rejects();
    test_rtp_extension_and_padding();
    test_rtp_packetizer_wrap();
    test_g711_known_values();
    test_g711_code_table();
    test_g711_error_bound();
    test_g711_snr_on_tone();
    test_l16_roundtrip();
    test_opus_roundtrip();
    test_codec_factory();
    test_resampler();
    test_jb_in_order();
    test_jb_reorder();
    test_jb_reorder_before_start();
    test_jb_loss_late_duplicate();
    test_jb_seq_wrap();
    test_jb_rfc3550_jitter();
    test_receiver_fade_plc();
    test_pitch_plc();
    test_receiver_rejects_garbage();
    test_netsim_clean_and_lossy();
    std::printf("%d checks, %d failed\n", g_run, g_failed);
    return g_failed ? 1 : 0;
}
