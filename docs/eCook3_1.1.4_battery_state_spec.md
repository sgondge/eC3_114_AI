# eCOOK3 1.1.4 — Battery Voltage & Charge-State Detection Spec

| | |
|---|---|
| Status | Draft r5 (2026-12-14) — decisions D1–D6 made; cell data and charger schematic (U401–U405) added; open: PA7 divider node, BQ297xy variant, IVREF datasheet values |
| Branch | `fw_1.1.4` |
| Replaces | `batVoltage.c`, `getBatV()` (Utils.c), ADC ISR body (ht32f5xxxx_01_it.c), `writeBatLevel()` (LEDC.c), BatV build in `send24Hrs()` (Payload.c) |
| Hardware | HT32F54253 ADC CH9 on PA7 (battery divider), PD0 = BQ25071 `CHG`, 1 × 18650 LiFePO4 1500 mAh (NX / Enix ACL9011) |

Goal: report a **correct battery voltage** and a **reliable battery state**: charging / discharging / full / empty / connected / disconnected, on all fielded hardware, with no hardware change required.

---

## 1. What is wrong today

| # | Where | Problem | Effect in the field |
|---|---|---|---|
| B1 | `batVoltage.c` `ADC_Configuration()` | ADC runs in **continuous mode** with EOC interrupt enabled. | The ADC ISR fires after every conversion — tens of thousands of interrupts per second at priority 2, all the time the MCU is awake. CPU load and jitter for no benefit. |
| B2 | `batVoltage.c` | `ADC_SamplingTimeConfig(HT_ADC, 0)` — minimum sample time on a resistor-divider source. | The sample capacitor does not settle → reading biased low and noisy. This is most likely why `getBatV()` uses a fudged 3.2 V reference instead of 3.3 V. |
| B3 | `Utils.c getBatV()` | Scale = `code/4095 × 3.2 × 2`. Hard-coded "Vref" of 3.2 V and ideal 2:1 divider. | Absolute error depends on the actual VDDA (LDO tolerance) and divider tolerance; not calibrated per board. Cannot be trusted to ±50 mV, which matters on a flat LiFePO4 curve. |
| B4 | `getBatV()` | Single raw sample, no averaging or filtering. Reads whatever the last conversion was. | Value jumps with modem TX bursts and noise. |
| B5 | `getBatV()` | Returns `0.0` (and leaves BatV at 0) until the first EOC; `gBATV_SingleEOC` is never cleared. | Meta can carry `"0.00X1"` (passes the 0–4.2 range check). Value is never marked stale. |
| B6 | `send24Hrs()` | Voltage is read **when meta is built** — normally right after power-on, while the charger is driving the cell or the modem is transmitting. | The reported number is charger voltage (3.5–3.7 V) or a TX dip, not battery condition. |
| B7 | `send24Hrs()` / docs | `Bat_CHG = GPIO_ReadInBit(PD0)` is sent raw: `X1` = not charging, `X0` = charging. This is the intended meaning (confirmed). | Firmware is right; `eCOOK3_Firmware_Specification.md` §8.2 and the ATEC data-infrastructure doc describe `X1` as charging — **docs need correcting**, not firmware. |
| B8 | `GPIO.c` | PD0 has no internal pull-up — **not a bug**: the board has an external 10 kΩ pull-up (confirmed). | None. |
| B9 | `send24Hrs()` | `CHG` high-Z means **any** of: full, no input power, battery absent-and-floating, charger in UVLO. No other input is used. | "Full", "on battery" and "no battery" are indistinguishable. |
| B10 | `LEDC.c writeBatLevel()` | Linear % between 2.6 V and 3.5 V. | LiFePO4 sits at 3.2–3.3 V for ~80 % of its capacity, and at 3.5–3.7 V whenever the charger is on. Display shows ~70–100 % almost always, 100 % while charging. Also the unreachable `else` branch writes digit 1 twice. |

## 2. BQ25071 behaviour the design relies on

Values from the TI BQ25071 datasheet (SLUSBK6), Electrical Characteristics.

| Parameter | Min | Typ | Max | Use in firmware |
|---|---|---|---|---|
| VBAT(OVCH) — fast charge ends, CHG → high-Z | 3.62 V | 3.70 V | 3.78 V | Upper bound of a healthy reading; > 3.85 V = sense fault |
| VBAT(REG) — output regulated here after full | 3.455 V | 3.50 V | 3.545 V | Input present + full ⇒ BAT ≈ 3.5 V |
| V(RCH) — recharge restarts below (absolute) | 3.1 V | 3.3 V | 3.5 V | CHG high-Z + input + V < 3.05 V ⇒ charger not working |
| V(LOWV) — precharge below | 0.5 V | 0.7 V | 0.9 V | Deeply discharged cell |
| Charge termination current | — | — | — | **None.** No taper; full = reaching OVCH |
| Safety timer | — | — | — | **None.** Firmware must supply one |

