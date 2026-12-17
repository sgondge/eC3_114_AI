# eCook3 1.1.4 — Store-full aggregate and flash wear (10-year life)

Status: **implemented 2026-12-16 (D-16)** in the working tree of `fw_1.1.4`, not committed. Simulation: 37 WR checks pass; full suite 464 passed / 29 failed (before: 424 / 30; the 29 are among the earlier 30). Rev 2 (13:30): store no longer reports full after a LIFO drain from a full store; `cook -d` folds into the aggregate past capacity. **Keil build and bench test pending.**
Files: `EEPROM.c/.h`, `Payload.c`, `FSM.c`, `ota_backup.c`, `cli.c`, `MDK_ARMv5/linker.lin`; tests `qa/sim/tests_wr.inc` (new), `qa/sim/sim_fw.c`, `qa/sim/sim.h`, `qa/sim/tests.c`, `qa/sim/tests_t2.inc`, `qa/sim/tests_t11.inc`, `qa/sim/tests_bk.inc`.

## 1. Requirement

| ID | Requirement |
|---|---|
| R-1 | When the cooking store is full, the **last block** keeps updating: every new session is folded into one aggregate record (`pan 'A'`). No stored session is overwritten or lost. |
| R-2 | Upload is LIFO. When the aggregate exists it is the newest block: it is published **alone, as a `CookAgg` payload**, first. After its PUBACK the remaining blocks are published newest-first as normal `Cook` chunks. |
| R-3 | Sessions folded while the aggregate publish waits for PUBACK are kept (remainder), never erased with the acked part. |
| R-4 | No flash page used by the application may exceed the endurance budget within **10 years** of field use, in any connection strategy or payload mode, including a unit that never connects. |
| R-5 | No change of the store base `0x00019000`, record size (20 B) or IAP. Stores written by 1.1.0 – 1.1.3.1 are read as they are. |

**Endurance assumption:** 10,000 erase/program cycles per page (typical HT32 figure). Confirm against the *Flash Memory Characteristics* table of the HT32F54253 datasheet; the worst page in §4.2 is at 15 % of that.

## 2. What the tree already did (R-1, R-2, R-3)

Behaviour kept as it was:

- `FSM.c` – when `Emulated_EEPROM_Cook_Store_Full()` the session goes to `cookStoreFullFold()` instead of a new slot.
- `Payload.c` `sendCookingSessionsChunk()` – if the newest record is `'A'` it is sent alone as `CookAgg` (`count`, `avgPwrW`, `totalSecs`, `pwrC`, `PgWh`, `mid = cookAggMid()`); the next call continues with `Cook` chunks newest-first.
- `cookAggKeepRemainder()` – after the PUBACK, sessions folded during the wait are kept.
- Essential mode (`sendCookingSessionsAggregated`) adds the aggregate's totals as they are.

The problem was **how** the aggregate and the store were written.

## 3. Wear findings in the tree before D-16

| # | Page | Writer | Erases | 10-year count (5 / 20 sessions per day) |
|---|---|---|---|---|
| W1 | `0x0001F800` (last store page) | `Emulated_EEPROM_Overwrite_Last_Cook_Session()` | **1 per fold** once full (read 1 KB to stack, erase, rewrite) | Unit that never connects: **18,265 / 73,060** |
| W2 | `0x00018C00` (session counter word) | `Emulated_EEPROM_Write_Cooking_Session_Num()` after every store and every delete | **1 per count change** | Upload per session: **~36,500 / ~146,000** |
| W3 | `0x00019000` (first store page) | `cook_reclaim()` after every delete; writes restarted at slot 0 | 1 each time the store drained to empty | Upload per session: **18,265 / 73,060** |
| W4 | `0x00002C00` (serial, secret key, runtime params — IAP range) | `write_runtime_params()` | 1 per changed parameter; `lb` costs **2** (set + expiry) | `lb` 1/day → 7,300. A power cut between erase and rewrite **wipes serial + secret key**. **Not changed by D-16** (decision 3). |

Also: W1 exposed ~51 un-uploaded sessions to a power cut on every fold; two 1 KB page buffers on the stack; `storeFailedEraseRest()` (dead code, `failpub` never incremented) erased the whole store and rewrote it from heap; region `AP` in `linker.lin` had no size limit.

## 4. Design (as implemented)

### 4.1 Overview

