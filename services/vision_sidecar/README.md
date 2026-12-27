# Optional External Vision Sidecar

Dargy works fully without this service. When enabled in **Settings -> External CV** (for example `http://<pc-lan-ip>:5055/recognize`), this lightweight HTTP service matches incoming drawer JPEGs against user-supplied reference images using perceptual hashing (`ImageHash` + `Pillow`).

## Run Locally
```powershell
python services/vision_sidecar/server.py
```

Place reference JPEGs named `<item_id>.jpg` inside `services/vision_sidecar/references/` with an optional `metadata.json`:
```json
{
  "item-0001": { "category": "Electronics" }
}
```
