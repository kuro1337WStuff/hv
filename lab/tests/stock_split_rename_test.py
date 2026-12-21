"""Check that the split of per-vCPU state from board state changed names only.

    python lab/tests/stock_split_rename_test.py            the check
    python lab/tests/stock_split_rename_test.py --report   list every function that differs from the base

The map `stock_split_rename_map.json` beside this file names a base revision,
the firmware files the split touched, and for every function whose text
changed the renames that turn the base text into the present one. The check
takes each function of each listed file from the base revision
(`git show <base>:<path>`), applies the function's renames to its token
stream and requires the result to equal the token stream of the present
source. Comments and white space are not tokens; everything else is,
preprocessor lines included.

What a rename may be. A rule replaces one token sequence by another, and
neither side may hold a keyword of control flow, a comparison, an arithmetic
or logical operator, an assignment, a brace or a semicolon: only names,
numbers and `( ) , -> . & * [ ]`. A changed condition, a changed constant in
a comparison, a new branch or a reordered statement therefore cannot be
written as a rule, and the function fails the comparison. `sizeof` is not a
name a rule may hold. The one exception is written as its own form,
`{"sizeof": [old operand, new operand], "pinned_by": assertion}`: it replaces
exactly `sizeof(old)` by `sizeof(new)`, both operands plain member paths, and
only if the present source holds the given `_Static_assert` that compares two
sizes, so the compiler proves that the size did not change. The other entry
kinds are closed shapes, each checked here:

  aliases   declarations put at the top of a function, `T *name=a->b;`: a
            name for a member, no call and no arithmetic;
  unaliased the same kind of declaration taken out of a function;
  dropped   declarations without an initialiser taken out of a function (the
            object is a member of a record now);
  moved     statements taken out of a function; the same statements, after
            the renames given with them, must stand in the function named;
  inserted  calls of the functions listed under `new`, put into a function;
  constructed  statements without control flow taken out of a function
            because a function listed under `new`, called in the same
            function (or in the one named by `in`), now does their work
            (cold values: covered by the cold test, not by this check);
  decl      one declaration replaced by another of the same name.

Functions listed under `new` have no base text: they construct the records
(addresses and cold values). They are not covered here, and that is the
point of listing them: lab/tests/stock_vcpu_layout_test.c compares every
address they bind and lab/tests/stock_vcpu_cold_test.c every cold byte.

Text outside functions (types, macros, objects, includes) is compared too:
per file, the base text with the listed `removed` pieces taken out and the
file's renames applied must equal the present text with the listed `added`
pieces taken out.

Without the base revision this check cannot run. A checkout without history
(the hosted checks use a depth-1 clone) is reported as SKIPPED with the
reason, on standard output and in the unittest result; it is not a pass.
"""
import json
import re
import subprocess
import sys
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
MAP_PATH = Path(__file__).with_name('stock_split_rename_map.json')

TOKEN = re.compile(r'''
    (?P<ws>[ \t\r\f\v]+|\\\r?\n)
  | (?P<nl>\n)
  | (?P<comment>/\*.*?\*/|//[^\n]*)
  | (?P<str>"(?:\\.|[^"\\\n])*")
  | (?P<chr>'(?:\\.|[^'\\\n])*')
  | (?P<num>\.?[0-9](?:[eEpP][+-]|[0-9A-Za-z_.])*)
  | (?P<id>[A-Za-z_][A-Za-z_0-9]*)
  | (?P<op>\.\.\.|<<=|>>=|->|\+\+|--|<<|>>|<=|>=|==|!=|&&|\|\||[-+*/%&|^]=|\#\#|[-+*/%&|^~!<>=?:;,.()\[\]{}\#])
''', re.S | re.X)
EOL = '<eol>'  # end of a preprocessor line; keeps directives apart from code


def tokens(text):
    """C tokens of `text`; a preprocessor line is its tokens followed by EOL."""
    out, pos, directive, line_start = [], 0, False, True
    while pos < len(text):
        m = TOKEN.match(text, pos)
        if not m:
            raise ValueError(f'cannot tokenise at offset {pos}: {text[pos:pos + 40]!r}')
        pos = m.end()
        kind = m.lastgroup
        if kind == 'nl':
            if directive:
                out.append(EOL)
                directive = False
            line_start = True
        elif kind == 'comment':
            if directive and '\n' in m.group():
                out.append(EOL)
                directive = False
                line_start = True
        elif kind != 'ws':
            if line_start and m.group() == '#':
                directive = True
            line_start = False
            out.append(m.group())
    if directive:
        out.append(EOL)
    return out


