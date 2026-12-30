# Nixie refresh and chart behavior

## Live price display in 1.0.39

Each WebSocket worker holds **one pending Bitcoin price**. If multiple prices
arrive before the main loop reads them, the newest replaces the pending one.
An older publication cannot displace a newer pending price. FX updates have a
separate slot so a burst of trades cannot erase the conversion rate. Some
intermediate trades in a burst can be skipped before chart aggregation.
Each connected worker reads up to eight buffered WebSocket frames per pass
and checks a three-millisecond budget before taking another frame. Trades
more than five seconds behind the clock at second resolution are discarded
before they can renew stream freshness.

The main loop compares exchange publication times at millisecond resolution
when available. A stream quote wins a tie with REST. For tied stream quotes,
the later receipt wins, with arrival order breaking same-millisecond ties.
A REST response without a market timestamp cannot replace an existing price
while a stream is fresh or if the clock accepted a quote during the request.
For undated snapshots the clock uses the validated HTTP Date. When live
streams are unavailable, the Kraken REST conversion request can also
supply its BTC/USD ticker. A late quote from another exchange can still confirm the current price
without replacing it or resetting its age.

After processing pending input, the loop writes the newest validated price
to the tubes immediately, rounded to the nearest dollar. It can show the
same dollar value several times or follow a price from $83,010 to $83,011
and back to $83,010. The clock never selects a price from chart history or
generates an estimate to make the digits move.

The frequency dial sets periodic refreshes at 100, 500, 1,500, 10,000 or
60,000 ms. A new quote bypasses this timer. A scheduled refresh repeats the
current price if no newer quote has arrived. A delayed loop skips missed
deadlines. For example, with a one-minute setting, a quote arriving two
seconds after the last refresh appears in that loop. It never has to wait
another 58 seconds.

The startup animation runs until the first accepted quote. If Wi-Fi drops,
the last real price remains visible and its receipt age continues to grow.
The five-second tube test temporarily takes priority. Market reception
continues during the test and the latest accepted price returns when it ends.

## Feeds and recovery

Coinbase is the preferred primary USD feed. Bitfinex supplies the midpoint
of the best bid and ask from its depth-one book. Kraken, Binance, Bitstamp
and Gemini provide stream failover. Kraken also supplies matched-trade
batches and USDT/USD conversion. FX-only ticks do not count as Bitcoin prices
or mask stale Bitcoin data. The frequency dial also sets the fallback REST
polling interval, subject to provider cooldowns. Unchanged prices on a healthy
feed do not trigger additional requests. Independent confirmation, history
and FX work have their own schedules.
See [verified endpoints, public quotas and payloads](SOURCES.md).

The Bitfinex connection carries three `P0/F0` depth-one books named
`tBTCUSD`, `tBTCUST` and `tUSTUSD`. `UST` is USDT in
these symbols. The direct quote is the BTC/USD best-bid/ask midpoint. The
additional converted USD quote multiplies the BTC/USDT midpoint by the
USDT/USD midpoint. Both conversion books must have acknowledged, distinct
channel IDs, valid snapshots and levels, acceptable spreads, no corruption,
and their own channel message or heartbeat within 35 seconds. Both FX book
levels must remain within 0.5–1.5 USD per USDT. Coinbase and all three
Bitfinex subscriptions still occupy only two TLS connections.

A converted quote is emitted only when an actual level publication is
processed on either conversion leg. Its publication timestamp is the
later of the two actual leg publication times; its receipt is the time that
real event was processed. Both books retain their own publication times.
Channel heartbeats produce no quote, accepted-price count or fresh receipt.
The main loop accepts a validated converted midpoint for tube selection and
price counters, but never adds it to canonical chart OHLC, alters range
caches or treats it as an executed BTC/USD trade.

The firmware tracks direct and converted book health separately. Each
required channel needs an acknowledged subscription, a complete valid
snapshot, a non-crossed spread of at most 1%, an established connection and
a message or heartbeat on that channel within 35 seconds. Required level
removal, corrupt data, subscription resets and disconnects invalidate the
affected book. Transport PONGs and traffic on another channel cannot keep
it healthy. A quiet, synchronized book can keep a feed healthy beyond five
seconds without triggering REST. Heartbeats never advance a price timestamp
or restore an older midpoint to the display.

