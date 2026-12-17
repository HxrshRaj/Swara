import { useState } from "react";

// Sends the chosen audio through engine/src/net: encode -> RTP -> simulated
// network (loss, delay, jitter, reordering) -> jitter buffer -> decode with
// packet-loss concealment. The backend runs the C++ swara_netsim binary and
// returns the received audio plus jitter / loss / codec stats and per-packet
// traces, which are drawn below.

const CODECS = [
  { key: "pcmu", label: "G.711 µ-law (8 kHz, 64 kbit/s)" },
  { key: "opus:16000", label: "Opus 16 kbit/s (48 kHz)" },
  { key: "opus:32000", label: "Opus 32 kbit/s (48 kHz)" },
  { key: "opus:64000", label: "Opus 64 kbit/s (48 kHz)" },
];

const PLC = [
  { key: "pitch", label: "Pitch-synchronous repeat" },
  { key: "fade", label: "Repeat last frame, fading" },
  { key: "codec", label: "Codec PLC (Opus only)" },
  { key: "zero", label: "Silence" },
];

function Trace({ xs, ys, label, unit, color }) {
  if (!xs?.length) return null;
  const w = 560, h = 90, pad = 4;
  const x0 = xs[0], x1 = xs[xs.length - 1] || x0 + 1;
  const yMax = Math.max(...ys, 1e-9);
  const pts = xs
    .map((x, i) => {
      const px = pad + ((x - x0) / (x1 - x0 || 1)) * (w - 2 * pad);
      const py = h - pad - (ys[i] / yMax) * (h - 2 * pad);
      return `${px.toFixed(1)},${py.toFixed(1)}`;
    })
    .join(" ");
  return (
    <figure className="net-trace">
      <figcaption>
        {label} — max {yMax.toFixed(2)} {unit}
      </figcaption>
      <svg viewBox={`0 0 ${w} ${h}`} role="img" aria-label={label}>
        <polyline points={pts} fill="none" stroke={color} strokeWidth="1.5" />
      </svg>
    </figure>
  );
}

