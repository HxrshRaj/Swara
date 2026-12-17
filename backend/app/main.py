import base64
import os
import shutil
import tempfile

from fastapi import FastAPI, File, Form, HTTPException, UploadFile
from fastapi.middleware.cors import CORSMiddleware
from fastapi.staticfiles import StaticFiles
from pydantic import BaseModel

from .engine_bridge import (
    EngineError, ENGINE_PATH, NETSIM_PATH, VALID_CODECS, VALID_EFFECTS, VALID_PLC,
    engine_available, netsim_available, run_engine, run_netsim,
)

app = FastAPI(title="Swara DSP API", description="Real-time audio DSP processing backend")

_cors_origins = os.environ.get("SWARA_CORS_ORIGINS", "*")
app.add_middleware(
    CORSMiddleware,
    allow_origins=["*"] if _cors_origins == "*" else _cors_origins.split(","),
    allow_methods=["*"],
    allow_headers=["*"],
)

MAX_UPLOAD_BYTES = 25 * 1024 * 1024  # 25 MB


class ProcessResponse(BaseModel):
    audio_base64: str
    stats: dict
    effects: list[str]
    buffer_size: int


@app.get("/api/health")
def health():
    return {
        "status": "ok",
        "engine_available": engine_available(),
        "engine_path": ENGINE_PATH,
        "netsim_available": netsim_available(),
    }


@app.get("/api/effects")
def list_effects():
    return {
        "effects": sorted(VALID_EFFECTS),
        "defaults": {
            "lp_cutoff": 4000.0, "lp_order": 4,
            "hp_cutoff": 300.0, "hp_order": 4,
            "delay_ms": 300.0, "delay_feedback": 0.35, "delay_mix": 0.35,
            "gate_frame": 1024, "gate_threshold_db": 10.0,
            "gate_floor_db": -26.0, "gate_knee_db": 6.0,
            "limiter_threshold": 0.89, "limiter_attack_ms": 1.0, "limiter_release_ms": 80.0,
        },
    }


@app.post("/api/process", response_model=ProcessResponse)
async def process_audio(
    file: UploadFile = File(...),
    effects: str = Form(..., description="Comma-separated effect names, e.g. 'lowpass,delay'"),
    buffer_size: int = Form(512),
    lp_cutoff: float | None = Form(None),
    lp_order: int | None = Form(None),
    hp_cutoff: float | None = Form(None),
    hp_order: int | None = Form(None),
    delay_ms: float | None = Form(None),
    delay_feedback: float | None = Form(None),
    delay_mix: float | None = Form(None),
    gate_frame: int | None = Form(None),
    gate_threshold_db: float | None = Form(None),
    gate_floor_db: float | None = Form(None),
    gate_knee_db: float | None = Form(None),
    limiter_threshold: float | None = Form(None),
    limiter_attack_ms: float | None = Form(None),
    limiter_release_ms: float | None = Form(None),
    benchmark: bool = Form(False),
    threaded: bool = Form(False),
):
    if not file.filename.lower().endswith(".wav"):
        raise HTTPException(400, "Only .wav files are supported")

    effect_list = [e.strip() for e in effects.split(",") if e.strip()]

    work_dir = tempfile.mkdtemp(prefix="swara_upload_")
    input_path = os.path.join(work_dir, "input.wav")
    try:
        size = 0
        with open(input_path, "wb") as f:
            while chunk := await file.read(1024 * 1024):
                size += len(chunk)
                if size > MAX_UPLOAD_BYTES:
                    raise HTTPException(413, "File too large (max 25 MB)")
                f.write(chunk)

        params = {
            "lp_cutoff": lp_cutoff, "lp_order": lp_order,
            "hp_cutoff": hp_cutoff, "hp_order": hp_order,
            "delay_ms": delay_ms, "delay_feedback": delay_feedback, "delay_mix": delay_mix,
            "gate_frame": gate_frame, "gate_threshold_db": gate_threshold_db,
            "gate_floor_db": gate_floor_db, "gate_knee_db": gate_knee_db,
            "limiter_threshold": limiter_threshold, "limiter_attack_ms": limiter_attack_ms,
            "limiter_release_ms": limiter_release_ms,
        }

        benchmark_sizes = [64, 128, 256, 512, 1024, 2048] if benchmark else None

        try:
            result = run_engine(
                input_path, effect_list, buffer_size=buffer_size,
                params=params, benchmark_sizes=benchmark_sizes, threaded=threaded,
            )
        except EngineError as e:
            raise HTTPException(500, str(e))

        with open(result.output_path, "rb") as f:
            audio_bytes = f.read()
        shutil.rmtree(os.path.dirname(result.output_path), ignore_errors=True)

        return ProcessResponse(
            audio_base64=base64.b64encode(audio_bytes).decode("ascii"),
            stats=result.stats,
            effects=effect_list,
            buffer_size=buffer_size,
        )
    finally:
        shutil.rmtree(work_dir, ignore_errors=True)


class NetworkResponse(BaseModel):
    audio_base64: str
    stats: dict


@app.get("/api/network/options")
def network_options():
    return {"codecs": sorted(VALID_CODECS), "plc": sorted(VALID_PLC), "available": netsim_available()}


@app.post("/api/network", response_model=NetworkResponse)
async def simulate_network(
    file: UploadFile = File(...),
    codec: str = Form("pcmu"),
    loss_pct: float = Form(0.0),
    jitter_ms: float = Form(10.0),
    delay_ms: float = Form(20.0),
    playout_ms: float = Form(60.0),
    reorder_pct: float = Form(0.0),
    plc: str = Form("pitch"),
    seed: int = Form(1),
):
    """Send the uploaded audio through RTP over a simulated network and return
    what the receiver plays out, with jitter / loss / codec statistics and the
    per-packet jitter and buffer-depth traces."""
    if not file.filename.lower().endswith(".wav"):
        raise HTTPException(400, "Only .wav files are supported")
    work_dir = tempfile.mkdtemp(prefix="swara_net_upload_")
    input_path = os.path.join(work_dir, "input.wav")
    try:
        size = 0
        with open(input_path, "wb") as f:
            while chunk := await file.read(1024 * 1024):
                size += len(chunk)
                if size > MAX_UPLOAD_BYTES:
                    raise HTTPException(413, "File too large (max 25 MB)")
                f.write(chunk)
        try:
            result = run_netsim(input_path, codec=codec, loss_pct=loss_pct, jitter_ms=jitter_ms,
                                delay_ms=delay_ms, playout_ms=playout_ms, reorder_pct=reorder_pct,
                                plc=plc, seed=seed)
        except EngineError as e:
            raise HTTPException(400 if "must be" in str(e) or "Unknown" in str(e) else 500, str(e))
        with open(result.output_path, "rb") as f:
            audio_bytes = f.read()
        shutil.rmtree(os.path.dirname(result.output_path), ignore_errors=True)
        return NetworkResponse(audio_base64=base64.b64encode(audio_bytes).decode("ascii"), stats=result.stats)
    finally:
        shutil.rmtree(work_dir, ignore_errors=True)


# In the deployed container the frontend is built and copied alongside the
# backend; mount it after the /api/* routes so those take precedence over
# the static-file catch-all. In local dev the dist/ directory won't exist
# (the frontend runs on its own Vite dev server instead), so this is a
# no-op there.
_FRONTEND_DIST = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "frontend", "dist")
if os.path.isdir(_FRONTEND_DIST):
    app.mount("/", StaticFiles(directory=_FRONTEND_DIST, html=True), name="frontend")
