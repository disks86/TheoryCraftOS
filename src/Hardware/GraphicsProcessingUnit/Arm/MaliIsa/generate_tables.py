#!/usr/bin/env python3
# TheoryCraftOS - a minimal UEFI x86_64 operating system.
# Copyright (C) 2026 Christopher Schaefer
#
# This program is free software: you can redistribute it and/or modify
# it under the terms of the GNU Affero General Public License as published
# by the Free Software Foundation, either version 3 of the License, or
# (at your option) any later version.
#
# This program is distributed in the hope that it will be useful,
# but WITHOUT ANY WARRANTY; without even the implied warranty of
# MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
# GNU Affero General Public License for more details.
#
# You should have received a copy of the GNU Affero General Public License
# along with this program.  If not, see <https://www.gnu.org/licenses/>.
#
# Writes the instruction tables of the Mali shader instruction sets from the companion files of docs/Hardware/Arm/MaliShaderIsa.md:
#
#   MaliIsaTablesBifrost.cpp   from MaliShaderIsa.Bifrost.md and MaliShaderIsa.BifrostEnums.md
#   MaliIsaTablesValhall.cpp   from MaliShaderIsa.Valhall1.md, MaliShaderIsa.Valhall2.md and MaliShaderIsa.ValhallEnums.md
#   MaliIsaTablesV15.cpp       from MaliShaderIsa.V15.md and MaliShaderIsa.V15Enums.md
#   MaliIsaTablesMidgard.cpp   from MaliShaderIsa.Midgard.md
#   MaliIsaTablesBifrostMessages.cpp from MaliShaderIsa.BifrostMessages.md
#
# Run from anywhere: python3 -I src/Hardware/GraphicsProcessingUnit/Arm/MaliIsa/generate_tables.py
# The formats of the generated arrays are declared in MaliIsaTables.hpp, MaliIsaMidgardTables.hpp and MaliIsaBifrostMessages.hpp. Do not edit the generated files: change the documents and run this again.
import os, re, sys

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.abspath(os.path.join(HERE, '..', '..', '..', '..', '..'))
DOCS = os.path.join(REPO, 'docs', 'Hardware', 'Arm')

LICENSE = '''/*
 * TheoryCraftOS - a minimal UEFI x86_64 operating system.
 * Copyright (C) 2026 Christopher Schaefer
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU Affero General Public License as published
 * by the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU Affero General Public License for more details.
 *
 * You should have received a copy of the GNU Affero General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */'''


def fail(msg):
    sys.stderr.write('generate_tables.py: ' + msg + '\n')
    sys.exit(1)


# ---------------------------------------------------------------- architecture numbers
# One byte: major << 4 | minor. A Valhall range "9 to 14" covers every minor of those majors.

def parse_arch_range(text, minor_ranges):
    text = text.strip()
    parts = text.split(' to ')
    def one(p, high):
        if '.' in p:
            a, b = p.split('.')
            return int(a) * 16 + int(b)
        return int(p) * 16 + (15 if high else 0)
    if len(parts) == 1:
        lo, hi = one(parts[0], False), one(parts[0], True)
    else:
        lo, hi = one(parts[0], False), one(parts[1], True)
    if not minor_ranges and '.' in text:
        fail('unexpected minor in ' + text)
    return lo, hi


# ---------------------------------------------------------------- enumerations

def read_enums(path, minor_ranges):
    enums = {}   # name -> list of (lo, hi, [(sym, value, canonical)])
    for line in open(path).read().split('\n'):
        m = re.match(r'^\| (\w+) \| ([\d. to]+) \| (.*) \|$', line)
        if not m:
            continue
        name, arch, values = m.group(1), m.group(2), m.group(3)
        lo, hi = parse_arch_range(arch, minor_ranges)
        vals = []
        for v in values.split(', '):
            vm = re.match(r'^(\w+)=(-?\d+)(\*?)$', v.strip())
            if not vm:
                fail('bad enum value %r in %s' % (v, name))
            vals.append((vm.group(1), int(vm.group(2)), vm.group(3) != '*'))
        enums.setdefault(name, []).append((lo, hi, vals))
    return enums


# ---------------------------------------------------------------- expressions

TOKEN = re.compile(r'\s*(0x[0-9A-Fa-f]+|0b[01]+|\d+|[A-Za-z_][A-Za-z_0-9]*|\|\||&&|==|!=|<=|>=|<<|>>|[-+&|^<>()\[\]{}:;,=/])')


def tokenize(text):
    pos, out = 0, []
    text = text.rstrip()
    while pos < len(text):
        m = TOKEN.match(text, pos)
        if not m:
            fail('cannot tokenize %r at %d' % (text, pos))
        out.append(m.group(1))
        pos = m.end()
    return out


class Expr:
    # kind: 'num', 'id', 'bin', 'call', 'slice', 'chain' (list of (value, cond or None), has_else), 'in'
    def __init__(self, kind, **kw):
        self.kind = kind
        self.__dict__.update(kw)


BINARY = [['||'], ['&&'], ['|'], ['^'], ['&'], ['==', '!='], ['<', '>', '<=', '>='], ['<<', '>>'], ['+', '-']]
FUNCTIONS = {'ones', 'popcount', 'order'}


