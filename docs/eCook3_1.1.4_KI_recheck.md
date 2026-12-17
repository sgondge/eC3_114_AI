# eCOOK3 1.1.4 — KI-01 to KI-06 re-check (REQ-24)

Date: 2026-12-16 | Branch: `fw_1.1.4` (working tree, after the `sscanf` removal) | Evidence: source review + host simulation `qa/sim/tests_ki.inc`, results in `qa/sim/results/fw_1.1.4_2026-12-16_KI_recheck.txt`

Tags: **[S]** stated by Sagar, **[V]** verified in source or simulation, **[E]** estimate. The simulation runs the real AP source against a modelled A7682E. It shows which AT commands the firmware sends and how often. It cannot show anything on the air (DNS packets, TCP segments, TLS records), so KI-02, KI-04 and KI-05 still need a PCAP from a bench unit to close.

## Summary

| KI | Issue | Status in 1.1.4 | Further change needed? |
|---|---|---|---|
| KI-01 | CLBS retry storm | **Done 2026-12-17.** At most 5 `AT+CLBS=4` per stove-on for the first 3 stove-ons that get no answer, then 1 per stove-on until CLBS answers again [V]. | No. The "never answered" streak is kept in RAM, not flash (see §1). |
| KI-02 | TCP ACK stall during TLS certificate delivery | MSS clamp `AT+CSOC="Mss",1240` is sent before every MQTT start (4 of 4 starts) [V]. | No firmware change. Confirm with one bench PCAP that the certificate no longer stalls. |
| KI-03 | Indefinite MQTT block retransmission | **Done 2026-12-17.** Unacknowledged blocks are kept (no data loss); the wait after each stop of 5 unconfirmed publishes now doubles: 10, 20, 40, 80, 160, then 320 min at most, back to 10 min after the next PUBACK [V]. | Root cause of the missed PUBACK (Blue) still open; the debug log shows every `+CMQTTPUB` result. |
| KI-04 | UART noise causing 10× TLS handshakes | The 10 ms inter-character delay patch is **still not in the AP source** [V]. 1.1.4 adds a different UART fix: wait for transmit-ring space and for TX to drain before the reply wait (`b90241b`). | Unknown until the patch is located. Sagar to say where the 10 ms patch lives (modem config? older branch?). |
| KI-05 | DNS storm, 20+ queries per reconnection | The firmware sends no DNS commands of its own (0 in a simulated day) [V]; name lookups happen inside the modem, once per `AT+CMQTTCONNECT`. 4 connects for 4 stove-ons on `on_demand` [V]. | No firmware lever beyond fewer connects. A PCAP is the only way to count real DNS queries per connect. |
| KI-06 | CLBS double call in secondary boot paths | **Fixed** [V]: exactly 1 `AT+CLBS=4` after power-on, 1 after an MCU reset, 0 after a stove OFF/ON (cache + `gsmNetworkReadyForClbs()` gate). | No. |

## 1. KI-01 — CLBS retry storm

**Code [V].** `Utils.c` `extractCoordinatesFromCLBSInternal()`: `AT+CLBS=0` then `AT+CLBS=4`, results cached 300 s (success) / 60 s (failure), at most `CLBS_MAX_MODEM_ATTEMPTS` = 5 modem calls, counter `g_clbs_modem_attempt_count`. The counter is reset by `resetEpochRetryStateOnGSMReset()` (`RTC.c:290`), which runs whenever the modem is powered again. `RTC.c __init__RTCEpoch()` keeps its own 5-try budget with a 60 s gap and a 24 h resync; it shares the modem budget above.

**Simulation [V]** (`m_clbs_ok = 0`, modem always answers `+CLBS: 1`):

| Scenario | `AT+CLBS=4` |
|---|---|
| 3 h, stove switched on again after each 10 min idle shut-off (18 stove-ons) | 90 (5 per stove-on) |
| 10 stove ON/OFF cycles | 50 (5 per cycle) |
| 5 MCU resets | 25 (5 per boot) |

The unbounded storm of the original finding is gone. What is left: the original root cause list named a missing `clbs_has_ever_succeeded` flag [S: prior notes]; there is still no such flag, so a unit in a no-coverage area spends 5 CLBS calls on every stove-on for its whole life. With 4 meals a day that is about 20 failing calls a day [E]; each `AT+CLBS=4` waits up to 8 s for the modem.

**Recommendation.** Keep a "CLBS has never succeeded" count in the runtime parameters (no new flash page; one byte). After, say, 3 stove-ons with no success, use 1 attempt per stove-on instead of 5, and go back to 5 after any success. Epoch then comes from `AT+CCLK` / device time as it does today when CLBS fails.

**Implemented 2026-12-17, in RAM instead of flash** (`Utils.c`, `g_clbs_fail_streak`). `resetCLBSModemAttemptCount()` runs at every modem power-up / stove-on; if that cycle used CLBS and got no answer, the streak goes up. From 3 on, the budget is 1 call per cycle; any `+CLBS: 0,…` answer sets it back to 0. RAM rather than flash because the MCU is battery backed (MCU resets are rare), it needs no runtime-parameter layout change and it writes nothing to the IAP-range page that holds the serial and key. After an MCU reset the unit starts again with 5 tries for 3 stove-ons. Simulation (KI-01): 3 h with 18 stove-ons, CLBS never answering: 30 calls (was 90); when CLBS answers again the single try gets the location; 10 ON/OFF cycles: 10 (was 50).