### 2.1 Cell: NX ACL9011, 18650 LiFePO4 (Enix datasheet V1, 2014-10-06)

| Parameter | Value | Use in firmware |
|---|---|---|
| Capacity | 1500 mAh nominal (1450–1550) | Charge timeout (§5.4) |
| Nominal voltage | 3.2 V | — |
| Charge cut-off voltage | 3.65 ± 0.05 V | Healthy upper limit; see note below |
| Charge cut-off current | 0.01 C (15 mA) | Not usable — BQ25071 has no termination current |
| Discharge cut-off | 2.5 V | EMPTY 2.80 V and CRITICAL 2.60 V stay above it |
| Internal resistance | ≤ 60 mΩ | TX-burst sag on battery ≈ 60–100 mV incl. wiring ⇒ 250 mV `HIGH_ESR` threshold (§5.3) has margin |
| Max continuous / pulse discharge | 4.5 A / 10 A for 5 s | No firmware limit needed |
| Charge temperature | 0 – 55 °C | See hardware note |
| Discharge temperature | −20 – 60 °C | — |

From the 0.5 C curves: discharge plateau ≈ 3.20–3.30 V from ~10 % to ~90 % used, knee to 2.5 V in the last ~5 %; charge plateau ≈ 3.30–3.40 V, rising sharply to cut-off only at the very end. Voltage rises only ~100 mV across most of a charge, which shapes the stall rule in §5.4.

The datasheet also lists "Charge voltage 4.2 ± 0.05 V". That is a Li-ion value and contradicts the 3.65 V cut-off on the same sheet and the charge curve; treat 3.65 V as correct and confirm with the supplier.

Hardware notes (not firmware):
- BQ25071 VBAT(OVCH) is 3.70 V typ / 3.78 V max, at or above the cell's 3.65 ± 0.05 V cut-off. The charger only touches OVCH briefly before dropping to the 3.50 V float, so this is a short overshoot, but it is outside the cell spec at the charger's upper tolerance.
- Cell must not charge above 55 °C. The device sits next to an induction hob. If TS is wired to fixed resistors (no NTC), nothing stops charging when hot. Worth checking (§10 item 5).

### 2.2 BQ25071 CHG pin truth table

| Charger condition | CHG |
|---|---|
| Precharge / fast charge | **Low** |
| Reached OVCH (full), relaxing/float at VBAT(REG) | High-Z |
| Fell below V(RCH) → new cycle | Low |
| Battery NTC (TS) hot/cold fault — charging suspended | **Low (still says "charging")** |
| Input below UVLO / no input | High-Z |

No PGOOD pin.

Consequences:
- **CHG low ⇒ input is present** (always true). CHG low does *not* guarantee current is flowing (TS fault).
- **CHG high-Z needs a second signal** to tell full from on-battery. We use the existing mains detection (§4.2).
- With input present and no cell, the cell node is held at ~3.5 V by the charger. Statically this looks like "full" (§5.3).

### 2.3 Board power path (from the charger schematic, U401–U405)

| Part | Function | What it means for firmware |
|---|---|---|
| U401 BQ25071, IN = `EXTERNAL_5V_SUPPLY` | Charger; OUT/BAT → `Lithium CELL+` | Charger input = external 5 V, which goes off with mains |
| R404 10 kΩ on ISET, EN tied to GND (as drawn) | ISET mode, input limit = 1000 A·Ω / 10 kΩ | **Charge current ≈ 100 mA** (90–110 mA). See §2.4 |
| R401 10 kΩ CHG → +3V3, net `BAT_CHG` | CHG status | PD0 = high when not charging, low when charging |
| R403 490 kΩ (LDO→TS), R405 100 kΩ (TS→GND), C405; net `Lithium CELL_NTC` on TS | TI's "TS not used" divider; TS ≈ 17 % of V(LDO), inside the 12.5–25 % window | **No temperature protection** unless an NTC is fitted (§10 item 5) |
| U403 BQ297xy + U402 DMN2053 in `Lithium CELL−` | Cell protector (over-charge, over-discharge, over-current) | If it trips, the cell is disconnected — firmware sees the same as no battery |
| Q401/Q402 DMP1045U back-to-back P-FETs, gates on `EXTERNAL_5V_SUPPLY` with R412 10 kΩ to GND; D401 Schottky from 5 V | **External power path.** 5 V present → P-FETs off, system runs from 5 V through D401. 5 V absent → gates pulled low, P-FETs on, system runs from the cell | With mains on, the **cell carries no system load**: all charger current goes into the cell, and modem TX does not load the cell |
| U404 TPS63070 buck-boost → U405 NCP115 3.3 V LDO | System supply | MCU VDD/VDDA from the LDO |