HTTP dispatch holds new handshakes but preserves established subscriptions.
Only a real data-RAM reservation can release the secondary. Routine quote/FX
requests defer rather than close the primary. OTA and infrequent candle
bootstrap jobs may pause it when necessary. After HTTP work, missing feeds
receive a bounded 35-second reconnect grace, including a missing secondary
while the primary remains healthy. TLS still reserves two separate 18 KiB
record allocations plus 24 KiB context/crypto headroom under the shared gate.
This fixes the pattern where requests for a different price repeatedly tore
down the second stream and left a sparse fallback as the only live source.

The initial OTA gate now uses a separate fixed 35-second grace set when
stream startup begins. Later HTTP jobs may extend reconnect warmup, but
cannot move that initial OTA deadline. The scheduled 60–90-second boot check
can therefore become eligible without waiting for repeatedly renewed HTTP
grace. Network availability, TLS memory and existing in-flight work still
control when the check can execute.

Version 1.0.21 arms the heartbeat timer only after the WebSocket upgrade
completes. A delayed PONG does not disconnect a feed that is delivering
valid messages; the independent 35-second message and 120-second Bitcoin
quote deadlines still detect dead or silent connections. A synchronized
current book is exempt from the quote deadline while its message health and
levels remain valid. Negative TLS
connection failures release the handshake gate immediately and retain their
error code for LAN diagnostics.

Version 1.0.28 retries a preferred feed from a fallback only after that
fallback has delivered no genuine quote for 30 seconds and the peer feed
has actual fresh prices or a validated current direct/converted book.
Socket connection alone is insufficient evidence that the peer can supply
prices. A fallback still delivering fresh real quotes is preserved, while
initial preferred selection, natural error failover, provider cooldowns and
exclusive recovery ownership remain intact. Earlier versions could replace
a healthy fallback after 30 seconds based only on another socket being
connected, causing repeated retries to reduce real quote availability.

Version 1.0.27 explicitly sets task priority 0 immediately before every
disconnected socket's handshake loop. A fallback can close and replace an
online socket earlier in the same worker step; previously, the step could
retain priority 1 and run preferred-feed TLS crypto before the next worker
iteration corrected it. That path could starve core 0's idle watchdog task.
The new handshake boundary resets priority even during such same-step
recovery, while established socket reads retain priority 1.

## Chart behavior

The matrix has 21 fixed UTC candles and 13 rows. Body and wick pixels are
fully on or off, without pulse dimming. Each displayed column has at least
one lit cell once a price is available. An observed candle includes its
open-to-close body and high-to-low wick; an unobserved column displays a
flat close hold without adding synthetic trades to its stored OHLC data.
The chart keeps one consistent venue across all five ranges, independent
of the selected view and Nixie frequency. Coinbase takes priority, then
Kraken; other trusted providers can fill in during an outage. A current
canonical source stays selected while connected and quiet for up to
30 seconds. A displayed book midpoint cannot replace recent canonical
observations for that interval, so a venue premium does not inflate chart
volatility. A returning Coinbase quote restores priority immediately. Bootstrap responses
also merge into every attempted range rather than replacing the selected
cache. Switching ranges preserves each cache and its scale.

Closed candles retain their UTC boundaries and scroll one column at a time.
Each range keeps its own price scale, with one-row panning at most every five
seconds, prompt expansion for significant spikes and a 30-minute smoothing
period for routine volatility changes. Candles and scale parameters
checkpoint at most every 30 seconds through immutable core-0 background
writes into separate CRC-protected files. Legacy history remains intact.
See [candle behavior, persistence and testing](CANDLE_CHART.md).

## Checking the live display

Run `python3 tools/clock_link.py status` on the same LAN as the clock. Check
these fields in a snapshot with `display_mode` set to `price`.

- `display_quote` should match `market_price`, and `display_digits` should
  equal the nearest whole dollar. `display_estimated` should be false and
  `estimated_frames` zero. `display_adjustment_usd` reflects rounding.
- `display_quote_age_ms` measures time since receipt. Scheduled rewrites
  leave this age running. `display_source` and `display_quote_kind` identify
  the exchange and whether the price came from a trade, direct midpoint or
  converted midpoint.
