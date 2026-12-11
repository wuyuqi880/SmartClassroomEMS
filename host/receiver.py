"""Receive QNX telemetry, save a shared snapshot, and optionally request GenAI."""
import argparse
import json
import os
import socket
import threading
import time
from pathlib import Path
from genai_summary import summarize

def reject_constant(value):
    raise ValueError("invalid JSON constant: " + value)

class Snapshot:
    def __init__(self, path):
        self.path = Path(path)
        self.lock = threading.Lock()
        self.state = {"telemetry": {}, "received_at_unix": None,
                      "summary": "GenAI disabled (use --ollama-model)."}
        self.path.parent.mkdir(parents=True, exist_ok=True)
        self.write_locked()

    def write_locked(self):
        tmp = self.path.with_name(self.path.name + ".tmp")
        try:
            tmp.write_text(json.dumps(self.state, allow_nan=False), encoding="utf-8")
            os.replace(tmp, self.path)
        except OSError as exc:
            print("Snapshot write failed:", exc, flush=True)

    def update(self, data):
        with self.lock:
            self.state["telemetry"] = data
            self.state["received_at_unix"] = time.time()
            self.write_locked()

    def read(self):
        with self.lock:
            return dict(self.state["telemetry"])

    def update_summary(self, value):
        with self.lock:
            self.state["summary"] = value
            self.write_locked()

def ai_worker(model, snapshot, stop):
    snapshot.update_summary("Waiting for telemetry for local GenAI.")
    while not stop.wait(15):
        data = snapshot.read()
        if data:
            snapshot.update_summary(summarize(model, data))

def main():
    p = argparse.ArgumentParser()
    p.add_argument("--bind", default="0.0.0.0")
    p.add_argument("--port", type=int, default=5005)
    p.add_argument("--log", default="results/member4/telemetry.jsonl")
    p.add_argument("--snapshot", default="results/member4/latest.json")
    p.add_argument("--ollama-model", help="Opt in to local Ollama")
    args = p.parse_args()
    stop = threading.Event()
    log = Path(args.log)
    log.parent.mkdir(parents=True, exist_ok=True)
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as sock:
        sock.bind((args.bind, args.port))
        sock.settimeout(1)
        snapshot = Snapshot(args.snapshot)
        if args.ollama_model:
            threading.Thread(target=ai_worker, args=(args.ollama_model, snapshot, stop),
                             daemon=True).start()
        print(f"UDP {args.bind}:{args.port}; snapshot {args.snapshot}", flush=True)
        try:
            while True:
                try:
                    raw, address = sock.recvfrom(8192)
                except socket.timeout:
                    continue
                try:
                    data = json.loads(raw.decode(), parse_constant=reject_constant)
                    if not isinstance(data, dict) or data.get("total_rooms") != 15:
                        raise ValueError("unexpected telemetry schema")
                    line = json.dumps(data, allow_nan=False)
                except (UnicodeError, ValueError, TypeError) as exc:
                    print("Invalid packet:", exc, flush=True)
                    continue
                snapshot.update(data)
                with log.open("a", encoding="utf-8") as out:
                    out.write(line + "\n")
                print(f"Received {len(raw)} bytes from {address}: {line}", flush=True)
        except KeyboardInterrupt:
            print("Receiver stopped")
        finally:
            stop.set()

if __name__ == "__main__":
    main()
