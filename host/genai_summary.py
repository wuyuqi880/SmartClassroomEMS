"""Optional local GenAI summary; advisory only, outside the QNX control loop."""
import json
import urllib.request

def summarize(model, data):
    prompt = ("Summarize this simulated classroom telemetry in three short sentences. "
              "State missing or invalid data, do not invent measurements, and do not "
              "recommend automatic control changes. " + json.dumps(data))
    try:
        req = urllib.request.Request(
            "http://127.0.0.1:11434/api/generate",
            data=json.dumps({"model": model, "prompt": prompt, "stream": False}).encode(),
            headers={"Content-Type": "application/json"})
        with urllib.request.urlopen(req, timeout=30) as response:
            output = json.load(response)["response"]
        return "Local GenAI (advisory only): " + str(output)
    except Exception as exc:
        return "Local GenAI unavailable: " + str(exc)