- `last_frame_gap_ms` can be shorter than `refresh_ms` when prices arrive.
  Repeats and reversals count as normal market behavior. The earlier
  fixed-cadence benchmark does not measure how quickly a new quote appears.
- `stream_dropped` can increase when one pending update replaces another.
  Compare `stream_source_quotes`, `accepted_quotes` and `display_quote_age_ms`
  to distinguish a burst from a silent feed. `current_books_mask` and
  `current_converted_books_mask` use bit 4 (16) for Bitfinex book health.

The `cadence-test` command temporarily selects a 500 ms periodic refresh
for 30 seconds. Live quotes still appear immediately. The normal dial
setting resumes automatically. See [wireless diagnostics](WIRELESS_DIAGNOSTICS.md)
for the collector and signed OTA controls.

For per-frame checks over USB, select the clock's serial port and set
`--interval-ms` to the dial setting. For example, use this command at 500 ms.

```sh
python3 tools/verify_device_refresh.py --port YOUR_ESP32_PORT --version 1.0.39 --interval-ms 500
```

For 1.0.39 the checker accepts early frames and repeated prices. It checks
the maximum gap, rejects estimates and verifies nearest-dollar rounding
with a half-cent allowance for the serial log's two-decimal precision.

## Earlier measurements

The reports below describe older firmware. Their fixed frame intervals,
minimum change ratios and anti-reversal targets were specific to those
versions. They do not measure 1.0.39.

The separate 2026-10-13 computer test used Coinbase USD ticker plus Kraken
USD BBO ticker and a JavaScript replica of the firmware selector. During a
60-second run, after five seconds of warmup, it received 325 Coinbase and
832 Kraken prices and emitted 547 frames. All 546 transitions changed the
whole-dollar value, including 516 multi-digit changes, with no empty frames
and 99–102 ms timer gaps. The test used observed quotes and the same
12-entry/five-second selection policy. This is evidence that the preferred
pair supplied sufficient alternatives in that sample, not an ESP32 timing
measurement or a promise of new market executions at every deadline.
See [the computer report](../test/usd_pair_frames_report.json). Device
acceptance is recorded separately for each installed release.

The first 1.0.20 assembled OTA run exposed further feed disconnects: its
100 ms timer was accurate, but only 46.3% of 1,797 transitions changed the
price, with 6.12 incoming prices/s and a 28-second quote gap. All 21 columns
remained displayed. The run includes startup and is retained as failed in
[the device report](../test/device_release_1.0.20_report.json). A follow-up
fix and another device measurement are required; the computer proof alone
is insufficient to accept this behavior.

The 1.0.21 sustained device run improved reception to 7.63 prices/s and
changed 1,669 of 1,800 transitions (92.7%). It still reclaimed the second
stream for HTTP after isolated unchanged frames, so the run is retained as
failed in [its report](../test/device_release_1.0.21_report.json). Version
1.0.22 then added a five-second sustained-sameness holdoff; 1.0.27 removes
sameness-only requests altogether while a live feed remains fresh.

The 1.0.22 device run kept both feeds connected, received 12.69 quotes/s,
and changed 1,797 of 1,798 100 ms transitions (99.94%). Only 863 transitions
changed multiple digits (48%); the two venues often occupied the same
ten-dollar band. Its [report](../test/device_release_1.0.22_report.json)
retains this unmet variation target. Bitfinex book diversity and consistent
chart venue selection address that remaining requirement in 1.0.23.

The 1.0.23 device was installed by signed main-branch OTA and boot-confirmed.
Its continuous collector measured 333.029 seconds of steady operation after
the scheduled startup update check: 3,330 frames averaged 100.009 ms; all
3,330 transitions changed the price and multiple digits. Coinbase plus
Bitfinex stayed connected, receiving 2,985 prices (8.96/s), without failures,
queue drops or rejected messages. All 21 matrix columns remained displayed;
the chart stayed on Coinbase while the Nixies selected both actual trades
and genuine book midpoints. Flash checkpoints advanced, minimum usable
data heap was 13,812 bytes, and no synthetic price offsets were used.
See [the passing device report](../test/device_release_1.0.23_report.json).