Consequences for this spec:
- With mains on, the cell node only sees the charger, the protector and the PA7 divider (~9 µA). A missing cell does **not** cause CHG chatter or TX sag there, so the dynamic checks planned in draft r4 do not work. §5.3 is rewritten around reset cause.
- With mains off, the MCU runs from the cell, so "running" ⇒ a cell is connected and the protector is closed.
- The TX-burst capture is still useful **on battery** as a cell-health check (`HIGH_ESR`, §5.3).

### 2.4 Charge current and charge time
K(ISET) = 900 / 1000 / 1100 A·Ω (min/typ/max), valid for R(ISET) 1–10 kΩ. With 10 kΩ: **90 / 100 / 110 mA** — the lowest current the ISET range supports. Because of the power path, all of it goes into the cell.

| | Value |
|---|---|
| Full charge from empty (1500 mAh) | ≈ 15 h at 100 mA, ≈ 17 h at 90 mA |
| Charge rate | ≈ 0.07 C |
| Voltage rise on the plateau | ≈ 100 mV over ~13 h ⇒ ≈ 7–8 mV/h |

Hardware note: at ~100 mA a cell drained by a long outage needs most of a day on mains to refill. If stoves are unplugged between meals this may never complete. Not a firmware issue; worth knowing when reading `BatS` data from the field.

## 3. Measurement chain (new)

### 3.1 ADC configuration
- **One-shot, software-triggered, polled.** No continuous mode, no ADC interrupt. Remove `NVIC_EnableIRQ(ADC_IRQn)` and empty the ISR body (keep the symbol).
- Sample time: `ADC_SamplingTimeConfig(HT_ADC, 63)` (start value; raise to 127/255 if readings change with sample time — see test T2).
- Enable the internal reference: `ADC_VREFConfig(HT_ADC, ADC_VREF_2V5); ADC_VREFCmd(HT_ADC, ENABLE);` and wait for it to settle (check the HT32F54253 datasheet for the startup time; use ≥ 1 ms until confirmed).
- Channels used: `ADC_CH_9` (PA7, battery divider) and `ADC_CH_IVREF` (= 12 on HT32F54243/53).

### 3.2 VDDA-independent conversion
VDDA comes from the 3.3 V LDO and is not exact. Measure the internal 2.5 V reference on the same ADC and take the ratio:

```
mV_bat = (code_ch9 × IVREF_mV × DIV_NUM) / (code_ivref × DIV_DEN)
```

- `IVREF_mV` = 2500, `DIV_NUM/DIV_DEN` = 2/1 (divider 200 kΩ / 200 kΩ, confirmed). Source impedance seen by the ADC is 100 kΩ, which is why the sample time must not be 0 (B2); ST = 63 gives far more than the ~10 µs settling this needs at any ADCLK in use. Divider drain from the cell ≈ 9 µA.
- Integer math only: 4095 × 2500 × 2 = 20.5 M, fits `uint32_t`.
- No factory calibration (D5). Accuracy is set by IVREF tolerance + divider resistor tolerance; T1 measures what that gives in practice.

### 3.3 Sampling and filtering
Per measurement tick (`bat_sample()`, ~2–3 ms blocking at typical ADCLK, fine for the main loop):
1. Select CH9, discard first conversion.
2. Take 8 conversions of CH9 → drop min and max → mean of 6.
3. Take 4 conversions of IVREF → mean.
4. Convert to mV (§3.2). Reject the tick if `code_ivref` is outside its plausible window (VDDA must be 3.0–3.6 V).

Then:
- `mv_inst` = this tick's value.
- `mv_filt` = IIR, `mv_filt += (mv_inst − mv_filt) / 8` at a 1 s tick (τ ≈ 8 s). Initialise to the first valid `mv_inst`.
- `mv_min_win`, `mv_max_win` over a 60 s window (for ripple / sag).
- `mv_rest` = **rest voltage**: copy of `mv_filt` captured when *discharging*, modem not transmitting for ≥ 10 min, and ≥ 30 min since charging stopped. Stored with `rest_ts` (device_time). This is the only voltage that maps to state of charge.

Cadence:
- 1 s tick while awake (`bftm0_ct` based, non-blocking scheduler in main loop).
- Immediately after deep-sleep wake (ADC clock is gated during sleep; `ADC_Configuration()` is already re-run on wake — move the reference enable there too).
- **TX burst capture (on battery only)**: when the modem is about to publish (hook where `AT+CMQTTPUB` is issued) and `!input_present`, run a fast burst: 128 single conversions of CH9 back-to-back (~3–5 ms), record min. Used only for the cell-health check (§5.3), never reported as BatV. With mains on the cell is not loaded by the modem (§2.3), so the burst is skipped.

Validity:
- `valid = false` until the first good tick. Consumers must check it — no more `0.00`.
- `age` tracked; a value older than 10 s is stale (e.g. right after wake).

