# Wireless diagnostics and OTA control

Firmware 1.0.11 and later expose a LAN service at `http://bitcoin-clock.local:8080`.
If multicast discovery fails, use the clock's IP on port 8080. It starts when
home Wi-Fi is connected and the setup portal has closed. The passwordless
provisioning hotspot still closes normally; diagnostics remain on home Wi-Fi.
No USB or external telemetry service is required.

The server runs in its own 6 KiB task on core 0 at idle priority. It reads
bounded, copied snapshots and queues commands, without touching display buses
or calling the updater on the display's core. The main loop publishes every
250 ms; the computer collects every 500 ms.

## Checking price freshness in 1.0.39

In `display_mode=price`, compare `market_price` with `display_quote` in the
same snapshot. They should match, and `display_digits` should show the
nearest whole dollar. `display_estimated` stays false and `estimated_frames`
stays zero in production. `display_adjustment_usd` records rounding.

The clock displays new validated quotes immediately at every dial setting.
`refresh_ms` is the periodic refresh interval. Incoming quotes can make
`last_frame_gap_ms` much shorter. Repeated dollars and returns to a previous
price are normal. `display_quote_age_ms` keeps increasing through a quiet
market or an outage, even while the timer rewrites the same price. Check
`wifi`, `streams`, `stream_source_age_ms` and the book health masks to
distinguish lost connectivity from a quiet market. The collector can skip
intermediate frames because it samples more slowly than the display.

## Telemetry fields

`GET /telemetry` reports firmware/device identity, snapshot age, both calibrated
millivolt readings and raw ADC counts, decoded and selected contacts, defaults,
expected voltage centers, frequency/range, market/stream counters, quote age,
commanded digits, price-frame counters/gaps, heap, HTTP/OTA state and boot-health
confirmation. Version 1.0.15 also reports byte-addressable `data_heap`,
`data_largest_allocation`, and `http_stack_remaining`; aggregate heap includes
instruction RAM that cannot hold TLS byte buffers. Since 1.0.13, the nested `ota` object reports the last check time,
check/install stage, HTTP status, candidate version, bytes received/total and
remaining retry delay. It distinguishes rejected manifests/downloads, failed
transfers, current/already-installed images and the post-activation retry limit. It distinguishes price, startup, blanking and tube-test modes.
Version 1.0.16 adds active `http_kind`/`http_source`, `last_http_status`,
`quote_request_pending`, `history_candles`, `history_saved_epoch`,
`chart_columns_mask` and `chart_pixels` for diagnosing fetching versus drawing.
In 1.0.39, `quote_request_pending` means a REST quote request is in flight.
Version 1.0.18 adds `price_transitions`, `price_changes` and
`multi_digit_changes`, counting every actual frame since the last frequency
change or return from blanking. Frame counts include periodic refreshes and
immediate price updates.
Version 1.0.20 adds `stream_source_mask`, `stream_source_quotes` and
`stream_source_age_ms` in the source order from `PriceSources.h`. The mask
identifies currently connected providers; the arrays count actual received BTC
quotes and their receipt ages. An unseen provider has age `UINT32_MAX`.
`stream_dropped` includes pending updates replaced by newer ones during a
burst. Each stream holds one pending Bitcoin price and a separate FX update.
`stream_rejected`, `stream_disconnects` and `stream_stack_remaining` report
rejected messages, feed disconnects and the lowest measured stream-task
stack headroom. FX ticks do not increment BTC quote counts.
Version 1.0.21 adds `stream_slots`, identifying each worker's current source,
connection phase and last stop reason, the source of that reason, HTTP/TLS
code and age. `stream_source_failures` counts failures separately for every
provider. Source 255 means none and reason age `UINT32_MAX` means no stop has
been recorded. These fields distinguish exchange refusal, TLS failure,
header/heartbeat timeouts, RAM waiting and deliberate HTTP/OTA reservations.
`display_quote_kind` identifies `last-trade`, `bbo-midpoint` or
`converted-bbo-midpoint`. `chart_source` and `chart_quote_age_ms` describe
the chart feed. Book midpoint timestamps mark publication time. The chart source can differ from the
displayed quote venue; premium display quotes do not alter a healthy
canonical chart.
The chart mask now contains every displayed candle column, including one-cell
carried-price markers for quiet or missing buckets. `history_candles` counts
only retained real OHLC buckets; placeholders are neither stored nor used to
rescale the chart. Pixel count includes candle bodies and wicks, all fully on.
`decoded=-1` means invalid input; an old `selected` can be retained.
`initialized=false` means the setting remains a default. No Wi-Fi credentials
or control token are included in samples.

