"""Real-socket loopback test for the RTP/UDP tools.

Starts swara_rtp_recv (UDP media + TCP control), streams a test signal to
it with swara_rtp_send in real time, queries STATS over the TCP control
channel while the stream is running, then STOPs and QUITs, and checks:

  - every packet the sender put on the wire was received, and every packet
    the sender dropped was detected as lost (loss detection from sequence
    gaps is exact when nothing is late),
  - the receiver's output has the expected SNR against the input,
  - the control channel answered START / STATS / STOP / QUIT.

Runs one case per codec/loss setting and prints a Markdown table.
Exit status is non-zero if any check fails. Linux only (POSIX sockets).

With --netem (needs root and the sch_netem qdisc) the impairment comes from
the kernel instead: `tc qdisc add dev lo root netem delay 20ms 10ms loss 5%`
is applied to loopback for the duration of the run and the sender adds
none. The sender then cannot know which packets the kernel dropped, so the
checks are on consistency (received + lost covers the stream) and on the
measured loss and jitter being in the range netem was asked for. Exits 0
with a SKIP message if netem is unavailable.
"""
import json
import os
import socket
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ENGINE = os.path.dirname(HERE)
BIN = os.path.join(ENGINE, "build", "net")
AUDIO = os.path.join(ENGINE, "test_audio", "music_like.wav")

failures = []


def check(name, cond, detail=""):
    print(f"  [{'PASS' if cond else 'FAIL'}] {name}" + (f" -- {detail}" if detail else ""))
    if not cond:
        failures.append(name)


def ctl(port, cmd):
    with socket.create_connection(("127.0.0.1", port), timeout=5) as s:
        s.sendall((cmd + "\n").encode())
        buf = b""
        while not buf.endswith(b"\n"):
            chunk = s.recv(65536)
            if not chunk:
                break
            buf += chunk
    return json.loads(buf.decode())


def wait_port(port, timeout=5.0):
    t0 = time.time()
    while time.time() - t0 < timeout:
        try:
            socket.create_connection(("127.0.0.1", port), timeout=0.2).close()
            return True
        except OSError:
            time.sleep(0.05)
    return False


def run_case(codec, loss, jitter_ms, plc, media_port, ctl_port):
    out_wav = f"/tmp/swara_loopback_{codec.replace(':', '_')}_{loss}.wav"
    recv = subprocess.Popen(
        [os.path.join(BIN, "swara_rtp_recv"), "--port", str(media_port), "--ctl-port", str(ctl_port),
         "--codec", codec, "--playout-ms", "60", "--plc", plc, "--wait-start",
         "--output", out_wav, "--ref", AUDIO, "--first-seq", "1000"],
        stderr=subprocess.DEVNULL)
    try:
        check("control port up", wait_port(ctl_port))
        started = ctl(ctl_port, "START")
        check("START acknowledged", started.get("state") == "running")

        sender = subprocess.Popen(
            [os.path.join(BIN, "swara_rtp_send"), "--input", AUDIO, "--codec", codec,
             "--port", str(media_port), "--first-seq", "1000", "--loss", str(loss),
             "--jitter-ms", str(jitter_ms), "--seed", "7"],
            stdout=subprocess.PIPE, text=True)
        time.sleep(1.5)
        live = ctl(ctl_port, "STATS")  # mid-stream, over TCP
        check("STATS mid-stream", live.get("received", 0) > 0, f"received so far {live.get('received')}")
        sent = json.loads(sender.communicate(timeout=30)[0])
        time.sleep(0.2)  # let the last packets arrive
        final = ctl(ctl_port, "STOP")
        quit_reply = ctl(ctl_port, "QUIT")
        check("QUIT acknowledged", "received" in quit_reply)
        recv.wait(timeout=5)

        check("all sent packets received", final["received"] == sent["sent"],
              f"sent {sent['sent']} received {final['received']}")
        # gaps are detected between the first and last packet that arrived;
        # drops before the first / after the last one are invisible without RTCP
        check("every dropped packet detected as lost", final["lost"] == sent["dropped_detectable"],
              f"dropped {sent['dropped']} (detectable {sent['dropped_detectable']}) lost {final['lost']}")
        check("no parse errors / late packets", final["parse_errors"] == 0 and final["late"] == 0)
        check("output written", os.path.exists(out_wav))
        return {"codec": final["codec"], "loss": loss, "jitter": jitter_ms, "plc": plc, "sent": sent, "final": final}
    finally:
        if recv.poll() is None:
            recv.kill()