1. **Ring store with lazy erase** (W3): new records continue after the last written slot and wrap; a page is erased only when the write position needs it. Each store page is erased about once per lap of the store.
2. **Aggregate journal page** (W1, W2): the aggregate lives in page `0x00018C00` (the retired counter page) as append-only snapshots. The page is erased once per 51 journal writes. No page with raw records is erased while it holds a live record.
3. **Counter word retired** (W2): sessions are counted by scanning (D-06).
4. **Linker guard:** `AP 0x00003000 0x00015C00`; an image that would reach `0x00018C00` fails to link.
5. `storeFailedEraseRest()`, `failpub`, `failedOffsets` removed.

### 4.2 Erase budget (10 years, 3,653 days), from the simulation

| Page | Measured | 10 years at 20 sessions/day | vs 10,000 |
|---|---|---|---|
| Worst store page, upload after every session | 14 in 20,000 sessions (WR-01) | ~52 | 0.5 % |
| Journal page, same run (`'E'` entries) | 7 in 20,000 | ~26 | 0.3 % |
| Journal page, unit that never connects | 98 in 5,000 folds (WR-02) | ~1,430 | 14 % |
| Store pages while full | 0 (WR-02) | 0 | — |
| Store / journal pages on reboot | 0 in 200 reboots (WR-10) | 0 | — |
| Counter page as counter | 0 | 0 | — |
| Params page `0x2C00` | unchanged (decision 3) | | |

### 4.3 Ring store (`EEPROM.c`)

Unchanged: area `0x00019000 – 0x0001FBFF`, 1,382 slots × 20 B, slot states FREE / LIVE / DEAD, delete = program word 0 to `0`, pan word written last.

**Layout facts:** 27 pages of 1 KB. Slots do not align to pages (1024 / 20 = 51.2); a slot can straddle two pages. A page may be erased only if **no LIVE slot overlaps it**. Bytes `0x0001FBF8 – 0x0001FBFF` are unused.

**State (RAM):** `g_cook_head` = next slot to write; `g_cook_live` = LIVE raw count. Order: circular from the head; "session index" stays "n-th LIVE record, oldest = 0".

**Invariant:** FREE slots only exist in the gap between the newest and the oldest record (pages are erased only next to the head, and only with no LIVE record in them). So **any** FREE slot is a valid head: starting the circular walk anywhere in the gap gives the same order.

**Boot (`cook_scan`):**

1. Read the journal first (§4.4); a still-LIVE `'E'` entry means an erase-ahead was cut: that page is erased again (nothing was written to it after the entry) and the entry killed.
2. Count LIVE slots.
3. All FREE → `head = 0` (factory reset, bootloader erase).
4. Any FREE run → `head` = start of the longest run.
5. No FREE slot at all → full store written linearly by 1.1.3.1 or older: order is slot 0 … 1381, `head` = slot after the newest LIVE record, so drained top pages can be reused.

**Write (`Emulated_EEPROM_Write_Cook_Session`)** — `cook_ensure_room()`, then write at the head (pan last), head + 1:

- Head slot DEAD: erase its page if no LIVE record overlaps it (erase-ahead), else step over it.
- Head FREE: OK if the next slot is FREE, or can be freed by an erase-ahead, or another FREE slot follows before the next LIVE one. That keeps at least one FREE slot after every write.
- Head on a LIVE slot (reached the oldest record), **or** head on the reserve FREE slot with no other way to keep one FREE slot: once per call, move the head back to just after the newest LIVE record. Records deleted newest-first (LIFO upload) can then be reused without a reboot. Still inside the gap.
- Otherwise the store is full.
- **Erase-ahead:** journal `'E'` entry naming the page → erase with IRQ off and `WDT_Restart()` → kill the entry.
- A slot whose write fails is retired (word 0 → 0) and skipped.

**Rev 2 fix (bench, 2026-12-16):** the first version moved the head back only in the LIVE-head case. After a full store was drained newest-first (1,381 → 1,103) the head sat on the reserve slot with the oldest record next, so the store reported full at 1,103 and every new session went into the aggregate. WR-13 reproduces it: now 254 of 278 new sessions are stored raw; the other 24 fold because their DEAD slots share a page with the newest remaining record and come back only when that page empties.

**Capacity:** a blank store takes 1,381 raw records (one slot stays FREE), then the aggregate starts. After a partial drain, DEAD slots that share a page with a LIVE record are reused only when that page empties; capacity is fully back after a complete drain (WR-12). "1382" is no longer a fixed index; the aggregate is the last block whatever the count.

**Delete (`Emulated_EEPROM_Delete_Cook_Sessions_Range`):** raw slots in the range → DEAD; if the range covers the newest index and an aggregate exists → journal tombstone. **No page is erased** (`cook_reclaim()` removed).

**Erase all** (factory reset, `cook -p`, OTA `fr`): erase the 27 store pages (blank ones skipped) and the journal page, write the journal magic, `head = 0`.