class Parser:
    def __init__(self, tokens):
        self.t = tokens
        self.i = 0

    def peek(self, k=0):
        return self.t[self.i + k] if self.i + k < len(self.t) else None

    def take(self, expect=None):
        tok = self.peek()
        if expect is not None and tok != expect:
            fail('expected %r, got %r in %s' % (expect, tok, ' '.join(self.t)))
        self.i += 1
        return tok

    def expr(self, level=0):
        if level == len(BINARY):
            return self.unary()
        left = self.expr(level + 1)
        while True:
            tok = self.peek()
            if tok in BINARY[level]:
                self.take()
                right = self.expr(level + 1)
                left = Expr('bin', op=tok, a=left, b=right)
            elif level == 5 and tok == 'in':
                self.take()
                self.take('{')
                syms = []
                while True:
                    syms.append(self.take())
                    if self.peek() == ',':
                        self.take()
                        continue
                    break
                self.take('}')
                left = Expr('in', a=left, syms=syms)
            else:
                return left

    def chain_items(self, closer):
        items, has_else = [], False
        while True:
            if self.peek() == 'else':
                self.take()
                items.append((self.expr(), None))
                has_else = True
                self.take(closer)
                return items, has_else
            value = self.expr()
            if self.peek() != 'if':
                fail('chain item without if in ' + ' '.join(self.t))
            self.take('if')
            cond = self.expr()
            items.append((value, cond))
            tok = self.take()
            if tok == closer:
                return items, has_else
            if tok != ';':
                fail('bad chain separator %r in %s' % (tok, ' '.join(self.t)))

    def unary(self):
        tok = self.peek()
        if tok == '(':
            # A parenthesised expression or a chain "(a if c; ...; else b)".
            save = self.i
            self.take()
            depth, j, is_chain = 0, self.i, False
            while j < len(self.t):
                x = self.t[j]
                if x in '([{':
                    depth += 1
                elif x in ')]}':
                    if depth == 0:
                        break
                    depth -= 1
                elif depth == 0 and x == 'if':
                    is_chain = True
                    break
                j += 1
            if is_chain:
                items, has_else = self.chain_items(')')
                node = Expr('chain', items=items, has_else=has_else)
            else:
                node = self.expr()
                self.take(')')
            return self.postfix(node)
        if tok == 'first' and self.peek(1) == 'of':
            self.take(); self.take(); self.take('[')
            items, has_else = self.chain_items(']')
            return Expr('chain', items=items, has_else=has_else)
        if tok is None:
            fail('unexpected end in ' + ' '.join(self.t))
        if re.match(r'^(0x[0-9A-Fa-f]+|0b[01]+|\d+)$', tok):
            self.take()
            return self.postfix(Expr('num', value=int(tok, 0)))
        if re.match(r'^[A-Za-z_]\w*$', tok):
            self.take()
            if tok in FUNCTIONS and self.peek() == '(':
                self.take('(')
                args = [self.expr()]
                while self.peek() == ',':
                    self.take()
                    args.append(self.expr())
                self.take(')')
                return self.postfix(Expr('call', name=tok, args=args))
            return self.postfix(Expr('id', name=tok))
        fail('unexpected token %r in %s' % (tok, ' '.join(self.t)))

    def postfix(self, node):
        if self.peek() == '[' and re.match(r'^\d+$', self.peek(1) or '') and self.peek(2) == ':':
            self.take('[')
            hi = int(self.take())
            self.take(':')
            lo = int(self.take())
            self.take(']')
            return Expr('slice', a=node, hi=hi, lo=lo)
        return node


# ---------------------------------------------------------------- instructions

class Slot:
    def __init__(self, name, role):
        self.name = name
        self.role = role          # field, virtual, fixed, computed, computed_virtual, state_fixed, state_field
        self.pos = 0
        self.width = 0
        self.type = 'uint'
        self.default = None
        self.only = None
        self.max = 0
        self.align = 0
        self.shr = 0
        self.value = 0
        self.expr = None
        self.states = []


ROLES = {'field': 0, 'virtual': 1, 'fixed': 2, 'computed': 3, 'computed_virtual': 4, 'state_fixed': 5, 'state_field': 6}
KINDS = {'uint': 0, 'int': 1, 'float': 2, 'bits': 3, 'pc_rel_label_signed': 4, 'pc_rel_label_unsigned': 5, 'SourceEncoding': 6,
         'SourceEncoding64': 7, 'enum': 8}
BITS_TYPES = {'V2F16', 'V2I16', 'V4I8'}
UNITS = {'fma.32': 0, 'add.32': 1, 'fma': 0, 'cvt': 2, 'sfu': 3, 'msg': 4}
OPERAND_KINDS = {'dest': 0, 'src': 1, 'sr_in': 2, 'sw_out': 3, 'sr_out': 4, 'imm': 5, 'label': 6}
# Types the expressions use that are not in the enumeration tables: order(a, b) compares two source selectors.
BUILTIN_ENUMS = {'SrcOrdering': [(0, 255, [('lt', 0, True), ('eq', 1, True), ('gt', 2, True)])]}


def split_top(text, sep='; '):
    parts, depth, cur, i = [], 0, '', 0
    while i < len(text):
        c = text[i]
        if c in '([{':
            depth += 1
        elif c in ')]}':
            depth -= 1
        if depth == 0 and text.startswith(sep, i):
            parts.append(cur)
            cur = ''
            i += len(sep)
            continue
        cur += c
        i += 1
    if cur.strip():
        parts.append(cur)
    return parts


def type_kind(t, enums=()):
    if t in enums:
        return 'enum'
    if t.endswith('_m') or t.endswith('_t') or t in BUILTIN_ENUMS:
        return 'enum'
    if t in BITS_TYPES:
        return 'bits'
    if t in KINDS:
        return t
    fail('unknown field type ' + t)


def parse_type_options(slot, opts):
    for o in opts:
        o = o.strip()
        if not o:
            continue
        if o.startswith('default '):
            slot.default = o[8:].strip()
        elif o.startswith('only '):
            slot.only = o[5:].strip().split('/')
        elif o.startswith('max '):
            slot.max = int(o[4:])
        elif o.startswith('encoded align('):
            slot.align = int(o[len('encoded align('):-1])
        elif o.startswith('encoded shr('):
            slot.shr = int(o[len('encoded shr('):-1])
        else:
            fail('unknown option %r' % o)


def parse_field(text, role):
    # "name[pos:width] type, options" or "name (virtual) type, options" with an optional " when S1 S2"
    states = []
    if ' when ' in text:
        text, w = text.split(' when ', 1)
        states = w.split()
    m = re.match(r'^(\w+)(?:\[(\d+):(\d+)\]| \(virtual\)) (\w+)((?:, .*)?)$', text.strip())
    if not m:
        fail('bad field %r' % text)
    slot = Slot(m.group(1), role if m.group(2) else 'virtual')
    if m.group(2):
        slot.pos, slot.width = int(m.group(2)), int(m.group(3))
    slot.type = m.group(4)
    parse_type_options(slot, m.group(5).split(', ')[1:] if m.group(5) else [])
    slot.states = states
    return slot


def parse_fixed(text, role):
    states = []
    if ' when ' in text:
        text, w = text.split(' when ', 1)
        states = w.split()
    m = re.match(r'^(\w+)(?:\[(\d+):(\d+)\]| \(virtual\))=(?:(\w+)\((-?\d+)\)|(-?\d+))$', text.strip())
    if not m:
        fail('bad fixed %r' % text)
    slot = Slot(m.group(1), role)
    if m.group(2):
        slot.pos, slot.width = int(m.group(2)), int(m.group(3))
    else:
        slot.role = 'fixed_virtual'
    slot.value = int(m.group(5)) if m.group(5) is not None else int(m.group(6))
    slot.fixed_symbol = m.group(4)
    slot.states = states
    return slot