export default function NetworkPanel({ apiUrl, sources }) {
  const [source, setSource] = useState("original");
  const [codec, setCodec] = useState("pcmu");
  const [lossPct, setLossPct] = useState(5);
  const [jitterMs, setJitterMs] = useState(10);
  const [delayMs, setDelayMs] = useState(20);
  const [playoutMs, setPlayoutMs] = useState(60);
  const [reorderPct, setReorderPct] = useState(0);
  const [plc, setPlc] = useState("pitch");
  const [loading, setLoading] = useState(false);
  const [error, setError] = useState(null);
  const [result, setResult] = useState(null);
  const [receivedUrl, setReceivedUrl] = useState(null);

  const blob = sources[source];

  async function run() {
    if (!blob) {
      setError("Choose a .wav file first.");
      return;
    }
    setLoading(true);
    setError(null);
    const form = new FormData();
    form.append("file", blob, "input.wav");
    form.append("codec", codec);
    form.append("loss_pct", String(lossPct));
    form.append("jitter_ms", String(jitterMs));
    form.append("delay_ms", String(delayMs));
    form.append("playout_ms", String(playoutMs));
    form.append("reorder_pct", String(reorderPct));
    form.append("plc", plc);
    try {
      const res = await fetch(`${apiUrl}/api/network`, { method: "POST", body: form });
      if (!res.ok) {
        const body = await res.json().catch(() => ({}));
        throw new Error(body.detail || `Request failed (${res.status})`);
      }
      const data = await res.json();
      const bytes = Uint8Array.from(atob(data.audio_base64), (c) => c.charCodeAt(0));
      setReceivedUrl(URL.createObjectURL(new Blob([bytes], { type: "audio/wav" })));
      setResult(data.stats);
    } catch (e) {
      setError(e.message || String(e));
    } finally {
      setLoading(false);
    }
  }

  const s = result;
  return (
    <section className="panel">
      <h3>Network</h3>
      <p className="latency-note">
        RTP over a simulated network (RFC 3550 packets, 20 ms frames), then a
        jitter buffer and packet-loss concealment — the same C++ code as the
        UDP tools in <code>engine/src/net</code>, run in virtual time.
      </p>
      <div className="params-grid">
        <label>
          Audio
          <select value={source} onChange={(e) => setSource(e.target.value)}>
            <option value="original">Original upload</option>
            <option value="processed" disabled={!sources.processed}>Processed output</option>
          </select>
        </label>
        <label>
          Codec
          <select value={codec} onChange={(e) => setCodec(e.target.value)}>
            {CODECS.map((c) => <option key={c.key} value={c.key}>{c.label}</option>)}
          </select>
        </label>
        <label>
          Packet loss (%)
          <input type="number" min={0} max={50} step={1} value={lossPct}
                 onChange={(e) => setLossPct(Number(e.target.value))} />
        </label>
        <label>
          Jitter, extra delay 0..N (ms)
          <input type="number" min={0} max={500} value={jitterMs}
                 onChange={(e) => setJitterMs(Number(e.target.value))} />
        </label>
        <label>
          One-way delay (ms)
          <input type="number" min={0} max={1000} value={delayMs}
                 onChange={(e) => setDelayMs(Number(e.target.value))} />
        </label>
        <label>
          Jitter-buffer playout delay (ms)
          <input type="number" min={0} max={1000} value={playoutMs}
                 onChange={(e) => setPlayoutMs(Number(e.target.value))} />
        </label>
        <label>
          Reordering (%)
          <input type="number" min={0} max={50} value={reorderPct}
                 onChange={(e) => setReorderPct(Number(e.target.value))} />
        </label>
        <label>
          Concealment
          <select value={plc} onChange={(e) => setPlc(e.target.value)}>
            {PLC.map((p) => <option key={p.key} value={p.key}>{p.label}</option>)}
          </select>
        </label>
      </div>
      <button onClick={run} disabled={loading || !blob}>
        {loading ? "Streaming…" : "Send over network"}
      </button>
      {error && <p className="error">{error}</p>}

      {s && (
        <div className="net-results">
          <div>
            <h3>Received</h3>
            {receivedUrl && <audio controls src={receivedUrl} />}
          </div>
          <table>
            <tbody>
              <tr><td>Codec</td><td>{s.codec} @ {s.clock_rate} Hz, PLC: {s.plc}</td></tr>
              <tr><td>Packets sent / received</td><td>{s.sent} / {s.received}</td></tr>
              <tr><td>Dropped by network</td><td>{s.dropped_by_network}</td></tr>
              <tr><td>Frames lost (concealed)</td><td>{s.lost} ({s.loss_pct.toFixed(2)}%)</td></tr>
              <tr><td>Late (missed playout)</td><td>{s.late}</td></tr>
              <tr><td>Reordered arrivals</td><td>{s.reordered}</td></tr>
              <tr><td>Interarrival jitter (RFC 3550)</td><td>{s.jitter_mean_ms.toFixed(2)} ms mean, {s.jitter_ms.toFixed(2)} ms at end</td></tr>
              <tr><td>Network delay</td><td>{s.net_delay_mean_ms.toFixed(1)} ms mean, {s.net_delay_max_ms.toFixed(1)} ms max</td></tr>
              <tr><td>End-to-end latency</td><td>{s.end_to_end_ms.toFixed(1)} ms</td></tr>
              <tr><td>SNR vs. sent audio</td><td>{s.snr_db.toFixed(1)} dB</td></tr>
              <tr><td>Bitrate (payload / on the wire)</td><td>{s.payload_kbps.toFixed(1)} / {s.wire_kbps.toFixed(1)} kbit/s</td></tr>
              <tr><td>Encode / decode per frame</td><td>{s.encode_us_mean.toFixed(1)} / {s.decode_us_mean.toFixed(1)} µs</td></tr>
            </tbody>
          </table>
          <Trace xs={s.arrival_s} ys={s.jitter_trace_ms} label="Interarrival jitter per packet" unit="ms" color="#4f8cff" />
          <Trace xs={s.arrival_s} ys={s.depth_trace} label="Jitter-buffer depth per packet" unit="packets" color="#22b07d" />
          <p className="latency-hint">
            SNR is a waveform measure: it rewards concealment that stays in
            phase and penalises perceptual codecs, so compare settings, not
            codecs, with it.
          </p>
        </div>
      )}
    </section>
  );
}
