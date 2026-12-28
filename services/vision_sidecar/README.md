# Optional External Vision Sidecar

Dargy works fully without this service. When enabled in **Settings -> External CV** (for example `http://<pc-lan-ip>:5055/recognize`), this lightweight HTTP service runs a **3-tier pipeline** with zero training data required:

1. **Local perceptual hashing (`ImageHash` + `Pillow`)** — matches user-supplied reference images offline instantly.
2. **Zero-shot Gemini Flash (optional, free tier)** — identifies arbitrary items when `GEMINI_API_KEY` is configured in `.env`.
3. **Local Ollama fallback (optional, offline)** — calls `qwen2.5vl:3b` at `http://127.0.0.1:11434` whenever Gemini is unavailable, unconfigured, or rate-limited (`HTTP 429`).

## Configuration (`.env`)
Copy `.env.example` in the repo root to `.env` and adjust as needed:
- `GEMINI_API_KEY=` — free key from <https://aistudio.google.com/apikey>
- `GEMINI_MODEL=gemini-3.8-flash`
- `OLLAMA_ENABLED=true`, `OLLAMA_URL=http://127.0.0.1:11434`, `OLLAMA_MODEL=qwen2.5vl:3b`
- `DARGY_CV_MODE=auto` (`auto`, `gemini`, `ollama`, or `local`)

## Run Locally
```powershell
python services/vision_sidecar/server.py
```

Check status:
```powershell
curl http://127.0.0.1:5055/health
```

Optional local reference JPEGs can be placed inside `services/vision_sidecar/references/` as `<item_id>.jpg` with an optional `metadata.json`:
```json
{
  "item-0001": { "name": "M4 Brass Standoffs", "category": "Electronics" }
}
```
