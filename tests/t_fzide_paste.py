#!/usr/bin/env python3
"""Drive fzide through a real pty and check that pasting lands verbatim.

Covers: bracketed paste (ESC[200~ .. ESC[201~) is enabled and read whole,
a multi-line paste goes in literally with no auto-indent, Ctrl-V reads the
system clipboard, and a yank emits an OSC 52 sequence.
"""
import fcntl
import os
import pty
import select
import struct
import subprocess
import sys
import tempfile
import termios
import time

HERE = os.path.dirname(os.path.abspath(__file__))
IDE = os.path.normpath(os.path.join(HERE, '..', 'editor', 'fzide'))
ESC = '\x1b'
P200 = ESC + '[200~'
P201 = ESC + '[201~'


class Term:
    def __init__(self, path):
        self.master, slave = pty.openpty()
        fcntl.ioctl(slave, termios.TIOCSWINSZ, struct.pack('HHHH', 24, 80, 0, 0))
        env = dict(os.environ)
        env['TERM'] = 'xterm-256color'
        env.pop('COLUMNS', None)
        env.pop('LINES', None)
        self.proc = subprocess.Popen([sys.executable, IDE, path],
                                     stdin=slave, stdout=slave, stderr=slave,
                                     env=env, close_fds=True)
        os.close(slave)
        self.out = ''
        self.settle(0.7)

    def settle(self, secs):
        """Drain the pty for a while."""
        end = time.time() + secs
        while time.time() < end:
            r, _, _ = select.select([self.master], [], [], 0.05)
            if r:
                try:
                    data = os.read(self.master, 65536)
                except OSError:
                    break
                if not data:
                    break
                self.out += data.decode('utf-8', 'replace')

    def send(self, s, pause=0.12):
        os.write(self.master, s.encode('utf-8'))
        self.settle(pause)

    def quit(self):
        try:
            os.write(self.master, b'\x1b:wq\r')
        except OSError:
            pass
        self.settle(0.5)
        try:
            self.proc.wait(timeout=3)
        except subprocess.TimeoutExpired:
            self.proc.kill()
            return 1
        return self.proc.returncode


fails = []


def check(name, got, want):
    if got != want:
        fails.append('%s: got %r want %r' % (name, got, want))


def run(path, keys):
    t = Term(path)
    for k in keys:
        t.send(k)
    rc = t.quit()
    return t, rc


with tempfile.TemporaryDirectory() as d:
    # 1. a bracketed multi-line paste in insert mode lands exactly as sent,
    #    indentation and tabs included, with no auto-indent added
    p1 = os.path.join(d, 'a.fz')
    open(p1, 'w').write('top\n')
    text = 'exists int x = 1;\n\tif (x > 0) {\n        println(x);\n}\n'
    t, rc = run(p1, ['i', P200 + text + P201, ESC])
    check('rc', rc, 0)
    check('bracketed paste', open(p1).read(), text + 'top\n')
    check('paste mode on', ESC + '[?2004h' in t.out, True)
    check('paste mode off', ESC + '[?2004l' in t.out, True)

    # 2. a paste in normal mode goes in as lines after the cursor line
    p2 = os.path.join(d, 'b.fz')
    open(p2, 'w').write('one\n')
    t, rc = run(p2, ['j', P200 + 'two\nthree\n' + P201, ESC])
    check('linewise paste', open(p2).read(), 'one\ntwo\nthree\n')

    # 3. a yank puts the text on the system clipboard via OSC 52 (base64)
    p3 = os.path.join(d, 'c.fz')
    open(p3, 'w').write('hello\n')
    t, rc = run(p3, ['y', 'y'])
    check('osc52 yank', ESC + ']52;c;aGVsbG8=' + ESC + '\\' in t.out, True)

    # 4. Ctrl-V reads the system clipboard: point the reader at a fake wl-paste
    p4 = os.path.join(d, 'd.fz')
    open(p4, 'w').write('')
    bindir = os.path.join(d, 'bin')
    os.makedirs(bindir)
    fake = os.path.join(bindir, 'wl-paste')
    open(fake, 'w').write('#!/bin/sh\nprintf "from the clipboard\\nline two\\n"\n')
    os.chmod(fake, 0o755)
    old = os.environ.get('PATH', '')
    os.environ['PATH'] = bindir + ':' + old
    try:
        t, rc = run(p4, ['i', '\x16', ESC])
    finally:
        os.environ['PATH'] = old
    # the file started as one empty line, so the paste leaves a trailing one
    check('ctrl-v paste', open(p4).read(),
          'from the clipboard\nline two\n\n')

    # 5. a paste that contains an ESC-free "q" must not quit the editor
    p5 = os.path.join(d, 'e.fz')
    open(p5, 'w').write('')
    t, rc = run(p5, ['i', P200 + 'qqqq\n:q!\n' + P201, ESC])
    check('paste is not keys', open(p5).read(), 'qqqq\n:q!\n\n')
    check('still alive', rc, 0)

if fails:
    for f in fails:
        print('FAIL ' + f)
    sys.exit(1)
print('ok')
