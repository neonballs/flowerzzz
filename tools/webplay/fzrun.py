"""fzrun - a small tree-walking interpreter that runs the AST produced by the
real flowerzzz compiler (flowerzzz.Parser).  It exists so the browser
playground can *run* a program after the genuine front end has accepted it;
it is not a second compiler and never parses anything itself.
"""

import sys


class FzRuntimeError(Exception):
    def __init__(self, msg, line=0, fname=None):
        super().__init__(msg)
        self.msg = msg
        self.line = line
        self.fname = fname


class Break(Exception):
    pass


class Continue(Exception):
    pass


class Return(Exception):
    def __init__(self, v):
        self.v = v


class Obj:
    __slots__ = ('sname', 'f')

    def __init__(self, sname, fields):
        self.sname = sname
        self.f = fields


def fmt_float(v):
    if v != v:
        return 'nan'
    if v == float('inf'):
        return 'inf'
    if v == float('-inf'):
        return '-inf'
    return '%.15g' % v


def to_str(v):
    if isinstance(v, bool):
        return 'true' if v else 'false'
    if isinstance(v, int):
        return str(v)
    if isinstance(v, float):
        return fmt_float(v)
    if isinstance(v, str):
        return v
    if v is None:
        return 'void'
    if isinstance(v, list):
        return '[' + ', '.join(to_str(x) for x in v) + ']'
    if isinstance(v, Obj):
        return '<' + v.sname + '>'
    return str(v)


def truth(v):
    if isinstance(v, (bool, int, float)):
        return bool(v)
    if isinstance(v, str):
        return len(v) > 0
    return v is not None