A later 1.0.23 quiet-book interval exposed a failure outside that passing
sample: the unchanged Bitfinex midpoint expired from selection after five
seconds despite a healthy synchronized connection. Losing that current
alternative triggered unnecessary REST work. The recorded 333-second pass
is retained for its actual conditions; it does not establish correct behavior
for the later quiet-book case. Version 1.0.24 fixes current-book eligibility
without extending old book entries or trades, rewriting their ages or
inventing new quotes. The signed 1.0.24 OTA installation and boot were verified. Its complete
ten-minute steady observation measured 5,996 frames and 5,996 genuine
multi-digit transitions, averaging 99.994 ms per frame. Both preferred feeds
stayed connected, with zero errors, disconnects, queue drops, rejections or
quote HTTP requests. They supplied 4,369 incoming prices (7.29/s); display
selection can reuse recent observations, so these are distinct from the
5,996 rendered transitions. The current-book exception was exercised in
seven samples with receipt ages over five seconds, reaching 7.578 seconds
without rewriting the original quote times.

All 21 chart columns remained displayed, the chart stayed on Coinbase,
checkpoints advanced, and usable data heap remained at least 11,980 bytes.
The cumulative frame-gap bounds since initial period setup were 82–114 ms;
the counter deltas and average cover the complete steady observation. See
[the passing v1.0.24 report](../test/device_release_1.0.24_report.json). The
[separate startup record](../test/device_release_1.0.24_startup_report.json)
retains initial feed acquisition and the scheduled OTA memory reservation,
including its temporary reduction in fresh-price variation. Startup and
network interruption limits remain as described above. Visible-output
verification remains false; telemetry records actual firmware commands.

The scheduled startup OTA manifest check did temporarily pause both feeds
for its conservative TLS reservation. This is retained separately in
[the startup report](../test/device_release_1.0.23_startup_report.json); its
100 ms command timer continued, but fresh-price changes paused until feeds
reconnected. Steady performance is not a claim of uninterrupted market
reception during startup, firmware checks, network outages or installation.
These reports measure commands and firmware state, not visible cathode light.

The 1.0.18 assembled LAN measurement averaged 100.007 ms but found
33–167 ms individual gaps during synchronous checkpoints. The result is
preserved in [the report](../test/device_release_1.0.18_report.json) as a failed
timing check. Version 1.0.19 moves immutable checkpoint writes to the existing
background worker without pausing streams or changing source cooldowns.

The 1.0.19 assembled repeat passed: 1,798 frames over 179.737 seconds
averaged 99.965 ms, with individual 89–111 ms gaps, no connection errors,
19–21 populated candle columns and advancing cache checkpoints. Of those
transitions, 1,423 changed the rounded price and 1,112 changed multiple digits.
The report retains these counts rather than treating every hardware refresh
as a new market price. See [the device report](../test/device_release_1.0.19_report.json).
Visible-output verification remains false because there is no feedback from
the display hardware.

Earlier passing change-rate reports do not test the distinct-change rule:
alternating two genuine venue prices can raise both changed-price and
multi-digit counters on every frame. Version 1.0.25 specifically prevented
that return to the preceding distinct value and selected less recently used
eligible prices before comparing digit changes. Its subsequent 180-second
steady device baseline recorded 1,801 changed transitions out of 1,801,
averaging 100.021 ms, with zero holds or reversals and both preferred feeds
healthy. See [the v1.0.25 device report](../test/device_release_1.0.25_report.json).
That run preceded display estimates and used actual received quotes.

The separate 90-second computer probe using the original Coinbase and direct
Bitfinex pair ran the actual compiled C++ parser, guard and selector with
modeled reception/frame fallback. After warmup, 575 of 788 transitions
changed the rounded value (73%), with 378 multi-digit changes, 213 holds and
zero distinct-value A → B → A reversals. Every displayed price was traceable
to a real accepted quote. See [the two-source report](../test/anti_repeat_quote_probe_report.json).
This shows why a third real quote is useful when the reversal rule blocks
two-price oscillation. Its computer timing and modeled frame orchestration
remain distinct from the assembled-device baseline above and visible output.

The final 60-second three-book computer run passed with the actual compiled
C++ parsers, guard and selector. After ten seconds of warmup, all 500
transitions changed the rounded price; 444 changed multiple digits (88.8%),
with zero reversals, holds or blanks. Frame gaps averaged 100.002 ms and
ranged from 97 to 103 ms. Both TLS connections stayed established without
errors and supplied 392 Coinbase trades, 172 direct USD book quotes and 40
converted book quotes. All 597 nonblank frames, including startup, were
traceable to an accepted real value with exact nearest-dollar rounding.
There were three startup blank frames before usable data arrived.