### 4.4 Aggregate journal (`0x00018C00 – 0x00018FFF`)

| Offset | Content |
|---|---|
| `+0x000` | magic `0x314A4741` ("AGJ1") |
| `+0x004 + 20·k`, k = 0…50 | entry k: same 20-byte packing and writer as a store slot (pan word last) |

Entry types: `'A'` aggregate snapshot (cumulative; `onT` = total s, `offT` = count, `pwr` = average W, `Ag` = Σ configured Wh, `Vg` = Σ measured Wh). `'T'` tombstone (no aggregate). `'E'` erase-ahead of the store page in `onT`, killed (word 0 → 0) when done. Anything else DEAD.

- **Current aggregate** = last LIVE `'A'`/`'T'` entry.
- **Write:** append; the previous entry is superseded, not killed, so a power cut leaves the old or the new state.
- **Compaction** when all 51 entries are used: erase the page, write the magic; for an `'E'` entry the current aggregate is written back as entry 0 first (an `'A'` or `'T'` replaces it anyway).
- **Boot:** word 0 ≠ magic (first boot after 1.1.3.1, after the bootloader erase) → erase the page if not blank, write the magic. The old counter value is discarded; a count of 65 is never taken for `'A'` (WR-07).

**Residual exposure:** a power cut inside a compaction (page erase + magic + new entry) loses the aggregate, never a raw record. WR-06: 6 of 24 cut positions. Only full units that keep folding compact with an aggregate present. Not gated on mains / battery: deferring would need the aggregate held in RAM. See decision 2.

### 4.5 API and callers

| Function | Behaviour |
|---|---|
| `Emulated_EEPROM_Read_Cooking_Session_Num()` | LIVE raw count + (aggregate ? 1 : 0) |
| `Emulated_EEPROM_Read_Cook_Session(i)` | `i` = raw count and aggregate exists → the journal snapshot; otherwise the i-th LIVE raw record |
| `Emulated_EEPROM_Read_Aggregate()` / `Write_Aggregate()` / `Delete_Aggregate()` | new; journal read / append snapshot / tombstone |
| `Emulated_EEPROM_Read_Last_Slot()`, `Emulated_EEPROM_Overwrite_Last_Cook_Session()` | kept as wrappers (`'A'` → journal, anything else → append) |
| `Emulated_EEPROM_Write_Cooking_Session_Num()` | no-op; its calls in `FSM.c`, `cli.c`, `ota_backup.c` removed |
| `Emulated_EEPROM_Read_Cooking_Session_Num_Flash()` | same as `Read_Cooking_Session_Num()` |
| `Emulated_EEPROM_Cook_Ring_Head()` | new; debug / tests |
| `intializeCookNum()` | `cook_scan()` only |

Callers:

- `cookStoreFullFold()`: no aggregate → a new one from this session alone (count 1); otherwise cumulative. **No raw record is touched** (decision 1).
- `cookAggKeepRemainder()`: reads the journal aggregate, writes the remainder as a new snapshot.
- `cookPublishAcked()` — **changed:** the aggregate is acknowledged through `Delete_Aggregate()` / the remainder, not through its index. All mode: aggregate alone. Essential mode: delete the `n−1` oldest raw records, then the aggregate (or keep the remainder). A raw session appended during the PUBACK wait can no longer be taken for the aggregate.
- `g_sent_is_agg` is set only when the journal holds an aggregate; a stray `'A'` record in the store is deleted by index like any record.
- `ota_backup.c`: backup reads through the index API (aggregate last). Restore: raw via `Write_Cook_Session`, `'A'` via `Write_Aggregate`.
- `cli.c` `cook -d N`: writes raw records while there is room; once the store is full the rest go through `cookStoreFullFold()`, the same path as a real session. Prints `Store full at n records, folding the rest into the aggregate` once, then `x dummy session(s) written, y folded into the aggregate (aggregate holds z). Records stored: n`. Every folded record is one journal write (a journal erase per 51); keep bench runs of thousands occasional.

### 4.6 Publish sequence when full (verified in WR-03)

```
store full: 1,381 raw + aggregate (count 19)
connect (Idle / Cooking / Error only)
  → CookAgg {count:19, …}            alone
  ← +CMQTTPUB ok  → tombstone (or remainder snapshot if folds arrived during the wait)
  → Cook [newest raw, next]           num_cooking_blocks per chunk, newest first
  ← ok → slots DEAD (no erase)
  … until empty, or the stove heads into ON/OFF
next session → ring write at head (erase-ahead only when the head reaches a DEAD page)
```

### 4.7 Debug logs (DC_COOK)

