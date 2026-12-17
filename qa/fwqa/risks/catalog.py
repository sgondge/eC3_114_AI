"""The 13 firmware-specific risk scenarios of the eCook3 product.

Each risk carries what a reviewer needs: trigger condition, base risk level, impact, mitigation and proposed test coverage. It
also carries the *evidence probes* the agent runs on every analysis (static findings, FSM issues, source patterns) and the regex that
maps the existing simulator tests (by ID or title) to the risk, so coverage can be computed instead of claimed.

Probe types
  finding : static findings with one of `rules` (optionally restricted by `file` / `func` regex)  -> defect evidence
  fsm     : FSM validator issues with one of `codes`                                                 -> defect evidence
  present : source regex matches (sites)                                                            -> context (informational)
  absent  : defect evidence when `regex` matches nowhere in `files` (a missing mitigation)
  defect  : every regex match is defect evidence (e.g. a forbidden construct)
"""
from __future__ import annotations

from dataclasses import asdict, dataclass, field
from typing import Any


@dataclass
class ProposedTest:
    id: str
    title: str
    kind: str                      # functional | negative | stress | fault | regression
    how: str                       # how to realise it (sim knob / host C unit / model test)
    faults: list[str] = field(default_factory=list)


@dataclass
class Risk:
    id: str
    name: str
    trigger: str
    level: str                     # base level: CRITICAL | HIGH | MEDIUM | LOW
    impact: str
    mitigation: str
    proposed: list[ProposedTest]
    probes: list[dict[str, Any]] = field(default_factory=list)
    sim_match: str = ""            # regex over "<id> <title>" of discovered sim tests
    faults: list[str] = field(default_factory=list)

    def to_dict(self) -> dict[str, Any]:
        return asdict(self)