## 2. KI-02 — TCP ACK stall during TLS certificate delivery

**Code [V].** `gsm.c gsmApplyA7682eUpstreamTcpMssClamp()` sends `AT+CSOC="Mss",1240`; `Payload.c` calls it in the MQTT start sequence before `AT+CSSLCFG` and `AT+CMQTTSTART`.

**Simulation [V].** 4 clamps for 4 MQTT starts and 4 TLS set-ups over 4 stove-ons.

**Open.** Whether the clamp actually ends the stall is a property of the network path. One bench PCAP (Onomondo trace) of a cold connect should show the 4-level certificate chain arriving without the retransmission pattern of the original finding.

## 3. KI-03 — Indefinite MQTT block retransmission

**Code [V].** 1.1.4 changes the publish logic: every payload is marked sent only on its own `+CMQTTPUB: 0,0` [S]; one publish in flight at a time; `AT+CMQTTPUB` written once per publish; after a failed or unanswered publish the next try waits, with 5 tries then a 600 s back-off (`Payload.c`). Blocks are never deleted without the PUBACK [S].

**Simulation [V]** (always_on, `+CMQTTPUB` never arrives, 2 sessions stored, 3 h):
- the same 2 sessions were published 57 times (19 per hour);
- both stayed in flash (no loss);
- once PUBACKs came back, both were delivered and erased within 15 min.

So the retransmission is now bounded in rate but not in lifetime, which is the "Blue" pattern on the dashboard (stove keeps resending the same stored data; root cause believed to be missed PUBACK [S]). Cost while it lasts: 19 resends per hour of a chunk of about 260 bytes (two sessions) plus MQTT/TLS framing, roughly 5–8 KB per connected hour [E], against the 1.5 MB/month target.

**Done 2026-12-17: growing back-off** (a variant of option 2 that cannot strand data for a day). `Payload.c cookPublishStop()`: the wait after each stop doubles from 600 s up to 19,200 s (320 min) and goes back to 600 s on the next acknowledged cook publish. About 25 resends a day instead of about 450 when the PUBACK never comes; once PUBACKs come back the data goes at the next try, at most 320 min later. Simulation (KI-03, 3 h): 25 resends (was 57), delivered and erased after PUBACKs returned. The constants are `COOK_UPLOAD_BACKOFF_S` and `COOK_STOPS_DOUBLING_MAX`.

**Options considered:**
1. Accept as is. Every resend carries the same `mid`, so the backend can drop duplicates; the data volume is the remaining cost.
2. Add a per-block resend budget per UTC day (for example 10), after which the block waits for the next day. No data is deleted.
3. Find why the PUBACK is missed (the Blue root cause); that removes the resends instead of limiting them. The debug mode now logs every `+CMQTTPUB` result, so a bench unit on the AWS IoT test client can show it.

## 4. KI-04 — UART noise causing 10× TLS handshakes

**Code [V].** No 10 ms inter-character delay exists in `utilities/UART0.c` or `project/AP`. The send path waits for ring space, waits for the TX ring to drain (bounded 120 ms) and then waits 42 ms for the reply. The repository history here starts at 2026-11-25, so the original patch is not in it. Same as handover-brief item U-22.

**Checked again 2026-12-17:** not on any branch of the repository (`main`, `fw_1.1.4`, both remotes) and not in the commit messages. **Needed from Sagar.** Where the validated 10 ms patch lives (another branch, a modem setting, or the IAP build). Until then, KI-04 cannot be called fixed from the source.

## 5. KI-05 — DNS storm

**Code [V].** No `AT+CDNS*` or other DNS command anywhere in the AP source. The broker name is resolved by the modem inside `AT+CMQTTCONNECT`.

**Simulation [V].** A day of 4 meals on `on_demand`: 4 `AT+CMQTTCONNECT`, 1 `AT+NETOPEN`, 0 DNS commands. Connects stay at one per stove-on, so the firmware no longer drives repeated reconnects that would multiply lookups.

**Open.** "20+ queries per reconnection" can only come from the modem's own resolver (retries, AAAA + A, or a short TTL). That needs a PCAP. If it is still there, the firmware-side mitigation would be to connect by IP (with SNI) or to pin a DNS server with `AT+CDNSCFG`; neither is recommended without a trace.

## 6. KI-06 — CLBS double call in secondary boot paths

**Code [V].** `NET_STEP_CLBS` calls `fetchCLBSEpochTime()` (one modem call) and then `extractCoordinatesFromCLBS()`, which takes the 60 s / 300 s cache. The `main.c` epoch path uses the CLBS epoch already obtained instead of calling again; the location path runs only while `clbs.success` is false.

**Simulation [V].** 1 `AT+CLBS=4` from power-on to 10 min connected; 1 after an MCU reset; 0 after a stove OFF/ON.

## 7. How to repeat

```
bash qa/sim/run.sh KI-0       # all KI scenarios, about 4 min
```

`qa/sim/sim.h` and `qa/sim/sim_modem.c` gained a small counter (`ki_pat` / `ki_cnt`) that counts AT lines by prefix. It only counts and changes no modem reply, so the other scenarios are not affected.