## 4. Inputs to the state machine

### 4.1 CHG (PD0)
- External 10 kΩ pull-up is fitted (confirmed); leave the internal pull resistor disabled. Pin high = CHG high-Z = not charging; pin low = charging.
- Sample every 10 ms (main loop / BFTM tick), debounce 3 samples → `chg_active` (true = pin low).
- Count edges in a sliding 60 s window → `chg_edges_60s` (diagnostic only — logged and shown by the CLI; not used for state decisions since the power path removed the chatter signature, §2.3).
- `chg_low_since` timestamp for the charge timer.

### 4.2 Input present (mains)
Reuse what 1.1.4 already has, no new hardware:
```
input_present =
    chg_active                                   // CHG low is only possible with input
 || (pb2_seen_high && pb2_status)                // new boards: 5 V detect on PB2
 || (isStoveI2cConnected() && !turnOff)          // legacy: power board alive on I2C
```
`input_known = chg_active || pb2_seen_high || isStoveI2cConnected()`. If nothing is known (factory bench, no stove), the state machine uses voltage only and can report `UNKNOWN` input.

**Confirmed:** the BQ25071 IN supply goes off when mains goes off. So "mains off" ⇔ "charger input off", and CHG high-Z with mains off always means running on battery.

## 5. Battery state machine

### 5.1 States (reported as one digit)

| Code | State | Meaning |
|---|---|---|
| 0 | `BAT_UNKNOWN` | No valid sample yet / inputs not known |
| 1 | `BAT_DISCHARGING` | No input; running on battery |
| 2 | `BAT_CHARGING` | Input present, CHG low, voltage behaving like a charging cell |
| 3 | `BAT_FULL` | Input present, CHG high-Z, V ≥ 3.40 V |
| 4 | `BAT_IDLE` | Input present, CHG high-Z, 3.05 V ≤ V < 3.40 V (waiting for recharge threshold) |
| 5 | `BAT_LOW` | Discharging and `mv_filt` ≤ 3.00 V |
| 6 | `BAT_EMPTY` | Discharging and `mv_filt` ≤ 2.80 V (flag `CRITICAL` at ≤ 2.60 V) |
| 7 | `BAT_CHARGE_FAULT` | Charger says charging but nothing is happening, or charger idle when it should charge (§5.4) |
| 8 | `BAT_ABSENT` | No cell, or cell disconnected by the protector (U403) — §5.3 |
| 9 | `BAT_SENSE_FAULT` | Reading implausible: < 1.50 V or > 3.85 V while the MCU is running |

"Connected / disconnected" = state ≠ 8 and ≠ 9 (and ≠ 0).

### 5.2 Transition rules (evaluated every 1 s)
All thresholds are `#define`s in `battery.h`, have ≥ 30 mV hysteresis, and need the condition to hold for the debounce time before the state changes.

| Priority | Condition | → State | Debounce |
|---|---|---|---|
| 1 | `mv_filt < 1500 || mv_filt > 3850` | SENSE_FAULT | 5 s |
| 2 | Absent detector true (§5.3) | ABSENT | — (detector has its own) |
| 3 | Charge-fault detector true (§5.4) | CHARGE_FAULT | — |
| 4 | `chg_active` | CHARGING | 3 s |
| 5 | `input_present && !chg_active && mv_filt ≥ 3400` | FULL | 30 s |
| 6 | `input_present && !chg_active && mv_filt ≥ 3050` | IDLE | 30 s |
| 7 | `!input_present && mv_filt ≤ 2800` (exit at > 2900) | EMPTY | 30 s |
| 8 | `!input_present && mv_filt ≤ 3000` (exit at > 3080) | LOW | 30 s |
| 9 | `!input_present` | DISCHARGING | 3 s |
| 10 | otherwise | UNKNOWN | — |

LOW/EMPTY use `mv_filt`, which includes load sag. With this cell (≤ 60 mΩ) the sag at light load is a few mV, so LOW 3.00 V sits at the end of the plateau and EMPTY 2.80 V on the knee, both above the 2.5 V cut-off. Tune from a real discharge log (test T6).

### 5.3 Battery absent detection

Because of the power path (§2.3):
- **Mains off:** the MCU runs from the cell. If firmware is running, the cell is there. ABSENT is impossible.
- **Mains on:** the system runs from 5 V. A missing cell leaves the cell node held at ~3.5 V by the charger with no load — statically identical to a full cell. Neither CHG chatter nor TX sag occurs.

What *does* give it away: with a cell connected, the MCU never loses power when mains goes off and comes back (the P-FETs hand over to the cell). With no cell, or the protector open, every mains-off is a full power loss and every mains-on is a **power-on reset**.