RISKS: list[Risk] = [
    Risk("RISK-01", "Device never reconnects to the cloud",
         "Cellular/MQTT session lost (coverage hole, broker restart, SIM or APN problem) and the connection state machine does not return "
         "to CONNECTING, or a guard (mqttConnectAllowed, stove state) keeps blocking it.",
         "HIGH",
         "Sessions and errors are only stored locally; the fleet silently stops reporting and the store fills up and starts folding into the aggregate.",
         "Every non-CONNECTED conn state must own an exit with a bounded timer; a watchdog on 'time since last successful publish' power-cycles the modem; "
         "a minimum reconnect attempt every N minutes regardless of back-off.",
         [ProposedTest("RISK-01/T1", "Network lost for 6 h with the stove on then off: device reconnects within the back-off ceiling after coverage returns", "fault",
                       "S->m_net_fault = NF_NO_SIGNAL for 6 h; then NF_NONE; assert fw_conn_state()==CONNECTED", ["FLT-01", "FLT-02"]),
          ProposedTest("RISK-01/T2", "Every conn state is left within its timeout (model test over the extracted FSM + sim run)", "model",
                       "fsm model: each state has a strict exit; sim: hold each state and run 1 h", ["FLT-03"]),
          ProposedTest("RISK-01/T3", "Broker refuses for 24 h: attempts stay bounded and resume afterwards", "fault", "S->m_connect_ok = 0", ["FLT-05"])],
         probes=[{"type": "fsm", "fsm": "conn", "codes": ["FSM003", "FSM004", "FSM005"]},
                 {"type": "finding", "rules": ["ERR001"], "func": r"(?i)connect|publish|subscribe|mqtt|gsm"},
                 {"type": "present", "regex": r"\bconnRetryCount\b", "files": r"Payload\.c", "label": "reconnect retry counter"},
                 {"type": "absent", "regex": r"connRetryCount\s*(?:>=|>|==)", "files": r"Payload\.c", "severity": "MEDIUM",
                  "label": "no cap/threshold test on connRetryCount: reconnect escalation not visible in code"}],
         sim_match=r"T10-0\d|T10-1[2-5]|KI-0[1-6]|R-0[2-5]|T7-09", faults=["FLT-01", "FLT-02", "FLT-03", "FLT-05"]),

    Risk("RISK-02", "Infinite retry loops",
         "A send/connect/modem command retry has no attempt cap or a failure path that jumps back to the retry (AT command timeout, PUBACK never arrives, CLBS fails).",
         "HIGH",
         "Radio and CPU stay busy, battery and data plan drain (CLBS/DNS storms), watchdog may be fed by the retry loop hiding a dead system.",
         "Every retry uses a counter with a cap followed by exponential back-off to a ceiling; loops that wait on hardware use deadlines (device_time based), "
         "never a bare while.",
         [ProposedTest("RISK-02/T1", "Modem never answers any AT command: retries are bounded, MCU still services keys and watchdog", "fault",
                       "S->m_powered = 0 / stop answering; run 1 h; count AT lines", ["FLT-13"]),
          ProposedTest("RISK-02/T2", "CLBS never succeeds: location requests per boot are bounded (KI-01 regression)", "regression", "S->m_clbs_ok = 0; sim_run_ms(...)", ["FLT-07"]),
          ProposedTest("RISK-02/T3", "Static gate: no unbounded `while` on an external condition without a deadline", "static", "fwqa analyze rule LOOP001 == 0 HIGH", [])],
         probes=[{"type": "finding", "rules": ["LOOP001", "WDT001"]},
                 {"type": "present", "regex": r"while\s*\(\s*(?:1|true)\s*\)|for\s*\(\s*;\s*;\s*\)", "files": r"project/AP/.*\.c", "label": "unbounded loop construct"}],
         sim_match=r"KI-0[1-6]|R-0[2-4]|T10-14", faults=["FLT-13", "FLT-02"]),

    Risk("RISK-03", "Incorrect power measurement",
         "Power-board current/voltage bytes mis-decoded (integer/fraction byte, scaling), wrong level table (single vs dual plate, boost), or arithmetic overflow in "
         "pwrC = W x s / 3600.",
         "MEDIUM",
         "Customers/pay-as-you-go are billed for the wrong energy, analytics and safety limits (power cap) act on wrong values.",
         "Spec-driven golden tables with property tests, unit tests for the I2C decode (fraction byte 0 etc.), overflow checks on accumulators.",
         [ProposedTest("RISK-03/T1", "I2C decode: every (integer, fraction) byte pair maps to A within 0.01 (exhaustive 65 536 cases on the host)", "functional",
                       "c_unit test of the decode function with a reference implementation", []),
          ProposedTest("RISK-03/T2", "Energy accumulator over 2 h at 1650 W stays below uint32 and matches W x s / 3600", "stress", "c_unit or sim T11-06 extended", []),
          ProposedTest("RISK-03/T3", "Measured current of exactly 4.00 A averaged as 4 A (T11-17 regression)", "regression", "sim T11-17", ["FLT-08"])],
         probes=[{"type": "finding", "rules": ["ARITH001", "ARITH002", "ARITH003", "TIME001"], "file": r"(?i)main|FSM|battery|eCooker|stove_stats|Utils"}],
         sim_match=r"T11-0[67]|T11-09|T11-17|T9-02|T9-13", faults=["FLT-08"]),

    Risk("RISK-04", "Corrupted session logs",
         "A flash word of the session store/journal is corrupt (power cut during write, bit rot, partial erase, legacy layout) and is read back and published, "
         "or breaks the ring pointers.",
         "HIGH",
         "Garbage sessions published, duplicate or missing sessions, ring head/tail inconsistent so no new session can be stored.",
         "Each record carries a validity marker/CRC verified on read; ring invariants checked at boot with automatic re-initialisation; erased-word (0xFFFFFFFF) handling.",
         [ProposedTest("RISK-04/T1", "Flip every word of a stored record in turn: boot completes and the record is rejected or repaired, never published as valid", "fault",
                       "poke flash words, sim_boot(), sim_count_pubs", ["FLT-06"]),
          ProposedTest("RISK-04/T2", "Counter word reads 0xFFFFFFFF / 'A' / random: store re-synchronises", "negative", "sim T2-CNT, WR-07 variants", ["FLT-06"]),
          ProposedTest("RISK-04/T3", "Ring buffer invariants (host unit test): head/tail/count after random push/pop/wrap sequences", "unit", "c_unit/test_ring_buffer.c", [])],
         probes=[{"type": "present", "regex": r"\b(?:crc|CRC)\w*\s*\(", "files": r"(EEPROM|CRC|ota_backup|iap_handler|ring_buffer)\.c", "label": "integrity check call"},
                 {"type": "finding", "rules": ["MEM001", "MEM002", "MEM003"], "file": r"(?i)EEPROM|ring_buffer|memory_utils|stove_stats"}],
         sim_match=r"T11-0[12]|T2-CNT|WR-0[57]|WR-1[0-3]|T11-1[35]", faults=["FLT-06", "FLT-11"]),

    Risk("RISK-05", "Cloud synchronisation failures",
         "Publish accepted by the modem but PUBACK lost, partial publish, wrong ordering of chunk/aggregate acknowledgement, or duplicate delivery after retry.",
         "HIGH",
         "Data loss (record erased before acknowledged), duplicates the backend cannot de-duplicate, store never drains.",
         "Erase only after the matching +CMQTTPUB: 0,0; stable message id (mid) across resends; bounded resend with back-off; sync state included in diagnostics.",
         [ProposedTest("RISK-05/T1", "PUBACK lost for every k-th chunk over 1 000 sessions: nothing lost, no mid changes, at most k duplicates", "stress", "S->m_pub_mode = PUB_LOST_ACK with period", ["FLT-04"]),
          ProposedTest("RISK-05/T2", "Link drop in the middle of a multi-chunk upload: resumes with the unacknowledged chunk only", "fault", "modem_mqtt_lost(0) at each chunk boundary", ["FLT-01"])],
         probes=[{"type": "finding", "rules": ["ERR001"], "func": r"(?i)publish|send|upload|payload|mqtt"},
                 {"type": "fsm", "fsm": "payload", "codes": ["FSM003", "FSM004", "FSM005"]}],
         sim_match=r"R-0[1-5]|T1-|T2-0[1-3]|T2-NEW|KI-03|T10-0[56]", faults=["FLT-04", "FLT-01"]),

    Risk("RISK-06", "RTC drift / invalid time",
         "RTC oscillator not starting, drift between network time syncs, time stored as ms vs s mix-up, or network time never received before the first session.",
         "MEDIUM",
         "Sessions published with wrong or 1970 timestamps, 24 h upload gating and idle/2 h shut-offs mis-fire, billing windows wrong.",
         "Bounded wait for LSE with fallback; plausibility check (epoch > build date) before use; resync on every connect; monotonic uptime for intervals.",
         [ProposedTest("RISK-06/T1", "No network time for the whole session: sessions carry a flagged/monotonic time and are corrected after the first sync (T10-15)", "fault", "S->m_clbs_ok = 0", ["FLT-07"]),
          ProposedTest("RISK-06/T2", "Epoch jumps backwards/forwards by days: timers based on device_time keep monotonic behaviour", "negative", "fw_set_epoch(...)", ["FLT-07"]),
          ProposedTest("RISK-06/T3", "RTC init cannot hang the boot (LSE never ready): the stove still starts", "fault", "target / host stub that never sets the ready flag", ["FLT-07"])],
         probes=[{"type": "finding", "rules": ["TIME001", "LOOP001"], "file": r"(?i)RTC|Utils|main|BFTM|GPTM"},
                 {"type": "present", "regex": r"RTC_\w*Ready|RTC_GetFlagStatus|CKCU_GetClockReadyStatus|CKCU_FLAG_LSE", "files": r"project/AP/.*\.c", "label": "RTC/LSE readiness wait"}],
         sim_match=r"T10-1[35]|T4-04|R-11", faults=["FLT-07"]),

    Risk("RISK-07", "Watchdog reset storms",
         "A fault repeats after every boot (corrupt store, unreachable modem, stuck I2C) and the watchdog or software reset restarts the device again and again.",
         "HIGH",
         "Boot loop: stove unusable, flash wear from boot-time writes, battery drain, no diagnostics reach the cloud.",
         "Persistent reset reason/counter with a boot-loop breaker (degraded mode after N resets within M minutes); watchdog fed only from a supervised main loop, never from an ISR.",
         [ProposedTest("RISK-07/T1", "100 consecutive resets with a corrupt store: boot reaches a stable degraded state and flash writes per boot stay bounded", "stress", "sim_power_cycle() x100 + counters", ["FLT-12", "FLT-06"]),
          ProposedTest("RISK-07/T2", "Watchdog is not fed from interrupt context (static gate WDT001)", "static", "fwqa analyze WDT001 == 0", []),
          ProposedTest("RISK-07/T3", "Reset reason is persisted and uploaded in the next meta payload", "functional", "S->rst_flags = ...; assert meta field", ["FLT-10"])],
         probes=[{"type": "finding", "rules": ["WDT001", "ISR001"]},
                 {"type": "present", "regex": r"NVIC_SystemReset\s*\(", "files": r"project/AP/.*\.c", "label": "software reset site"},
                 {"type": "absent", "regex": r"(?i)(?:reset|rst|boot)_?(?:count|cnt|counter)\b", "files": r"project/AP/.*\.(?:c|h)", "severity": "MEDIUM",
                  "label": "no persistent reset/boot counter: a reset loop cannot be detected or broken"}],
         sim_match=r"WR-10|T9-17|T5-05|T7-0?9", faults=["FLT-12", "FLT-15"]),

    Risk("RISK-08", "State-machine lockups",
         "A state has no handler/exit, a transition guard flag is never cleared (updateAnimationActive), or an unproducible event is the only way out.",
         "HIGH",
         "Stove ignores keys (soft lock) or cannot be switched off; only a power cycle recovers.",
         "Every state has an ON/OFF exit and a timeout to the safe state; guards are cleared on every completion/abort path; the agent's FSM validator gates the build.",
         [ProposedTest("RISK-08/T1", "Model test: every reachable state can reach STATE_ONOFF through producible events", "model", "fsm model.can_reach(effective=True)", []),
          ProposedTest("RISK-08/T2", "Hold each state for 2 h with random keys: stove ends in a defined state, ON/OFF always works", "stress", "sim random key fuzz per state", ["FLT-08"]),
          ProposedTest("RISK-08/T3", "Transition guard (updateAnimationActive) cleared when the animation is aborted by a power cut", "regression", "sim + sim_power_cycle", ["FLT-10"])],
         probes=[{"type": "fsm", "codes": ["FSM003", "FSM004", "FSM005", "FSM014", "FSM016"]}],
         sim_match=r"T9-\d\d", faults=["FLT-08", "FLT-15"]),

    Risk("RISK-09", "Invalid battery state",
         "Battery sensing misreads (open divider, VDDA drift, TX burst sag), stale value after sleep, hysteresis/debounce error, charge fault mis-detected.",
         "MEDIUM",
         "OTA started on a flat cell (brick risk), false 'battery absent', stove shut off early or never warns.",
         "Plausibility gate before use, state with hysteresis and debounce per spec, OTA gate re-checks battery immediately before hand-over.",
         [ProposedTest("RISK-09/T1", "Sweep VBAT 2.5-4.4 V in 10 mV steps up and down: state transitions match the spec table with hysteresis", "functional", "bat_unit.c with S->bat_mv", ["FLT-10"]),
          ProposedTest("RISK-09/T2", "ADC returns 0 / 4095 / floating: SENSE_FAULT, no OTA", "negative", "S->bat_adc = ...", ["FLT-10"])],
         probes=[{"type": "finding", "rules": ["ARITH001", "ARITH002", "ARITH003", "LOGIC001", "MEM001"], "file": r"(?i)battery"}],
         sim_match=r"BAT-0\d|B-\d\d", faults=["FLT-10"]),

    Risk("RISK-10", "Modem recovery failure",
         "Modem hangs, loses registration, or ignores AT commands and the recovery (power-cycle, CFUN, reinit) is not reached, capped or escalated.",
         "HIGH",
         "Connectivity lost until a power cycle, or an endless power-cycle loop draining the battery and the modem supply.",
         "Escalating recovery ladder (AT -> CFUN -> PWRKEY cycle -> long off period) with counters and a cooldown; recovery state exposed in diagnostics.",
         [ProposedTest("RISK-10/T1", "Modem hangs after boot and while connected: recovered within 3 power cycles", "fault", "S->m_powered = 0 / no replies", ["FLT-13"]),
          ProposedTest("RISK-10/T2", "Modem never recovers: power cycles are rate-limited (<= N per hour) and the stove keeps working", "stress", "modem dead for 24 h; count S->m_power_ons", ["FLT-13", "FLT-03"])],
         probes=[{"type": "present", "regex": r"GSMpoweron\s*\(|resetCGSNRetryCountOnGSMReset|resetEpochRetryStateOnGSMReset", "files": r"project/AP/.*\.c", "label": "modem power/reset path"},
                 {"type": "finding", "rules": ["ERR001", "LOOP001"], "file": r"(?i)gsm|Payload"}],
         sim_match=r"T10-14|T7-09|KI-0[1-6]", faults=["FLT-13", "FLT-03"]),

    Risk("RISK-11", "Memory exhaustion",
         "16 KB SRAM: stack (2.5 KB) overflow through deep call chains/large locals, heap (6 KB) fragmentation or leak, large static buffers (payload 1.1 KB).",
         "HIGH",
         "Random HardFault or silent corruption in the field, reset storms, impossible to reproduce.",
         "Static stack-depth bound, forbid malloc in the main flow or pool it, RAM budget gate from the map file, stack painting on target.",
         [ProposedTest("RISK-11/T1", "RAM/flash budget gate: map file usage below the warn thresholds", "static", "fwqa monitor parse HT32.map", ["FLT-16"]),
          ProposedTest("RISK-11/T2", "Static worst-case stack depth along the main call chain below 75 % of 2560 B", "static", "fwqa analyze STACK001", ["FLT-16"]),
          ProposedTest("RISK-11/T3", "Heap soak on target: free bytes slope < 8 B/h over 24 h (runtime monitor trace)", "stress", "fwqa monitor --trace heap.csv", ["FLT-16"])],
         probes=[{"type": "finding", "rules": ["STACK001", "RECUR001", "MEM001", "MEM002", "MEM003", "MEM004", "MEM005", "MEM006"]},
                 {"type": "present", "regex": r"\b(?:malloc|calloc|realloc|free)\s*\(", "files": r"project/AP/.*\.c|utilities/.*\.c", "label": "dynamic allocation site"}],
         sim_match=r"T11-08|DBG-0[23]", faults=["FLT-16"]),

    Risk("RISK-12", "Flash wear",
         "Frequent erases of the same page (ring not spread, parameter writes on every change, journal compaction loops, boot-time writes, writes from an ISR).",
         "HIGH",
         "Flash cells reach 10k cycles early (daily upload on a hot page): data loss, device bricked in the field after months.",
         "Wear-levelled ring with erase-ahead, write-coalescing for parameters, per-boot write budget, wear counters uploaded, no flash access from ISR.",
         [ProposedTest("RISK-12/T1", "20 000 sessions: max page erases within 1.2x of mean (WR-01)", "stress", "sim page_erases[]", ["FLT-11"]),
          ProposedTest("RISK-12/T2", "100 reboots with data stored: erases per boot <= 1 (WR-10)", "stress", "sim_power_cycle() x100", ["FLT-12"]),
          ProposedTest("RISK-12/T3", "Static gate: no FLASH_* call reachable from an interrupt handler (ISR002)", "static", "fwqa analyze ISR002 == 0", [])],
         probes=[{"type": "finding", "rules": ["ISR002"]},
                 {"type": "present", "regex": r"\bFLASH_(?:ErasePage|MassErase|Erase\w*)\s*\(", "files": r".*\.c", "label": "flash erase site"}],
         sim_match=r"WR-\d\d|T11-03|T11-15|R-06", faults=["FLT-11", "FLT-12", "FLT-17"]),

    Risk("RISK-13", "Transaction loss on power failure",
         "Mains or battery lost between 'session closed' and 'session durably stored', or in the middle of erase-ahead / journal append / OTA backup restore.",
         "HIGH",
         "A paid or billed cooking session vanishes or is duplicated; an interrupted OTA restore leaves the store half-written.",
         "Append-then-commit ordering with a validity word written last, journal compaction that is restartable, store scan on boot, session closed on the first sign of mains loss.",
         [ProposedTest("RISK-13/T1", "Power cut at every flash operation of append / compaction / erase-ahead (WR-05/06) - all operations, no sampling", "fault", "S->flash_ops_until_powercut = n for n = 1..N", ["FLT-11"]),
          ProposedTest("RISK-13/T2", "Mains cut while cooking, at 100 random times: the session is present exactly once after recovery", "stress", "sim_mains(0) at random times + sim_power_cycle()", ["FLT-10"]),
          ProposedTest("RISK-13/T3", "Power cut during OTA backup restore (BK-07)", "fault", "S->flash_ops_until_powercut during restore", ["FLT-11", "FLT-14"])],
         probes=[{"type": "present", "regex": r"(?i)\b(?:journal|commit|valid(?:ity)?|FREE_SLOT|erase_ahead)\w*", "files": r"project/AP/(?:EEPROM|stove_stats|ota_backup)\.c", "label": "commit/validity marker handling"},
                 {"type": "finding", "rules": ["ERR001"], "func": r"(?i)erase|program|flash|write|store|save|backup|restore"}],
         sim_match=r"T2-03|WR-0[56]|BK-0\d|T9-16|T5-0[15]|T11-02", faults=["FLT-11", "FLT-10", "FLT-17"]),
]


def by_id() -> dict[str, Risk]:
    return {r.id: r for r in RISKS}
