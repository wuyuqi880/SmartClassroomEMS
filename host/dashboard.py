"""Read-only dashboard: snapshot, bounded telemetry history and recorded experiments."""
import argparse
import json
import math
import time
from pathlib import Path
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

HTML_PATH = Path(__file__).with_name("dashboard.html")
EXPERIMENTS_PATH = HTML_PATH.parent.parent / "results" / "dashboard_experiments.json"


def read_snapshot(path):
    default = {"telemetry": {}, "age_seconds": None, "summary": "Waiting for telemetry"}
    try:
        state = json.loads(path.read_text(encoding="utf-8"))
        telemetry = state.get("telemetry", {})
        received = state.get("received_at_unix")
        if not isinstance(telemetry, dict):
            return default
        age = max(0.0, time.time() - float(received)) if received is not None else None
        if received is not None and not math.isfinite(float(received)):
            return default
        result = {"telemetry": telemetry, "age_seconds": age,
                  "summary": str(state.get("summary", ""))}
        json.dumps(result, allow_nan=False)
        return result
    except (OSError, ValueError, TypeError, AttributeError, OverflowError):
        return default


def numeric(v):
    return isinstance(v, (int, float)) and not isinstance(v, bool) and math.isfinite(v)


def read_history(path, snapshot, limit=120):
    """Read at most 256 KiB and 120 recent packets; never join reset epochs."""
    current = snapshot.get("telemetry", {})
    stamp = current.get("timestamp_ns")
    minute = current.get("simulated_minute")
    if not numeric(stamp) or not numeric(minute):
        return []
    keys = ("timestamp_ns", "simulated_minute", "average_temperature_c",
            "occupied_rooms", "valid_rooms", "energy_kwh", "fixed_energy_kwh",
            "relay_states_confirmed", "complete_energy_interval")
    try:
        with path.open("rb") as f:
            size = f.seek(0, 2)
            offset = max(0, size - 262144)
            f.seek(offset)
            if offset:
                f.readline()
            lines = f.read(262144).splitlines()
    except OSError:
        return []
    points = []
    for line in lines:
        try:
            row = json.loads(line)
            if not isinstance(row, dict) or row.get("total_rooms") != 15:
                continue
            t, m = row.get("timestamp_ns"), row.get("simulated_minute")
            if not numeric(t) or not numeric(m) or m < 0:
                continue
            if points and (t < points[-1]["timestamp_ns"] or m < points[-1]["simulated_minute"]):
                points.clear()
            if t > stamp or m > minute + 0.001:
                continue
            if points and t == points[-1]["timestamp_ns"]:
                continue
            point = {k: row.get(k) if numeric(row.get(k)) else None for k in keys}
            for k in ("relay_states_confirmed", "complete_energy_interval"):
                point[k] = row.get(k) is True
            if not point["relay_states_confirmed"] or not point["complete_energy_interval"]:
                point["energy_kwh"] = point["fixed_energy_kwh"] = None
            points.append(point)
        except (ValueError, TypeError, OverflowError):
            continue
    # Receiver writes snapshot before log. Allow one packet's lag, not unrelated sessions.
    if not points or stamp - points[-1]["timestamp_ns"] > 12_000_000_000:
        return []
    return points[-limit:]


def read_experiments():
    try:
        data = json.loads(EXPERIMENTS_PATH.read_text(encoding="utf-8"))
        json.dumps(data, allow_nan=False)
        return data if isinstance(data, dict) else {}
    except (OSError, ValueError, TypeError):
        return {}


def main():
    p = argparse.ArgumentParser()
    p.add_argument("--snapshot", default="results/member4/latest.json")
    p.add_argument("--history", help="JSONL log matching the snapshot (default: sibling telemetry.jsonl)")
    p.add_argument("--recorded", action="store_true", help="Explicitly label this saved session, never as live")
    p.add_argument("--web-port", type=int, default=8088)
    args = p.parse_args()
    snapshot = Path(args.snapshot)
    history = Path(args.history) if args.history else snapshot.with_name("telemetry.jsonl")
    html = HTML_PATH.read_bytes()
    experiments = read_experiments()

    class Handler(BaseHTTPRequestHandler):
        def do_GET(self):
            if self.path in ("/data", "/history", "/experiments"):
                state = read_snapshot(snapshot)
                state["recorded"] = args.recorded
                value = state if self.path == "/data" else (
                    {"points": read_history(history, state), "recorded": args.recorded}
                    if self.path == "/history" else experiments)
                body = json.dumps(value, allow_nan=False).encode()
                kind = "application/json"
            elif self.path == "/":
                body, kind = html, "text/html; charset=utf-8"
            else:
                self.send_error(404)
                return
            self.send_response(200)
            self.send_header("Content-Type", kind)
            self.send_header("Cache-Control", "no-store")
            self.send_header("X-Content-Type-Options", "nosniff")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)

        def log_message(self, *_):
            pass

    with ThreadingHTTPServer(("127.0.0.1", args.web_port), Handler) as server:
        print(f"Dashboard http://127.0.0.1:{args.web_port}; snapshot {snapshot.resolve()}; recorded={args.recorded}", flush=True)
        try:
            server.serve_forever()
        except KeyboardInterrupt:
            pass


if __name__ == "__main__":
    main()