**Rule A — power-on reset with mains present.** At boot `bat_init()` reads the reset flags (`RSTCU_GetResetFlagStatus(RSTCU_FLAG_PORST)`; the IAP does not clear them), then clears them. If PORST is set **and** `input_present` within the first 10 s ⇒ `BAT_ABSENT`, flag `ABSENT_POR`.
- First install with a cell and no mains boots on the cell (`input_present` false) ⇒ not flagged.
- First install with cell and mains together is also a POR with mains. To avoid a false ABSENT here, Rule A is cleared by Rule C below, and the state is only reported after a 5 min confirmation (`BatS` shows ABSENT only after 5 min).

**Rule B — voltage with POR.** Supporting evidence used in the confirmation window: after a POR with mains, no cell ⇒ CHG high-Z and `mv_filt` already at 3.45–3.55 V (charger float) within seconds of boot. A real cell below V(RCH) (3.1–3.5 V) shows CHG low and a voltage well below 3.45 V. If CHG is low for ≥ 60 s at any time, a cell is taking charge ⇒ clear.

**Rule C — clear.** ABSENT clears when (a) CHG low continuously ≥ 60 s (a cell is charging), or (b) mains goes off and the MCU keeps running (`input_present` falls and we are still alive 5 s later — only possible with a cell).

**Known false positive:** a healthy cell above V(RCH) (≈ 3.3 V+) fitted and powered for the first time together with mains may leave CHG high-Z (the datasheet does not say whether a cycle starts at power-up above V(RCH)), so Rule C(a) never fires and ABSENT is reported until the first mains-off clears it via C(b). Only affects first install / service with mains connected; T7c checks which way the charger behaves.

**Limitation (state in docs):** a cell removed **while mains is on** cannot be detected until the next mains-off (when the device loses power) and the following mains-on (Rule A). A full cell at float and an empty slot read the same. A real fix needs hardware (EN under MCU control to pause charging for ~2 s — without a cell the 23 µF on the node discharges into the divider at ~0.4 V/s, a cell holds; or a pack NTC on TS).

**Cell health on battery (HIGH_ESR).** On battery the modem TX burst loads the cell. Expected sag with a healthy cell ≤ 60 mΩ plus wiring at ~1 A peak: ≈ 60–100 mV. `mv_filt − burst_min ≥ 250 mV` on two consecutive publishes ⇒ set flag `HIGH_ESR` (cell ageing or poor contact). State is not changed.

### 5.4 Charge fault detection (firmware safety timer)
The BQ25071 has no timer and keeps CHG low during a TS fault.
- **Stalled:** `chg_active` continuously for ≥ 4 h **and** `mv_filt` changed by ≤ +5 mV over that 4 h window **and** `mv_filt < 3400` ⇒ CHARGE_FAULT, flag `STALLED` (TS fault — only possible if an NTC is fitted — or charger thermal fold-back). At ~100 mA the plateau rises only ≈ 7–8 mV/h (§2.4), so a 4 h window expects ≈ 30 mV; 5 mV leaves margin. System load is not a cause: with mains on the cell carries none (§2.3). Confirm in T4.
- **Timeout:** `chg_active` continuously for > `BAT_CHG_TIMEOUT_MIN` ⇒ CHARGE_FAULT, flag `TIMEOUT`.
  `BAT_CHG_TIMEOUT_MIN = 1.5 × 1500 mAh × 60 / BAT_ICHG_MA`. With R404 = 10 kΩ, `BAT_ICHG_MA` = 90 (minimum of K(ISET) tolerance) ⇒ **1500 min (25 h)**. The timer counts only while `chg_active`; it pauses (does not reset) across mains-off periods shorter than 1 h and resets on FULL, so a charge spread over several days of mains use is not flagged.
- **Not charging:** `input_present && !chg_active && mv_filt < 3050` for ≥ 2 min ⇒ CHARGE_FAULT, flag `NO_CHARGE` (should have restarted at V(RCH); charger in UVLO/OVP/thermal off, or input detection wrong).
- Clear when CHG/voltage behave normally for 5 min, or on input removal.

### 5.5 Level bars (display only)
Based on `mv_rest` if it is < 6 h old, else `mv_filt` while discharging. Starting values (LiFePO4, 25 °C, light load), to be tuned from T6:

| Bars | Voltage |
|---|---|
| 4 | ≥ 3.32 V |
| 3 | ≥ 3.27 V |
| 2 | ≥ 3.22 V |
| 1 | ≥ 3.10 V |
| 0 (blink) | < 3.10 V |

No percentage is reported anywhere — voltage cannot give a meaningful % on this chemistry.

## 6. Module design

New `battery.c / battery.h` (replaces `batVoltage.c`; `getBatV()` becomes a thin wrapper for existing callers).

