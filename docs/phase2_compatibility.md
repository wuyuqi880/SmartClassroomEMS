# Phase 2 compatibility and experiment configuration

## Normal runtime
Default Sensor history synchronization remains mode 1; actuator uses an explicit PI mutex. Do not use the unsynchronized sensor build for the normal demo. The main control coordinator (priority 40) processes a snapshot on a nominal 100 ms absolute period. Three building workers use explicit FIFO priority 40. A dedicated publisher (FIFO 25, nominal 500 ms) owns the IPC connection and monotonically increasing sequence; it reads a PI-protected latest-batch mailbox. IPC and anomaly delivery occur after releasing the mailbox, not in the control loop. Anomaly edges are accumulated between publications; repeated same-room events may coalesce. Startup checks and logs configured scheduling. These periods and priorities are configuration, not measured deadlines.

Analytics event loop and aggregator use FIFO 20; UDP worker FIFO 10; optional bounded CPU load FIFO 30. Replay rejection stops the offending publisher/client instead of disabling validation. Use a new broker for each isolated test or choose a valid --first-seq from logs. Broker teardown checks join/detach/destroy results. Runtime shutdown/reconnect must still be exercised.

## Simulation time and safety
100 ms real = 1 simulated minute (600x), 144 s real = 24 simulated hours. Analytics uses CLOCK_MONOTONIC and starts its simulated Monday 00:00 at its first available batch. Fixed-time reference is 07:00-18:00 on weekdays; integration clips intervals crossing these boundaries. Energy is a zero-order-hold model, not a meter reading. It accumulates only consecutive complete fresh relay-confirmed samples, skips uncovered gaps, and exposes simulated_minute and energy_coverage_sim_seconds. Energy remains null until coverage exists and --relay-ready is supplied. Lamp rating 40 W remains a demonstration assumption until the paper/team confirms the actual value. Sensor occupancy/temperature are still synthetic random values, not a timetable-calibrated dataset; do not claim a validated physical energy-saving percentage or aligned daily occupancy schedule.

Actuator and analytics share the existing analytics age threshold of 3 real seconds through include/simulation_time.h (provisional engineering policy). Actuator rejects absent, future, stale, invalid and mismatched-marker records. Analytics excludes invalid or inconsistent records; stable sensor markers are even. The original protocol header, config, message layout, IDs and replay checks are unchanged.

## Experiment preparation (not executed)
Use one vCPU and the same target/build/workload configuration. Retain actual stdout, exit codes and CSVs. Do not reuse existing output directories.
- Normal: sensor_node --seconds 30 --timing-dir /tmp/ems_normal
- Integrated B: sensor_node --experiment-lock sem --seconds 144 --timing-dir /tmp/ems_runB
- Integrated C: sensor_node --experiment-lock mutex --seconds 144 --timing-dir /tmp/ems_runC
  Both experimental options deliberately make the real P25 publisher hold the actuator state lock for 10 ms per 500 ms publication. Start analytics with --load-cycles 720 for the nominal 144 s CPU-load experiment (150 ms busy / 200 ms period). Start broker first; coordinate the run start and record actual load overlap. The hold is injected stress, not normal code or the exact historical standalone workload. The control coordinator submits the batch and can wait for this lock before signalling the actuator; response starts at snapshot handoff, not the original sensor timer release. Do not conflate these results with the report's old timing analysis.
- Sensor race baseline: make OUT=build/x86_64-runA SENSOR_SYNC_MODE=0 sensor_node
- Sensor PI comparison: make OUT=build/x86_64-sensorPI SENSOR_SYNC_MODE=2 sensor_node
  Use separate executables/outputs. Mode 0 is an intentionally unsafe unsynchronized C data-race baseline on an isolated virtual target. Do not run it as a normal deployment. Check observed torn records; the result may be zero and must not be fabricated. The sensor history lock and actuator state lock are distinct. Mode 1 is the original default mutex, not a non-inheriting semaphore. A controlled comparable race test and final integrated timing evidence still need to be executed and checked.
- Original actuator_demo remains available for controlled standalone semaphore/PI comparisons and delay injection. Preserve existing evidence; new runs have new output directories.

## Build evidence
Normal make -B all: 17 targets built on QNX SDP 8.0, no compiler warnings/errors found.
Separate Run A and Sensor PI binaries built without compiler warnings/errors.
Logs are local in build/phase2_final_build.log, build/phase2_runA_build.log and build/phase2_sensorPI_build.log.
New assertions cover compressed day/week timing, schedule boundaries, and elapsed stale/future room timestamps. Compiled, not yet run on QNX.
Host Python runtime, UDP, Dashboard, real FIFO checks, timing, shutdown and all final regression assertions remain to be verified on the actual target. No report results changed.