def split_functions(toks):
    """-> ({name: tokens of the definition}, tokens outside every definition).
    A definition is `... name ( ... ) { ... }` at brace depth 0 outside a
    preprocessor line."""
    functions, outside = {}, []
    i, start = 0, 0
    n = len(toks)
    while i < n:
        t = toks[i]
        if t == '#':  # a directive at file scope: skip to its end
            while toks[i] != EOL:
                i += 1
            i += 1
            outside.extend(toks[start:i])
            start = i
            continue
        if t in (';',):
            i += 1
            outside.extend(toks[start:i])
            start = i
            continue
        if t == '{':  # a type or an initialiser: skip the braces
            i = match(toks, i) + 1
            continue
        if t == '(' and i > start and re.fullmatch(r'[A-Za-z_]\w*', toks[i - 1]):
            close = match(toks, i)
            if close + 1 < n and toks[close + 1] == '{':
                end = match(toks, close + 1) + 1
                name = toks[i - 1]
                if name in functions:
                    raise ValueError(f'function {name} defined twice in one file')
                functions[name] = toks[start:end]
                i = start = end
                continue
            i = close + 1
            continue
        i += 1
    outside.extend(toks[start:])
    return functions, outside


def match(toks, i):
    """Index of the bracket that closes toks[i]."""
    pairs = {'(': ')', '{': '}', '[': ']'}
    want, depth = pairs[toks[i]], 0
    for j in range(i, len(toks)):
        if toks[j] == toks[i]:
            depth += 1
        elif toks[j] == want:
            depth -= 1
            if not depth:
                return j
    raise ValueError('unbalanced ' + toks[i])


def find(hay, needle, start=0):
    n = len(needle)
    for i in range(start, len(hay) - n + 1):
        if hay[i:i + n] == needle:
            return i
    return -1


def replace_all(hay, old, new):
    """Replace every occurrence; -> (tokens, count)."""
    out, i, count = [], 0, 0
    while True:
        j = find(hay, old, i)
        if j < 0:
            return out + hay[i:], count
        out += hay[i:j] + new
        i = j + len(old)
        count += 1


def remove_once(hay, piece, what):
    j = find(hay, piece)
    if j < 0:
        raise AssertionError(f'{what}: not found: {" ".join(piece)}')
    if find(hay, piece, j + 1) >= 0:
        raise AssertionError(f'{what}: found more than once: {" ".join(piece)}')
    return hay[:j] + hay[j + len(piece):]


CONTROL = {'if', 'else', 'for', 'while', 'do', 'switch', 'case', 'default', 'goto', 'return', 'break',
           'continue', 'sizeof'}
RENAME_PUNCT = {'(', ')', ',', '->', '.', '&', '*', '[', ']'}
NAME = re.compile(r'[A-Za-z_]\w*\Z')
NUMBER = re.compile(r'[0-9]\w*\Z')


def rename_token_ok(t):
    return t in RENAME_PUNCT or NUMBER.match(t) or (NAME.match(t) and t not in CONTROL)


def check_rule(old, new, where):
    """A rule may only rename: see the module text."""
    for side in (old, new):
        bad = [t for t in side if not rename_token_ok(t)]
        if bad:
            raise AssertionError(f'{where}: a rename may not contain {bad}: {" ".join(side)}')
    if not old:
        raise AssertionError(f'{where}: empty left side')


def size_rule(rule, where, source):
    """The explicit sizeof form -> (old tokens, new tokens). `source` is the
    present token stream that must hold the pinning assertion."""
    if set(rule) != {'sizeof', 'pinned_by'} or len(rule['sizeof']) != 2:
        raise AssertionError(f'{where}: a size rule is {{"sizeof": [old, new], "pinned_by": assertion}}')
    operands = [tokens(text) for text in rule['sizeof']]
    for operand in operands:
        if not operand or any(not (t in ('->', '.') or (NAME.match(t) and t not in CONTROL)) for t in operand):
            raise AssertionError(f'{where}: a size operand is a member path: {" ".join(operand)}')
    pin = tokens(rule['pinned_by'])
    if (pin[:2] != ['_Static_assert', '('] or pin[-2:] != [')', ';'] or pin.count('sizeof') != 2
            or pin.count('==') != 1 or any(t in CONTROL - {'sizeof'} or t in ('?', '||', '&&', '!=') for t in pin)):
        raise AssertionError(f'{where}: "pinned_by" is one _Static_assert(sizeof ... == sizeof ..., "text");')
    if source is None or find(source, pin) < 0:
        raise AssertionError(f'{where}: the present source does not hold the assertion {rule["pinned_by"]}')
    return [['sizeof', '('] + operand + [')'] for operand in operands]