```c
typedef enum { BAT_UNKNOWN=0, BAT_DISCHARGING, BAT_CHARGING, BAT_FULL, BAT_IDLE,
               BAT_LOW, BAT_EMPTY, BAT_CHARGE_FAULT, BAT_ABSENT, BAT_SENSE_FAULT } bat_state_t;

#define BATF_CRITICAL  0x01
#define BATF_STALLED   0x02
#define BATF_TIMEOUT   0x04
#define BATF_NO_CHARGE 0x08
#define BATF_HIGH_ESR  0x10
#define BATF_INPUT_UNK 0x20
#define BATF_ABSENT_POR 0x40   /* ABSENT raised by power-on reset with mains (§5.3) */

typedef struct {
    bool        valid;
    uint16_t    mv;          /* mv_filt */
    uint16_t    mv_rest;     /* 0 = none captured */
    uint32_t    rest_ts;
    bat_state_t state;
    uint8_t     flags;
    bool        chg_active;
    bool        input_present;
} bat_info_t;

void  bat_init(void);              /* ADC + IVREF + PD0 input; reads and clears RSTCU reset flags (§5.3) */
void  bat_on_wake(void);           /* re-arm after deep sleep, mark stale */
void  bat_task(void);              /* call every main-loop pass; self-schedules 10 ms / 1 s */
void  bat_tx_burst_capture(void);  /* call just before AT+CMQTTPUB; no-op when mains present */
const bat_info_t* bat_get(void);
bool  bat_ota_allowed(void);       /* §7.1 */
bool  bat_iap_handover_allowed(void); /* §7.2 last check: mains on, or >= 3100 mV and no fault */
const char* bat_state_name(bat_state_t s);   /* for DLOG / CLI */
float getBatV(void);               /* legacy: returns mv/1000.0f, 0 if !valid */
```

- No floats inside the module; float only in the legacy wrapper.
- RAM ≈ 60 B, flash ≈ 1.5–2 KB at -O2 (fits the 1.1.4 memory plan).
- State changes logged with `DLOG(DC_PWR, "bat %s->%s mv=%u chg=%u in=%u fl=%02x", …)`; a 60 s summary line in debug mode gives the characterisation data for T6.
- CLI (factory mode): `bat` prints `bat_info_t` + raw ADC codes (CH9, IVREF). No calibration command.

Call sites:
| File | Change |
|---|---|
| `main.c` | `bat_init()` instead of `ADC_Configuration()`; `bat_task()` in the main loop; drop ADC NVIC enable |
| `TouchFunction.c` (wake path) | `bat_on_wake()` instead of `ADC_Configuration()` |
| `ht32f5xxxx_01_it.c` | Empty the ADC ISR |
| `Payload.c send24Hrs()` | Use `bat_get()`; format per §7; never emit a value when `!valid` |
| `Payload.c` / GSM publish path | `bat_tx_burst_capture()` before `AT+CMQTTPUB` |
| `FSM.c` LOCK long-press | `writeBatState(bat_get())` instead of `writeBatLevel(getBatV())` |
| `LEDC.c` | New `writeBatState()` (§8); remove old linear-% code |
| `ota_commands.c` / `main.c` OTA flow | `bat_ota_allowed()` at each checkpoint in §7.2; stricter `bat_iap_handover_allowed()` right before jumping to IAP |

## 7. Payload

Decided (D1, 2026-12-14):
- **`BatV` unchanged in format and meaning**: `"%.2fX%d"`, flag = **1 not charging, 0 charging** (same as all fielded firmware). Flag source = debounced `chg_active` (`X0` when `chg_active`, else `X1`). Voltage = `mv_filt` (now correct). `"NA"` if `!valid` — never `0.00`.
- **New field `BatS` added in 1.1.4**: `"BatS":"<state>X<flags hex>X<rest V>X<rest age h>"`, e.g. `"BatS":"1X00X3.29X4"`. `state` = §5.1 code, `flags` = `BATF_*` bits, rest V `"0.00"` and age `0` when no rest voltage captured since boot. Placed in `"stat"` after `BatV`. About 25 bytes once per meta; check the 512-byte meta buffer still has margin with the longest `sid`/`loc`.

Meta example:
```json
"stat":{"BatV":"3.31X1","BatS":"1X00X3.29X4","STL":"1X0X0","stvcnt":"5"}
```

Docs to correct: `eCOOK3_Firmware_Specification.md` §8.2 and the ATEC data-infrastructure doc (meta payload, `"BatV": "3.66X1" // ... charging status`) — state that X1 = not charging, X0 = charging, and add `BatS`.

### 7.1 OTA gate (D3, decided)
`bat_ota_allowed()` returns true when:
- `input_present` (mains on), **or**
- state ∈ {DISCHARGING, FULL, IDLE, CHARGING} — i.e. **not** LOW, EMPTY, CHARGE_FAULT, ABSENT, SENSE_FAULT, UNKNOWN.

