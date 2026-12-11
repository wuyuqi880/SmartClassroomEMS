# Team development workflow
| Member | Branch | Module |
|---|---|---|
| Nada | feature/sensor | src/sensor_node |
| Heba | feature/actuator | src/actuator_ctrl |
| Yuqi | feature/ipc-broker | src/ipc_security_broker |
| Nawseedah | feature/analytics | src/telemetry_genai_client |

The sensor and actuator may be separate source files in the same QNX process. Keep the three-process architecture agreed in the report.

1. Accept the repository invitation, clone the repository, and check out your branch.
2. Review docs/integration_handoff.md. Agree on include/protocol.h and include/config.h before implementing code.
3. Work in your module. If changing shared files or the Makefile, coordinate first.
4. Build with QNX SDP 8.0 and run on the virtual target; record actual test evidence.
5. Commit your own work with meaningful messages and push your branch.
6. Open a pull request to main for review and integration.

The current repository contains the IPC prototype, Member 1's sensor node, and the Member 1 + Member 2 sensor/actuator integration on `feature/actuator`. The analytics client remains pending. The integrated target and report's full timing, priority inversion and profiler evidence still need QNX verification. Do not commit QNX licenses, personal credentials, local VM images or build binaries. Demo constants in config.h are not real security credentials.