def parse_computed(text):
    out = []
    p = Parser(tokenize(text))
    while p.peek() is not None:
        name = p.take()
        if p.peek() == '[':
            p.take('['); pos = int(p.take()); p.take(':'); width = int(p.take()); p.take(']')
            slot = Slot(name, 'computed')
            slot.pos, slot.width = pos, width
        else:
            p.take('('); p.take('virtual'); p.take(')')
            slot = Slot(name, 'computed_virtual')
        p.take('=')
        slot.expr = p.expr()
        slot.type = None
        if p.peek() == '(':
            # the type annotation: (type, default x, only a/b)
            p.take('(')
            depth, toks = 0, []
            while True:
                tok = p.take()
                if tok == '(':
                    depth += 1
                elif tok == ')':
                    if depth == 0:
                        break
                    depth -= 1
                toks.append(tok)
            ann = ' '.join(toks).replace(' / ', '/').replace(' ( ', '(').replace(' )', ')')
            parts = ann.split(' , ')
            slot.type = parts[0].strip()
            parse_type_options(slot, parts[1:])
        if p.peek() == 'when':
            p.take()
            while p.peek() not in (None, ';'):
                slot.states.append(p.take())
        if p.peek() == ';':
            p.take()
        out.append(slot)
    return out


class Instruction:
    pass


def read_instructions(paths, minor_ranges):
    instrs = []
    for path in paths:
        text = open(path).read()
        blocks = re.split(r'\n#### ', text)[1:]
        for b in blocks:
            lines = b.split('\n')
            head = lines[0].strip()
            hm = re.match(r'^(\S+)(?: \(alias of (\S+)\))?$', head)
            if not hm:
                fail('bad heading ' + head)
            ins = Instruction()
            ins.name, ins.alias = hm.group(1), hm.group(2)
            body = '\n'.join(lines[1:])
            um = re.search(r'Unit `([\w.]+)`, architecture ([\d. to]+)\. Match `0x([0-9A-F]+)` under mask `0x([0-9A-F]+)`\.', body)
            if not um:
                fail('no unit line for ' + head)
            ins.unit = um.group(1)
            ins.arch_lo, ins.arch_hi = parse_arch_range(um.group(2), minor_ranges)
            ins.match, ins.mask = int(um.group(3), 16), int(um.group(4), 16)
            items, cur = [], None
            for l in lines[1:]:
                if l.startswith('- '):
                    if cur is not None:
                        items.append(cur)
                    cur = l[2:]
                elif l.startswith('  ') and cur is not None:
                    cur += ' ' + l.strip()
                elif l.startswith('## '):
                    break
                else:
                    if cur is not None:
                        items.append(cur)
                    cur = None
            if cur is not None:
                items.append(cur)
            ins.syntax = None
            ins.slots, ins.states, ins.zero, ins.ignored = [], [], [], []
            for it in items:
                key, _, val = it.partition(': ')
                if key == 'Syntax':
                    ins.syntax = val.strip().strip('`').strip()
                elif key == 'Fixed':
                    for f in split_top(val):
                        ins.slots.append(parse_fixed(f, 'fixed'))
                elif key == 'Must be zero':
                    for f in val.split(', '):
                        m = re.match(r'^\[(\d+):(\d+)\]$', f.strip())
                        ins.zero.append((int(m.group(1)), int(m.group(2))))
                elif key == 'Ignored':
                    for f in val.split(', '):
                        m = re.match(r'^\[(\d+):(\d+)\]$', f.strip())
                        ins.ignored.append((int(m.group(1)), int(m.group(2))))
                elif key == 'Fields':
                    for f in split_top(val):
                        ins.slots.append(parse_field(f, 'field'))
                elif key == 'Computed':
                    ins.slots.extend(parse_computed(val))
                elif key == 'States':
                    for s in split_top(val):
                        name, _, cond = s.partition(': ')
                        ins.states.append((name.strip(), Parser(tokenize(cond)).expr()))
                elif key == 'Per state':
                    for s in split_top(val):
                        if re.match(r'^\w+\[\d+:\d+\]=', s.strip()):
                            ins.slots.append(parse_fixed(s, 'state_fixed'))
                        else:
                            ins.slots.append(parse_field(s, 'state_field'))
                else:
                    fail('unknown item %r in %s' % (key, head))
            if ins.syntax is None:
                fail('no syntax for ' + head)
            instrs.append(ins)
    return instrs


# ---------------------------------------------------------------- resolution and bytecode

OPS = ['Const', 'Var', 'Slice', 'Add', 'Sub', 'Shl', 'Shr', 'And', 'Or', 'Xor', 'Eq', 'Ne', 'Lt', 'Gt', 'Le', 'Ge', 'LogicAnd',
       'LogicOr', 'Ones', 'Popcount', 'Order', 'Select', 'Fail']
BINOPS = {'+': 'Add', '-': 'Sub', '<<': 'Shl', '>>': 'Shr', '&': 'And', '|': 'Or', '^': 'Xor', '==': 'Eq', '!=': 'Ne', '<': 'Lt',
          '>': 'Gt', '<=': 'Le', '>=': 'Ge', '&&': 'LogicAnd', '||': 'LogicOr'}


class Isa:
    def __init__(self, label, enums, minor_ranges):
        self.label = label
        self.enums = dict(enums)
        self.enums.update(BUILTIN_ENUMS)
        self.minor_ranges = minor_ranges

    def versions(self, enum, lo, hi):
        if enum not in self.enums:
            fail('%s: unknown enumeration %s' % (self.label, enum))
        out = [v for v in self.enums[enum] if v[0] <= hi and v[1] >= lo]
        if not out:
            fail('%s: enumeration %s has no version for %x..%x' % (self.label, enum, lo, hi))
        return out

    def symbol(self, enum, sym, lo, hi, context):
        values = set()
        for (_, _, vals) in self.versions(enum, lo, hi):
            for (s, v, _) in vals:
                if s == sym:
                    values.add(v)
        if len(values) != 1:
            return None
        return values.pop()


