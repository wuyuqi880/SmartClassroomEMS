# Host Dashboard

Independent read-only host interface for Smart Classroom EMS (SDG 4). The UDP receiver owns the atomic snapshot; the dashboard never binds the UDP port, writes to QNX control, or invokes GenAI. No additional packages, CDN, accounts, or internet access are required.

## Run on the Windows host

Use the same snapshot path in both processes, and a fresh output directory for each run.

```cmd
python host\receiver.py --bind 192.168.15.1 --port 5005 --snapshot build\phase6-demo\latest.json --log build\phase6-demo\telemetry.jsonl
python host\dashboard.py --snapshot build\phase6-demo\latest.json --web-port 8088
```

The bind address is specific to the verified VMware host. Adjust for another host network. On the integration laptop, Python is installed at D:\Python314\python.exe. Open http://127.0.0.1:8088. The dashboard listens only on loopback.

## Display and limitations

The page uses only the existing analytics JSON: valid/occupied classrooms, mean temperature, active AC/lamp relays, invalid/inconsistent records, anomaly/alarm counters, compressed simulated clock and estimated cumulative energy. It polls the local HTTP endpoint every second. The expected UDP period is 5 seconds; after 12 seconds without a packet, the last values are explicitly marked stale. Energy is hidden when relay outputs are unconfirmed, and percentage reduction is undefined while the fixed reference is zero. Negative savings are labelled an increase. Cumulative estimates exclude incomplete intervals and show the energy coverage and lamp power assumption. Energy values are SIL model estimates, not meter readings.

The raw JSON is available in a collapsed details panel. GenAI is optional, with no model invoked by this UI. No per-room values or individual security rejection counters exist in the current aggregate UDP schema; these are not fabricated.

## Verification

Phase 6: nine DOM-logic assertions passed (missing data, recorded example, stale state, negative savings, zero baseline, unconfirmed relays, anomaly/invalid counters, incomplete sample, API error). Missing/stale snapshot API checks passed. A new 24-second QNX run delivered three real UDP packets to the receiver. Dashboard HTTP /data returned real QNX telemetry. A 1440 x 1000 Edge screenshot was captured during live reception and visually reviewed. All three QNX processes exited zero. The screenshot is display evidence, not a timing experiment. See local build/phase6_live_20261211_213901 and build/phase6_ui_test.log. GenAI model execution was not tested.