Hold BOOT for one second and release to toggle matrix diagnostics. Short taps
cycle selected settings, voltages, quote/price-frame counters, IP octets and
a five-second tube test. `F0309` above `R0926` means frequency 309 mV and range
926 mV. A `?` means the current input is unconfirmed or differs from the held
setting. The IP's first pair of octets appears for two seconds, followed by
its last pair. Five-second BOOT hold still reopens Wi-Fi setup; provisioning
status takes priority during setup.

## Computer collector

The Python standard-library collector runs on the same LAN as the clock and
retries discovery/reconnections, including OTA reboots. Pass a fallback address
with `--fallback-host YOUR_ESP32_IP` before the operation. It remains running
while this computer is awake; it does not install a login/startup service.
After discovery it uses the reported LAN IP to avoid repeated slow mDNS lookups,
verifies the same device identity on every sample and falls back to discovery
if the address changes.

```sh
python3 tools/clock_link.py start
python3 tools/clock_link.py status
python3 tools/clock_link.py mark frequency-position-1
python3 tools/clock_link.py readings
python3 tools/clock_link.py tube-test
python3 tools/clock_link.py cadence-test
python3 tools/clock_link.py chart
```

Files under the ignored `test/.build/telemetry/` directory are accessible to
Codex in this workspace on later turns:

- `latest.json`: latest successful snapshot and receipt time.
- `connection.json`: current availability; check before treating an older
  `latest.json` as live data.
- `samples.jsonl`: timestamped samples and optional position labels.
- `samples.previous.jsonl`: previous samples after 10 MiB rotation.
- `collector.log` / `collector.pid.json`: background process status.

The collector records independently; it does not make Codex keep working
after a conversation ends. For calibration, move one dial through all five
contacts, holding each at least three seconds, while leaving the other dial
still. Label positions with `mark`, or tell Codex which dial/position is set.
Use observed values to update the separate calibration arrays in physical
lowest-to-highest order, then publish another signed firmware version. The
1.0.12 calibration uses only the fresh range-first / frequency-second sweep;
both switches run from POS5 to POS1. See [the mapping](PCB_PIN_MAP.md).

## Triggering an update

```sh
python3 tools/clock_link.py ota --expect 1.0.39 --wait 240
```

First publish and verify the signed newer release and `main` manifest. The tool
obtains an ephemeral token and queues an immediate OTA check, bypassing the
six-hour schedule. Existing HTTP work finishes first, and the current boot
must be health-confirmed. Signature, board, version, hash, trusted download
hosts, retry policy and rollback checks remain enforced. Since 1.0.13, a
failed download or flash operation that never activates an image clears its
attempt marker so a remote check can retry immediately. Successfully activated
images retain the one-day retry limit if they crash and roll back. Manifest
requests also send `Cache-Control: no-cache`. No arbitrary firmware
URL or unsigned image is accepted. `--expect`/`--wait` confirms that the requested
version is running and health-confirmed. While waiting, it repeats an idle,
health-confirmed old version's check at most once every 30 seconds to recover
from cached manifests and transient errors. It does not interrupt ongoing
HTTP work or repeat checks during the expected new version's boot validation.

`cadence-test` sets the periodic refresh to 500 ms for 30 seconds, including
when no switches are attached. New quotes still bypass the timer.
`cadence_test=true` identifies the override. Selected dial readings stay
unchanged. The clock returns to the dial setting automatically. Use `chart`
to end the override early.

The browser provides the same voltage, chart, tube-test, cadence and update controls.
POSTs require the token and reject unrelated browser origins. GETs need no
token. A first installation from 1.0.10 or earlier uses the existing boot-time
OTA check: power-cycle with BOOT released after publishing the new manifest.
Once 1.0.11 is installed, updates can be triggered remotely without opening
the clock.

Host tests exercise actual handlers, queue bounds/ownership, authorization,
network/portal gating, mDNS failure, rollover, main-loop commands, BOOT gestures
and numeric matrix glyphs. The collector is tested against a real local HTTP
server for fallback/reconnect, malformed/stale/oversized data, collection,
labels, rotation and concurrent writes. Counters measure commanded output,
not cathode light: eXixe has no MISO acknowledgment. Use the visible tube test
to check assembled hardware.
