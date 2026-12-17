#!/usr/bin/env python3
"""Local stand-in for the aggregator (Phase 1). Serves the firmware's mock JSON.

  python3 -I stub_server.py [port]      (default 8088, token from env DASH_TOKEN, default "dev")
  /api/v1/dash   -> ../main/mock_dash.json with ts = now
  /api/v1/wake   -> wake.json next to this file if present, else {"wake":false}
                    e.g. {"wake":true,"page":"printer","ids":["test-1"],"sleep_hint_s":120}
  POST /api/v1/pihole/pause -> {"ok":true}
"""
import json, os, sys, time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

HERE = os.path.dirname(os.path.abspath(__file__))
TOKEN = os.environ.get("DASH_TOKEN", "dev")


def stamp(o, now):
    if isinstance(o, dict):
        return {k: (now if k == "ts" and v == 0 else stamp(v, now)) for k, v in o.items()}
    if isinstance(o, list):
        return [stamp(x, now) for x in o]
    return o


class H(BaseHTTPRequestHandler):
    def reply(self, obj, code=200):
        b = json.dumps(obj, separators=(",", ":")).encode()
        self.send_response(code)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(b)))
        self.end_headers()
        self.wfile.write(b)

    def authed(self):
        if self.headers.get("Authorization") != f"Bearer {TOKEN}":
            self.reply({"error": "unauthorized"}, 401)
            return False
        return True

    def do_GET(self):
        if not self.authed():
            return
        if self.path == "/api/v1/dash":
            self.reply(stamp(json.load(open(os.path.join(HERE, "..", "main", "mock_dash.json"))), int(time.time())))
        elif self.path == "/api/v1/wake":
            p = os.path.join(HERE, "wake.json")
            self.reply(json.load(open(p)) if os.path.exists(p) else {"wake": False})
        else:
            self.reply({"error": "not found"}, 404)

    def do_POST(self):
        if not self.authed():
            return
        if self.path == "/api/v1/pihole/pause":
            self.reply({"ok": True, "until": int(time.time()) + 300})
        else:
            self.reply({"error": "not found"}, 404)


if __name__ == "__main__":
    port = int(sys.argv[1]) if len(sys.argv) > 1 else 8088
    print(f"stub on :{port}")
    ThreadingHTTPServer(("0.0.0.0", port), H).serve_forever()