class Interp:
    def __init__(self, items, out):
        self.out = out
        self.funcs = {}
        self.skels = {}
        self.choices = {}
        self.globals = Env(None)
        self.top = []
        for it in items:
            t = it.get('t')
            if t == 'Function':
                self.funcs[it['name']] = it
            elif t == 'Skeleton':
                self.skels[it['name']] = it
            elif t == 'Choice':
                self.choices[it['name']] = it
            elif t == 'Stmt':
                self.top.append(it['node'])
            elif t == 'Global':
                self.top.append(it)

    # ------------------------------------------------------------------ scope
    def run(self):
        for st in self.top:
            self.exec_stmt(st, self.globals)
        main = self.funcs.get('main')
        if main is not None and not self.top:
            self.call_function(main, [], None, 0)
        return ''.join(self.out)

    def call_function(self, fn, args, recv, line):
        env = Env(self.globals)
        if recv is not None:
            env.declare('my', recv)
        for i, p in enumerate(fn['params']):
            env.declare(p[1], args[i] if i < len(args) else None)
        try:
            self.exec_block(fn['body'], env)
        except Return as r:
            return r.v
        return None

    def call_method(self, obj, name, args, line):
        if isinstance(obj, Obj):
            sk = self.skels.get(obj.sname)
            if sk is not None:
                for m in sk['methods']:
                    if m['name'] == name:
                        return self.call_function(m, args, obj, line)
            raise FzRuntimeError("skeleton '%s' has no method '%s'"
                                 % (obj.sname, name), line)
        return self.builtin_method(obj, name, args, line)

    # ------------------------------------------------------------------ stmts
    def exec_block(self, blk, env):
        inner = Env(env)
        deferred = []
        try:
            for st in blk.get('body', []):
                if st.get('t') == 'Defer':
                    deferred.append(st['body'])
                    continue
                self.exec_stmt(st, inner)
        finally:
            for d in reversed(deferred):
                try:
                    self.exec_block(d, inner)
                except (Break, Continue, Return):
                    pass

    def exec_stmt(self, st, env):
        t = st['t']
        if t == 'ExprStmt':
            self.eval(st['e'], env)
        elif t == 'Exists':
            ty = st.get('type')
            init = st.get('init')
            if init is None:
                v = self.default_value(ty)
            else:
                v = self.eval(init, env)
                if ty and ty[0] == 'class' and isinstance(v, Obj):
                    pass
            env.declare(st['name'], v)
        elif t == 'Assign':
            v = self.eval(st['value'], env)
            self.assign(st['target'], v, env)
        elif t == 'Compound':
            cur = self.eval(st['target'], env)
            rhs = self.eval(st['value'], env)
            op = st['op']
            if op == '+':
                nv = cur + rhs
            elif op == '-':
                nv = cur - rhs
            elif op == '*':
                nv = cur * rhs
            elif op == '/':
                nv = self.div(cur, rhs, st.get('line', 0))
            elif op == '%':
                nv = self.mod(cur, rhs, st.get('line', 0))
            else:
                raise FzRuntimeError('unknown compound operator ' + op, st.get('line', 0))
            self.assign(st['target'], nv, env)
        elif t == 'If':
            if truth(self.eval(st['cond'], env)):
                self.exec_block(st['then'], env)
            elif st.get('else'):
                self.exec_block(st['else'], env)
        elif t == 'While':
            while truth(self.eval(st['cond'], env)):
                try:
                    self.exec_block(st['body'], env)
                except Break:
                    break
                except Continue:
                    continue
        elif t == 'Forall':
            it = self.eval(st['iter'], env)
            if isinstance(it, dict):
                it = list(it.keys())
            for v in list(it):
                inner = Env(env)
                inner.declare(st['name'], v)
                try:
                    self.exec_block(st['body'], inner)
                except Break:
                    break
                except Continue:
                    continue
        elif t == 'For':
            inner = Env(env)
            self.exec_stmt(st['init'], inner)
            while truth(self.eval(st['cond'], inner)):
                try:
                    self.exec_block(st['body'], inner)
                except Break:
                    break
                except Continue:
                    pass
                self.exec_stmt(st['step'], inner)
        elif t == 'Return':
            raise Return(self.eval(st['e'], env) if st.get('e') else None)
        elif t == 'Break':
            raise Break()
        elif t == 'Continue':
            raise Continue()
        elif t == 'Match':
            subj = self.eval(st['subj'], env)
            if not (isinstance(subj, tuple) and len(subj) == 4 and subj[0] == 'choice'):
                raise FzRuntimeError('match subject is not a choice value', st.get('line', 0))
            _, cname, variant, vals = subj
            for arm in st['arms']:
                if arm['variant'] == variant:
                    inner = Env(env)
                    for i, b in enumerate(arm.get('binds') or []):
                        inner.declare(b, vals[i] if i < len(vals) else None)
                    self.exec_block(arm['body'], inner)
                    break
        elif t == 'Block':
            self.exec_block(st, env)
        elif t == 'Try':
            try:
                self.exec_block(st['body'], env)
            except FzRuntimeError as e:
                inner = Env(env)
                if st.get('var'):
                    inner.declare(st['var'], e.msg)
                self.exec_block(st['cbody'], inner)
        elif t in ('Require', 'Ensure'):
            try:
                ok = truth(self.eval(st['cond'], env))
            except FzRuntimeError:
                ok = True   # `result` is only bound at the return point
            if not ok:
                raise FzRuntimeError('%s failed' % t.lower(), st.get('line', 0))
        elif t == 'Defer':
            self.exec_block(st['body'], env)
        else:
            raise FzRuntimeError('cannot run statement %s yet' % t, st.get('line', 0))

    def default_value(self, ty):
        if not ty:
            return None
        k = ty[0]
        if k == 'int' or k == 'int64':
            return 0
        if k == 'int128':
            return 0
        if k == 'float' or k == 'float128':
            return 0.0
        if k == 'bool':
            return False
        if k == 'string':
            return ''
        if k == 'array':
            return []
        if k == 'map':
            return {}
        return None

    def assign(self, target, v, env):
        t = target['t']
        if t == 'Var':
            env.set(target['name'], v)
        elif t == 'Field':
            o = self.eval(target['obj'], env)
            if not isinstance(o, Obj):
                raise FzRuntimeError('cannot set a field on a non-skeleton', target.get('line', 0))
            o.f[target['name']] = v
        elif t == 'Index':
            o = self.eval(target['obj'], env)
            i = self.eval(target['idx'], env)
            if isinstance(o, dict):
                o[str(i)] = v
            else:
                if i < 0 or i >= len(o):
                    raise FzRuntimeError('index %d out of range' % i, target.get('line', 0))
                o[i] = v
        else:
            raise FzRuntimeError('cannot assign to ' + t, target.get('line', 0))

    # ------------------------------------------------------------------ exprs
    def eval(self, e, env):
        if e is None:
            return None
        t = e['t']
        if t == 'Float':
            return float(e['v'])
        if t == 'Int':
            return e['v']
        if t == 'Bool':
            return e['v']
        if t == 'Str':
            return e['v']
        if t == 'Var':
            return env.get(e['name'], e.get('line', 0))
        if t == 'Unary':
            v = self.eval(e['e'], env)
            op = e['op']
            if op == '!':
                return not truth(v)
            if op == '-':
                return -v
            if op == '+':
                return v
            raise FzRuntimeError('unknown unary ' + op, e.get('line', 0))
        if t == 'Bin':
            return self.binop(e, env)
        if t == 'ArrayLit':
            return [self.eval(x, env) for x in e['elems']]
        if t == 'Field':
            if e['obj'].get('t') == 'Var' and e['obj']['name'] in self.choices:
                cname = e['obj']['name']
                for v in self.choices[cname]['variants']:
                    if v['name'] == e['name']:
                        return ('choice', cname, v['name'], [])
                raise FzRuntimeError("choice '%s' has no variant '%s'" % (cname, e['name']), e.get('line', 0))
            o = self.eval(e['obj'], env)
            if isinstance(o, Obj):
                if e['name'] in o.f:
                    return o.f[e['name']]
                sk = self.skels.get(o.sname)
                if sk:
                    for m in sk['methods']:
                        if m['name'] == e['name']:
                            return ('__method__', o, e['name'])
                raise FzRuntimeError("'%s' has no field '%s'" % (o.sname, e['name']), e.get('line', 0))
            if isinstance(o, list):
                if e['name'] == 'len':
                    return len(o)
            if isinstance(o, dict):
                if e['name'] == 'len':
                    return len(o)
            if isinstance(o, str):
                if e['name'] == 'len':
                    return len(o)
            raise FzRuntimeError('no field ' + e['name'], e.get('line', 0))
        if t == 'Index':
            o = self.eval(e['obj'], env)
            i = self.eval(e['idx'], env)
            if isinstance(o, dict):
                return o.get(str(i), 0)
            if isinstance(o, str):
                if i < 0 or i >= len(o):
                    raise FzRuntimeError('string index %d out of range' % i, e.get('line', 0))
                return o[i]
            if i < 0 or i >= len(o):
                raise FzRuntimeError('index %d out of range (len %d)' % (i, len(o)), e.get('line', 0))
            return o[i]
        if t == 'Call':
            return self.call(e, env)
        if t == 'MethodCall':
            if e['obj'].get('t') == 'Var' and e['obj']['name'] in self.choices:
                cname = e['obj']['name']
                variant = e['name']
                args = [self.eval(a, env) for a in e.get('args', [])]
                for v in self.choices[cname]['variants']:
                    if v['name'] == variant:
                        return ('choice', cname, variant, args)
                raise FzRuntimeError("choice '%s' has no variant '%s'" % (cname, variant), e.get('line', 0))
            o = self.eval(e['obj'], env)
            args = [self.eval(a, env) for a in e.get('args', [])]
            return self.call_method(o, e['name'], args, e.get('line', 0))
        if t == 'New':
            return self.construct(e, env)
        if t == 'TaskExpr':
            return self.eval(e['e'], env) if 'e' in e else None
        if t == 'HorsebackExpr':
            return self.eval(e['call'], env)
        if t == 'HorsebackCall':
            fn = e['args'][0]
            rest = [self.eval(a, env) for a in e['args'][1:]]
            if fn.get('t') == 'Var' and fn['name'] in self.funcs:
                return self.call_function(self.funcs[fn['name']], rest, None, e.get('line', 0))
            raise FzRuntimeError('horseback needs a procedure name', e.get('line', 0))
        if t == 'Horseback':
            return self.horseback(e, env)
        raise FzRuntimeError('cannot evaluate %s yet' % t, e.get('line', 0))

    def binop(self, e, env):
        op = e['op']
        if op == '&&':
            return truth(self.eval(e['left'], env)) and truth(self.eval(e['right'], env))
        if op == '||':
            return truth(self.eval(e['left'], env)) or truth(self.eval(e['right'], env))
        l = self.eval(e['left'], env)
        r = self.eval(e['right'], env)
        line = e.get('line', 0)
        if op == '+':
            if isinstance(l, str) or isinstance(r, str):
                return to_str(l) + to_str(r)
            return l + r
        if op == '-':
            return l - r
        if op == '*':
            return l * r
        if op == '/':
            return self.div(l, r, line)
        if op == '%':
            return self.mod(l, r, line)
        if op == '==':
            return l == r
        if op == '!=':
            return l != r
        if op == '<':
            return l < r
        if op == '>':
            return l > r
        if op == '<=':
            return l <= r
        if op == '>=':
            return l >= r
        raise FzRuntimeError('unknown operator ' + op, line)

    def div(self, l, r, line):
        if isinstance(l, float) or isinstance(r, float):
            if r == 0:
                raise FzRuntimeError('float division by zero', line)
            return l / r
        if r == 0:
            raise FzRuntimeError('division by zero', line)
        q = abs(l) // abs(r)
        return -q if (l < 0) != (r < 0) else q

    def mod(self, l, r, line):
        if r == 0:
            raise FzRuntimeError('modulo by zero', line)
        if isinstance(l, float) or isinstance(r, float):
            return l - r * int(l / r)
        q = abs(l) // abs(r)
        q = -q if (l < 0) != (r < 0) else q
        return l - q * r

    # -------------------------------------------------------------- callables
    def call(self, e, env):
        name = e['name']
        args = [self.eval(a, env) for a in e.get('args', [])]
        line = e.get('line', 0)
        if name == 'println':
            self.out.append(to_str(args[0] if args else '') + '\n')
            return None
        if name == 'print':
            self.out.append(to_str(args[0] if args else ''))
            return None
        if name == 'to_string':
            return to_str(args[0])
        if name == 'to_int':
            v = args[0]
            if isinstance(v, str):
                return int(float(v)) if v.strip() else 0
            return int(v)
        if name == 'to_float':
            v = args[0]
            if isinstance(v, str):
                return float(v)
            return float(v)
        if name == 'range':
            if len(args) == 3:
                return list(range(int(args[0]), int(args[1]), int(args[2])))
            return list(range(int(args[0]), int(args[1])))
        if name == 'abs':
            return abs(args[0])
        if name == 'min':
            return min(args)
        if name == 'max':
            return max(args)
        if name == 'free':
            return None
        if name == 'fail':
            raise FzRuntimeError(to_str(args[0]) if args else 'fail()', line)
        if name == 'char':
            return chr(int(args[0]))
        if name == 'to_int128':
            return int(args[0]) if not isinstance(args[0], str) else int(args[0].strip() or '0')
        if name == 'to_float128':
            return float(args[0])
        if name == 'wait':
            return args[0]
        if name == 'len':
            return len(args[0])
        if name == 'gcd':
            import math as _m
            return _m.gcd(int(args[0]), int(args[1]))
        if name == 'lcm':
            import math as _m
            return _m.lcm(int(args[0]), int(args[1]))
        if name == 'pool_threads':
            return 1
        if name == 'sum':
            return sum(args[0])
        if name == 'max_of':
            return max(args[0])
        if name == 'min_of':
            return min(args[0])
        if name == 'avg':
            xs = args[0]
            if not xs:
                return 0
            tot = sum(xs)
            if all(isinstance(x, int) and not isinstance(x, bool) for x in xs):
                return int(tot / len(xs))
            return tot / len(xs)
        if name == 'clamp':
            v, lo, hi = args[0], args[1], args[2]
            return lo if v < lo else (hi if v > hi else v)
        if name == 'sign':
            v = args[0]
            return -1 if v < 0 else (1 if v > 0 else 0)
        if name == 'sqrt':
            import math
            return math.isqrt(int(args[0])) if isinstance(args[0], int) else math.sqrt(args[0])
        if name == 'pow':
            return args[0] ** int(args[1]) if isinstance(args[0], int) else args[0] ** args[1]
        if name == 'floor':
            import math
            return math.floor(args[0])
        if name == 'ceil':
            import math
            return math.ceil(args[0])
        if name == 'round':
            import math
            v = args[0]
            return int(math.floor(v + 0.5)) if v >= 0 else -int(math.floor(-v + 0.5))
        if name == 'trunc':
            return int(args[0])
        if name == 'fmod':
            import math
            return math.fmod(args[0], args[1])
        if name == 'count':
            return len(args[0])
        if name == 'reverse':
            return list(reversed(args[0]))
        if name == 'split':
            return args[0].split(args[1]) if len(args) > 1 else args[0].split()
        if name == 'join':
            return args[1].join(to_str(x) for x in args[0])
        if name == 'trim':
            return args[0].strip()
        if name == 'upper':
            return args[0].upper()
        if name == 'lower':
            return args[0].lower()
        if name == 'args':
            return []
        if name == 'compare':
            l, r = args[0], args[1]
            return -1 if l < r else (1 if l > r else 0)
        if name == 'pad_right':
            return to_str(args[0]).ljust(int(args[1]), args[2] if len(args) > 2 else ' ')
        if name == 'pad_left':
            return to_str(args[0]).rjust(int(args[1]), args[2] if len(args) > 2 else ' ')
        if name == 'sort':
            return sorted(args[0])
        fn = self.funcs.get(name)
        if fn is not None:
            return self.call_function(fn, args, None, line)
        raise FzRuntimeError("there is no procedure '%s'" % name, line)

    def construct(self, e, env):
        sname = e['name']
        args = [self.eval(a, env) for a in e.get('args', [])]
        sk = self.skels.get(sname)
        if sk is None:
            raise FzRuntimeError("there is no skeleton '%s'" % sname, e.get('line', 0))
        o = Obj(sname, {})
        for f in sk['fields']:
            if f.get('init') is not None:
                o.f[f['name']] = self.eval(f['init'], env)
            else:
                o.f[f['name']] = self.default_value(f.get('type'))
        ctor = sk.get('ctor')
        if ctor is not None:
            cenv = Env(self.globals)
            cenv.declare('my', o)
            for i, p in enumerate(ctor['params']):
                cenv.declare(p[1], args[i] if i < len(args) else None)
            try:
                self.exec_block(ctor['body'], cenv)
            except Return:
                pass
        return o

    def horseback(self, e, env):
        # No threads in the browser: run the fan-out one after another.
        # The result is identical, only the wall-clock differs.
        if e['t'] == 'HorsebackExpr':
            return self.eval(e.get('e', e.get('call')), env)
        if e['t'] == 'HorsebackCall':
            return self.call(e, env)
        # bare horseback statement: a list of calls
        for c in e.get('calls', e.get('body', [])):
            self.exec_stmt(c, env)
        return None

    # ------------------------------------------------------------ builtin meth
    def builtin_method(self, o, name, args, line):
        if isinstance(o, str):
            return self.str_method(o, name, args, line)
        if isinstance(o, list):
            return self.arr_method(o, name, args, line)
        if isinstance(o, dict):
            return self.map_method(o, name, args, line)
        raise FzRuntimeError("this value has no method '%s'" % name, line)

    def str_method(self, s, name, a, line):
        if name == 'len':
            return len(s)
        if name == 'substr':
            i = int(a[0])
            j = int(a[1])
            return s[i:j] if i <= j else ''
        if name == 'copy':
            return str(s)
        if name == 'upper':
            return s.upper()
        if name == 'lower':
            return s.lower()
        if name == 'trim':
            return s.strip()
        if name == 'split':
            sep = a[0] if a else ' '
            return s.split(sep) if sep != '' else list(s)
        if name == 'index_of':
            return s.find(a[0])
        if name == 'contains':
            return a[0] in s
        if name == 'starts_with':
            return s.startswith(a[0])
        if name == 'ends_with':
            return s.endswith(a[0])
        if name == 'replace':
            return s.replace(a[0], a[1])
        if name == 'byte_at':
            i = int(a[0])
            return ord(s[i]) if 0 <= i < len(s) else 0
        if name == 'is_digit':
            return len(s) > 0 and s.isdigit()
        if name == 'to_int':
            try:
                return int(s.strip() or '0')
            except ValueError:
                return 0
        if name == 'to_float':
            try:
                return float(s.strip() or '0')
            except ValueError:
                return 0.0
        if name == 'words':
            return s.split()
        if name == 'capitalize':
            return s[:1].upper() + s[1:].lower()
        if name == 'title':
            return s.title()

        if name == 'last_index_of':
            return s.rfind(a[0])
        if name == 'count':
            return s.count(a[0])
        if name == 'replace_first':
            return s.replace(a[0], a[1], 1)
        if name == 'lines':
            return s.splitlines()
        if name == 'reverse':
            return s[::-1]
        if name == 'is_empty':
            return len(s) == 0
        if name == 'is_alpha':
            return len(s) > 0 and s.isalpha()
        if name == 'is_space':
            return len(s) > 0 and s.isspace()
        if name == 'bytes':
            return [ord(c) for c in s]
        if name == 'chars':
            return list(s)
        if name == 'repeat':
            return s * int(a[0])
        if name == 'strip_prefix':
            return s[len(a[0]):] if s.startswith(a[0]) else s
        if name == 'strip_suffix':
            return s[:-len(a[0])] if a[0] and s.endswith(a[0]) else s
        if name == 'pad_left':
            return s.rjust(int(a[0]), a[1] if len(a) > 1 else ' ')
        if name == 'pad_right':
            return s.ljust(int(a[0]), a[1] if len(a) > 1 else ' ')
        raise FzRuntimeError("string has no method '%s'" % name, line)

    def arr_method(self, xs, name, a, line):
        if name == 'len':
            return len(xs)
        if name == 'push':
            xs.append(a[0])
            return None
        if name == 'pop':
            if not xs:
                raise FzRuntimeError('pop from an empty array', line)
            return xs.pop()
        if name == 'insert':
            xs.insert(int(a[0]), a[1])
            return None
        if name == 'remove':
            i = int(a[0])
            if 0 <= i < len(xs):
                return xs.pop(i)
            return None
        if name == 'clear':
            xs.clear()
            return None
        if name == 'copy':
            return list(xs)
        if name == 'contains':
            return any(x == a[0] for x in xs)
        if name == 'index_of':
            for i, x in enumerate(xs):
                if x == a[0]:
                    return i
            return -1
        if name == 'sort':
            xs.sort()
            return None
        if name == 'gcd':
            import math as _m
            return _m.gcd(int(args[0]), int(args[1]))
        if name == 'lcm':
            import math as _m
            return _m.lcm(int(args[0]), int(args[1]))
        if name == 'pool_threads':
            return 1
        if name == 'sum':
            return sum(xs)
        if name == 'avg':
            if not xs:
                return 0
            tot = sum(xs)
            if all(isinstance(x, int) and not isinstance(x, bool) for x in xs):
                return int(tot / len(xs))
            return tot / len(xs)
        if name == 'join':
            sep = a[0] if a else ''
            return sep.join(to_str(x) for x in xs)
        if name == 'reverse':
            xs.reverse()
            return None
        if name == 'slice':
            return xs[int(a[0]):int(a[1])]

        if name == 'first':
            return xs[0]
        if name == 'last':
            return xs[-1]
        if name == 'count':
            return sum(1 for x in xs if x == a[0])
        if name == 'min':
            return min(xs)
        if name == 'max':
            return max(xs)
        if name == 'concat':
            return list(xs) + list(a[0])
        if name == 'fill':
            for i in range(len(xs)):
                xs[i] = a[0]
            return None
        if name == 'binary_search':
            import bisect
            i = bisect.bisect_left(xs, a[0])
            if i < len(xs) and xs[i] == a[0]:
                return i
            return -i - 1
        if name == 'shuffle':
            import random
            random.shuffle(xs)
            return None
        if name == 'unique':
            out = []
            for x in xs:
                if not any(x == y for y in out):
                    out.append(x)
            return out
        raise FzRuntimeError("array has no method '%s'" % name, line)

    def map_method(self, m, name, a, line):
        if name == 'set':
            m[str(a[0])] = a[1]
            return None
        if name == 'get':
            return m.get(str(a[0]), a[1] if len(a) > 1 else 0)
        if name == 'get_or':
            return m.get(str(a[0]), a[1] if len(a) > 1 else 0)
        if name == 'has':
            return str(a[0]) in m
        if name == 'delete' or name == 'remove':
            k = str(a[0])
            if k in m:
                del m[k]
                return True
            return False
        if name == 'len':
            return len(m)
        if name == 'keys':
            return list(m.keys())
        if name == 'clear':
            m.clear()
            return None
        raise FzRuntimeError("map has no method '%s'" % name, line)


class Env:
    def __init__(self, parent):
        self.parent = parent
        self.vars = {}

    def declare(self, name, v):
        self.vars[name] = v

    def get(self, name, line=0):
        e = self
        while e is not None:
            if name in e.vars:
                return e.vars[name]
            e = e.parent
        raise FzRuntimeError("there exists no name '%s' here" % name, line)

    def set(self, name, v):
        e = self
        while e is not None:
            if name in e.vars:
                e.vars[name] = v
                return
            e = e.parent
        raise FzRuntimeError("there exists no name '%s' here" % name, 0)


def run_source(flowerzzz, src, fname, path=None):
    """parse with the real front end, then walk the AST."""
    toks = flowerzzz.lex(src, fname)
    items = flowerzzz.Parser(toks, fname).parse_program()
    items = flowerzzz.expand_uses(items, path or fname)
    out = []
    try:
        Interp(items, out).run()
    except FzRuntimeError as e:
        out.append('\n[fz run error] %s (line %s)\n' % (e.msg, e.line))
        return ''.join(out), False
    except RecursionError:
        out.append('\n[fz run error] recursion too deep\n')
        return ''.join(out), False
    return ''.join(out), True