def compile_expr(isa, ins, slot_index, slot_types, node, hint, ops):
    """Appends the bytecode of `node`; `hint` is the enumeration that bare symbols are resolved in."""
    def emit(op, arg=0, imm=0):
        ops.append((OPS.index(op), arg, imm))

    def type_of(n):
        if n.kind == 'id' and n.name in slot_index:
            return slot_types[n.name]
        if n.kind == 'call' and n.name == 'order':
            return 'SrcOrdering'
        return None

    def sym_value(name, enum):
        if isinstance(enum, tuple):
            found = set()
            for en, versions in isa.enums.items():
                for (lo, hi, vals) in versions:
                    if lo > ins.arch_hi or hi < ins.arch_lo:
                        continue
                    d = {sy: v for (sy, v, _) in vals}
                    if d.get(enum[1]) == enum[2] and name in d:
                        found.add(d[name])
            if len(found) == 1:
                return found.pop()
            fail('%s %s: symbol %r against fixed %s=%d: %s' % (isa.label, ins.name, name, enum[1], enum[2], found))
        if enum is not None and enum in isa.enums:
            v = isa.symbol(enum, name, ins.arch_lo, ins.arch_hi, ins.name)
            if v is not None:
                return v
        fail('%s %s: cannot resolve symbol %r (hint %s)' % (isa.label, ins.name, name, enum))

    def go(n, hint):
        if n.kind == 'num':
            emit('Const', 0, n.value)
        elif n.kind == 'id':
            if n.name in slot_index:
                emit('Var', slot_index[n.name])
            else:
                emit('Const', 0, sym_value(n.name, hint))
        elif n.kind == 'slice':
            go(n.a, hint)
            emit('Slice', n.hi, n.lo)
        elif n.kind == 'call':
            if n.name == 'order':
                go(n.args[0], None)
                go(n.args[1], None)
                emit('Order')
            else:
                go(n.args[0], None)
                emit('Ones' if n.name == 'ones' else 'Popcount')
        elif n.kind == 'in':
            t = type_of(n.a)
            for k, s in enumerate(n.syms):
                go(n.a, None)
                emit('Const', 0, sym_value(s, t))
                emit('Eq')
                if k:
                    emit('LogicOr')
        elif n.kind == 'bin':
            if n.op in ('==', '!=', '<', '>', '<=', '>='):
                ta, tb = type_of(n.a), type_of(n.b)
                go(n.a, tb or hint)
                go(n.b, ta or hint)
            elif n.op in ('&&', '||'):
                go(n.a, None)
                go(n.b, None)
            else:
                ta, tb = type_of(n.a), type_of(n.b)
                go(n.a, tb or hint)
                go(n.b, ta or hint)
            emit(BINOPS[n.op])
        elif n.kind == 'chain':
            # (v1 if c1; v2 if c2; else v3) -> c1 ? v1 : (c2 ? v2 : v3); without else the last alternative fails.
            def rest(k):
                if k == len(n.items):
                    emit('Fail')
                    return
                value, cond = n.items[k]
                if cond is None:
                    go(value, hint)
                    return
                go(cond, None)
                go(value, hint)
                rest(k + 1)
                emit('Select')
            rest(0)
        else:
            fail('unknown node ' + n.kind)
    go(node, hint)


def parse_syntax(ins):
    s = ins.syntax
    head, sep, ops = s.partition(' : ')
    if not sep:
        if s.endswith(' :'):
            head, ops = s[:-2], ''
        else:
            fail('syntax without colon: ' + s)
    words = head.split()
    mnemonic = words[0]
    if mnemonic != ins.name:
        fail('syntax mnemonic %s differs from %s' % (mnemonic, ins.name))
    modifiers = []
    for w in words[1:]:
        m = re.match(r'^\{\.(\w+)\}$', w)
        if not m:
            fail('bad modifier %r in %s' % (w, s))
        modifiers.append(m.group(1))
    operands = []
    for o in [x for x in ops.split(', ') if x.strip()]:
        o = o.strip()
        mods = re.findall(r'\{\.(\w+)\}', o)
        base = re.sub(r'\{[^}]*\}', '', o)
        if base == 'dest':
            operands.append(('dest', 'dest', mods))
        elif re.match(r'^src\d+$', base):
            operands.append(('src', base, mods))
        elif base in ('sr(in)', 'sw(out)', 'sr(out)'):
            operands.append(({'sr(in)': 'sr_in', 'sw(out)': 'sw_out', 'sr(out)': 'sr_out'}[base], base, mods))
        elif base.startswith('#'):
            name, _, t = base[1:].partition(':')
            operands.append(('imm', name, mods))
        elif base.startswith('@'):
            name, _, t = base[1:].partition(':')
            operands.append(('label', name, mods))
        else:
            fail('bad operand %r in %s' % (o, s))
    return modifiers, operands


