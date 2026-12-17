"""API tests for the Network endpoint (needs engine/build/net/swara_netsim).

    pip install -r backend/requirements.txt -r backend/requirements-dev.txt
    make -C engine net
    pytest backend/tests
"""
import io
import math
import struct
import wave

import pytest
from fastapi.testclient import TestClient

from backend.app.main import app
from backend.app.engine_bridge import netsim_available

client = TestClient(app)
pytestmark = pytest.mark.skipif(not netsim_available(), reason="swara_netsim not built (make -C engine net)")


def tone_wav(seconds=2.0, rate=44100, hz=440.0):
    n = int(seconds * rate)
    frames = b"".join(struct.pack("<h", int(12000 * math.sin(2 * math.pi * hz * i / rate))) for i in range(n))
    buf = io.BytesIO()
    with wave.open(buf, "wb") as w:
        w.setnchannels(1)
        w.setsampwidth(2)
        w.setframerate(rate)
        w.writeframes(frames)
    return buf.getvalue()


def post(**form):
    return client.post("/api/network", files={"file": ("t.wav", tone_wav(), "audio/wav")}, data=form)


def test_health_reports_netsim():
    assert client.get("/api/health").json()["netsim_available"] is True


def test_clean_network_has_no_loss():
    r = post(codec="pcmu", loss_pct="0", jitter_ms="10", playout_ms="60")
    assert r.status_code == 200
    s = r.json()["stats"]
    assert s["frames"] == 100 and s["lost"] == 0 and s["late"] == 0
    assert s["snr_db"] > 30
    assert len(s["jitter_trace_ms"]) == s["received"] == len(s["depth_trace"])
    assert r.json()["audio_base64"]


def test_loss_is_detected_and_concealed():
    s = post(codec="opus:32000", loss_pct="10", plc="codec", seed="3").json()["stats"]
    assert s["dropped_by_network"] > 0
    assert s["lost"] == s["dropped_by_network"]
    assert 0 < s["concealed"] <= s["lost"]  # frames before the first arrival are silence, not PLC


def test_rejects_bad_parameters():
    assert post(codec="mp3").status_code == 400
    assert post(loss_pct="80").status_code == 400
    assert post(plc="magic").status_code == 400
    r = client.post("/api/network", files={"file": ("t.txt", b"hello", "text/plain")})
    assert r.status_code == 400
