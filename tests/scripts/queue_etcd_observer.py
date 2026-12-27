import json
import ssl
import threading
from http.server import BaseHTTPRequestHandler
from socketserver import ThreadingTCPServer


class ObserveEtcd(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, *args):
        pass

    def do_POST(self):
        data = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        reply = self.server.voter.post(self.path.removeprefix("/v3/"), data)
        self.server.calls.append((self.client_address[1], self.headers.get("Expect")))
        if len(self.server.calls) >= 4:
            self.server.ready.set()
        if self.server.deliver is not None and not self.server.deliver(self.path, data, reply):
            self.close_connection = True
            return
        body = json.dumps(reply).encode()
        self.send_response(200)
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)


def observe(stack, voter, deliver=None):
    context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    context.load_verify_locations(voter.certificates / "client-ca.crt")
    context.verify_mode = ssl.CERT_REQUIRED
    context.load_cert_chain(voter.certificates / "server.crt", voter.certificates / "server.key")
    proxy = stack.enter_context(ThreadingTCPServer(("127.0.0.1", 0), ObserveEtcd))
    proxy.daemon_threads = True
    proxy.socket = context.wrap_socket(proxy.socket, server_side=True)
    proxy.voter = voter
    proxy.calls = []
    proxy.deliver = deliver
    proxy.ready = threading.Event()
    thread = threading.Thread(target=proxy.serve_forever, daemon=True)
    thread.start()
    stack.callback(thread.join)
    stack.callback(proxy.shutdown)
    return proxy