The current converted-head exception was exercised in 17 frames whose real
receipt age exceeded five seconds, reaching 14.491 seconds. Heartbeats did
not create new quotes or reset those ages. See [the three-book computer report](../test/anti_repeat_three_books_probe_report.json).
The full host suite and ESP32 build passed for that pre-estimate version.
This probe models reception and frame orchestration on the computer; it is
separate from the assembled-device baseline. Actual application/SPI host cases
cover stale/offline conditions at all five refresh settings, estimate bounds,
original quote ages and unchanged real-data counters/history.

The 1.0.26 live acceptance run is retained as failed after an unexplained
reboot around 164 seconds. See [its report with separate boot segments](../test/device_release_1.0.26_report.json).
Usable data heap reached 2,052 bytes earlier, around 52 seconds; that reading
does not establish the cause of the later reboot. Manual restart remains
possible, and the old firmware did not expose a reset-reason field.

Review established a separate same-step TLS priority defect, corrected in
1.0.27 as described above. It is not proven to have caused the observed
1.0.26 reboot. Fresh-feed sameness-only REST and the extendable initial OTA
gate were also corrected, with reset-reason diagnostics supporting later
measurements.

The subsequent 1.0.27 live run verified motion over 240.103 seconds: 2,401
of 2,401 transitions changed, with 1,511 display estimates and zero holds,
distinct-value reversals, resets or collection errors. Command gaps averaged
100.00125 ms, ranging from 85 to 113 ms; all 21 chart columns stayed lit.
There were no estimate-bound or marker errors, and the maximum adjustment
was $8. Its automatic OTA check completed at 86.181 seconds.

The [1.0.27 report](../test/device_release_1.0.27_report.json) is nevertheless
retained as failed for the two-feed health target: only one stream remained
connected at the end. Repeated preferred-feed retries replaced working
fallbacks, and actual quote age reached 49.754 seconds. Display estimates
kept the numbers moving through that gap; they did not refresh the actual
market data. Version 1.0.28 preserves a fresh fallback and requires a truly
fresh peer before intentional preferred recovery. Its signed OTA installation and boot were confirmed. The
[v1.0.28 device report](../test/device_release_1.0.28_report.json) passed:
all 2,397 transitions changed over 239.716 seconds at an average 100.007 ms,
with 91–110 ms gaps and zero holds, reversals, resets or collection errors.
All 21 columns remained displayed; 389 estimate frames stayed within $8,
with no bounds, rounding, marker or adjustment errors. The automatic OTA
check ran at 78.689 seconds and flash checkpoints advanced. Bitstamp and
Bitfinex then stayed connected for 138.932 seconds without failures; real
latest accepted quote age stayed within 3.558 seconds in that retained pair. One Coinbase
and one Kraken TLS failure occurred earlier during recovery. Estimates
maintained the display through those gaps without renewing market data.
These counters verify commands rather than visible cathode/matrix light.

The prior 1.0.15 bare-ESP32 measurement passed its 30-second diagnostic but did
not exercise ongoing minute-history requests on the assembled 5-minute range.
It is preserved in [that release report](../test/device_release_1.0.15_report.json).
The new starvation regression checks the missing coverage explicitly.

## Local verification

Run `pio run` and `python3 tools/run_tests.py`. The host suites model
the network, SPI modules and flash. For the live path, check bursts,
out-of-order quotes, repeated prices, stale feeds, offline operation,
all five dial settings and timer rollover. Also check FX conversion,
chart persistence, provider recovery, TLS validation, signed OTA and
boot rollback. Telemetry reports firmware commands. Visible tube and
matrix output require inspection because eXixe has no cathode feedback.

The preserved protocol, CS pins and matrix mapping follow the working demo.
See [the manufacturer protocol](https://github.com/dekuNukem/exixe/blob/master/technical_details.md),
[PCB mapping](PCB_PIN_MAP.md), [endpoint documentation](SOURCES.md), and
[wireless collection/update commands](WIRELESS_DIAGNOSTICS.md).
