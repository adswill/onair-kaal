#!/usr/bin/env python3
# A small stand-in for rigctld (text protocol) for screenshots and tries without a radio: python3 tools/fake_rigctld.py [port]
import socketserver, sys
state = {"f": "7100000", "m": "USB"}
class H(socketserver.StreamRequestHandler):
    def handle(self):
        for raw in self.rfile:
            c = raw.decode().strip().split()
            if not c: continue
            if c[0] == "f": r = state["f"] + "\n"
            elif c[0] == "m": r = state["m"] + "\n2400\n"
            elif c[0] == "F": state["f"] = str(int(float(c[1]))); r = "RPRT 0\n"
            elif c[0] == "M": state["m"] = c[1]; r = "RPRT 0\n"
            elif c[0] in ("T", "L", "S"): r = "RPRT 0\n"
            else: r = "RPRT -11\n"
            self.wfile.write(r.encode())
class S(socketserver.ThreadingTCPServer): allow_reuse_address = True; daemon_threads = True
S(("127.0.0.1", int(sys.argv[1]) if len(sys.argv) > 1 else 4532), H).serve_forever()
