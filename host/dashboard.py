"""Read-only dashboard for the shared host telemetry snapshot."""
import argparse
import json
import time
from pathlib import Path
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

HTML = """<!doctype html><html lang=en><meta charset=utf-8><meta name=viewport content="width=device-width,initial-scale=1">
<title>Smart Classroom EMS</title>
<style>body{font:15px system-ui;margin:0;background:#f2f6f9;color:#182d40}
header{background:#fff;border-bottom:1px solid #dbe4eb;padding:24px 5vw}
h1{font-size:24px;margin:0}#status{color:#526779;margin-bottom:0}
section{max-width:1150px;margin:24px auto;padding:0 20px}
main{display:grid;grid-template-columns:repeat(auto-fit,minmax(190px,1fr));gap:14px}
article,pre{background:white;border:1px solid #dce3eb;border-radius:12px;padding:18px}
article strong{display:block;font-size:26px;margin-top:12px}
h2{font-size:18px}pre{white-space:pre-wrap;overflow-wrap:anywhere}
.note{color:#526779}</style>
<header><h1>Smart Classroom EMS</h1><p id=status>Waiting for telemetry...</p></header>
<section><h2>Live classroom overview</h2><main id=cards></main>
<p class=note id=energy-note></p><h2>GenAI advisory summary</h2><pre id=summary></pre>
<h2>Latest telemetry</h2><pre id=raw></pre></section>
<script>
async function refresh(){try{const response=await fetch('/data',{cache:'no-store'});if(!response.ok)throw Error('HTTP error');
const d=await response.json(),s=d.telemetry;
document.getElementById('status').textContent=d.age_seconds===null?'Waiting for QNX telemetry':(d.age_seconds>12?'Stale / disconnected':'Receiving')+' | Last packet '+d.age_seconds.toFixed(1)+' s ago';
const fields=[['Valid rooms',s.valid_rooms],['Occupied rooms',s.occupied_rooms],['Average temperature (C)',s.average_temperature_c],['Invalid rooms',s.invalid_rooms],['Inconsistent records',s.inconsistent_records],['Active AC',s.active_ac],['Active lamps',s.active_lamps],['Anomalies',s.anomaly_count],['Alarms',s.alarm_count],['Energy (kWh)',s.energy_kwh],['Fixed-time energy (kWh)',s.fixed_energy_kwh],['Energy saved (%)',s.energy_saving_percent]];
const cards=document.getElementById('cards');cards.replaceChildren();
for(const [k,v] of fields){const a=document.createElement('article');a.textContent=k;const b=document.createElement('strong');b.textContent=v??'N/A';a.append(b);cards.append(a)}
document.getElementById('energy-note').textContent=!s.relay_states_confirmed?'Energy estimates unavailable until actuator states are confirmed.':!s.complete_energy_interval?'Incomplete sample coverage; cumulative energy estimates exclude invalid intervals.':'Model-based energy estimates; not physical meter measurements.';
document.getElementById('summary').textContent=d.summary;
document.getElementById('raw').textContent=JSON.stringify(s,null,2);
}catch(e){document.getElementById('status').textContent='Dashboard unavailable';document.getElementById('cards').replaceChildren();document.getElementById('summary').textContent='Unavailable';document.getElementById('raw').textContent='';document.getElementById('energy-note').textContent=''}}
refresh();setInterval(refresh,1000);
</script></html>"""

def read_snapshot(path):
    default = {"telemetry": {}, "age_seconds": None, "summary": "Waiting for telemetry"}
    try:
        state = json.loads(path.read_text(encoding="utf-8"))
        telemetry = state.get("telemetry", {})
        received = state.get("received_at_unix")
        if not isinstance(telemetry, dict):
            return default
        age = max(0.0, time.time()-float(received)) if received is not None else None
        return {"telemetry": telemetry, "age_seconds": age,
                "summary": str(state.get("summary", ""))}
    except (OSError, ValueError, TypeError, AttributeError):
        return default

def main():
    p = argparse.ArgumentParser()
    p.add_argument("--snapshot", default="results/member4/latest.json")
    p.add_argument("--web-port", type=int, default=8088)
    args = p.parse_args()
    snapshot = Path(args.snapshot)

    class Handler(BaseHTTPRequestHandler):
        def do_GET(self):
            if self.path == "/data":
                body = json.dumps(read_snapshot(snapshot), allow_nan=False).encode()
                kind = "application/json"
            elif self.path == "/":
                body, kind = HTML.encode(), "text/html; charset=utf-8"
            else:
                self.send_error(404)
                return
            self.send_response(200)
            self.send_header("Content-Type", kind)
            self.send_header("Cache-Control", "no-store")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)

        def log_message(self, *_):
            pass

    with ThreadingHTTPServer(("127.0.0.1", args.web_port), Handler) as server:
        print(f"Dashboard http://127.0.0.1:{args.web_port}; snapshot {snapshot.resolve()}", flush=True)
        try:
            server.serve_forever()
        except KeyboardInterrupt:
            pass

if __name__ == "__main__":
    main()