def build(isa, instrs, word_bits_for_unit):
    names = {}
    name_list = []

    def name_id(s):
        if s not in names:
            names[s] = len(name_list)
            name_list.append(s)
        return names[s]

    # Enumerations: every version of every enumeration the instructions use (all of them, simply).
    enum_rows, enum_values = [], []
    enum_ids = {}
    for en in sorted(isa.enums):
        enum_ids[en] = name_id(en)
        for (lo, hi, vals) in isa.enums[en]:
            first = len(enum_values)
            for (s, v, canon) in vals:
                if v < 0 or v > 0xFFFF:
                    fail('enum value out of range')
                enum_values.append((name_id(s), v, 1 if canon else 0))
            enum_rows.append((enum_ids[en], lo, hi, first, len(vals)))

    slot_rows, slot_dedup, slot_refs = [], {}, []
    expr_ops, expr_dedup = [], {}
    state_rows, state_dedup = [], {}
    operand_rows, modifier_refs = [], []
    ins_rows = []
    max_slots, max_search = 0, 1
    implicit = []

    def add_expr(ops):
        key = tuple(ops)
        if key in expr_dedup:
            return expr_dedup[key]
        first = len(expr_ops)
        expr_ops.extend(ops)
        expr_dedup[key] = (first, len(ops))
        return expr_dedup[key]

    for ins in instrs:
        modifiers, operands = parse_syntax(ins)
        # Slots: merge duplicates by name (a computed real field also listed as a field, a fixed virtual, ...).
        slots = []
        by_name = {}
        for s in ins.slots:
            if s.name in by_name and s.role not in ('state_fixed', 'state_field', 'computed'):
                prev = by_name[s.name]
                fail('%s %s: slot %s twice (%s, %s)' % (isa.label, ins.name, s.name, prev.role, s.role))
            if s.name in by_name:
                # a field present in several states, or a computed field written per state: one slot per occurrence
                s.name_dup = True
            by_name.setdefault(s.name, s)
            slots.append(s)
        # Every modifier and operand name must have a slot; operands without one (Bifrost staging) are allowed.
        slot_index = {}
        for k, s in enumerate(slots):
            slot_index.setdefault(s.name, k)
        # Types for the symbol hints.
        slot_types = {}
        for s in slots:
            if s.name in slot_types:
                continue
            t = s.type if s.type is not None else None
            if s.role in ('fixed', 'state_fixed', 'fixed_virtual') and getattr(s, 'fixed_symbol', None) is None:
                t = 'uint'
            if s.role in ('fixed', 'state_fixed', 'fixed_virtual') and getattr(s, 'fixed_symbol', None) is not None:
                # The enumeration of a fixed field is not named: symbols compared with it are looked up in every enumeration that gives
                # the fixed symbol the fixed value.
                t = ('fixed', s.fixed_symbol, s.value)
            slot_types[s.name] = t
        for s in slots:
            if s.role in ('computed', 'computed_virtual') and s.type is None:
                s.type = 'uint'
                # a computed field without annotation inherits the type of a field of the same name, if any
        for k, s in enumerate(slots):
            if s.type is None:
                s.type = 'uint'
        state_names = [n for (n, _) in ins.states]
        # state conditions
        st_first = len(state_rows)
        for (n, cond) in ins.states:
            ops = []
            compile_expr(isa, ins, slot_index, slot_types, cond, None, ops)
            first, count = add_expr(ops)
            state_rows.append((name_id(n), first, count))
        # slot rows
        ref_first = len(slot_refs)
        search = 1
        for s in slots:
            kind = type_kind(s.type, isa.enums) if s.type else 'uint'
            enum = s.type if kind == 'enum' else None
            only_mask = 0
            if s.only is not None:
                if enum is None:
                    fail('only on a non-enum field')
                for o in s.only:
                    v = isa.symbol(enum, o, ins.arch_lo, ins.arch_hi, ins.name)
                    if v is None or v >= 64:
                        fail('%s %s: only value %s' % (isa.label, ins.name, o))
                    only_mask |= 1 << v
            has_default, default = 0, 0
            if s.default is not None:
                if enum is not None:
                    v = isa.symbol(enum, s.default, ins.arch_lo, ins.arch_hi, ins.name)
                    if v is None:
                        fail('%s %s: default %s of %s' % (isa.label, ins.name, s.default, s.name))
                    default = v
                else:
                    default = int(s.default, 0)
                has_default = 1
            value = s.value if s.role in ('fixed', 'state_fixed', 'fixed_virtual') else default
            if s.role in ('fixed', 'state_fixed', 'fixed_virtual') and s.value < 0:
                value = s.value & ((1 << max(s.width, 1)) - 1)
            expr = (0, 0)
            if s.expr is not None:
                ops = []
                compile_expr(isa, ins, slot_index, slot_types, s.expr, enum, ops)
                expr = add_expr(ops)
            state_mask = 0
            for st in s.states:
                if st not in state_names:
                    fail('%s %s: unknown state %s' % (isa.label, ins.name, st))
                state_mask |= 1 << state_names.index(st)
            if len(state_names) > 16:
                fail('too many states')
            role = s.role if s.role != 'fixed_virtual' else 'fixed'
            if s.role == 'virtual' and s.expr is None:
                if kind != 'enum':
                    fail('%s %s: free virtual %s is not an enumeration' % (isa.label, ins.name, s.name))
                n = 0
                for (_, _, vals) in isa.versions(enum, ins.arch_lo, ins.arch_hi):
                    n = max(n, len(vals))
                search *= n
            if s.role == 'state_field':
                search *= 2
            # flags: bit 0 has a default; bit 1 a decoder-only virtual (its expression reads a computed field, so the encoder does not
            # evaluate it); bit 2 the slot repeats a name (a per-state variant): its value lives in the slot `canon`.
            decode_only = 0
            if s.role == 'computed_virtual':
                def reads_computed(n):
                    if n.kind == 'id':
                        return n.name in slot_index and slots[slot_index[n.name]].role == 'computed'
                    kids = []
                    for attr in ('a', 'b'):
                        if hasattr(n, attr):
                            kids.append(getattr(n, attr))
                    if n.kind == 'call':
                        kids += n.args
                    if n.kind == 'chain':
                        for (v, c) in n.items:
                            kids.append(v)
                            if c is not None:
                                kids.append(c)
                    return any(reads_computed(k) for k in kids)
                # A virtual value the syntax names is the assembler's input: its expression only recovers it when decoding. Any other one (a
                # source ordering) is derived from the fields when encoding, and so must not read a computed field.
                syntax_names = set(modifiers) | set(o[1] for o in operands) | set(m for o in operands for m in o[2])
                if s.name in syntax_names:
                    decode_only = 2
                elif reads_computed(s.expr):
                    fail('%s %s: derived virtual %s reads a computed field' % (isa.label, ins.name, s.name))
            canon = slot_index[s.name]
            flags = has_default | decode_only | (4 if slots[canon] is not s else 0)
            row = (only_mask, expr[0], value, name_id(s.name), enum_ids[enum] if enum else 0xFFFF, expr[1], state_mask, s.max,
                   s.pos, s.width, ROLES[role], KINDS[kind], s.align, s.shr, flags, canon)
            if row not in slot_dedup:
                slot_dedup[row] = len(slot_rows)
                slot_rows.append(row)
            slot_refs.append(slot_dedup[row])
        # virtual fields that also have a decoder expression are not searched
        max_search = max(max_search, search)
        max_slots = max(max_slots, len(slots))

        def slot_of(n):
            if n not in slot_index:
                fail('%s %s: syntax names %s, which has no slot' % (isa.label, ins.name, n))
            return slot_index[n]
        mod_first = len(modifier_refs)
        for mname in modifiers:
            modifier_refs.append(slot_of(mname))
        op_first = len(operand_rows)
        for (okind, oname, omods) in operands:
            target = 0xFFFF
            if okind == 'dest':
                target = slot_of('dest_register_index') if 'dest_register_index' in slot_index else 0xFFFF
            elif okind == 'src':
                if oname in slot_index:
                    target = slot_of(oname)
                elif isa.label == 'Bifrost':
                    implicit.append('%s %s' % (ins.name, oname))   # read through the tuple's FAU index, not a field
                else:
                    fail('%s %s: source %s has no field' % (isa.label, ins.name, oname))
            elif okind == 'sr_in':
                target = slot_of('staging_register_index') if 'staging_register_index' in slot_index else 0xFFFF
            elif okind == 'sw_out':
                if 'staging_register_write_index' in slot_index:
                    target = slot_of('staging_register_write_index')
                elif 'staging_register_index' in slot_index:
                    target = slot_of('staging_register_index')
            elif okind in ('imm', 'label'):
                target = slot_of(oname)
            if okind in ('dest', 'sr_in', 'sw_out') and target == 0xFFFF and isa.label != 'Bifrost':
                fail('%s %s: operand %s has no register field' % (isa.label, ins.name, okind))
            mf = len(modifier_refs)
            for mname in omods:
                modifier_refs.append(slot_of(mname))
            operand_rows.append((target, mf, len(omods), OPERAND_KINDS[okind], name_id(oname)))
        ignore = 0
        for (pos, width) in ins.ignored:
            ignore |= ((1 << width) - 1) << pos
        unit = UNITS[ins.unit]
        ins_rows.append((ins.match, ins.mask, ignore, ref_first, name_id(ins.name), name_id(ins.alias) if ins.alias else 0xFFFF,
                         len(slots), st_first, len(ins.states), unit, ins.arch_lo, ins.arch_hi, op_first, len(operands), mod_first,
                         len(modifiers), word_bits_for_unit[ins.unit]))
    return dict(names=name_list, enum_rows=enum_rows, enum_values=enum_values, slot_rows=slot_rows, slot_refs=slot_refs,
                expr_ops=expr_ops, state_rows=state_rows, operand_rows=operand_rows, modifier_refs=modifier_refs, ins_rows=ins_rows,
                max_slots=max_slots, max_search=max_search, implicit=implicit)


