# Sensor Calibration & Quantity Estimation

## 1. Load-Cell Noise Filtering & Stability Pipeline

1. **Non-Blocking Acquisition (`10 SPS` default on stock HX711)**:
   - Only read when `DOUT == LOW`. If `DOUT` stays unchanged/unready for `> 1500 ms`, transition sensor health to `DISCONNECTED`.
2. **Median-of-5 Spike Rejection**:
   - Filters impulsive electrical spikes (MOSFET switching, mechanical drawer bumps).
3. **Exponential Moving Average (EMA)**:
   - Smooths residual thermal/ADC jitter (`alpha` configurable, default `0.30`).
4. **Outlier Guard**:
   - Rejects physically impossible instantaneous jumps (`> 10,000 g` or saturated `0x7FFFFF` / `0x800000` ADC rail values -> `INVALID_READING`).
5. **Stability Window**:
   - A reading is marked `stable = true` only when the last `N` samples (default `N = 8`, ~0.8 s) fall within `±stability_band_g` (default `±0.5 g`).
   - Small fluctuations within `deadband_g` (default `0.4 g`) do **not** generate inventory events.

---

## 2. Tare and Calibration Formulas

- **Raw-to-Grams Conversion**:
  $$W_{\text{grams}} = \frac{\text{raw\_filtered} - \text{tare\_offset}}{\text{calibration\_factor}}$$
- **Tare Operation**: Captures current stable filtered raw reading as `tare_offset`.
- **Two-Step Scale Calibration**:
  1. Tare the empty drawer (`W_0 = 0 g`).
  2. Place a known reference mass $M_{\text{known}}$ (recommended `200 g – 1000 g`, e.g., `500.0 g`).
  3. Firmware computes:
     $$\text{calibration\_factor} = \frac{\text{raw\_with\_mass} - \text{tare\_offset}}{M_{\text{known}}}$$
  4. Persists `calibration_factor` and `tare_offset` to NVS (`sb_cal`).

---

## 3. Quantity Estimation & Honesty Rules

For a single known item type assigned to `drawer-1`:

$$\text{Estimated Quantity} = \operatorname{round}\!\left(\frac{\max(0,\, W_{\text{net}})}{W_{\text{unit}}}\right)$$

Where $W_{\text{net}} = W_{\text{grams}} - W_{\text{empty\_container}}$:
- **Residual Tolerance**:
  $$\text{residual\_ratio} = \frac{|W_{\text{net}} - (\text{qty} \times W_{\text{unit}})|}{W_{\text{unit}}}$$
  - If `residual_ratio <= 0.15` and scale is stable and item weight ≥ `2 × noise_floor`, confidence is high (`0.85–0.98`).
  - If `residual_ratio > 0.30`, or `W_unit` is very small relative to noise floor (e.g., `< 0.25 g` resistor on a 5 kg load cell), or multiple item types coexist in one drawer, firmware sets **`needs_verification = true`** and flags the result in the dashboard instead of guessing quantities.
- **No Silent Overwrites**: Data marked `source: "user_verified"` is never overwritten by low-confidence automated estimates.