def apply_rules(toks, rules, where, need_match=True, source=None):
    for rule in rules:
        if isinstance(rule, dict):
            old, new = size_rule(rule, where, source)
            old_text = ' '.join(old)
        else:
            old_text, new_text = rule
            old, new = tokens(old_text), tokens(new_text)
            check_rule(old, new, where)
        toks, count = replace_all(toks, old, new)
        if need_match and not count:
            raise AssertionError(f'{where}: rule matches nothing: {old_text}')
    return toks


def check_alias(stmt, where):
    """`[const] T [*] name = [&] a (-> | .) b ... ;`"""
    if stmt.count('=') != 1 or stmt[-1] != ';' or stmt.count(';') != 1:
        raise AssertionError(f'{where}: not one initialised declaration: {" ".join(stmt)}')
    eq = stmt.index('=')
    left, right = stmt[:eq], stmt[eq + 1:-1]
    if not left or not NAME.match(left[-1]) or any(not (NAME.match(t) or t == '*') or t in CONTROL for t in left):
        raise AssertionError(f'{where}: left side of an alias: {" ".join(stmt)}')
    if not right or any(not (t in ('->', '.', '&') or (NAME.match(t) and t not in CONTROL)) for t in right):
        raise AssertionError(f'{where}: an alias names a member, nothing else: {" ".join(stmt)}')


def check_dropped(stmt, where):
    """`T [*] name [ [N] ] ;`: a declaration without an initialiser."""
    body = stmt[:-1]
    if stmt[-1] != ';' or any(not (NAME.match(t) or NUMBER.match(t) or t in ('*', '[', ']')) or t in CONTROL
                              for t in body) or len([t for t in body if NAME.match(t)]) < 2:
        raise AssertionError(f'{where}: not a plain declaration: {" ".join(stmt)}')


def check_plain_statements(stmt, where):
    """Statements without control flow and without a block. The text is
    matched as it stands (a sizeof in it may stay); what changes in it goes
    through the rules, which may not hold a sizeof outside the pinned form."""
    bad = [t for t in stmt if t in CONTROL - {'sizeof'} or t in ('{', '}', '?')]
    if bad or stmt[-1] not in (';', EOL):
        raise AssertionError(f'{where}: moved text holds {bad or "no final ;"}: {" ".join(stmt)}')


def check_inserted(stmt, new_functions, where):
    """`constructor ( names ) ;`"""
    if len(stmt) < 4 or stmt[0] not in new_functions or stmt[1] != '(' or stmt[-2:] != [')', ';']:
        raise AssertionError(f'{where}: an inserted statement calls a function listed under "new": {" ".join(stmt)}')
    check_rule(stmt[2:-2] or ['0'], [], where)


def check_decl(old, new, where):
    """One declaration replaced by one that declares the same name."""
    for stmt in (old, new):
        bad = [t for t in stmt if t in CONTROL or t == '?']
        if bad or stmt.count(';') != 1 or stmt[-1] != ';' or '=' not in stmt:
            raise AssertionError(f'{where}: not one initialised declaration: {" ".join(stmt)}')
    if old[old.index('=') - 1] != new[new.index('=') - 1]:
        raise AssertionError(f'{where}: the declared name differs: {" ".join(old)} / {" ".join(new)}')