def c_string(s):
    return '"' + s.replace('\\', '\\\\').replace('"', '\\"') + '"'


def write_table_cpp(path, ident, label, isa_enum, data, sources):
    blob, offsets = [], []
    pos = 0
    for n in data['names']:
        offsets.append((pos, len(n)))
        blob.append(n + '\\0')
        pos += len(n) + 1
    out = [LICENSE, '',
           '// The %s instruction tables, generated by generate_tables.py from %s.' % (label, ', '.join(sources)),
           '// Do not edit: change the documents and run the generator again. The formats are declared in MaliIsaTables.hpp.',
           '#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaTables.hpp"', '',
           'namespace hardware::mali_isa::table {', 'namespace {', '']
    # the name blob, in pieces the compiler concatenates
    out.append('constexpr char kBlob[] =')
    line = '    "'
    for piece in blob:
        if len(line) + len(piece) > 140:
            out.append(line + '"')
            line = '    "'
        line += piece.replace('"', '\\"')
    out.append(line + '";')
    out.append('constexpr Name kNames[] = {')
    for k in range(0, len(offsets), 8):
        out.append('    ' + ' '.join('{%d, %d},' % o for o in offsets[k:k + 8]))
    out.append('};')
    out.append('constexpr EnumVersion kEnums[] = {')
    for r in data['enum_rows']:
        out.append('    {%d, 0x%02X, 0x%02X, %d, %d},' % r)
    out.append('};')
    out.append('constexpr EnumValue kEnumValues[] = {')
    vals = ['{%d, %d, %d},' % v for v in data['enum_values']]
    for k in range(0, len(vals), 8):
        out.append('    ' + ' '.join(vals[k:k + 8]))
    out.append('};')
    out.append('constexpr ExprOp kExpr[] = {')
    ops = ['{%dLL, %d, Op::%s},' % (imm, arg, OPS[op]) for (op, arg, imm) in data['expr_ops']]
    for k in range(0, len(ops), 6):
        out.append('    ' + ' '.join(ops[k:k + 6]))
    if not ops:
        out.append('    {0, 0, Op::Fail},')
    out.append('};')
    out.append('constexpr State kStates[] = {')
    for r in data['state_rows']:
        out.append('    {%d, %d, %d},' % (r[1], r[0], r[2]))
    if not data['state_rows']:
        out.append('    {0, 0, 0},')
    out.append('};')
    out.append('constexpr Slot kSlots[] = {')
    for r in data['slot_rows']:
        (only, ef, value, name, enum, ec, sm, mx, pos, width, role, kind, align, shr, flags, canon) = r
        out.append('    {0x%XULL, %d, %d, %d, %d, %d, %d, %d, %d, %d, Role(%d), Kind(%d), %d, %d, %d, %d},' %
                   (only, ef, value & 0xFFFFFFFF, name, enum, ec, sm, mx, pos, width, role, kind, align, shr, flags, canon))
    out.append('};')
    out.append('constexpr uint16_t kSlotRefs[] = {')
    refs = ['%d,' % r for r in data['slot_refs']]
    for k in range(0, len(refs), 24):
        out.append('    ' + ' '.join(refs[k:k + 24]))
    out.append('};')
    out.append('constexpr Operand kOperands[] = {')
    for r in data['operand_rows']:
        out.append('    {%d, %d, %d, OperandKind(%d), %d},' % r)
    out.append('};')
    out.append('constexpr uint16_t kModifierRefs[] = {')
    refs = ['%d,' % r for r in data['modifier_refs']]
    for k in range(0, len(refs), 24):
        out.append('    ' + ' '.join(refs[k:k + 24]))
    out.append('};')
    out.append('constexpr Instruction kInstructions[] = {')
    for r in data['ins_rows']:
        (match, mask, ignore, rf, name, alias, sc, sf, scount, unit, lo, hi, of, oc, mf, mc, bits) = r
        out.append('    {0x%016XULL, 0x%016XULL, 0x%XULL, %d, %d, %d, %d, %d, %d, Unit(%d), 0x%02X, 0x%02X, %d, %d, %d, %d, %d},' %
                   (match, mask, ignore, rf, name, alias, sc, sf, scount, unit, lo, hi, of, oc, mf, mc, bits))
    out.append('};')
    out += ['', '}  // namespace', '',
            'const TableSet %s = {' % ident,
            '    Isa::%s, ArrayView<const char>(kBlob, sizeof(kBlob)), ArrayView<const Name>(kNames), ArrayView<const EnumVersion>(kEnums),' % isa_enum,
            '    ArrayView<const EnumValue>(kEnumValues), ArrayView<const ExprOp>(kExpr), ArrayView<const State>(kStates),',
            '    ArrayView<const Slot>(kSlots), ArrayView<const uint16_t>(kSlotRefs), ArrayView<const Operand>(kOperands),',
            '    ArrayView<const uint16_t>(kModifierRefs), ArrayView<const Instruction>(kInstructions),',
            '};', '', '}  // namespace hardware::mali_isa::table', '']
    open(path, 'w').write('\n'.join(out))
    return data['max_slots'], data['max_search']


