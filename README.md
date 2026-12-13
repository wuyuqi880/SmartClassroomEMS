# Smart Classroom Energy Management System (EMS)

**SCSE 3143 · Ubiquitous Computing · QNX Neutrino SIL · SDG 4**

A software-in-the-loop adaptation of a published occupancy-based smart classroom energy management system. The prototype simulates 15 classrooms across three buildings, applies real-time lamp/AC control, validates native IPC, and sends aggregate telemetry to a read-only host dashboard.

## Architecture

```mermaid
flowchart TD 
    S[Three building sensor workers] --> H[Protected sensor snapshot]
    H --> A[Actuator and watchdog]
    A --> M[PI-protected telemetry mailbox]
    M --> P[Independent publisher]
    P -->|QNX native IPC| B[IPC security broker]
    B -->|Registered event and fetch| C[Analytics client]
    C -->|JSON / UDP| R[Windows receiver]
    R --> D[Local dashboard]
```

Three QNX processes: `sensor_node`, `ipc_security_broker`, and `telemetry_genai_client`. Host Python services run separately. Normal mode and deliberately injected concurrency experiments are separated.

## Modules

| Module | Responsibility |
|---|---|
| Sensor Node | Periodic simulated readings, validation, filtering, history and snapshot |
| Actuator & Watchdog | Relay decisions, safe invalid/stale/torn handling, deadline monitoring |
| IPC Security Gateway | Token/CRC/type/sequence validation, event notification and disconnect cleanup |
| Analytics & Fault Injection | Compressed simulation clock, energy estimates, UDP and bounded workload |
| Host Dashboard | Read-only classroom monitoring, energy comparison and connection status |

## Build and run

QNX SDP 8.0, x86_64, with QNX virtual target. Initialize the SDK environment, then from the repository root:

```sh
make all
```

Deploy the three production binaries from `build/x86_64-debug` to the QNX target. On the host, start the receiver and dashboard in separate terminals (adjust the VM host IP for your environment):

```sh
python host/receiver.py --bind 192.168.15.1 --port 5005 --snapshot build/demo/latest.json --log build/demo/telemetry.jsonl
python host/dashboard.py --snapshot build/demo/latest.json --web-port 8088
```

On QNX, start the following commands in separate shells, with the broker first:

```sh
./ipc_security_broker
./sensor_node --seconds 152 --timing-dir timing_day
./telemetry_genai_client --host 192.168.15.1 --port 5005 --relay-ready
```

Open http://127.0.0.1:8088 on the host. Use fresh output directories and a fresh broker for isolated regression scenarios. Do not run the intentionally unprotected sensor variant as a normal system.

## Verification

Observed on QNX 8.0.0, x86_64, one vCPU on 11 December 2026.

| Evidence | Observed result |
|---|---|
| Regression scenarios | 15/15 passed |
| Normal 152 s integrated run | 1,518 actuator jobs; zero observed 20 ms misses |
| Integrated IPC | 303 publisher RTT samples; mean 0.135 ms; max 0.362 ms |
| Host UDP | 30/30 received in normal day run |
| Controlled race test | Unprotected markers 3/2; protected 4/4; fail-safe behavior verified |
| Historical standalone B/C | 411/720 vs 0/720 actuator deadline misses |
| Live client failure/recovery | Subscription cleared, sensing continued, valid restart and UDP resumed |

The historical B/C harness is distinct from the new 30-second integrated B/C trials. The latter both had zero actuator misses. Sensor interval jitter exceeded the 1 ms target. The one-day energy estimate (50.622 vs 66.677 kWh) is based on simulated inputs and assumed lamp power, not physical measurements. No kernel .kev file was collected; the recorded timing evidence uses high-resolution monotonic timestamps. Optional GenAI model execution was not verified.

See [final experimental summary](results/final_verification.md), [experiment configuration](docs/phase2_compatibility.md), [dashboard documentation](host/DASHBOARD.md), and [integration handoff](docs/integration_handoff.md). Original member evidence remains in the repository. Full raw integrated evidence is distributed with the course submission, separately from this branch.

## Team

| Member | Technical role |
|---|---|
| Nada | Sensor and context-aware filtering |
| Hebatulla | Actuator and watchdog |
| Wu Yuqi | IPC security gateway, final integration and dashboard |
| Nawseedah | Analytics and fault injection |

Original member branches and commit history are retained. AI-assisted coding and report preparation are disclosed in the technical report. Demo tokens and CRC are not cryptographic authentication; use this prototype only in the isolated development environment.

## Base publication

I. B. Sulistiawati et al., “An energy management system in smart classroom using CupCarbon simulator,” ETASR, 2025. DOI: 10.48084/etasr.11773.