class Split:
    """The map, the base text and the present text, as token streams."""

    def __init__(self, read_base, read_now, mapping):
        self.map = mapping
        self.new_functions = set(mapping.get('new', []))
        self.base_fn, self.now_fn, self.base_top, self.now_top = {}, {}, {}, {}
        self.where = {}
        self.source = []  # every present token of the listed files: where a size pin must stand
        for path in mapping['files']:
            if path not in mapping.get('new_files', []):
                fn, top = split_functions(tokens(read_base(path)))
                self._merge(self.base_fn, fn, path, 'base')
                self.base_top[path] = top
            now = tokens(read_now(path))
            self.source += now
            fn, top = split_functions(now)
            self._merge(self.now_fn, fn, path, 'present')
            for name in fn:
                self.where[name] = path
            self.now_top[path] = top

    @staticmethod
    def _merge(into, fn, path, which):
        for name, toks in fn.items():
            if name in into:
                raise AssertionError(f'{which}: {name} is defined in two of the listed files ({path})')
            into[name] = toks

    def entry(self, name):
        return self.map.get('functions', {}).get(name, {})

    def expected(self, name):
        """Base text of the function `name` with its map entry applied."""
        e = self.entry(name)
        where = f'function {name}'
        base_name = e.get('base', name)
        if base_name not in self.base_fn:
            raise AssertionError(f'{where}: no function {base_name} in the base revision; list it under "new" '
                                 f'only if it constructs a record')
        toks = list(self.base_fn[base_name])
        for stmt_text in e.get('dropped', []):
            stmt = tokens(stmt_text)
            check_dropped(stmt, where)
            toks = remove_once(toks, stmt, where + ' dropped')
        for stmt_text in e.get('unaliased', []):
            stmt = tokens(stmt_text)
            check_alias(stmt, where)
            toks = remove_once(toks, stmt, where + ' unaliased')
        for item in e.get('constructed', []):
            old = tokens(item['old'])
            check_plain_statements(old, where)
            toks = remove_once(toks, old, where + ' constructed')
            caller = item.get('in', name)  # the function whose inserted statement calls the constructor
            calls = [tokens(s)[0] for s in self.entry(caller).get('inserted', [])]
            if item['by'] not in self.new_functions or item['by'] not in calls:
                raise AssertionError(f'{where}: "constructed" names {item["by"]}, which is not a function listed '
                                     f'under "new" and called by an inserted statement of {caller}')
        for move in e.get('moved', []):
            old = tokens(move['old'])
            check_plain_statements(old, where)
            toks = remove_once(toks, old, where + ' moved')
            renamed = apply_rules(old, move.get('rules', []), where + ' moved', source=self.source)
            if renamed != tokens(move['new']):
                raise AssertionError(f'{where}: moved text is not its renamed base text: {move["new"]}')
            if move['to'] not in self.now_fn or find(self.now_fn[move['to']], renamed) < 0:
                raise AssertionError(f'{where}: moved text is not in {move["to"]}: {move["new"]}')
        for old_text, new_text in e.get('decl', []):
            old, new = tokens(old_text), tokens(new_text)
            check_decl(old, new, where)
            at = find(toks, old)
            if at < 0 or find(toks, old, at + 1) >= 0:
                raise AssertionError(f'{where} decl: not found exactly once: {old_text}')
            toks = toks[:at] + new + toks[at + len(old):]
        toks = apply_rules(toks, e.get('rules', []), where, source=self.source)
        toks = apply_rules(toks, self.map.get('global', []), where, need_match=False)
        return toks

    def present(self, name):
        """Present text of `name` without what the map lists as put in."""
        e = self.entry(name)
        where = f'function {name}'
        toks = list(self.now_fn[name])
        for stmt_text in e.get('aliases', []):
            stmt = tokens(stmt_text)
            check_alias(stmt, where)
            toks = remove_once(toks, stmt, where + ' alias')
        for stmt_text in e.get('inserted', []):
            stmt = tokens(stmt_text)
            check_inserted(stmt, self.new_functions, where)
            toks = remove_once(toks, stmt, where + ' inserted')
        return toks

    def compare_function(self, name):
        """None, or a message that says where `name` differs from its base."""
        want = self.expected(name)
        have = self.present(name)
        if want == have:
            return None
        i = next((k for k in range(min(len(want), len(have))) if want[k] != have[k]), min(len(want), len(have)))
        return (f'{self.where[name]}: function {name} is not its base text under the listed renames; first '
                f'difference at token {i}:\n  base+map: {" ".join(want[max(0, i - 8):i + 12])}\n'
                f'  present : {" ".join(have[max(0, i - 8):i + 12])}')

    def function_failures(self):
        out = []
        base_names = {self.entry(n).get('base', n) for n in self.now_fn if n not in self.new_functions}
        for name in sorted(self.now_fn):
            if name in self.new_functions:
                if name in self.base_fn:
                    out.append(f'{name} is listed under "new" but exists in the base revision')
                continue
            try:
                message = self.compare_function(name)
            except AssertionError as error:
                message = str(error)
            if message:
                out.append(message)
        for name in sorted(set(self.base_fn) - base_names):
            if name not in self.map.get('removed_functions', []):
                out.append(f'function {name} of the base revision is gone and not listed under "removed_functions"')
        for name in self.new_functions - set(self.now_fn):
            out.append(f'"new" lists {name}, which no listed file defines')
        return out

    def toplevel_failures(self):
        out = []
        for path in self.map['files']:
            e = self.map.get('toplevel', {}).get(path, {})
            where = f'{path} outside functions'
            try:
                have = list(self.now_top[path])
                for piece in e.get('added', []):
                    have = remove_once(have, tokens(piece), where + ' added')
                if path in self.map.get('new_files', []):
                    continue  # all of it is new: types and the constructors listed under "new"
                want = list(self.base_top[path])
                for piece in e.get('removed', []):
                    want = remove_once(want, tokens(piece), where + ' removed')
                want = apply_rules(want, e.get('rules', []), where)
                if want != have:
                    i = next((k for k in range(min(len(want), len(have))) if want[k] != have[k]),
                             min(len(want), len(have)))
                    out.append(f'{where}: differs from the base text; first difference at token {i}:\n'
                               f'  base+map: {" ".join(want[max(0, i - 8):i + 12])}\n'
                               f'  present : {" ".join(have[max(0, i - 8):i + 12])}')
            except AssertionError as error:
                out.append(str(error))
        return out


