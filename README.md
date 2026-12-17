# Swara — Real-Time Audio DSP Processor

A full-stack, deployable audio effects processor built around a genuine C++
DSP engine: real IIR filter math, a real FFT (KissFFT) driving a spectral
noise gate, and a real circular-buffer delay line — wrapped in a FastAPI
backend and a React frontend so it's demoable from a browser, not just a
CLI.

**Live deployment: https://swara-7lye.onrender.com** — deployed on Render
from this repo's `Dockerfile`/`render.yaml`; the C++ engine is compiled and
running for real on the server (check `/api/health`), not mocked.

## What it does

Upload a `.wav` file, pick one or more effects (lowpass/highpass Butterworth
filter, delay/echo, or an FFT-based spectral noise gate), and get back the
processed audio plus the *actual measured* per-buffer processing latency
from the C++ engine — not an estimate.

## Real measured latency

Numbers below are from `engine/tools/verify_correctness.py`'s test signals,
run through the compiled `swara_engine` binary on the development machine
(Windows 11, MinGW-w64 g++ 15.2, `-O2`), instrumented with
`std::chrono::high_resolution_clock` around each buffer-in → buffer-out
call — see [`engine/include/latency.h`](engine/include/latency.h) and the
`Stopwatch`/`LatencyStats` usage in [`engine/src/main.cpp`](engine/src/main.cpp).
Reproduce with:

```bash
cd engine
make
./build/swara_engine --input test_audio/music_like.wav --output /tmp/out.wav \
  --effects lowpass,delay,noisegate --buffer-size 512 \
  --benchmark-sizes 64,128,256,512,1024,2048,4096
```

### Full chain (lowpass + delay + noise gate) vs. real-time budget

| Buffer (samples) | RT budget (µs) | mean (µs) | p50 (µs) | p95 (µs) | p99 (µs) | max (µs) |
|---:|---:|---:|---:|---:|---:|---:|
| 64   | 1,451  | 6.5   | 1.4   | 34.6  | 68.7   | 120.8  |
| 128  | 2,902  | 14.1  | 2.4   | 42.5  | 103.1  | 1189.2 |
| 256  | 5,805  | 33.4  | 34.2  | 104.8 | 198.8  | 711.7  |
| 512  | 11,610 | 62.6  | 42.0  | 126.2 | 181.6  | 223.3  |
| 1024 | 23,220 | 102.1 | 78.7  | 210.9 | 296.7  | 497.4  |
| 2048 | 46,440 | 220.4 | 173.5 | 389.0 | 470.6  | 480.4  |
| 4096 | 92,880 | 497.3 | 318.5 | 964.5 | 1453.2 | 1664.3 |

"RT budget" is how long a buffer of that size represents at 44.1 kHz
(`buffer_size / sample_rate`) — the deadline a real-time audio callback
would have to hit. At every buffer size tested, mean processing time is
**1-2 orders of magnitude under budget**, with real per-run variance
(min/max spread) rather than a single flat number — that spread is genuine
OS scheduling jitter on a non-realtime desktop OS, not synthetic noise.

### Per-effect breakdown (buffer = 512 samples, single effect each)

| Effect | mean (µs) | p50 (µs) | p95 (µs) | p99 (µs) |
|---|---:|---:|---:|---:|
| Lowpass (Butterworth, order 4)  | 3.3  | 3.4  | 4.0   | 4.2   |
| Delay / echo                    | 4.7  | 4.0  | 7.7   | 8.2   |
| Spectral noise gate (FFT, 1024) | 48.3 | 45.2 | 73.7  | 86.2  |

The noise gate costs ~10-15x more than the biquad filter or delay line per
buffer — expected, since it's doing a forward FFT, per-bin gain
computation, and inverse FFT per hop, versus a handful of multiply-adds per
sample for the others. It also has **algorithmic latency** the other two
don't (see [`docs/dsp-design.md`](docs/dsp-design.md#algorithmic-latency-distinct-from-processing-time)):
the first ~11.6 ms of gated output is structurally silent because a full
STFT analysis frame has to accumulate first. That's a genuine property of
frequency-domain block processing, not a measurement artifact, and it's
reported separately from the compute-time numbers above.

Full JSON output (all buffer sizes, all effects) is reproducible via the
command above; `engine/tools/verify_correctness.py` also re-derives
correctness independently (see below) each time it runs.