# ---------------------------------------------------------------- Midgard opcode tables

MIDGARD_TAG_KINDS = {'invalid': 'Invalid', 'break': 'Break', 'tex/vt': 'TextureVertex', 'tex': 'Texture', 'tex/bar': 'TextureBarrier',
                     'ldst': 'LoadStore', 'unk1': 'Unknown6', 'unk2': 'Unknown7'}
MIDGARD_UNITS = {'VMUL': 1, 'SADD': 2, 'VADD': 4, 'SMUL': 8, 'VLUT': 16}
MIDGARD_LDST_FLAGS = {'store': 1, 'special-mask': 2, 'side-effects': 4, 'address': 8, 'atomic': 16, 'attrib': 32,
                      'no properties in reference': 64}


def read_midgard():
    text = open(os.path.join(DOCS, 'MaliShaderIsa.Midgard.md')).read()
    sections = re.split(r'\n## ', text)
    tables = {}
    for sec in sections:
        title = sec.split('\n')[0]
        rows = [l for l in sec.split('\n') if l.startswith('| ') and not l.startswith('| ---') and not l.startswith('|---')]
        rows = [[c.strip() for c in r.strip().strip('|').split('|')] for r in rows]
        for key in ('Bundle tags', 'ALU opcodes', 'Load/store opcodes', 'Texture opcodes'):
            if title.startswith(key):
                tables[key] = rows
    for key, head in (('Bundle tags', ['Tag', 'Kind', 'Quadwords']), ('ALU opcodes', ['Opcode', 'Name', 'Mnemonic', 'Units', 'Flags']),
                      ('Load/store opcodes', ['Opcode', 'Name', 'Mnemonic', 'Size', 'Flags']), ('Texture opcodes', ['Opcode', 'Name', 'Mnemonic'])):
        if key not in tables or tables[key][0] != head:
            fail('Midgard: table %s missing or with other columns' % key)
    return tables


def write_midgard(path):
    tables = read_midgard()
    tags = tables['Bundle tags'][1:]
    if len(tags) != 16 or [int(r[0]) for r in tags] != list(range(16)):
        fail('Midgard: %d tag rows' % len(tags))
    out = [LICENSE, '',
           '// The Midgard bundle tags and opcode tables, generated by generate_tables.py from docs/Hardware/Arm/MaliShaderIsa.Midgard.md.',
           '// Do not edit: change the document and run the generator again. The formats are declared in MaliIsaMidgardTables.hpp.',
           '#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaMidgardTables.hpp"', '',
           'namespace hardware::mali_isa::midgard {', '']
    out.append('const Tag kTags[16] = {')
    for (tag, kind, quads) in tags:
        if kind in MIDGARD_TAG_KINDS:
            k = MIDGARD_TAG_KINDS[kind]
        else:
            m = re.match(r'^(alu|aluw)/(\d+)$', kind)
            if not m:
                fail('Midgard: tag kind %s' % kind)
            k = 'Alu' if m.group(1) == 'alu' else 'AluWriteout'
            if int(m.group(2)) != 4 * int(quads):
                fail('Midgard: tag %s quadwords' % tag)
        out.append('    {TagKind::%s, %d},   // %s %s' % (k, int(quads), tag, kind))
    out.append('};')
    out.append('')
    alu = tables['ALU opcodes'][1:]
    out.append('const AluOpcode kAluOpcodes[%d] = {' % len(alu))
    seen = set()
    for (op, name, mnem, units, flags) in alu:
        code = int(op, 0)
        if code in seen or code > 255:
            fail('Midgard: ALU opcode %s' % op)
        seen.add(code)
        umask = 0
        for u in units.split():
            if u not in MIDGARD_UNITS:
                fail('Midgard: unit %s' % u)
            umask |= MIDGARD_UNITS[u]
        fmask, channels = 0, 0
        for f in [x.strip() for x in flags.split(';') if x.strip()]:
            if f == 'commutative':
                fmask |= 1
            elif f == 'int/float conversion':
                fmask |= 2
            elif f.startswith('takes rounding mode'):
                fmask |= 4
            elif f == 'operand in source 2, r24 in source 1':
                fmask |= 8
            elif re.match(r'^channels \d+$', f):
                channels = int(f.split()[1])
            else:
                fail('Midgard: ALU flag %s' % f)
        out.append('    {0x%02X, 0x%02X, 0x%X, %d, %s, %s},' % (code, umask, fmask, channels, c_string(name), c_string(mnem)))
    out.append('};')
    out.append('')
    ldst = tables['Load/store opcodes'][1:]
    out.append('const LoadStoreOpcode kLoadStoreOpcodes[%d] = {' % len(ldst))
    seen = set()
    for (op, name, mnem, size, flags) in ldst:
        code = int(op, 0)
        if code in seen or code > 255:
            fail('Midgard: load/store opcode %s' % op)
        seen.add(code)
        if size not in ('', '16', '32', '64'):
            fail('Midgard: size %s' % size)
        fmask = 0
        for f in [x.strip() for x in flags.split(';') if x.strip()]:
            if f not in MIDGARD_LDST_FLAGS:
                fail('Midgard: load/store flag %s' % f)
            fmask |= MIDGARD_LDST_FLAGS[f]
        out.append('    {0x%02X, %d, 0x%02X, %s, %s},' % (code, int(size) if size else 0, fmask, c_string(name), c_string(mnem)))
    out.append('};')
    out.append('')
    tex = tables['Texture opcodes'][1:]
    out.append('const TextureOpcode kTextureOpcodes[%d] = {' % len(tex))
    for (op, name, mnem) in tex:
        code = int(op, 0)
        if code > 15:
            fail('Midgard: texture opcode %s' % op)
        out.append('    {%d, %s, %s},' % (code, c_string(name), c_string(mnem)))
    out.append('};')
    out += ['', '}  // namespace hardware::mali_isa::midgard', '']
    open(path, 'w').write('\n'.join(out))
    return 'Midgard: 16 tags, %d ALU, %d load/store, %d texture opcodes' % (len(alu), len(ldst), len(tex))


