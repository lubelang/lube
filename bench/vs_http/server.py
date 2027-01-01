"""The six answers, by the server in Python's standard library (http.server, a thread for each connection). server.py PORT"""
import html, json, os, sys
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import parse_qs, unquote, urlsplit

SECURITY = {} if os.environ.get('BARE') else {
    'Content-Security-Policy': "default-src 'self'; script-src 'self'; style-src 'self'; img-src 'self'; connect-src 'self'; object-src 'none'; base-uri 'none'; form-action 'self'; frame-ancestors 'none'",
    'X-Content-Type-Options': 'nosniff', 'Referrer-Policy': 'same-origin', 'Cross-Origin-Opener-Policy': 'same-origin',
    'Cross-Origin-Resource-Policy': 'same-origin', 'X-Frame-Options': 'DENY'}
USERS = [dict(id=i, name=f'User {i} "Ace"', email=f'user{i}@example.com', active=i % 3 != 0) for i in range(1, 21)]
ROWS = [dict(id=i, name=f'Item <{i}> & "co"', price=i * 3) for i in range(1, 101)]

def page_row(r): return f"<tr><td>{r['id']}</td><td>{html.escape(r['name'])}</td><td>{r['price']}</td></tr>"
def page(): return f"<!doctype html>\n<table><tbody>{''.join(map(page_row, ROWS))}</tbody></table>"

class Handler(BaseHTTPRequestHandler):
    protocol_version, wbufsize, disable_nagle_algorithm = 'HTTP/1.1', 1 << 16, True   # (the head and the body in one send)
    def log_message(self, *a): pass
    def answer(self, body, kind='text/plain; charset=utf-8', cache='no-store'):
        body = body if isinstance(body, bytes) else body.encode()
        self.send_response(200)
        for k, v in SECURITY.items(): self.send_header(k, v)
        self.send_header('Content-Type', kind); self.send_header('Content-Length', str(len(body))); self.send_header('Cache-Control', cache)
        self.end_headers(); self.wfile.write(body)
    def do_GET(self):
        url = urlsplit(self.path); path = url.path
        if path == '/': self.answer('Hello, World!')
        elif path.startswith('/hello/'): self.answer(f"{parse_qs(url.query)['greeting'][0]}, {unquote(path[7:])}!")
        elif path == '/users': self.answer(json.dumps(USERS, separators=(',', ':')), 'application/json')
        elif path == '/page': self.answer(page(), 'text/html; charset=utf-8')
        elif path == '/static/app.css':
            with open('public/app.css', 'rb') as f: self.answer(f.read(), 'text/css; charset=utf-8', 'no-cache')
        else: self.send_error(404)
    def do_POST(self):
        form = parse_qs(self.rfile.read(int(self.headers['Content-Length'])).decode())
        self.answer(f"{form['name'][0]}: {int(form['price'][0]) * int(form['count'][0])}")

class Server(ThreadingHTTPServer): request_queue_size = 512
Server(('127.0.0.1', int(sys.argv[1])), Handler).serve_forever()
