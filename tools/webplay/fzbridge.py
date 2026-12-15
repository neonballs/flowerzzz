"""fzbridge - the handful of entry points the browser playground calls.

Everything here goes through the real flowerzzz compiler: lexer, parser,
auditor, type checker and C emitter are the ones in flowerzzz.py, untouched.
"""

import json
import os
import sys
import traceback

import flowerzzz as FZ
import fzrun

WORK = os.environ.get('FZ_WORK', '/work')
RUNTIME_H = os.path.join(WORK, 'fz_runtime.h')

# diagnostics read the source back by its display name, so make the staging
# directory the working directory: `bad.fz` and `/work/bad.fz` are then the
# same file.
try:
    os.chdir(WORK)
except Exception:
    pass


def _stage(src, fname):
    path = os.path.join(WORK, fname)
    d = os.path.dirname(path)
    if d and not os.path.isdir(d):
        os.makedirs(d)
    with open(path, 'w') as f:
        f.write(src)
    return path


def _front_end(src, path, fname):
    """lex, parse, audit.  Returns (tokens, items, notes)."""
    toks = FZ.lex(src, fname)
    items = FZ.Parser(toks, fname).parse_program()
    try:
        notes = FZ.Auditor(FZ.expand_uses(items, path), fname).run()
    except Exception:
        notes = []
    notes.sort(key=lambda n: (n[4] or '', n[1], n[2]))
    return toks, items, notes


def _render_notes(notes, path):
    out = []
    for kind, ln, col, msg, fn, helps, extra, label, width in notes:
        out.append(FZ.format_warning(msg, ln, col, fn, path, help=helps,
                                     notes=extra, label=label, width=width))
    return '\n\n'.join(out)


def fz_compile(src, fname='app.fz'):
    """check + emit C.  Returns a JSON string."""
    path = _stage(src, fname)
    res = {'ok': False, 'diag': '', 'warnings': '', 'c': '', 'code': ''}
    try:
        toks, items, notes = _front_end(src, path, fname)
        res['warnings'] = _render_notes(notes, fname)
    except FZ.FzError as e:
        res['diag'] = FZ.format_error(e, fname)
        res['code'] = FZ.error_code(e.msg)
        return json.dumps(res)
    except Exception:
        res['diag'] = traceback.format_exc()
        return json.dumps(res)
    try:
        comp = FZ.Compiler(FZ.expand_uses(items, path), fname)
        res['c'] = comp.generate()
        res['ok'] = True
    except FZ.FzError as e:
        res['diag'] = FZ.format_error(e, fname)
        res['code'] = FZ.error_code(e.msg)
    except Exception:
        res['diag'] = traceback.format_exc()
    return json.dumps(res)


def fz_run(src, fname='app.fz'):
    """compile with the real front end, then walk its AST."""
    path = _stage(src, fname)
    res = {'ok': False, 'out': '', 'diag': '', 'warnings': ''}
    try:
        toks, items, notes = _front_end(src, path, fname)
        res['warnings'] = _render_notes(notes, fname)
    except FZ.FzError as e:
        res['diag'] = FZ.format_error(e, fname)
        return json.dumps(res)
    except Exception:
        res['diag'] = traceback.format_exc()
        return json.dumps(res)
    try:
        out, ok = fzrun.run_source(FZ, src, path, fname)
        res['out'] = out
        res['ok'] = ok
    except Exception:
        res['diag'] = traceback.format_exc()
    return json.dumps(res)


def fz_tokens(src, fname='app.fz'):
    path = _stage(src, fname)
    try:
        toks = FZ.lex(src, fname)
        toks3 = [(t[0], t[1], t[2]) for t in toks]
        return json.dumps({'ok': True, 'out': FZ.dump_tokens(toks3)})
    except FZ.FzError as e:
        return json.dumps({'ok': False, 'out': FZ.format_error(e, path)})


def fz_ast(src, fname='app.fz'):
    path = _stage(src, fname)
    try:
        toks = FZ.lex(src, fname)
        items = FZ.Parser(toks, fname).parse_program()
        return json.dumps({'ok': True, 'out': FZ.dump_ast(items)})
    except FZ.FzError as e:
        return json.dumps({'ok': False, 'out': FZ.format_error(e, path)})