# ---------------------------------------------------------------- Bifrost message and scheduling properties

BIFROST_MESSAGE_TYPES = {'-': 'kNoMessage', 'varying': '1', 'attribute': '2', 'tex': '3', 'vartex': '4', 'load': '5', 'store': '6',
                         'atomic': '7', 'barrier': '8', 'blend': '9', 'tile': '10', 'z_stencil': '12', 'atest': '13', 'job': '14',
                         'job_management': 'kUnknownMessageType'}


def write_bifrost_messages(path):
    text = open(os.path.join(DOCS, 'MaliShaderIsa.BifrostMessages.md')).read()
    rows = [l for l in text.split('\n') if l.startswith('| ') and not l.startswith('| ---') and not l.startswith('|---')]
    rows = [[c.strip() for c in r.strip().strip('|').split('|')] for r in rows]
    if rows[0] != ['Instruction', 'Unit', 'Message type (clause header)', 'Staging register use', 'Last tuple only', 'No T sources', 'Destinations']:
        fail('Bifrost messages: columns')
    out = [LICENSE, '',
           '// The Bifrost message and scheduling properties, generated by generate_tables.py from docs/Hardware/Arm/MaliShaderIsa.BifrostMessages.md.',
           '// Do not edit: change the document and run the generator again. The format is declared in MaliIsaBifrostMessages.hpp.',
           '#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaBifrostMessages.hpp"', '',
           'namespace hardware::mali_isa::bifrost {', '']
    body = rows[1:]
    out.append('const MessageRow kMessageRows[%d] = {' % len(body))
    seen = set()
    for (ins, unit, mtype, staging, last, no_t, dests) in body:
        m = re.match(r'^(\S+)(?: \((FMA|ADD), encoding 0x([0-9A-F]+)\))?$', ins)
        if not m:
            fail('Bifrost messages: instruction %s' % ins)
        mnemonic, encoding = m.group(1), int(m.group(3), 16) if m.group(3) else 0
        if unit not in ('FMA', 'ADD'):
            fail('Bifrost messages: unit %s' % unit)
        if (mnemonic, unit) in seen:
            fail('Bifrost messages: %s twice' % ins)
        seen.add((mnemonic, unit))
        if mtype.startswith('none in the description; schedule it as a message'):
            t = 'kScheduleAsMessage'
        elif mtype in BIFROST_MESSAGE_TYPES:
            t = BIFROST_MESSAGE_TYPES[mtype]
        else:
            fail('Bifrost messages: message type %s' % mtype)
        if staging == '-':
            use, count = 'None', '0'
        else:
            sm = re.match(r'^(read|write|read\+write), (?:(\d+) registers?|count from the (sr_count modifier|register format/vecsize))$', staging)
            if not sm:
                fail('Bifrost messages: staging %s' % staging)
            use = {'read': 'Read', 'write': 'Write', 'read+write': 'ReadWrite'}[sm.group(1)]
            if sm.group(2):
                count = sm.group(2)
            else:
                count = 'kCountFromSrCount' if sm.group(3) == 'sr_count modifier' else 'kCountFromFormat'
        if last not in ('-', 'yes') or no_t not in ('-', 'yes') or not dests.isdigit():
            fail('Bifrost messages: flags of %s' % ins)
        out.append('    {%s, 0x%X, table::Unit::%s, %s, StagingUse::%s, %s, %s, %s, %s},' %
                   (c_string(mnemonic), encoding, 'Fma' if unit == 'FMA' else 'Add', t, use, count,
                    'true' if last == 'yes' else 'false', 'true' if no_t == 'yes' else 'false', dests))
    out.append('};')
    out += ['', '}  // namespace hardware::mali_isa::bifrost', '']
    open(path, 'w').write('\n'.join(out))
    return 'Bifrost messages: %d rows' % len(body)


def main():
    bifrost_enums = read_enums(os.path.join(DOCS, 'MaliShaderIsa.BifrostEnums.md'), True)
    valhall_enums = read_enums(os.path.join(DOCS, 'MaliShaderIsa.ValhallEnums.md'), False)
    v15_enums = read_enums(os.path.join(DOCS, 'MaliShaderIsa.V15Enums.md'), False)
    sets = [
        ('Bifrost', 'kBifrostTables', 'Bifrost', bifrost_enums, ['MaliShaderIsa.Bifrost.md'], True, {'fma.32': 23, 'add.32': 20},
         'MaliIsaTablesBifrost.cpp', ['MaliShaderIsa.Bifrost.md', 'MaliShaderIsa.BifrostEnums.md']),
        ('Valhall', 'kValhallTables', 'Valhall', valhall_enums, ['MaliShaderIsa.Valhall1.md', 'MaliShaderIsa.Valhall2.md'], False,
         {'fma': 64, 'cvt': 64, 'sfu': 64, 'msg': 64}, 'MaliIsaTablesValhall.cpp',
         ['MaliShaderIsa.Valhall1.md', 'MaliShaderIsa.Valhall2.md', 'MaliShaderIsa.ValhallEnums.md']),
        ('V15', 'kV15Tables', 'V15', v15_enums, ['MaliShaderIsa.V15.md'], False, {'fma': 64, 'cvt': 64, 'sfu': 64, 'msg': 64},
         'MaliIsaTablesV15.cpp', ['MaliShaderIsa.V15.md', 'MaliShaderIsa.V15Enums.md']),
    ]
    report = []
    for (label, ident, isa_enum, enums, files, minors, bits, outname, sources) in sets:
        isa = Isa(label, enums, minors)
        instrs = read_instructions([os.path.join(DOCS, f) for f in files], minors)
        data = build(isa, instrs, bits)
        ms, mx = write_table_cpp(os.path.join(HERE, outname), ident, label, isa_enum, data, ['docs/Hardware/Arm/' + s for s in sources])
        report.append('%s: %d instructions, %d unique slots, %d expression ops, at most %d slots, search at most %d' %
                      (label, len(instrs), len(data['slot_rows']), len(data['expr_ops']), ms, mx))
        if ms > 48:
            fail('more slots than DecodedInstruction holds')
    report.append(write_midgard(os.path.join(HERE, 'MaliIsaTablesMidgard.cpp')))
    report.append(write_bifrost_messages(os.path.join(HERE, 'MaliIsaTablesBifrostMessages.cpp')))
    print('\n'.join(report))


if __name__ == '__main__':
    main()