def git(*args):
    return subprocess.run(['git', '-C', str(ROOT), *args], capture_output=True, text=True, encoding='utf-8')


def base_missing(base):
    """None when `git show <base>:path` can work, else the reason it cannot."""
    try:
        r = git('cat-file', '-e', base + '^{commit}')
    except OSError as error:
        return f'git cannot be run ({error})'
    if r.returncode:
        return (f'base revision {base} is not in this checkout (no history: a depth-1 clone, or not a git '
                f'checkout)')
    return None


def load():
    mapping = json.loads(MAP_PATH.read_text(encoding='utf-8'))
    base = mapping['base']

    def read_base(path):
        r = git('show', f'{base}:{path}')
        if r.returncode:
            raise AssertionError(f'git show {base}:{path} failed: {r.stderr.strip()}')
        return r.stdout

    def read_now(path):
        return (ROOT / path).read_text(encoding='utf-8')
    return mapping, read_base, read_now


SKIP_TEXT = 'SKIPPED, NOT RUN: the rename check needs the base revision: '


class RenameOnly(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.mapping = json.loads(MAP_PATH.read_text(encoding='utf-8'))
        cls.reason = base_missing(cls.mapping['base'])
        if cls.reason:
            print(SKIP_TEXT + cls.reason, flush=True)
            raise unittest.SkipTest(SKIP_TEXT + cls.reason)
        mapping, read_base, read_now = load()
        cls.split = Split(read_base, read_now, mapping)

    def test_every_changed_firmware_file_is_listed(self):
        r = git('diff', '--name-only', self.mapping['base'], '--', 'firmware')
        self.assertEqual(r.returncode, 0, r.stderr)
        changed = {p for p in r.stdout.split() if p.endswith(('.h', '.c'))}
        untracked = git('ls-files', '--others', '--exclude-standard', '--', 'firmware').stdout.split()
        changed |= {p for p in untracked if p.endswith(('.h', '.c'))}
        self.assertEqual(sorted(changed - set(self.mapping['files'])), [],
                         'firmware files that differ from the base and are not in the map')
        self.assertEqual(sorted(set(self.mapping['files']) - changed), [], 'listed files that do not differ')

    def test_every_function_is_its_base_text_renamed(self):
        failures = self.split.function_failures()
        self.assertEqual(failures, [], '\n' + '\n'.join(failures))

    def test_text_outside_functions(self):
        failures = self.split.toplevel_failures()
        self.assertEqual(failures, [], '\n' + '\n'.join(failures))

    def test_an_edited_condition_fails_and_no_rule_can_hide_it(self):
        """The checker on its own input: change one comparison in a function
        the split touched and it must fail; a rule that would accept the
        change is refused for its operator."""
        name = self.mapping['selftest_function']
        original = self.split.now_fn[name]
        at = next(i for i, t in enumerate(original) if t == '<')
        try:
            self.split.now_fn[name] = original[:at] + ['<='] + original[at + 1:]
            self.assertIsNotNone(self.split.compare_function(name))
        finally:
            self.split.now_fn[name] = original
        self.assertIsNone(self.split.compare_function(name))
        with self.assertRaises(AssertionError):
            check_rule(tokens('a < b'), tokens('a <= b'), 'self-test')
        for text in ('if', 'x ? y', 'a = b', 'a ; b', '{', 'a == b', 'a || b', '! a', 'return', 'sizeof(a)'):
            with self.assertRaises(AssertionError, msg=text):
                check_rule(tokens(text), tokens('a'), 'self-test')


class Tokeniser(unittest.TestCase):
    """Runs without history: the parts of the check that need no base."""

    def test_tokens(self):
        self.assertEqual(tokens('a->b /* c */ <<= 0x1fu; // d\n"s\\"t" \'\\n\''),
                         ['a', '->', 'b', '<<=', '0x1fu', ';', '"s\\"t"', "'\\n'"])
        self.assertEqual(tokens('#if A \\\n  && B\nx;\n#endif'),
                         ['#', 'if', 'A', '&&', 'B', EOL, 'x', ';', '#', 'endif', EOL])

    def test_functions(self):
        fn, top = split_functions(tokens(
            'typedef struct { int a; } T;\n#define M(x) do { x; } while (0)\n'
            'static inline int f(int a) { if (a) { return 1; } return M(a); }\n'
            'static const int t[]={1,2};\nint g(void)\n{ return 0; }\n'))
        self.assertEqual(sorted(fn), ['f', 'g'])
        self.assertEqual(fn['g'], tokens('int g(void) { return 0; }'))
        self.assertNotIn('return', top)

    def test_shapes(self):
        check_alias(tokens('UINT8 *vmcb=v->vmcb;'), 't')
        check_alias(tokens('StockPeiPorts *ports=&board->ports;'), 't')
        for bad in ('UINT8 *vmcb=f(v);', 'int a=b+1;', 'int a=b; c=d;'):
            with self.assertRaises(AssertionError, msg=bad):
                check_alias(tokens(bad), 't')
        check_dropped(tokens('UINT32 policy[6];'), 't')
        with self.assertRaises(AssertionError):
            check_dropped(tokens('UINT32 policy=1;'), 't')
        check_inserted(tokens('make(&a,b->c);'), {'make'}, 't')
        with self.assertRaises(AssertionError):
            check_inserted(tokens('other(&a);'), {'make'}, 't')
        with self.assertRaises(AssertionError):
            check_plain_statements(tokens('if (a) b();'), 't')
        pin = '_Static_assert(sizeof(((B *)0)->p)==sizeof(P),"same");'
        good = {'sizeof': ['b', 'b->p'], 'pinned_by': pin}
        self.assertEqual(apply_rules(tokens('f(sizeof(b));'), [good], 't', source=tokens(pin)),
                         tokens('f(sizeof(b->p));'))
        for bad, source in ((good, tokens('x;')),                                   # assertion not in the source
                            ({'sizeof': ['b', 'b+1'], 'pinned_by': pin}, tokens(pin)),   # not a member path
                            ({'sizeof': ['b', 'b->p'], 'pinned_by': '_Static_assert(1,"x");'},
                             tokens('_Static_assert(1,"x");'))):                    # does not compare sizes
            with self.assertRaises(AssertionError):
                apply_rules(tokens('f(sizeof(b));'), [bad], 't', source=source)


def report():
    mapping, read_base, read_now = load()
    reason = base_missing(mapping['base'])
    if reason:
        print(SKIP_TEXT + reason)
        return 0
    split = Split(read_base, read_now, mapping)
    for line in split.function_failures() + split.toplevel_failures():
        print(line)
    same = sum(1 for n in split.now_fn if split.base_fn.get(n) == split.now_fn[n])
    print(f'{len(split.now_fn)} functions in {len(mapping["files"])} files; {same} identical to the base')
    return 0


if __name__ == '__main__':
    if '--report' in sys.argv:
        sys.exit(report())
    unittest.main(verbosity=2)
