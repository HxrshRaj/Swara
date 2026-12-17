# net_loopback_test.py --netem, GitHub Actions ubuntu-latest, run 50033139793 (commit afec0d6), 2026-12-17

case (netem delay 20ms+-10ms loss 5%): pcmu plc=pitch
  [PASS] control port up
  [PASS] QUIT acknowledged over an impaired TCP connection
  [PASS] received + lost covers the stream -- sent 150 received 142 lost 8
  [PASS] measured loss near 5% -- 5.3%
  [PASS] measured jitter > 1 ms -- 7.33 ms
case (netem delay 20ms+-10ms loss 5%): opus:32000 plc=codec
  [PASS] control port up
  [PASS] QUIT acknowledged over an impaired TCP connection
  [PASS] received + lost covers the stream -- sent 150 received 137 lost 12
  [PASS] measured loss near 5% -- 8.1%
  [PASS] measured jitter > 1 ms -- 5.30 ms

| codec | netem | sent | received | lost | loss | late | RFC 3550 jitter (ms) | SNR (dB) |
|---|---|---:|---:|---:|---:|---:|---:|---:|
| PCMU | delay 20ms +/-10ms, loss 5% | 150 | 142 | 8 | 5.3% | 0 | 7.33 | 27.2 |
| Opus 32k | delay 20ms +/-10ms, loss 5% | 150 | 137 | 12 | 8.1% | 0 | 5.30 | 14.8 |
netem checks PASSED.