When false: do not start the download/IAP; keep the OTA request pending and re-check on the next attempt (mains returning or a better battery state allows it). Log `DLOG(DC_PWR, "ota blocked: bat %s", …)`. Gate applies before the cooking-block backup step too, so a blocked OTA never leaves a half-done backup. Existing OTA status reporting should carry a "blocked by battery" reason if the status format has room (otherwise log only).

Note: on battery ABSENT is impossible and UNKNOWN only occurs before the first valid sample, so in practice the gate blocks LOW/EMPTY/fault cases on battery. With mains on, OTA is always allowed (system runs from 5 V); if mains drops mid-OTA the P-FETs hand the system to the cell, and §7.2 decides from there.

### 7.2 Brick protection during OTA (D2)
The gate in §7.1 is checked at **every** point where OTA moves to a riskier step, not only at the start:

| Checkpoint | If `bat_ota_allowed()` is false |
|---|---|
| Before starting the download | Don't start; request stays pending |
| Before the cooking-block backup to the GSM module | Don't start the backup; request stays pending |
| During download (checked every 1 s by `bat_task`) | Stop the download cleanly; nothing in MCU flash has been touched; request stays pending and restarts from the beginning later |
| **Last check, immediately before handing over to IAP (flash erase/program)** | Do not hand over. Stricter rule here: mains on, **or** on battery with `mv_filt ≥ 3100 mV` and no fault flag. Request stays pending |

Rationale: the AP image is erased and programmed by the IAP, which cannot be changed on fielded units, so a power loss after handover can leave no valid application. Everything up to handover is reversible; the last check is the one that prevents bricking. On this cell 3.10 V is still on the discharge plateau (a few % capacity left at worst, i.e. tens of mAh), far more than an IAP run needs at tens of mA for under a minute, and 600 mV above the 2.5 V cut-off. At ≤ 60 mΩ the IAP load causes only a few mV of sag. The modem is not transmitting during IAP programming, so the sag seen during download does not apply there.

Mains dropping **after** handover cannot be stopped by firmware; with the margin above, the battery carries the IAP to completion. Test T16 measures how long programming takes on battery and the voltage drop over it.

### 7.3 Empty battery behaviour (D2)
LOW and EMPTY change nothing about how the stove works: cooking, keys, display, data storage and uploads all stay as they are (cooking needs mains anyway, and with mains on the battery is charging). The only effects of LOW/EMPTY are:
- OTA blocked (§7.1, §7.2);
- `BatS` state and the LOCK display (§8).

## 8. Display (LOCK long-press)

| State | 7-seg |
|---|---|
| DISCHARGING / LOW | Bars from §5.5 (existing 0-pattern style); LOW blinks |
| CHARGING | Bars fill animation, 1 step / 500 ms |
| FULL / IDLE | 4 bars steady |
| EMPTY, ABSENT, CHARGE_FAULT, SENSE_FAULT | `[   _]` — digits 1–3 blank, digit 4 bottom segment only — **blinking for 5 s**, then back to the previous display (D6) |
| UNKNOWN | `----` |

`[   _]` uses the same pattern for all four states; the payload `BatS` tells them apart.

## 9. Decisions

| ID | Question | Decision |
|---|---|---|
| D1 | Payload flag meaning and `BatS` | **Decided:** keep X1 = not charging, X0 = charging; add `BatS` in 1.1.4 (§7) |
| D3 | OTA gate | **Decided:** OTA only when mains on, or battery not LOW/EMPTY/faulted (§7.1) |
| D2 | Empty battery behaviour | **Decided:** stove stays fully functional; empty/low only blocks OTA, with brick protection at every OTA step (§7.2, §7.3) |
| D4 | Charge-fault and absent visible to the user? | Payload + LOCK display only; no unprompted alarms in 1.1.4 |
| D5 | Factory calibration | **Decided:** none |
| D6 | 7-seg for EMPTY / ABSENT / FAULT | **Decided:** `[   _]` blinking for 5 s (§8) |

## 10. Hardware facts

