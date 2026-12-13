# Experimental evidence

SmartClassroomEMS, QNX SDP 8.0 x86_64 software-in-the-loop (SIL). This directory contains selected actual QNX run records, not generated measurements. Synthetic classroom inputs and software relay outputs are used; energy is a model estimate.

| Folder | Report section | Evidence |
|---|---|---|
| 01_IPC_Security | 4.2.3, 4.3 | Eight status checks, four event checks, integrated event and disconnect tests, original Phase 6 RTT samples |
| 02_Race_Condition | 4.2.1 | Deterministic no-lock/PI logs and test-only instrumentation |
| 03_Priority_Inversion | 4.2.2 | Original historical standalone B/C CSVs (720 releases each); comparison chart; separate repository actuator CSVs |
| 04_Timing_Verification | 4.3 | Five integrated run actuator/watchdog CSVs and original metrics; corrected chart |
| 05_Energy_Analysis | 4.4 | Normal-day UDP telemetry; use the sample at 1440.001 simulated minutes, not the final sample |
| 06_System_Integration | 4.1, 4.3 | Regression summary, disconnect log, final live runtime console and actual QNX thread list |
| 07_Dashboard | 4.4 | Current dashboard live screenshot and matching API response (recorded=false) |

## Measurement boundaries
The Phase 5 timing experiments used the production source revision 279366e. The later dashboard screenshot comes from the final integrated demonstration, a separate 60-second run. Do not combine those samples with the historical standalone tests. Each integrated A/B/C comparison lasted 30 seconds; the normal run lasted 152 seconds. The deterministic race test deliberately forces a read/write overlap, while the separate 20-second gap tests observed no torn records. The historical standalone B/C results were 411/720 vs 0/720 deadline misses and 197.117 vs 7.514 ms maximum response. The integrated tests observed zero actuator deadline misses but missed the sensor-jitter target. No kernel System Profiler trace was collected for those runs; CLOCK_MONOTONIC application timing does not establish formal WCET or end-to-end schedulability. See results/final_verification.md and results/ipc_phase6_runtime.md. No physical energy measurements or GenAI model execution are claimed.

The original logs are retained locally. Charts are derived from recorded data; the dashboard image is an actual live browser capture. The image is a functional demonstration, not a timing trace. The screenshot is from early simulated time, when the fixed-time energy reference is zero.