## Verified correctness, not just "it compiled"

`engine/tools/verify_correctness.py` doesn't trust the C++ engine's own
math — it re-analyzes the *output audio* with `numpy.fft` (a library the
engine doesn't use) against known test signals:

```bash
cd engine
python tools/gen_test_signal.py       # generates test_audio/*.wav
python tools/verify_correctness.py    # builds+runs the engine, checks output spectra
```

Current result: **all 9 checks pass**, including a 4th-order Butterworth
lowpass rejecting a 6000 Hz tone by 64 dB while passing a 200 Hz tone,
monotonic rolloff across a 100 Hz-8000 Hz sweep, a delay line reproducing
echoes within ±1 sample of the configured delay time with correct feedback
decay, and a spectral gate attenuating quiet noise ~12 dB more than loud
bursts. Details and the filter math behind each check are in
[`docs/dsp-design.md`](docs/dsp-design.md).

## Architecture

```
 Browser (React)                FastAPI backend               C++ DSP engine
┌──────────────────┐  multipart ┌───────────────────┐  subprocess ┌──────────────────┐
│ upload .wav       │──────────▶│ POST /api/process  │────────────▶│ swara_engine CLI  │
│ pick effects      │           │  - saves upload    │             │  - reads WAV       │
│ play orig/processed│◀──────────│  - shells out to   │◀────────────│  - streams through │
│ show latency table │  JSON:    │    the engine       │  stats.json │    effect chain,   │
└──────────────────┘  audio+    │  - returns audio     │  + out.wav │    fixed-size      │
                       stats     │    (base64) + stats  │            │    blocks          │
                                 └───────────────────┘             │  - writes WAV +    │
                                                                    │    measured latency │
                                                                    └──────────────────┘
```

- **C++ engine** (`engine/`): standalone CLI, no dependency on the backend.
  Built with a plain `Makefile` (no CMake — see "Why no CMake" below)
  against [KissFFT](https://github.com/mborgerding/kissfft) (vendored in
  `engine/third_party/kissfft/`, BSD-3, unmodified).
- **Backend** (`backend/`): FastAPI, chosen for async file I/O, automatic
  request validation via Pydantic, and because Python's `subprocess` module
  makes shelling out to a compiled binary trivial and safe (argument list,
  not shell string — no injection surface). The engine is invoked via
  **subprocess**, not a Python/C++ binding (pybind11 etc.) — see
  [`backend/app/engine_bridge.py`](backend/app/engine_bridge.py) for the
  reasoning (the engine is a self-contained streaming CLI with no
  per-sample call boundary to cross, so a binding would add build
  complexity without a real benefit here).
- **Frontend** (`frontend/`): React + Vite. Plain `fetch`/`FormData` to the
  backend, `<audio>` elements with `URL.createObjectURL` for playback —
  no audio-specific framework needed since the DSP work all happens
  server-side.

### Why no CMake

The engine builds with a small hand-written `Makefile`
(`engine/Makefile`) instead of CMake. This was a pragmatic call for the
development environment this was built in (CMake wasn't installed, and the
build graph here — a handful of `.cpp`/`.c` files with one shared include
path — doesn't need CMake's cross-platform abstraction machinery). The
Makefile does still handle both targets it needs to: MinGW/Windows
(static-links the C++ runtime, since dynamically linking against whatever
`libstdc++-6.dll` happens to be first on `PATH` caused real, silent heap
corruption during development — see the commit history) and Linux/Docker
(dynamic linking, which is fine and normal inside a controlled container
image).

## Running locally

### 1. Build and verify the C++ engine

```bash
cd engine
make
python tools/gen_test_signal.py
python tools/verify_correctness.py
```

### 2. Run the backend

```bash
cd backend
python -m venv venv && source venv/bin/activate   # or venv\Scripts\activate on Windows
pip install -r requirements.txt
export SWARA_ENGINE_PATH=../engine/build/swara_engine   # swara_engine.exe on Windows
uvicorn app.main:app --reload --port 8000
```

Check it's alive and can see the engine: `curl http://127.0.0.1:8000/api/health`

### 3. Run the frontend

```bash
cd frontend
npm install
npm run dev
```

Open the printed local URL (default `http://localhost:5173`), upload a
`.wav` file, pick effects, and hit "Process audio."

### 4. Or run everything in one container (production-equivalent)

```bash
docker build -t swara:local .
docker run -p 8000:8000 swara:local
```

This compiles the engine for Linux (not the Windows build above), builds
the frontend, and serves both from one FastAPI process at
`http://localhost:8000` — the same image used for deployment.

## Deployment

**Live: https://swara-7lye.onrender.com**

Deployed on [Render](https://render.com) from the root
[`Dockerfile`](Dockerfile) via the [`render.yaml`](render.yaml) Blueprint:
one build compiles the real C++ engine for Linux, builds the frontend, and
the resulting image serves both from a single FastAPI process. Verified
after deploying, against the live URL (not just the local Docker build):
`/api/health` reports the compiled engine binary is present and running,
and a real `/api/process` upload returns genuinely processed audio (a
different waveform from the input, playable in the browser) plus real
per-buffer latency numbers measured on the live server — re-run twice to
confirm the numbers are stable (consistently tens of microseconds mean per
buffer against an 11.6 ms budget at 512 samples/44.1kHz), not a fluke.

To redeploy or deploy your own copy: on [render.com](https://render.com),
**New → Blueprint**, point it at this repo — Render reads `render.yaml` and
builds the `Dockerfile` automatically, no manual config needed. Railway
works the same way (point it at the repo; it detects the `Dockerfile`) if
preferred instead.

## C11 module: ring buffer and peak limiter

`engine/c/` holds two primitives written in plain C11, with no dynamic allocation and checked arguments:
a lock-free single-producer/single-consumer ring buffer (C11 atomics) and a peak limiter. The limiter is
available as the `limiter` effect in the engine CLI, the API and the web UI.

`engine --threaded` (also a checkbox in the web UI) runs the effect chain as a three-thread pipeline
(reader, DSP, collector) that passes blocks through two of these ring buffers. Its output is checked to be
sample-for-sample identical to the single-threaded path for every effect, and the whole engine runs under
ThreadSanitizer in CI.

Measured on a 2-core Xeon @ 2.10 GHz in a cloud container: 138 unit checks pass under gcc and clang,
including AddressSanitizer, UndefinedBehaviorSanitizer and ThreadSanitizer runs (the ring buffer has a
two-thread, 2-million-sample ordering test). Line coverage of the two C files is 100% (gcov). Fuzzing found two real
bugs in the limiter (NaN input, and a NaN smoothing coefficient from extreme parameters, the second found by
clang libFuzzer in CI); both are fixed with regression tests, and 1,000,000 random inputs now pass under ASan and UBSan. Breaking the limiter's output clamp or the ring's
wrap-around on purpose makes tests fail. The two-thread ring buffer moved about 276 to 330 million samples
per second over three runs of `bench_ring` on that machine.

Honest limits: the module is not certified and makes no claim of MISRA C or DO-178C compliance; the
benchmark is from one shared cloud machine, so treat the numbers as indicative; the threaded mode is for
one file at a time, not a live audio device.
Objective-C wrappers (`engine/objc/`, `SWRingBuffer` and `SWLimiter`, 46 checks) show the same C core used from
Objective-C; they are built with GNUstep on Linux in CI and not yet built with Xcode.
Details: [`engine/c/README.md`](engine/c/README.md), [`engine/objc/README.md`](engine/objc/README.md).

## Networking module: RTP/UDP streaming, codecs and a jitter buffer

`engine/src/net/` streams audio over RTP/UDP the way a VoIP stack does, in plain C/C++ with POSIX sockets.
The only outside library is libopus (BSD licence).

| Piece | File(s) | What it does |
|---|---|---|
| RTP (RFC 3550) | `rtp.h/.c` | Writes and parses the 12-byte header (V=2, P, X, CC, M, PT, seq, timestamp, SSRC). Supports CSRC lists, header extensions and padding. Rejects malformed packets with an error code. |
| G.711 µ-law | `g711.h/.c` | Written from scratch: bias 0x84, clip at 32635, 8-bit segment/mantissa encoding. All 65,536 16-bit inputs are checked in the tests. |
| Codecs | `codec.h/.cpp` | One interface for L16 (uncompressed), PCMU (G.711 at 8 kHz) and Opus via libopus (48 kHz, 20 ms frames, bitrate set with `opus:N`). |
| Jitter buffer | `jitter_buffer.h/.cpp` | Puts packets back in sequence order, handles sequence wrap-around, drops duplicates and late packets, and marks gaps as lost. Computes RFC 3550 interarrival jitter, `J += (abs(D) - J) / 16`. |
| Packet-loss concealment | `stream.cpp` | `zero` plays silence. `fade` repeats the last frame and fades it out. `pitch` repeats the last pitch period, in the style of G.711 Appendix I. `codec` uses Opus's own PLC. Recovery crossfades over 2.5 ms. |
| Impairment simulator | `netsim_core.cpp`, `swara_netsim` | Runs sender, network and receiver in virtual time: delay, uniform jitter, loss, reordering and duplicates, all seeded. The same audio can be compared across loss rates and PLC modes. |
| UDP tools | `swara_rtp_send`, `swara_rtp_recv` | Real sockets with real-time pacing. The sender can add loss, jitter and reordering itself. The receiver plays out on a clock, writes a WAV file and reports SNR against a reference. |
| TCP control channel | `swara_rtp_recv --ctl-port`, `swara_netctl` | Line-based `START` / `STOP` / `STATS` / `QUIT` over TCP. `STATS` returns JSON. |

```mermaid
flowchart LR
  subgraph Sender["swara_rtp_send"]
    W[WAV in] --> RS[resample to codec rate] --> FR[20 ms frames] --> ENC["encode<br/>L16 / PCMU / Opus"] --> PK["RTP packetizer<br/>seq, timestamp, SSRC"]
  end
  PK -- "UDP datagrams" --> NET{{"network<br/>delay · jitter · loss · reorder<br/>(simulator, sender options or tc netem)"}}
  NET -- "UDP" --> PR
  subgraph Receiver["swara_rtp_recv"]
    PR["rtp_parse<br/>(validate)"] --> JB["jitter buffer<br/>reorder · dedupe · loss detection<br/>RFC 3550 jitter"] --> PO["playout clock<br/>(playout delay)"] --> DEC["decode, or PLC<br/>if the frame is missing"] --> OUT[WAV out + SNR vs reference]
  end
  CTL["swara_netctl"] <-- "TCP: START / STOP / STATS / QUIT" --> Receiver
```

### Why UDP for audio and TCP for control

Audio goes over UDP because a late audio frame is worthless. The playout clock has already moved past it by the
time a retransmission could arrive. TCP would deliver every byte in order, so one lost segment would stall every
frame behind it (head-of-line blocking) until the retransmit arrives. In this design a lost packet costs one
concealed 20 ms frame; under TCP it would cost a gap of a full retransmission timeout or more. UDP leaves the
receiver to deal with loss and disorder, which is what the RTP sequence numbers, timestamps and jitter buffer are
for.

Control messages are the opposite case. They are rare and small, and losing or reordering `STOP` or `STATS` is a
bug, not a quality drop, so TCP's reliable ordered delivery is worth its latency there. The netem test sends the
control commands over the same impaired link as the audio, and they still arrive intact.

### Codec comparison (measured)

From `make net-bench`, `music_like.wav` (3 s, 44.1 kHz mono), on an Intel i5-1335U under WSL2. Times are mean
microseconds per 20 ms frame (p99 values are in the full results). Ratio is against the 44.1 kHz 16-bit source (705.6 kbit/s). SNR is measured after decode, against
the source resampled to the codec rate and aligned for Opus's lookahead.

| Codec | Rate | kbit/s | Ratio | Encode µs/frame | Decode µs/frame | SNR (dB) |
|---|---:|---:|---:|---:|---:|---:|
| L16 (reference) | 48 kHz | 768 | 0.9:1 | 1.60 | 0.45 | 86.7 |
| G.711 µ-law (PCMU) | 8 kHz | 64 | 11.0:1 | 0.81 | 0.16 | 38.2 |
| Opus 16k | 48 kHz | 16.4 | 42.9:1 | 66.3 | 12.0 | 19.7 |
| Opus 32k | 48 kHz | 32.0 | 22.1:1 | 65.9 | 13.4 | 23.5 |
| Opus 64k | 48 kHz | 64.8 | 10.9:1 | 58.2 | 19.3 | 33.3 |
| Opus 128k | 48 kHz | 129.3 | 5.5:1 | 66.2 | 25.0 | 36.8 |

The full table for all three test signals, with p99 times, is in
[`docs/results/net-bench.md`](docs/results/net-bench.md). On the synthetic `two_tone.wav`, Opus at 16 and 32
kbit/s scores only 2–12 dB SNR. That is expected: Opus is a perceptual codec and does not try to match the
waveform sample for sample, so a low SNR does not mean it sounds bad. G.711 is a waveform codec, so its SNR is
nearly the same on every signal (about 38 dB). That makes SNR a fair loss-damage metric within one codec, but not
a fair quality ranking across codecs.

### Loss vs quality (measured)

`swara_netsim --sweep --repeat 20` streams `music_like.wav` 20 times back to back (60 s, 3000 frames). It uses
20 ms one-way delay, 0–10 ms uniform jitter and a 60 ms playout delay, with the same seeded loss pattern for
every row. Values are SNR in dB of the played-out audio against the source.

| Codec / PLC | 0% loss | 1% | 5% | 10% |
|---|---:|---:|---:|---:|
| PCMU, zero (silence) | 38.2 | 20.9 | 13.5 | 10.0 |
| PCMU, fade (repeat last frame) | 38.2 | 17.5 | 10.1 | 6.7 |
| **PCMU, pitch** | 38.2 | **35.3** | **27.9** | **24.0** |
| Opus 32k, zero | 27.9 | 18.3 | 11.1 | 7.8 |
| Opus 32k, fade | 27.9 | 16.1 | 8.9 | 5.7 |
| Opus 32k, pitch | 27.9 | 22.4 | 15.6 | 12.5 |
| **Opus 32k, codec (libopus PLC)** | 27.9 | **27.7** | **22.5** | **17.5** |

Frames actually lost: 0, 24, 133 and 296 of 3000. The measured mean RFC 3550 jitter is 3.28 ms, which matches the
theoretical value of 10/3 ms for uniform 0–10 ms jitter. End-to-end latency, from capture to playout, is 101.4 ms
for PCMU and 107.9 ms for Opus; the extra 6.5 ms is Opus's 312-sample lookahead. At 0% loss Opus scores 27.9 dB here, against
23.5 dB in the codec table, for the same file repeated 20 times. I have not tracked down the cause of that gap, so
compare Opus rows only within one table.

The surprising result is that `fade`, the obvious frame-repeat approach, scores lower than silence. A repeated
20 ms frame is out of phase with the signal it replaces, so it adds error instead of removing it. Pitch-period
repetition stays in phase. In the unit tests, the concealed frames of a 200 Hz tone score 21.8 dB with `pitch`,
10.8 dB with `fade` and 0 dB with `zero`. That is why `pitch` is the default for PCMU, and `codec` the
recommended mode for Opus.

### Over real sockets (measured)

`make net-loopback` (`engine/tools/net_loopback_test.py`) runs `swara_rtp_send` and `swara_rtp_recv` over real
UDP on localhost, 3 s each. It drives the receiver over the TCP control channel and checks that every packet the
sender dropped was detected as lost. Full log: [`docs/results/net-loopback.txt`](docs/results/net-loopback.txt).

| Case | Sent | Received | Lost (all detected) | RFC 3550 jitter (ms) | SNR (dB) |
|---|---:|---:|---:|---:|---:|
| PCMU, no impairment | 150 | 150 | 0 | 0.17 | 38.2 |
| PCMU, 5% loss, 0–10 ms jitter | 150 | 144 | 6 | 3.61 | 32.4 |
| Opus 32k, no impairment | 150 | 150 | 0 | 0.25 | 23.5 |
| Opus 32k, 5% loss, 0–10 ms jitter | 150 | 144 | 6 | 3.66 | 19.0 |

In CI the same script also runs with `--netem`. There the loss and jitter come from the Linux kernel (`tc qdisc
... netem delay 20ms 10ms loss 5%` on the loopback interface), not from the sender. From GitHub Actions run
50033139793 ([`docs/results/net-netem-ci.md`](docs/results/net-netem-ci.md)):

| Codec | netem | Sent | Received | Lost | Jitter (ms) | SNR (dB) |
|---|---|---:|---:|---:|---:|---:|
| PCMU | delay 20 ms ± 10 ms, loss 5% | 150 | 142 | 8 | 7.33 | 27.2 |
| Opus 32k | delay 20 ms ± 10 ms, loss 5% | 150 | 137 | 12 | 5.30 | 14.8 |

netem's loss is random, so the actual loss differs from the 5% asked for. In the Opus run, received plus lost is
149, not 150: the final packet was dropped, and nothing comes after it to reveal the gap (see Known limitations).

### Tests

- `make net-test`: 254 unit checks. They cover header round-trips and every parse-error path, sequence
  wrap-around, G.711 against all 65,536 inputs, codec SNR bounds, jitter-buffer reordering, duplicates, late
  packets and loss counting, the RFC 3550 jitter formula against a hand-computed sequence, every PLC mode, and
  the simulator's accounting. `make net-test-asan` runs the same checks under AddressSanitizer and
  UndefinedBehaviorSanitizer.
- `make net-fuzz` sends 1,000,000 random and mutated datagrams into `rtp_parse` under ASan and UBSan.
  `make net-fuzz-libfuzzer` is the clang libFuzzer version: locally it ran 19.2 million inputs in 31 s with no
  crash.
- `make net-loopback` runs the socket tests above.
- `backend/tests/test_network_api.py`: 4 pytest tests for the HTTP endpoint.
- All of these run in the `net` and `backend-api` CI jobs. The `--netem` run only happens in CI.

### Trying it

```bash
cd engine && make net                      # needs libopus-dev and pkg-config
./build/net/swara_netsim --input test_audio/music_like.wav --codec opus:32000 --loss 5 --plc codec --output out.wav
./build/net/swara_rtp_recv --codec pcmu --port 5004 --ctl-port 5005 --output rx.wav --ref test_audio/music_like.wav &
./build/net/swara_rtp_send --input test_audio/music_like.wav --codec pcmu --port 5004 --loss 5 --jitter-ms 10
./build/net/swara_netctl --port 5005 STATS
./build/net/swara_netctl --port 5005 STOP
```

The web UI has a **Network** panel, backed by `POST /api/network`. You choose a codec, loss, jitter, delay,
playout delay and PLC mode. It plays back what the receiver would output, and shows the stats and a
per-packet chart of jitter and buffer depth. It runs `swara_netsim`, the virtual-time simulator, on the server.

### Known limitations

- **No live streaming in the browser.** The Network panel runs the simulator on the uploaded file and returns
  the result. It does not stream RTP to or from the browser, which would need WebRTC.
- **SNR is not a perceptual score.** It shows how much loss and concealment damage the waveform, but it
  penalises Opus for things a listener would not hear. No PESQ, POLQA or ViSQOL measurement was made; ViSQOL is
  open source and would be the next step.
- **The loss sweep runs in virtual time.** It is deterministic and repeatable, but it does not model a real
  network's bursty loss: the loss is independent per packet. The real-socket tests are short (3 s, 150
  packets), and the only kernel-impaired run is the one in CI. `tc netem` is not available in the WSL2 kernel I
  developed on, so the netem path was not run locally.
- **A lost final packet cannot be detected.** The receiver only learns about a gap from the next packet's
  sequence number, so if the last packets of a stream are lost, nothing reveals them. There is no RTCP. Sender
  reports would fix this, and RTCP receiver reports would carry loss and jitter back to the sender.
- **No SRTP or encryption**, no SDP or SIP negotiation, and no adaptive jitter buffer. The playout delay is fixed.
- **One machine.** All local timings come from a single laptop (i5-1335U under WSL2) and will vary on other
  hardware.

## Repository layout

```
engine/     C++ DSP engine (filters, FFT noise gate, delay line, CLI, tests)
engine/c/   C11 module: lock-free ring buffer and peak limiter, with tests (see engine/c/README.md)
engine/objc/ Objective-C wrappers around the C module, with tests (see engine/objc/README.md)
engine/src/net/ RTP/UDP streaming, G.711 and Opus codecs, jitter buffer, PLC, impairment simulator, tools
engine/tests/net/ Networking unit tests and the RTP parser fuzz target
backend/    FastAPI service wrapping the engine
frontend/   React UI
docs/       DSP design notes (docs/dsp-design.md), measured networking results (docs/results/)
Dockerfile  Multi-stage build: frontend (Node) + engine (Linux g++) + runtime (Python)
```

## Docs

- [`docs/dsp-design.md`](docs/dsp-design.md) — filter design (cutoff, order,
  IIR vs FIR, Butterworth Q derivation), the STFT/FFT approach behind the
  noise gate, and the delay line implementation.
- [`docs/results/`](docs/results/) — raw output of `make net-bench`, `make net-loopback` and the CI
  netem run that the networking tables above are taken from.