1. ~~Divider on PA7~~ — **confirmed 200 kΩ / 200 kΩ (2:1)**. Still useful: resistor tolerance (1 %?) and whether a filter cap sits on PA7.
2. ~~CHG pull-up~~ — **confirmed external 10 kΩ on PD0.**
3. ~~Charger IN source~~ — **confirmed: goes off with mains.**
4. BQ25071 EN — tied to GND as drawn (ISET mode). Confirm on the layout; if it were floating the charger would run in USB500 mode (~467 mA) and `BAT_CHG_TIMEOUT_MIN` changes.
5. TS — R403 490 kΩ / R405 100 kΩ (TI "TS not used" values) with net `Lithium CELL_NTC`. As fitted there is **no over-temperature charge protection**; the cell must not charge above 55 °C. If an NTC is ever fitted on `Lithium CELL_NTC`, the 490k/100k divider must be redesigned — a typical 10 kΩ NTC in parallel with R405 pulls TS below V(HOT) and charging would never start.
6. ~~Cell / ISET~~ — **confirmed NX ACL9011 1500 mAh; R404 = 10 kΩ ⇒ ~100 mA** (§2.4).
7. HT32F54253 IVREF accuracy and start-up time (datasheet).
8. **PA7 divider node** — confirm it sits on `Lithium CELL+` (cell side). If it were on the system rail after the P-FETs, it would read 5 V-derived voltage with mains on.
9. **U403 BQ297xy variant** — check its over-discharge (and over-charge) thresholds suit LiFePO4. Many BQ297xy variants are Li-ion parts (over-charge ~4.2–4.3 V, over-discharge 2.5–2.8 V). If over-discharge is above 2.80 V, the protector cuts the cell before firmware reaches EMPTY; firmware then sees a POR on the next mains-on and reports ABSENT (§5.3).

For the next board revision: route BQ25071 EN to an MCU GPIO (lets firmware pause charging for ~2 s to test for a cell with mains on, §5.3), and fit a proper NTC network on TS (temperature protection; an open NTC also shows a missing pack). `EXTERNAL_5V_SUPPLY` to an MCU input (divider) would give a direct "mains present" signal on legacy boards that lack PB2.

## 11. Tests

| ID | Test | Pass |
|---|---|---|
| T1 | Bench PSU in place of cell (through 1 Ω), sweep 2.6–3.7 V, mains off | `mv` within ±30 mV of DMM at every step (no calibration) |
| T2 | Repeat T1 with sample time 63 / 127 / 255 | Readings differ < 5 mV (else raise sample time) |
| T3 | Vary VDDA 3.1–3.5 V (if the LDO can be bypassed) | `mv` changes < 10 mV |
| T4 | Real cell, mains on from ~10 % SOC (≈ 3.0 V) to full | CHARGING → FULL; CHG edge count stays < 3/h; BatV flag X0 while charging, X1 once FULL; log charge time (expect ~15 h at ~100 mA) and the worst 4 h voltage rise on the plateau (must stay > 5 mV, else retune §5.4); peak voltage at OVCH recorded; measure actual charge current |
| T5 | Mains off at FULL | FULL → DISCHARGING within 5 s; `mv_rest` captured after the rest conditions |
| T6 | Full discharge on battery with debug mode logging | LOW and EMPTY trigger; log used to tune §5.2 / §5.5 thresholds |
| T7 | No cell fitted, apply mains (POR) | ABSENT after the 5 min confirmation, `BATF_ABSENT_POR` set |
| T7b | Cell fitted, mains on, then remove mains | Device keeps running on cell; any ABSENT clears; no POR on next mains-on |
| T7c | Cell at ~3.0 V and mains applied together (first install) | Short ABSENT candidate cleared by Rule C (CHG low ≥ 60 s); never reported |
| T7d | Remove cell while mains on | Documented limitation: stays FULL/IDLE until next mains cycle, then ABSENT |
| T7e | On battery, cell with added series resistance (~0.3 Ω) during publish | `HIGH_ESR` flag set after two publishes |
| T8 | Force TS out of window (short R405) while charging | CHARGE_FAULT/STALLED after 4 h |
| T9 | Disconnect PA7 divider (or ground it) | SENSE_FAULT |
| T10 | Deep sleep / wake cycles | No stale value reported; first post-wake value within 1 s |
| T11 | ADC interrupt count (debug counter) | Zero ADC IRQs after the change |
| T12 | Meta payload on AWS IoT test client | `BatV` and `BatS` match CLI `bat` output; `BatV` flag X0 while charging, X1 otherwise |
| T14 | OTA request on battery at LOW (PSU at 2.95 V, mains off) | OTA not started, no backup written, "ota blocked" logged; same request proceeds once mains is on |
| T15 | OTA request with mains on and battery LOW | OTA proceeds |
| T16 | Mains off, battery at 3.15 V, run a full OTA to completion on battery | IAP completes; log programming time and voltage minimum during it |
| T17 | Mains off during download, battery drops to LOW (PSU ramp) | Download stops, no handover to IAP, app keeps running, request pending; completes after mains returns |
| T18 | Battery at 3.05 V on battery, OTA reaches handover check | Handover refused (below 3.10 V), "ota blocked" logged |
| T19 | Mains off, battery LOW/EMPTY | Stove UI, keys, storage and uploads behave normally |
| T20 | LOCK long-press at EMPTY, with no battery (mains on), and with TS fault | `[   _]` blinks 5 s then display restores |
| T13 | Host sim (`qa/sim/`): feed synthetic voltage/CHG traces into `bat_task()` | All transitions in §5.2–5.4 hit, including hysteresis and debounce |
