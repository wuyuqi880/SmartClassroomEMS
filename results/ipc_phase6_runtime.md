# Member 3 - WU YUQI: QNX IPC runtime evidence

Observed 2026-12-09; documented 2026-12-11. Target: QNX Neutrino SDP 8.0 x86_64 virtual target via VS Code QNX Toolkit. Source versions: b88eee1 (initial Phase 6 checks), 4557c13 (corrected integration test), inferred from development sequence. Screenshots do not independently identify the exact build hash or vCPU count. This report transcribes observed screenshots; no raw terminal export or new run is claimed. Original images are retained in the separate evidence package, pending transfer into the repository.

| Test | Observed result |
|---|---|
| Broker startup | Two workers READY; PTHREAD_PRIO_INHERIT initialized |
| Basic security validation | 8/8 passed |
| Secure asynchronous events | 4/4 passed |
| Original integration test | Failed same-process disconnect assertion; corrected in 4557c13 |
| Revised integration test | Alert notification, 100 publications, 100 notifications and latest batch retrieval passed |
| Forced disconnect | All three checks passed |
| Broker-side subscription cleanup | subscriptions_cleared=1 and subsequent requests OK |

## Publisher round-trip time

| Metric | Observed value |
|---|---:|
| Sample count | 100 |
| Mean | 0.114660 ms |
| Maximum | 1.946666 ms (sample 95) |
| Minimum | 0.042757 ms |
| Successful data-ready notifications | 100/100 |

The [sample CSV](ipc_rtt_100.csv) contains all 100 screenshot-transcribed elapsed MsgSend RTT values in nanoseconds. Sum = 11,466,023 ns; mean = 114,660.23 ns, matching the displayed mean rounded to six decimal places in milliseconds. These measurements are for the standalone synthetic IPC workload with logging enabled, not integrated Run A/B/C results or a proven worst-case bound.

## Observed console excerpts

```text
RESULT 8/8 passed
RESULT 4/4 passed
PASS anomaly and alarm notification with counters
PASS publisher continuity and latest batch
PASS all 100 data-ready notifications received
RTT samples=100 mean_ms=0.114660 max_ms=1.946666
RESULT integration checks passed
PASS child registered before forced termination
PASS kernel disconnect after SIGKILL; check broker subscriptions_cleared=1
PASS broker accepts and returns telemetry after client death
RESULT disconnect checks passed
[broker] DISCONNECT scoid=65537 subscriptions_cleared=1 total=2
[broker] worker=1 type=24579 source=3 seq=1001 status=OK
[broker] worker=1 type=24577 source=1 seq=1000 status=OK
[broker] worker=1 type=24579 source=3 seq=1002 status=OK
```

## Pending verification

- Archive original screenshots and raw terminal logs where available.
- Graceful shutdown: on an isolated target, obtain broker PID with pidin ar, send SIGTERM to the broker from the target shell; capture STOPPED summary and confirm exit. Debugger Stop is not proof of graceful shutdown.
- Concurrent workload and scheduling/priority inheritance: measure actual behavior under concurrent publication, fetches and CPU load. Two workers ready is not proof of priority inheritance under contention.
- Review mutex lock/unlock, pthread_join and resource cleanup return values.
- Team approval of proposed validity bit; real module integration and Run A/B/C measurements.

No protocol or source code changes are included in this evidence update.
