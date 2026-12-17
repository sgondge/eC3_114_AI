"""Fault-injection catalogue.

Each fault names the *injection mechanism available in the eCook3 host simulator* (sim/sim.h), the recovery that must be
observed, the risks it exercises, and whether the simulator can express it today. Gaps are explicit: the agent reports them as
missing coverage instead of pretending a fault is covered.
"""
from __future__ import annotations

from dataclasses import asdict, dataclass, field
from typing import Any


@dataclass
class Fault:
    id: str
    name: str
    category: str                      # network | cloud | storage | time | sensor | power | memory | modem
    inject: str                        # how to inject it in the simulator (code the generator emits)
    support: str                       # full | partial | none  (simulator support)
    recovery: str                      # what must be true afterwards
    risks: list[str] = field(default_factory=list)
    existing: str = ""                 # regex over sim test IDs/titles that already exercise this fault
    gap_note: str = ""                 # what is missing when support != full

    def to_dict(self) -> dict[str, Any]:
        return asdict(self)


FAULTS: list[Fault] = [
    Fault("FLT-01", "Cellular link drops while connected", "network",
          "modem_mqtt_lost(1);  /* with +CMQTTCONNLOST URC */  and  modem_mqtt_lost(0);  /* silent drop */", "full",
          "conn state leaves CONNECTED, reconnect is attempted with bounded back-off, queued sessions are not lost, "
          "a PUBACK-less publish is retried with the same mid", ["RISK-01", "RISK-02", "RISK-05"],
          r"T10-1[24]|T10-0[56]|R-0[2-5]|KI-0[3]"),
    Fault("FLT-02", "Weak / no signal", "network", "S->m_net_fault = NF_NO_SIGNAL;", "full",
          "firmware keeps the stove usable, retries with back-off (not a tight AT loop), connects once signal returns",
          ["RISK-01", "RISK-02", "RISK-10"], r"KI-0[1256]|T10-1[2-5]"),
    Fault("FLT-03", "SIM missing / SIM failure", "network", "S->m_net_fault = NF_NO_SIM;  /* also NF_REG_DENIED, NF_NO_ATTACH */", "full",
          "no reconnect storm, modem is not power-cycled forever, cooking unaffected, recovers when the SIM returns",
          ["RISK-01", "RISK-02", "RISK-10"], r"T10-0[1-3]|KI-0[56]",
          ),
    Fault("FLT-04", "Cloud / broker timeout (no PUBACK)", "cloud",
          "S->m_pub_mode = PUB_LOST_ACK;  /* or PUB_SILENT_DROP, PUB_FAIL_URC */", "full",
          "payload stays queued until acknowledged, bounded retries then back-off, no duplicate mid, store does not overflow",
          ["RISK-05", "RISK-02", "RISK-13"], r"R-0[1-5]|T2-0[23]|T1-ERR|KI-03|T3-14"),
    Fault("FLT-05", "Broker refuses the connection", "cloud", "S->m_connect_ok = 0;", "full",
          "retry with a capped counter, recovery after the broker accepts again",
          ["RISK-01", "RISK-02"], r"T10-12"),
    Fault("FLT-06", "Corrupted session store / EEPROM word", "storage",
          "*(volatile uint32_t*)addr = 0xFFFFFFFF;  /* flash is mapped at 0 in the sim: poke a counter or record word */", "partial",
          "boot completes, corrupt record is skipped or the store is re-initialised, nothing is uploaded with garbage values",
          ["RISK-04", "RISK-13"], r"T2-CNT|WR-07",
          gap_note="Only a few corruptions are exercised (counter word, legacy layouts). No random bit-flip / CRC-mismatch campaign."),
    Fault("FLT-07", "RTC failure / network time unavailable", "time",
          "S->m_clbs_ok = 0;  and  fw_set_epoch(0|jump);", "partial",
          "sessions use a plausible time, time resyncs when available, no negative or 1970 durations published",
          ["RISK-06"], r"T10-1[35]|T4-04",
          gap_note="The RTC peripheral (LSE start, drift) is not modelled; only the network time source is."),
    Fault("FLT-08", "Sensor (pot / power-board) disconnect", "sensor", "sim_set_pb_error(plate, 0 /* E0 */);  /* 8 = none */", "full",
          "error raised after the documented debounce, heating stopped, session closed, restarts only per spec",
          ["RISK-03", "RISK-08"], r"R-10|T4-08|T9-15"),
    Fault("FLT-09", "Power-board absent / I2C failure", "sensor", "S->pb2_present = 0;", "partial",
          "ON key ignored, no heating command, no unbounded I2C retry", ["RISK-03", "RISK-08"], r"T9-18",
          gap_note="I2C NACK / bus-stuck timing is not modelled."),
    Fault("FLT-10", "Brownout / mains loss", "power", "sim_mains(0);  /* + S->bat_mv = ...; S->rst_flags = RSTCU_FLAG_BOD */", "full",
          "session is closed and stored, no unattended heating on return, battery state machine follows spec",
          ["RISK-09", "RISK-13"], r"T5-0[15]|T9-16|BAT-0|B-0"),
    Fault("FLT-11", "Power cut during flash write", "power", "S->flash_ops_until_powercut = N;  /* then boot again */", "full",
          "store is consistent after boot, no record lost or duplicated, counters sane",
          ["RISK-13", "RISK-04", "RISK-12"], r"T2-03|WR-0[56]|BK-07"),
    Fault("FLT-12", "Repeated power cycling / reset storm", "power", "for (i = 0; i < N; i++) { sim_power_cycle(); sim_boot(); sim_run_ms(...); }", "full",
          "boot loop is bounded, flash wear per boot is bounded, no unattended heating", ["RISK-07", "RISK-12"], r"WR-10|T9-17|T5-05"),
    Fault("FLT-13", "Modem stops answering", "modem", "S->m_powered = 0; /* or stop modem_tick() answers */", "full",
          "firmware notices within the timeout, power-cycles the modem a bounded number of times, reconnects",
          ["RISK-10", "RISK-01"], r"T10-14|T7-09"),
    Fault("FLT-14", "Modem file-system failure (OTA backup)", "modem", "S->m_cftranrx_fail = 1|2|3;  S->m_cftrantx_fail_n = N;", "full",
          "update not started with an unverified backup, sessions kept", ["RISK-13", "RISK-11"], r"BK-0[89]|T3-1[34]"),
    Fault("FLT-15", "Debug/serial port stall", "modem", "S->usart1_stall = 1;", "full",
          "logging never blocks the main loop or the watchdog", ["RISK-07", "RISK-08"], r"DBG-02"),
    Fault("FLT-16", "Heap / stack exhaustion", "memory", "(not injectable in the host build: needs target or map-based analysis)", "none",
          "n/a on host: verified by static stack/heap budget (qa monitor) and on-target stack painting",
          ["RISK-11"], "",
          gap_note="The host simulator links glibc malloc and a 8 MB stack. Use `fwqa monitor` (map budget, static stack) and target runs."),
    Fault("FLT-17", "Flash program/erase error", "storage", "(sim flash never fails: add a sim hook `S->flash_fail_next`)", "none",
          "driver error is propagated, record is retried or dropped with an error code, store stays consistent",
          ["RISK-12", "RISK-13", "RISK-04"], "",
          gap_note="No injection point for a failing FLASH_ProgramWordData / erase. Proposed sim extension in docs/ROADMAP.md."),
]


def by_id() -> dict[str, Fault]:
    return {f.id: f for f in FAULTS}
