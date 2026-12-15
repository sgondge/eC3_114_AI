# eCook3 1.1.4_t1: what changed and how to test it

Branch `fw_1.1.4`, on top of v1.1.3.1 (`7be54d2`). Source changes only; not compiled with Keil yet and not run on a device.
FW string: `1.1.4_t1` (`project/AP/eCooker.c`). No new source files, so the Keil projects need no change.

## Changes

| Area | Change | Files |
|---|---|---|
| Publish result | Every payload type is marked sent only on its `+CMQTTPUB` line. `AT+CMQTTPUB` is written once per publish and never repeated. Only one publish is in flight at a time (cook chunk, meta, error, or command response), so the next `+CMQTTPUB` line belongs to it. | `Payload.c`, `Payload.h`, `Utils.c`, `main.c` |
| Meta | `send24Hrs()` only starts the publish. `auxPubCheck()` marks it sent, clears the counters and sends `AT+CSCLK=2` when `+CMQTTPUB: 0,0` arrives. Once per boot, then every `metaIntervalS`. After a failed publish the next attempt waits 60 s, then 600 s. | `Payload.c` |
| Errors | Queued errors are removed only after `+CMQTTPUB: 0,0`. On a failed publish they stay queued (before: they were freed and lost). Same 60 s / 600 s wait. | `Payload.c` |
| Command responses | Response publish takes the single publish slot; commands wait while any publish is waiting; no response is attempted when MQTT is not connected. `fw`: the modem reset waits for the response result (max 65 s). | `Utils.c`, `main.c` |
| `mid` | `"mid":"<decimal uint64>"` added after `ts` in the cooking (`Cook`) and aggregated (`CookAgg`) payloads. FNV-1a 64-bit. Not yet on meta/error payloads (not defined). | `Payload.c` |
| ICCID for `mid` | Folded ICCID stored in runtime params (two new words at the end of `RuntimeParams`); written when first read and when the modem reports a different ICCID; kept through `rd`. 0 until first read. | `Utils.c`, `Utils.h`, `main.c` |
| Debug mode | CLI `gsm -d1` / `gsm -d0`. RAM only, off after reset. Prints `[TX]` every AT line sent, `[RX]` replies, `[CONN] state n`, `[PUB] ...` results on USART1. | `cli.c`, `cli.h`, `utilities/UART0.c`, `utilities/UART0.h` |
| Timeout | Cook ACK wait 60 s -> 65 s so the modem's own 60 s result arrives first. | `Payload.c` |

`utilities/UART0.c` is shared with the IAP project: it gains one pointer variable and three `if` checks. Rebuild the IAP and confirm it still fits 12 KB, or keep flashing the released IAP.

## Debug output

```
[CONN] state n     0 DISCONNECTED, 1 NETWORK_INIT, 2 NETWORK_READY, 3 CONNECTING, 4 CONNECTED, 5 DISCONNECTING
[PUB] kind k ok r  k: 1 meta, 2 error, 3 command response; r: 1 = +CMQTTPUB: 0,0, 0 = error code or no result in 65 s
[PUB] cook acked
[PUB] cook failed n
```

Enable: 0 + Boost from OFF (factory mode) -> `gsm -d1` on USART1 -> leave factory mode with the ON/OFF key. Do not reset.

## `mid` reference (for test T1-10)

Session mid: FNV-1a 64 over, little-endian: serial (4 bytes), ICCID fold (8), onT (4), offT (4), power in watts (2), pan character (1).
ICCID fold: all digits, `fold = fold*10 + d` in uint64 with wrap-around; 0 if never read.
Chunk / aggregate mid: FNV-1a 64 from the seed over each session mid (8 bytes, little-endian) in payload order.

```python
SEED, PRIME, M = 0xCBF29CE484222325, 0x100000001B3, (1 << 64) - 1
def fnv(h, value, nbytes):
    for b in value.to_bytes(nbytes, "little"):
        h = ((h ^ b) * PRIME) & M
    return h
def iccid_fold(iccid):
    f = 0
    for ch in iccid:
        f = (f * 10 + int(ch)) & M
    return f
def session_mid(serial, iccid, onT, offT, watts, pan):
    h = SEED
    for v, n in ((serial, 4), (iccid_fold(iccid) if iccid else 0, 8),
                 (onT & 0xFFFFFFFF, 4), (offT & 0xFFFFFFFF, 4), (watts, 2), (ord(pan), 1)):
        h = fnv(h, v, n)
    return h
def payload_mid(session_mids):
    h = SEED
    for m in session_mids:
        h = fnv(h, m, 8)
    return h
# example: one chunk of two sessions
m = [session_mid(542530001, "89914012345678901234", 1748519000, 1748519420, 900, "L"),
     session_mid(542530001, "89914012345678901234", 1748519100, 1748519280, 1650, "R")]
print(payload_mid(m))
```

## Known limits of this build

- Upload order is still oldest first; LIFO, the option-byte fix and store-full behaviour are T2.
- A late `+CMQTTPUB` that arrives after the 65 s timeout would be taken as the result of the next publish. The modem reports its own result at 60 s, so this should not occur; watch for it in test T1-09.
- `so` (remote shutoff) tears MQTT down before its response is sent, as in 1.1.3.1, so that response is not delivered unless the strategy is `always_on`. Left unchanged: the shutoff must come first.
- The first write of the ICCID fold programs two erased flash words in the page that also holds the serial ID and secret key. No page erase is needed for that first write; a later SIM swap does erase and rewrite the page (existing behaviour of every parameter write).