def netem_main():
    add = ["tc", "qdisc", "add", "dev", "lo", "root", "netem", "delay", "20ms", "10ms", "loss", "5%"]
    if subprocess.run(add, capture_output=True).returncode != 0:
        print("SKIP: tc netem is not available on this kernel")
        return 0
    rows = []
    try:
        for i, (codec, plc) in enumerate([("pcmu", "pitch"), ("opus:32000", "codec")]):
            print(f"case (netem delay 20ms+-10ms loss 5%): {codec} plc={plc}")
            mp, cp = 15104 + 2 * i, 15105 + 2 * i
            out_wav = f"/tmp/swara_netem_{i}.wav"
            recv = subprocess.Popen(
                [os.path.join(BIN, "swara_rtp_recv"), "--port", str(mp), "--ctl-port", str(cp), "--codec", codec,
                 "--playout-ms", "80", "--plc", plc, "--output", out_wav, "--ref", AUDIO, "--first-seq", "1000"],
                stderr=subprocess.DEVNULL)
            try:
                check("control port up", wait_port(cp, 10))
                sender = subprocess.run(
                    [os.path.join(BIN, "swara_rtp_send"), "--input", AUDIO, "--codec", codec, "--port", str(mp),
                     "--first-seq", "1000"], capture_output=True, text=True, timeout=60)
                sent = json.loads(sender.stdout)
                time.sleep(0.5)
                final = None
                for _ in range(5):  # the control connection itself crosses netem (5% loss): TCP retransmits
                    try:
                        final = ctl(cp, "QUIT")
                        break
                    except (OSError, ValueError):
                        time.sleep(0.5)
                check("QUIT acknowledged over an impaired TCP connection", final is not None)
                if final is None:
                    continue
                recv.wait(timeout=10)
                covered = final["received"] + final["lost"]
                check("received + lost covers the stream", sent["sent"] - 4 <= covered <= sent["sent"],
                      f"sent {sent['sent']} received {final['received']} lost {final['lost']}")
                lp = 100.0 * final["lost"] / max(1, covered)
                check("measured loss near 5%", 0.5 <= lp <= 15.0, f"{lp:.1f}%")
                check("measured jitter > 1 ms", final["jitter_ms"] > 1.0, f"{final['jitter_ms']:.2f} ms")
                rows.append((final, sent, lp))
            finally:
                if recv.poll() is None:
                    recv.kill()
    finally:
        subprocess.run(["tc", "qdisc", "del", "dev", "lo", "root"], capture_output=True)
    print()
    print("| codec | netem | sent | received | lost | loss | late | RFC 3550 jitter (ms) | SNR (dB) |")
    print("|---|---|---:|---:|---:|---:|---:|---:|---:|")
    for f, s, lp in rows:
        print(f"| {f['codec']} | delay 20ms +/-10ms, loss 5% | {s['sent']} | {f['received']} | {f['lost']} | "
              f"{lp:.1f}% | {f['late']} | {f['jitter_ms']:.2f} | {f.get('snr_db', 0):.1f} |")
    if failures:
        print(f"{len(failures)} check(s) FAILED: {failures}")
        return 1
    print("netem checks PASSED.")
    return 0


def main():
    if not os.path.exists(AUDIO):
        print("run tools/gen_test_signal.py first")
        return 2
    if "--netem" in sys.argv:
        return netem_main()
    cases = [("pcmu", 0, 0, "pitch"), ("pcmu", 5, 10, "pitch"), ("opus:32000", 0, 0, "codec"), ("opus:32000", 5, 10, "codec")]
    rows = []
    for i, (codec, loss, jit, plc) in enumerate(cases):
        print(f"case: {codec} loss={loss}% jitter=0-{jit} ms plc={plc}")
        rows.append(run_case(codec, loss, jit, plc, 15004 + 2 * i, 15005 + 2 * i))
        snr = rows[-1]["final"].get("snr_db", 0)
        floor = 30.0 if codec == "pcmu" and loss == 0 else 10.0
        check(f"SNR >= {floor} dB", snr >= floor, f"{snr:.1f} dB")

    print()
    print("| codec | sender loss | jitter | sent | dropped | received | lost (detected) | RFC 3550 jitter (ms) | SNR (dB) | stream time (s) |")
    print("|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|")
    for r in rows:
        s, f = r["sent"], r["final"]
        print(f"| {f['codec']} | {r['loss']}% | 0-{r['jitter']} ms | {s['sent'] + s['dropped']} | {s['dropped']} | "
              f"{f['received']} | {f['lost']} | {f['jitter_ms']:.2f} | {f.get('snr_db', 0):.1f} | {s['elapsed_s']:.2f} |")
    print()
    if failures:
        print(f"{len(failures)} check(s) FAILED: {failures}")
        return 1
    print("All loopback checks PASSED.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
