#!/usr/bin/env python3
"""flowerzzz playground - a tiny local server around the real compiler.

POST /api/run   {code, stdin, release, audit}  -> {ok, out, err, c, notes, ms}
GET  /api/examples                            -> [{name, code}]
GET  /                                        -> the page
"""
import json, os, subprocess, sys, tempfile, time, shutil
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
FZ = os.path.join(ROOT, 'flowerzzz.py')
EXAMPLES = os.path.join(ROOT, 'examples')
MAX_OUT = 200_000


def run_fz(code, stdin='', release=False, audit=False):
    t0 = time.time()
    work = tempfile.mkdtemp(prefix='fzplay_')
    src = os.path.join(work, 'main.fz')
    try:
        with open(src, 'w', encoding='utf-8') as f:
            f.write(code)
        # copy examples so `use` in a snippet can find them
        for extra in ('mod',):
            p = os.path.join(work, extra)
            if os.path.isdir(os.path.join(ROOT, 'tests', extra)):
                shutil.copytree(os.path.join(ROOT, 'tests', extra), p)
        cmd = [sys.executable, FZ, src, '--emit-c']
        if release:
            cmd.append('--release')
        csrc = ''
        err = ''
        # 1. generate C
        p = subprocess.run(cmd, capture_output=True, text=True, timeout=30, cwd=work)
        cpath = os.path.join(work, 'main.c')
        if os.path.exists(cpath):
            with open(cpath, encoding='utf-8') as f:
                csrc = f.read()
        if p.returncode != 0:
            return {'ok': False, 'phase': 'compile', 'out': '',
                    'err': (p.stderr or p.stdout)[:MAX_OUT], 'c': csrc,
                    'ms': int((time.time() - t0) * 1000)}
        err = p.stderr
        # 2. audit, if asked
        notes = ''
        if audit:
            a = subprocess.run([sys.executable, FZ, src, '--audit', '--check'],
                               capture_output=True, text=True, timeout=30, cwd=work)
            notes = (a.stderr or '')[:MAX_OUT]
        # 3. build and run
        exe = os.path.join(work, 'main')
        b = subprocess.run(['gcc', '-O2', '-o', exe, cpath, '-lm'],
                           capture_output=True, text=True, timeout=120)
        if b.returncode != 0:
            return {'ok': False, 'phase': 'c', 'out': '',
                    'err': b.stderr[:MAX_OUT], 'c': csrc,
                    'notes': notes, 'ms': int((time.time() - t0) * 1000)}
        try:
            r = subprocess.run([exe], input=stdin, capture_output=True,
                               text=True, timeout=10, cwd=work)
            out, rerr, rc = r.stdout, r.stderr, r.returncode
        except subprocess.TimeoutExpired:
            out, rerr, rc = '', 'timed out after 10s - is there an endless loop?', 124
        return {'ok': rc == 0, 'phase': 'run', 'out': out[:MAX_OUT],
                'err': (err + rerr)[:MAX_OUT], 'c': csrc, 'notes': notes,
                'rc': rc, 'ms': int((time.time() - t0) * 1000)}
    except subprocess.TimeoutExpired:
        return {'ok': False, 'phase': 'timeout', 'out': '', 'err': 'took too long', 'c': ''}
    finally:
        shutil.rmtree(work, ignore_errors=True)


def load_examples():
    out = []
    if not os.path.isdir(EXAMPLES):
        return out
    for name in sorted(os.listdir(EXAMPLES)):
        if not name.endswith('.fz'):
            continue
        try:
            with open(os.path.join(EXAMPLES, name), encoding='utf-8') as f:
                out.append({'name': name, 'code': f.read()})
        except OSError:
            pass
    return out


class Handler(BaseHTTPRequestHandler):
    def log_message(self, *a):
        pass

    def _send(self, code, body, ctype='application/json'):
        data = body if isinstance(body, bytes) else body.encode('utf-8')
        self.send_response(code)
        self.send_header('Content-Type', ctype)
        self.send_header('Content-Length', str(len(data)))
        self.send_header('Cache-Control', 'no-store')
        self.end_headers()
        self.wfile.write(data)

    def do_GET(self):
        if self.path.startswith('/api/examples'):
            return self._send(200, json.dumps(load_examples()))
        page = os.path.join(HERE, 'index-server.html')
        if not os.path.exists(page):
            return self._send(500, "index-server.html missing", "text/plain")
        with open(page, 'rb') as f:
            self._send(200, f.read(), 'text/html; charset=utf-8')

    def do_POST(self):
        if not self.path.startswith('/api/run'):
            return self._send(404, json.dumps({'err': 'no such endpoint'}))
        try:
            n = int(self.headers.get('Content-Length') or 0)
            body = json.loads(self.rfile.read(n) or b'{}')
        except (ValueError, json.JSONDecodeError):
            return self._send(400, json.dumps({'err': 'bad request'}))
        code = body.get('code') or ''
        if len(code) > 400_000:
            return self._send(413, json.dumps({'err': 'that program is too large'}))
        res = run_fz(code, body.get('stdin', ''),
                     bool(body.get('release')), bool(body.get('audit')))
        return self._send(200, json.dumps(res))


def main():
    port = int(os.environ.get('FZPLAY_PORT', '8770'))
    srv = ThreadingHTTPServer(('127.0.0.1', port), Handler)
    print('flowerzzz playground on http://127.0.0.1:%d' % port, flush=True)
    try:
        srv.serve_forever()
    except KeyboardInterrupt:
        pass


if __name__ == '__main__':
    main()