`ring head %u live %u agg %u` (boot), `erase-ahead page %x (head %u)`, `ring head back from %u to %u`, `store full: head %u, live %u` (once until room again), `agg journal compacted`, `agg deleted`, warnings `agg journal initialised`, `erase of page %x repeated`; errors on failed flash writes.

## 5. Tests

Simulation, `qa/sim/tests_wr.inc` (run `qa/sim/run.sh WR`). Flash model: erase counter per page, power cut before flash operation k.

| ID | What | Result 2026-12-16 |
|---|---|---|
| WR-01 | 20,000 sessions, each deleted at once; then 1,500 with a reboot every 10 | worst store page 14 erases, journal 7; with reboots worst page 2; no NOR violation |
| WR-02 | Never connects: full, then 5,000 folds; reboot | 0 store-page erases, 98 journal erases, aggregate 5,000, raw records kept in order, same after reboot |
| WR-03 | Full + 19 folded, connect | `CookAgg` count 19 alone, then `Cook` starting at the newest raw record, then older; journal aggregate gone after the PUBACK |
| WR-05 | Power cut at operations 0–15 of a store wrap (erase-ahead of page 0x19000 + writes) | no record lost or duplicated, order kept, writing continues, no NOR violation |
| WR-06 | Power cut at operations 0–23 of journal appends + compaction | aggregate old or new value, never corrupt; raw records untouched; lost in 6 runs (compaction window) |
| WR-07 | 1.1.3.1 stores: 500 records; 1,382 records with no FREE slot and counter = 65 | read in order, no false aggregate, journal initialised; folding when full; after a LIFO drain of 200, new raw records fit without a reboot |
| WR-10 | 100 reboots empty, 100 with 30 records | 0 erases |
| WR-11 | Factory erase with full store + aggregate | store and journal blank, magic, head 0, empty after reboot |
| WR-12 | Partial drains, wrap past slot 1381, reboot, LIFO drain, full drain | order kept across the wrap and the reboot; capacity back after a full drain |
| WR-13 | Full store, newest 278 deleted (LIFO), 278 new sessions, no reboot (bench case) | 254 stored raw, 24 folded, none lost, order kept |
| WR-04, -08, -09 | Remainder, essential mode, backup / restore | covered by existing T11-16, T2-ESS / T2-ESS17, BK-06 / BK-07 (pass) |

Existing tests updated for decision 1: R-07 (aggregate of the 2 sessions that did not fit, count = raw + 1, first upload `CookAgg` count 2), T11-15 (`cook -d 5000` after 7: 1,381 raw + aggregate of 3,626; checks NOR violations in the store only), BK-06 (titles). Helpers: `fw_add_sessions` stops at store full; `fw_add_agg` uses `Write_Aggregate`; new `fw_store_capacity`, `fw_store_full`, `fw_ring_head`, `fw_has_agg`, `fw_wr_*`.

Full suite before: 424 passed / 30 failed. After rev 2: 464 / 29; T11-15 now passes, the other 29 are the earlier known items (serial word in `eCooker.c` programmed over the simulated serial, and others). R-06, R-07 and T5-05 report NOR violations; all are at `0x2C00` (checked), none in the store or the journal.

Bench (device), to do: `cook -d 1400` on an empty store (expect 1,381 raw + an aggregate of 19), cook 3 real sessions, connect to the AWS IoT test client, check `CookAgg` then `Cook` order and values; in debug mode check `ring head` at boot and `erase-ahead` lines; read back `0x00018C00`.

## 6. Decisions

1. **Aggregate location — implemented as proposed:** aggregate in the journal page; the store keeps all raw sessions; the aggregate starts with the first session that does not fit. Same payloads as before.
2. **Journal compaction exposure — implemented without a power gate:** a power cut inside a compaction can lose the aggregate (not raw data). Fully safe needs a second free page; not available (image headroom).
3. **Params page (W4) — open.** How often is `lb` sent in the field? At 1/day it uses ~73 % of the budget, and every erase of that page risks the serial and secret key. Options: keep `lb_cap_until_epoch` in RAM only (cap ends at reboot), or log it in the journal page as another entry type. Decide together with IAP security.
4. **Linker guard — implemented:** `AP 0x00003000 0x00015C00` in `linker.lin` (the AP project's scatter file per `Project_54253.uvprojx`).

## 7. Code size and RAM

Estimate: ring + journal ≈ +0.8 KB; removed `cook_reclaim`, the counter and last-slot page rewrites, `storeFailedEraseRest` ≈ −0.6 KB. Stack: two 1 KB page buffers removed. **Not built in Keil yet:** confirm size from `HT32.map` after the `-O2` build; the new linker limit turns an overflow into a link error.
