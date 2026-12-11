# Host Dashboard
Independent read-only UI for the Smart Classroom EMS telemetry snapshot.
The receiver writes results/member4/latest.json atomically. The dashboard never binds the UDP port, changes QNX control, or invokes GenAI; it reads the receiver's JSON and displays it.
Run both host programs from the same repository root (or pass the same absolute --snapshot path to both):
```cmd
python host\receiver.py --port 5005
python host\dashboard.py --web-port 8088
```
Open http://127.0.0.1:8088. The dashboard listens only on loopback. It reports absent/stale data and does not invent measurements. The receiver and dashboard are separately maintained components.
Host execution and QNX end-to-end validation are pending; Python was unavailable on the development Windows host.
