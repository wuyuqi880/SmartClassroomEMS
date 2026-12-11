"""Read-only dashboard for the shared host telemetry snapshot."""
import argparse
import json
import math
import time
from pathlib import Path
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

HTML_PATH = Path(__file__).with_name("dashboard.html")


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


def main():
    p = argparse.ArgumentParser()
    p.add_argument("--snapshot", default="results/member4/latest.json")
    p.add_argument("--web-port", type=int, default=8088)
    args = p.parse_args()
    snapshot = Path(args.snapshot)
    html = HTML_PATH.read_bytes()

    class Handler(BaseHTTPRequestHandler):
        def do_GET(self):
            if self.path == "/data":
                body = json.dumps(read_snapshot(snapshot), allow_nan=False).encode()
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
        print(f"Dashboard http://127.0.0.1:{args.web_port}; snapshot {snapshot.resolve()}", flush=True)
        try:
            server.serve_forever()
        except KeyboardInterrupt:
            pass


if __name__ == "__main__":
    main()
