# ============================================================================
# yolo_desc.py — SOLO local image understanding (object-level).
# Uses the user's existing .venv (ultralytics + onnxruntime) and yolov8n.onnx
# to detect objects in an image and prints a comma-joined class list
# (e.g. "person, dog").
#
# Two modes:
#   * one-shot  : python yolo_desc.py <image_path>  (C++ fallback path)
#   * --serve   : persistent HTTP worker. Loads the ONNX model ONCE and keeps
#                 it resident; C++ (vision.cpp) POSTs {"path": img} to
#                 http://127.0.0.1:<port>/describe and gets the class list back.
#                 This removes per-image python startup + model reload, which
#                 is the main source of slow image understanding.
#                 GET /health -> {"status":"ok"}
# ============================================================================
import sys, os, json

MODEL = os.environ.get("YOLO_MODEL", "models/yolov8n.onnx")

def _describe(model, img):
    res = model.predict(img, verbose=False)
    names = set()
    for r in res:
        if r.boxes is not None:
            for c in r.boxes.cls:
                try:
                    names.add(r.names[int(c)])
                except Exception:
                    pass
    return ",".join(sorted(names))

def serve(port):
    import http.server, threading
    from ultralytics import YOLO
    model = YOLO(MODEL)  # load once, keep resident
    class H(http.server.BaseHTTPRequestHandler):
        def log_message(self, *a):
            pass
        def _send(self, code, body):
            b = json.dumps(body).encode("utf-8")
            self.send_response(code)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(b)))
            self.end_headers()
            self.wfile.write(b)
        def do_GET(self):
            if self.path.startswith("/health"):
                self._send(200, {"status": "ok"})
            else:
                self._send(404, {"error": "not found"})
        def do_POST(self):
            try:
                ln = int(self.headers.get("Content-Length", 0) or 0)
                body = json.loads(self.rfile.read(ln).decode("utf-8", "replace"))
                img = body.get("path", "")
                if not img or not os.path.isfile(img):
                    self._send(400, {"error": "missing image path"})
                    return
                desc = _describe(model, img)
                self._send(200, {"desc": desc})
            except Exception as e:
                self._send(500, {"error": str(e)})
    http.server.HTTPServer(("127.0.0.1", port), H).serve_forever()

def main():
    if len(sys.argv) >= 2 and sys.argv[1] == "--serve":
        port = 9123
        if len(sys.argv) >= 3:
            try:
                port = int(sys.argv[2])
            except Exception:
                pass
        serve(port)
        return 0
    if len(sys.argv) < 2:
        print("", end="", flush=True); return 0
    img = sys.argv[1]
    if not os.path.isfile(img):
        print("", end="", flush=True); return 0
    try:
        from ultralytics import YOLO
        model = YOLO(MODEL)
        print(_describe(model, img), end="", flush=True)
    except Exception as e:
        sys.stderr.write("yolo_err: %s\n" % e)
        print("", end="", flush=True)
    return 0

if __name__ == "__main__":
    sys.exit(main())
