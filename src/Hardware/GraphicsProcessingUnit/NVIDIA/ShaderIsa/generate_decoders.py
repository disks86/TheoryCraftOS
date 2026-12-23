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
# Writes the decoding tables of the SM 2.x/3.0, SM 3.2-3.7, SM 5.x/6.x and SM 7.0+ instruction decoders (NvIsaDecoder.hpp) from the NAK
# encoding tables of docs/Hardware/Nvidia/ShaderIsa.Sm20Fermi.md, ShaderIsa.Sm32Kepler.md, ShaderIsa.Sm50Maxwell.md and
# ShaderIsa.Sm70Volta.md. Run from anywhere:
#   python3 -I src/Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/generate_decoders.py
#
# The NAK tables are encoder tables: one table per operation, each row a condition, the bits it writes and what goes there. A decoder is
# built from them by turning every opcode row into a decoding entry:
#
# - The condition column is a path of nested clauses ("access.space is Shared; if has_ugpr"). Clauses at one nesting level form chains
#   (if / else if / otherwise, or the arms of one match "X is A", "X is B"); every clause is resolved to an arm of a chain.
# - Clauses on the shader model ("if e.sm >= 100", "if has_ugpr", that is SM 7.3) become a range of shader models, checked when decoding;
#   an "otherwise" arm takes the models its earlier arms leave.
# - Clauses on the operands ("if is_uniform()", "tex is Bindless") cannot be read back from the bits by themselves; the opcode row's own
#   path fixes the arm of every chain it passes through, so a row in another arm of such a chain is not part of that entry, a row in the
#   same arm is ("definite"), and a row behind a chain the opcode does not fix may or may not apply ("possible": its bits are allowed,
#   its value is not checked).
# - The opcode's bits are matched, less the bits a field of the same entry writes over them (Maxwell's 32-bit immediate forms reuse the
#   low opcode bits). Rows that write a constant ("true", "false", "0x7", "unused: predicate dst") are checked as fixed values, which is
#   how operations sharing an opcode (IADD3 and IADD3.X, LDC's two uniform forms) are told apart. Where two operations share an opcode
#   and one fixes a bit the other's table does not mention, the other takes that bit as 0.
# - SM 7.0+ ALU forms ("via ALU form (dst = dst; src0 = src0; src1 = ZERO; src2 = src1)") are expanded by the decoder from section 6.5 of
#   ShaderIsa.md (the form number in bits 11:9 and the operand slots); the entry records which form, and the role of each slot.
#
# - SM 2.x / 3.0 operand forms ("**form A unit Float opcode 0x14**: dst; src0; src1; unused", 6.2) and SM 3.2 ALU forms ("**opcode 0xc2c
#   (immediate form) / 0x22c (register or c[] form)**, ALU form: ...", 6.3; two entries) are expanded by the decoder the same way; the unit
#   (2:0) or form selector (1:0) row of an entry's own path becomes part of its opcode.
#
# Where the NAK table is cut short in the document, the entry takes what is missing from the codegen table of the same file
# (SUPPLEMENTS below, and the SM 2.x - 3.7 supplements further down), with the reason.
import os
import re

here = os.path.dirname(os.path.abspath(__file__))
repo = os.path.abspath(os.path.join(here, '..', '..', '..', '..', '..'))

SM_NONE = 255


def split_cells(line):
    cells, cell, escaped = [], '', False
    for ch in line.strip()[1:-1]:
        if escaped:
            cell += ch
            escaped = False
        elif ch == '\\':
            escaped = True
        elif ch == '|':
            cells.append(cell.strip())
            cell = ''
        else:
            cell += ch
    cells.append(cell.strip())
    return cells


def c_string(text):
    return '"' + text.replace('\\', '\\\\').replace('"', '\\"') + '"'


def parse_ranges(bits):
    """The bit ranges of a Bits cell, low field first as written ("23:16, 81:34" -> [(16, 8), (34, 48)])."""
    m = re.match(r'^\d+\+2i:\d+\+2i \(lane 0 at (\d+):(\d+), lane 3 at (\d+):(\d+)\)$', bits)
    if m:   # the per-lane FSWZADD operations: four 2-bit fields, one range from lane 0 to lane 3
        lo, hi = int(m.group(2)), int(m.group(3))
        return [(lo, hi - lo + 1)]
    ranges = []
    for part in re.split(r',| or | \+ ', bits):
        part = part.strip()
        m = re.match(r'^(\d+)(?::(\d+))?$', part)
        if m:
            hi = int(m.group(1))
            lo = int(m.group(2)) if m.group(2) else hi
            assert lo <= hi < 128, bits
            ranges.append((lo, hi - lo + 1))
        elif part not in ('-', ''):
            return None
    return ranges


def read_tables(doc, first, last, lenient=False):
    """{instruction: [(path, bits, ranges, field)]} of the Condition tables between two headings, in document order."""
    lines = open(os.path.join(repo, 'docs/Hardware/Nvidia/' + doc)).read().splitlines()
    start = lines.index(first)
    end = lines.index(last) if last is not None else len(lines)
    tables = {}
    order = []
    instruction = None
    in_table = False
    for line in lines[start:end]:
        if line.startswith('#### '):
            instruction = line[5:].strip()
            continue
        if line.startswith('| Condition |'):
            in_table = True
            if instruction not in tables:
                tables[instruction] = []
                order.append(instruction)
            continue
        if not line.startswith('|'):
            in_table = False
            continue
        if not in_table or line.startswith('|---'):
            continue
        cells = split_cells(line)
        if lenient and len(cells) != 3:
            continue   # the codegen section has a few tables with other columns
        assert len(cells) == 3, line
        condition, bits, field = cells
        path = [c.strip() for c in condition.split(';')]
        tables[instruction].append((path, bits, parse_ranges(bits), field))
    return order, tables


# --- conditions -------------------------------------------------------------------------------------------------------------------

def sm_test(text):
    """The models (lo, hi) a clause on the shader model admits, or None when it is not one ("has_ugpr" is SM 7.3, as the tables say)."""
    t = text
    for prefix in ('else if ', 'if '):
        if t.startswith(prefix):
            t = t[len(prefix):]
            break
    if t == 'has_ugpr':
        return (73, SM_NONE)
    m = re.match(r'^(?:e\.)?sm (>=|<) (\d+)$', t)
    if m:
        n = int(m.group(2))
        return (n, SM_NONE) if m.group(1) == '>=' else (0, n)
    return None


def mixed_sm(text):
    """For "if e.sm >= 90 && atom_type.is_float()": the models of the shader-model conjunct (the operand part stays an operand clause)."""
    t = re.sub(r'^(else if|if) ', '', text)
    parts = [p.strip() for p in t.split('&&')]
    if len(parts) < 2:
        return None
    for p in parts:
        r = sm_test(p)
        if r:
            return r
    return None


def match_subject(text):
    m = re.match(r'^(.*?)\s*\bis\b ', text)
    if m and not text.startswith('if ') and not text.startswith('else if '):
        return m.group(1).strip()
    return None


def complement(intervals):
    """The models outside a union of intervals, as one interval (the tables' chains only ever leave one). 255 is "no upper bound"."""
    covered = [False] * SM_NONE
    for lo, hi in intervals:
        for s in range(lo, min(hi, SM_NONE)):
            covered[s] = True
    free = [s for s in range(SM_NONE) if not covered[s]]
    if not free:
        return (0, 0)
    lo, hi = free[0], free[-1] + 1
    assert all(not covered[s] for s in range(lo, hi)), intervals
    return (lo, SM_NONE if hi >= SM_NONE else hi)


class Chain:
    def __init__(self, ident, subject):
        self.ident = ident
        self.subject = subject
        self.arms = []            # clause texts
        self.sm = []              # per arm: the models it admits (pure shader-model chains), else None
        self.operand = True       # an arm depends on the operands (it cannot be resolved from the shader model alone)


def resolve(rows):
    """Resolves the path of every row to [(chain id, arm index, models, operand)] per level."""
    chains = []
    current = {}   # path prefix (tuple) -> Chain
    resolved = []
    for path, bits, ranges, field in rows:
        levels = []
        for i, clause in enumerate(path):
            prefix = tuple(path[:i])
            if clause in ('always', '') or clause.startswith('for each'):
                current.pop(prefix, None)
                levels.append(None)
                continue
            chain = current.get(prefix)
            subject = match_subject(clause)
            if chain is not None and chain.arms[-1] == clause:
                arm = len(chain.arms) - 1
            elif chain is not None and (clause.startswith('else if ') or clause == 'otherwise' or
                                        (subject is not None and chain.subject is not None and
                                         (subject == chain.subject or subject == '') and clause not in chain.arms)):
                chain.arms.append(clause)
                arm = len(chain.arms) - 1
                chain.sm.append(None)
            elif chain is not None and clause in chain.arms:
                arm = chain.arms.index(clause)   # back in an earlier arm of the same match
            else:
                assert not clause.startswith('else if ') and clause != 'otherwise', (path, clause)
                chain = Chain(len(chains), subject)
                chains.append(chain)
                current[prefix] = chain
                chain.arms.append(clause)
                chain.sm.append(None)
                arm = 0
            # Shader-model arms: an if / else if on the model, or otherwise after nothing but such arms.
            if chain.sm[arm] is None:
                pure = sm_test(clause)
                if pure is not None and all(chain.sm[k] is not None for k in range(arm)):
                    earlier = complement([s for s in chain.sm[:arm]]) if arm else (0, SM_NONE)
                    chain.sm[arm] = (max(pure[0], earlier[0]), min(pure[1], earlier[1]))
                elif clause == 'otherwise' and arm > 0 and all(chain.sm[k] is not None for k in range(arm)):
                    chain.sm[arm] = complement(chain.sm[:arm])
            levels.append((chain, arm))
        resolved.append(levels)
    # A chain is a shader-model chain when every arm is.
    for chain in chains:
        chain.operand = any(s is None for s in chain.sm)
    out = []
    for levels in resolved:
        lv = []
        for item in levels:
            if item is None:
                lv.append(None)
                continue
            chain, arm = item
            if chain.operand:
                clause = chain.arms[arm]
                partial = mixed_sm(clause)
                lv.append((chain.ident, arm, partial if partial else (0, SM_NONE), True))
            else:
                lv.append((chain.ident, arm, chain.sm[arm], False))
        out.append(lv)
    return out


def intersect(a, b):
    return (max(a[0], b[0]), min(a[1], b[1]))


# --- fields -----------------------------------------------------------------------------------------------------------------------

CONST_PRED = re.compile(r'^(true|false|True|False): (?:uniform )?predicate \((?:PT|UPT) = 7\)$')
CONST_INV = re.compile(r'^(true|false|True|False): invert$')
UNUSED_PRED = re.compile(r'^unused: (?:uniform )?predicate dst \((?:PT|UPT) = 7 when unused\)$')
UNUSED_GPR = re.compile(r'^unused: GPR \(RZ = 255\)$')
# SM 2.x - 3.7: a register slot the operation fills with the zero register ("0: GPR (RZ = 63)", "unused: GPR (RZ = 63)"), the unit of
# a single-opcode table ("unit Mem") and the form selector of an SM 3.2 table ("functional-unit/form selector 2").
OLD_ZERO_GPR = re.compile(r'^(?:0|Zero|unused): GPR \(RZ = (63|255)\)$')
OLD_UNIT = re.compile(r'^unit (Float|Double|Imm32|Int|Move|Mem|Tex|Exec)$')
OLD_SELECTOR = re.compile(r'^functional-unit/form selector ([0-3])$')
SM20_UNITS = {'Float': 0, 'Double': 1, 'Imm32': 2, 'Int': 3, 'Move': 4, 'Mem': 5, 'Tex': 6, 'Exec': 7}


def classify(field, width, old=False):
    """(kind, value): 'fixed' with its value, or 'value' for any value. `old`: the SM 2.x - 3.7 tables' own constant rows too."""
    if old:
        m = OLD_ZERO_GPR.match(field)
        if m:
            return ('fixed', int(m.group(1)))
        m = OLD_UNIT.match(field)
        if m:
            return ('fixed', SM20_UNITS[m.group(1)])
        m = OLD_SELECTOR.match(field)
        if m:
            return ('fixed', int(m.group(1)))
    if field in ('true', 'false'):
        return ('fixed', 1 if field == 'true' else 0)
    m = re.match(r'^(0x[0-9a-f]+|\d+)$', field)
    if m:
        return ('fixed', int(m.group(1), 0))
    m = CONST_PRED.match(field)
    if m:
        return ('fixed', 7)
    m = CONST_INV.match(field)
    if m:
        return ('fixed', 1 if m.group(1).lower() == 'false' else 0)
    if UNUSED_PRED.match(field):
        return ('fixed', 7)
    if UNUSED_GPR.match(field):
        return ('fixed', 255)
    return ('value', 0)


ALU_FORM = re.compile(r'^\*\*opcode (0x[0-9a-f]+|opcode)\*\* via (uniform ALU|FP16x2 ALU|ALU) form \((.*)\)$')
OPCODE = re.compile(r'^\*\*opcode (0x[0-9a-f]+)\*\*(.*)$')
# An opcode chosen inside the row ("**opcode if self.right { 0x5cf8 } else { 0x5bf8 }**", "**opcode match self.access.space { ... }**"):
# every value it names is an opcode of the entry, and the rows behind the same choice are taken as possible.
CHOSEN_OPCODE = re.compile(r'^\*\*opcode (?:if|match) [^*]*\*\*$')


def alu_roles(text):
    """The roles of dst, src0, src1, src2 in "dst = dst; src0 = unused; src1 = src; src2 = unused, type src_types()[0]"."""
    typed = ', type ' in text
    text = text.split(', type ')[0]
    roles = {}
    for part in text.split(';'):
        part = part.strip()
        m = re.match(r'^(dst|src0|src1|src2) = (.*)$', part)
        assert m, text
        value = m.group(2).strip()
        roles[m.group(1)] = 'unused' if value in ('unused', 'None') else 'zero' if value == 'ZERO' else 'operand'
    return roles, typed


SM70_FORMS = ('Alu', 'UniformAlu', 'Fp16Alu', 'UniformMov')
ROLE = {'operand': 'DecodeRole::Operand', 'zero': 'DecodeRole::Zero', 'unused': 'DecodeRole::Unused'}

# Where a NAK table of the document is cut short, what the decoder takes in its place, from the codegen table of the same file:
#   F2F, F2I, FRnd: the NAK opcode is a variable ("**opcode opcode**", its definition cut off in the document); codegen's F2F / F2I / FRND
#     give the 32-bit form (0x104 / 0x105 / 0x107) and the 64-bit one (0x110 / 0x111 / 0x113).
#   Bar: the NAK table gives only the opcode; codegen's BAR gives the operand fields (see the BAR table of the codegen section).
SUPPLEMENTS = {
    'Sm70': {
        'F2F': [('F2F', 'if typeSizeof(sType) != 8 && typeSizeof(dType) != 8'), ('F2F', 'otherwise')],
        'F2I': [('F2I', 'if typeSizeof(sType) != 8 && typeSizeof(dType) != 8'), ('F2I', 'otherwise')],
        'FRnd': [('FRND', 'if typeSizeof(sType) != 8 && typeSizeof(dType) != 8'), ('FRND', 'otherwise')],
    },
}


def codegen_opcode(tables, name, condition):
    for path, bits, ranges, field in tables[name]:
        if '; '.join(path) == condition:
            m = re.match(r'^\*\*emitFormA: opcode (0x[0-9a-f]+)', field)
            if m:
                return int(m.group(1), 16)
    raise SystemExit('no codegen opcode for %s / %s' % (name, condition))


class Entry:
    pass


# The codegen BAR rows give the opcode as "opcode word 1 = (5 << 9) | 0x11d": the form and the operation of bits 11:0.
CODEGEN_FORM_OPCODE = re.compile(r'^\*\*opcode word 1 = \((\d) << 9\) \| (0x[0-9a-f]+)\*\*$')
# The Maxwell codegen rows give the opcode as the whole upper word ("**opcode word 1 = 0xf0a80000**": bits 63:48 = 0xf0a8).
CODEGEN_WORD_OPCODE = re.compile(r'^\*\*opcode word 1 = (0x[0-9a-f]{4})0000\*\*$')
# Control fields (6.5) a NAK row writes (NANOSLEEP's 111:106): the scheduler owns those bits, so the row is not checked as a constant.
CONTROL_BITS = (105, 126)


def build(doc, first, last, helpers_end, old=False, fixup=None):
    order, tables = read_tables(doc, first, last)
    # A row that calls a helper without bits of its own ("| always | - | set_mem_access(access) |") takes the helper's rows that give bits
    # (set_mem_access: 45 the address size, 50:48 the memory type), under the calling row's condition.
    helper_order, helpers = read_tables(doc, last, helpers_end)
    by_name = {name.split(' ')[0]: rows for name, rows in helpers.items()}
    for name in order:
        expanded = []
        for path, bits, ranges, field in tables[name]:
            m = re.match(r'^(set_\w+)\(', field)
            if bits == '-' and m and m.group(1) in by_name:
                for hpath, hbits, hranges, hfield in by_name[m.group(1)]:
                    if hranges:
                        expanded.append((path, hbits, hranges, hfield))
                continue
            expanded.append((path, bits, ranges, field))
        tables[name] = expanded
    if fixup:
        fixup(tables)
    return order, tables, build_entries(order, tables, old=old)


# SM 2.x / 3.0 operand forms (ShaderIsa.md 6.2), a row at "2:0, 63:58":
#   "**form A unit Float opcode 0x14**: dst; src0; src1; unused"   (the fourth slot "(src2)" when there is a source 2)
#   "**form A (no dst) unit Float opcode 0x8**: src0; src1"        "**form A imm32, opcode 0xa**: dst = dst; src0 = src0; imm = imm32"
#   "**form B unit Move (immediate typed as Float) opcode 0x4**: dst; src"        "**form B imm32 opcode 0x6**: dst; imm32"
SM20_FORM = re.compile(r'^\*\*form (A|B)( \(no dst\))?(?: (imm32),? opcode| unit (\w+)( \(immediate typed as Float\))? opcode) (0x[0-9a-f]+)\*\*: (.*)$')
# SM 3.2 ALU forms (6.3): "**opcode 0xc2c (immediate form) / 0x22c (register or c[] form)**, ALU form: dst = (dst); src0 = src0; src1 = src1;
# src2 = unused; float immediate = true". The immediate form has form selector 1 and a full 12-bit opcode; the register / c[] form selector 2
# and a 10-bit opcode, bits 63:62 holding the operand order (codegen's Form_21 in the same file gives the selectors and the order bits).
SM32_ALU = re.compile(r'^\*\*opcode (0x[0-9a-f]+) \(immediate form\) / (0x[0-9a-f]+) \(register or c\[\] form\)\*\*, ALU form: (.*)$')
SM32_SELECTOR_IMM, SM32_SELECTOR_REG = 1, 2


def sm20_roles(match):
    form_b, no_dst, imm32 = match.group(1) == 'B', match.group(2) is not None, match.group(3) is not None
    slots = [x.strip() for x in match.group(7).split(';')]
    roles = {'dst': 'unused' if no_dst else 'operand', 'src0': 'unused' if form_b else 'operand', 'src1': 'operand', 'src2': 'unused'}
    if not form_b and not imm32 and not no_dst:
        assert len(slots) == 4, match.group(0)
        roles['src2'] = 'operand' if slots[3].startswith('(') else 'unused'
        assert slots[3] == 'unused' or slots[3].startswith('('), match.group(0)
    return roles


def sm32_roles(text):
    parts = dict(p.strip().split(' = ', 1) for p in text.split(';'))
    roles = {'dst': 'unused' if parts['dst'] == 'unused' else 'operand', 'src0': 'operand', 'src1': 'operand',
             'src2': 'unused' if parts['src2'] == 'unused' else 'operand'}
    return roles, parts['float immediate'] == 'true'


def build_entries(order, tables, rename=None, old=False):
    entries = []
    for name in order:
        rows = tables[name]
        resolved = resolve(rows)
        for index, (path, bits, ranges, field) in enumerate(rows):
            alu = ALU_FORM.match(field)
            plain = OPCODE.match(field)
            coded = CODEGEN_FORM_OPCODE.match(field)
            word = CODEGEN_WORD_OPCODE.match(field)
            chosen = CHOSEN_OPCODE.match(field)
            form20 = SM20_FORM.match(field) if old else None
            alu32 = SM32_ALU.match(field) if old else None
            if not (alu or plain or coded or word or chosen or form20 or alu32) or ranges is None or not ranges:
                continue
            levels = resolved[index]
            commits = {}
            sm = (0, SM_NONE)
            for item in levels:
                if item is None:
                    continue
                chain, arm, models, operand = item
                commits[chain] = arm
                sm = intersect(sm, models)
            if sm[0] >= sm[1]:
                continue
            e = Entry()
            e.name = rename or name
            e.condition = '; '.join(path)
            e.sm = sm
            e.form = 'None'
            e.roles = None
            e.typed = False
            e.opcode_range = ranges[0]
            e.fixed_bits = []
            if form20:
                assert ranges == [(0, 3), (58, 6)], (name, bits)
                e.form = 'Sm20Imm32' if form20.group(3) else 'Sm20Slot'
                e.roles = sm20_roles(form20)
                unit = 'Imm32' if form20.group(3) else form20.group(4)
                e.typed = unit in ('Float', 'Double') or form20.group(5) is not None
                e.opcode_range = (58, 6)
                e.fixed_bits = [(0, 3, SM20_UNITS[unit])]
                e.opcodes = [int(form20.group(6), 16)]
            elif alu32:
                assert ranges == [(52, 12)], (name, bits)
                e.form = 'Sm32AluImm'
                e.roles, e.typed = sm32_roles(alu32.group(3))
                e.opcode_range = (52, 12)
                e.fixed_bits = [(0, 2, SM32_SELECTOR_IMM)]
                e.opcodes = [int(alu32.group(1), 16)]
                e.reg_opcode = int(alu32.group(2), 16)
                assert e.reg_opcode < 0x400, field
            elif alu:
                e.form = {'uniform ALU': 'UniformAlu', 'FP16x2 ALU': 'Fp16Alu', 'ALU': 'Alu'}[alu.group(2)]
                e.roles, e.typed = alu_roles(alu.group(3))
                e.opcodes = [int(alu.group(1), 16)] if alu.group(1) != 'opcode' else None
            elif coded:
                e.opcode_range = (0, 12)
                e.opcodes = [(int(coded.group(1)) << 9) | int(coded.group(2), 16)]
            elif word:
                e.opcode_range = (48, 16)
                e.opcodes = [int(word.group(1), 16)]
            elif chosen:
                e.opcodes = [int(v, 16) for v in re.findall(r'0x[0-9a-f]+', field)]
                assert len(e.opcodes) >= 2, field
            else:
                e.opcodes = [int(plain.group(1), 16)]
            # The rows of this entry.
            e.fields = []
            for j, (rpath, rbits, rranges, rfield) in enumerate(rows):
                if j == index or not rranges or rfield.startswith('**opcode'):
                    continue
                definite = True
                rsm = (0, SM_NONE)
                excluded = False
                for item in resolved[j]:
                    if item is None:
                        continue
                    chain, arm, models, operand = item
                    rsm = intersect(rsm, models)
                    if chain in commits:
                        if commits[chain] != arm:
                            excluded = True
                    elif operand:
                        definite = False
                if excluded:
                    continue
                rsm = intersect(rsm, sm)
                if rsm[0] >= rsm[1]:
                    continue
                width = sum(w for lo, w in rranges)
                kind, value = classify(rfield, width, old)
                if all(lo >= CONTROL_BITS[0] and lo + w <= CONTROL_BITS[1] for lo, w in rranges):
                    kind = 'value'
                # UMOV ("if is_uniform()": opcode 0xc82 with "11:9 form", its source written by encode_alu_ureg / encode_alu_imm): the
                # operation in 8:0, the form 6 (a uniform register at 32) or 4 (an immediate at 63:32), decoded with the ALU forms.
                if rfield == 'form' and rranges == [(9, 3)]:
                    e.form = 'UniformMov'
                    e.roles = {'dst': 'operand', 'src0': 'unused', 'src1': 'operand', 'src2': 'unused'}
                    continue
                # Uniform register fields grow from 6 to 8 bits on SM 10.0 (ShaderIsa.md 6.5), whether or not the row says so.
                ugpr_wide = 'UGPR' in rfield and len(rranges) == 1 and rranges[0][1] == 6
                e.fields.append(dict(text=rfield, ranges=rranges, kind=kind, value=value, definite=definite, sm=rsm, ugpr_wide=ugpr_wide))
            if old:
                # The unit (SM 2.x, 2:0) or form selector (SM 3.2, 1:0) row of the entry's own path is part of its opcode.
                kept = []
                for f in e.fields:
                    unit_row = OLD_UNIT.match(f['text']) and f['ranges'] == [(0, 3)]
                    selector_row = OLD_SELECTOR.match(f['text']) and f['ranges'] == [(0, 2)]
                    if (unit_row or selector_row) and f['definite'] and not e.fixed_bits:
                        e.fixed_bits = [(0, f['ranges'][0][1], f['value'])]
                        continue
                    kept.append(f)
                e.fields = kept
            entries.append(e)
            if alu32:
                # The register / c[] form: the same fields, a 10-bit opcode (63:62 hold the operand order) and form selector 2.
                r = Entry()
                r.__dict__.update(e.__dict__)
                r.form = 'Sm32AluReg'
                r.opcode_range = (52, 10)
                r.fixed_bits = [(0, 2, SM32_SELECTOR_REG)]
                r.opcodes = [e.reg_opcode]
                r.fields = [dict(f) for f in e.fields]
                entries.append(r)
    return entries


def finish_entries(entries):
    """Opcode mask and value of every entry, and the sibling rule for operations that share an opcode."""
    for e in entries:
        lo, width = e.opcode_range
        mask = ((1 << width) - 1) << lo
        fixed = getattr(e, 'fixed_bits', [])
        for flo, fw, fv in fixed:
            mask |= ((1 << fw) - 1) << flo
        if e.form in SM70_FORMS:
            mask &= (1 << 9) - 1   # the operation; bits 11:9 hold the form
        if e.form == 'Sm32AluImm':
            mask &= ~(1 << 59)     # the immediate's sign (6.3)
        for f in e.fields:
            for flo, fw in f['ranges']:
                mask &= ~(((1 << fw) - 1) << flo)
        e.mask = mask
        extra = 0
        for flo, fw, fv in fixed:
            extra |= fv << flo
        e.values = [(((op << lo) | extra) & mask) for op in e.opcodes]
    # Sibling rule: entries of different operations with the same opcode and form kind and overlapping models. A bit that a definite field
    # of one covers (a fixed value, or an operand such as OUT's out_type) and the other's table does not mention at all is 0 in the other:
    # IADD3 is IADD3.X with bit 74 clear, OUT.FINAL is OUT with no out_type.
    for a in entries:
        for b in entries:
            if a is b or a.name == b.name or a.form != b.form or a.mask != b.mask or set(a.values) != set(b.values):
                continue
            if max(a.sm[0], b.sm[0]) >= min(a.sm[1], b.sm[1]):
                continue
            covered = 0
            for f in a.fields:
                for flo, fw in f['ranges']:
                    covered |= ((1 << fw) - 1) << flo
            for f in b.fields:
                if not f['definite'] or f.get('implied'):
                    continue
                if f['kind'] == 'fixed' and f['value'] == 0:
                    continue
                for flo, fw in f['ranges']:
                    for k in range(fw):
                        if not (covered >> (flo + k)) & 1:
                            a.fields.append(dict(text='0 (%s of %s)' % (f['text'], b.name), ranges=[(flo + k, 1)], kind='fixed', value=0,
                                                 definite=True, sm=a.sm, ugpr_wide=False, implied=True))
                            covered |= 1 << (flo + k)


def emit(doc, entries, out_name):
    out = ['// Generated by generate_decoders.py from docs/Hardware/Nvidia/%s (the NAK encoding tables): do not edit.' % doc,
           '// Decoding entries (one per opcode row) and their fields; see generate_decoders.py for how the conditions are resolved.',
           '']
    field_lines = []
    entry_lines = []
    for e in entries:
        first = len(field_lines)
        for f in e.fields:
            r = list(f['ranges']) + [(0, 0)] * (3 - len(f['ranges']))
            assert len(f['ranges']) <= 3, f
            flags = []
            if f['ugpr_wide']:
                flags.append('kDecodeUgprWide')
            field_lines.append('{%s, {{%d, %d}, {%d, %d}, {%d, %d}}, 0x%xull, DecodeKind::%s, %s, %d, %d, %s},' % (
                c_string(f['text']), r[0][0], r[0][1], r[1][0], r[1][1], r[2][0], r[2][1], f['value'],
                {'fixed': 'Fixed', 'value': 'Value'}[f['kind']], 'true' if f['definite'] else 'false', f['sm'][0], f['sm'][1],
                ' | '.join(flags) if flags else '0'))
        for v in e.values:
            roles = e.roles or {'dst': 'operand', 'src0': 'operand', 'src1': 'operand', 'src2': 'operand'}
            entry_lines.append('{%s, %s, %d, %d, {0x%xull, 0x%xull}, {0x%xull, 0x%xull}, DecodeForm::%s, %s, %s, %s, %s, %s, %d, %d},' % (
                c_string(e.name), c_string(e.condition), e.sm[0], e.sm[1], e.mask & ((1 << 64) - 1), e.mask >> 64,
                v & ((1 << 64) - 1), v >> 64, e.form, 'true' if e.typed else 'false', ROLE[roles['dst']], ROLE[roles['src0']],
                ROLE[roles['src1']], ROLE[roles['src2']], first, len(field_lines) - first))
    out.append('#ifdef NVISA_DECODE_FIELDS')
    out += field_lines
    out.append('#else')
    out += entry_lines
    out.append('#endif')
    out.append('')
    open(os.path.join(here, out_name), 'w').write('\n'.join(out))
    return len(entry_lines), len(field_lines)


def supplement_sm70(entries, doc):
    cg_order, cg_tables = read_tables(doc, '## Codegen encodings (GV100 emitter)', None, lenient=True)
    out = []
    for e in entries:
        if e.opcodes is not None:
            out.append(e)
            continue
        sources = SUPPLEMENTS['Sm70'].get(e.name)
        assert sources, 'no supplement for the variable opcode of ' + e.name
        e.opcodes = [codegen_opcode(cg_tables, n, c) & 0x1ff for n, c in sources]
        out.append(e)
    # BAR: the NAK table gives only BAR.SYNC 0 (0xb1d, form 5 of operation 0x11d); the codegen table gives the three operand forms (1: the
    # barrier id in a GPR, 4: the id immediate and the thread count in a GPR, 5: the id immediate) with the operation and reduction fields.
    out = [e for e in out if e.name != 'Bar']
    bar = build_entries(['BAR'], {'BAR': cg_tables['BAR']}, rename='Bar')
    assert len(bar) == 3, 'BAR: %d codegen forms' % len(bar)
    return out + bar


# SM 5.x rows the unit's encoder takes from the GM107 codegen tables because the NAK table lacks them, and which the decoder therefore
# accepts as possible fields of the NAK entry (a NAK constant row under them is no longer checked):
#   Ipa: codegen's indexed-attribute flag (38) and saturate (51), where NAK writes false.
#   SuLd, SuSt, SuAtom: codegen's immediate surface handle (SUHandle: 51 set, the handle in 48:36), where NAK takes only a GPR.
SM50_CODEGEN_FIELDS = {
    'Ipa': ('IPA', ('38', '51')),
    'SuLd': ('SUHandle (shared field helper)', None),
    'SuSt': ('SUHandle (shared field helper)', None),
    'SuAtom': ('SUHandle (shared field helper)', None),
}
# The bound TEX opcode: NAK's table writes 0x0380, which leaves 63:58 clear (no decoder reads it as TEX); the unit uses codegen's 0xc038 (the
# status file's open gaps), so the decoder takes codegen's TEX "otherwise" opcode for that entry.
SM50_CODEGEN_OPCODES = {('Tex', 'tex is Bound(idx)'): ('TEX', 'otherwise')}


def supplement_sm50(entries, doc):
    cg_order, cg_tables = read_tables(doc, '## Codegen encodings (GM107 emitter)', None, lenient=True)
    # BAR: the NAK table gives only BAR.SYNC 0 (opcode 0xf0a8 with the zero register, PT and zero fields); the codegen table gives the
    # operation (39:32), the barrier id and thread count in GPRs or immediates (43 and 44 select the immediates) and the predicate. Both are
    # kept: the decoder picks the NAK form where its constants hold.
    bar = build_entries(['BAR'], {'BAR': cg_tables['BAR']}, rename='Bar')
    assert len(bar) == 1, 'BAR: %d codegen forms' % len(bar)
    for e in entries:
        key = (e.name, e.condition)
        if key in SM50_CODEGEN_OPCODES:
            name, condition = SM50_CODEGEN_OPCODES[key]
            found = [f for p, b, r, f in cg_tables[name] if '; '.join(p) == condition and CODEGEN_WORD_OPCODE.match(f)]
            assert len(found) == 1, key
            e.opcodes = [int(CODEGEN_WORD_OPCODE.match(found[0]).group(1), 16)]
        if e.name in SM50_CODEGEN_FIELDS:
            table, bits = SM50_CODEGEN_FIELDS[e.name]
            added = []
            for path, rbits, ranges, field in cg_tables[table]:
                if not ranges or field.startswith('**') or (bits is not None and rbits not in bits):
                    continue
                added.append(dict(text='codegen %s: %s' % (table.split(' ')[0], field), ranges=ranges, kind='value', value=0, definite=False,
                                  sm=e.sm, ugpr_wide=False))
            assert added, e.name
            cover = 0
            for f in added:
                for lo, w in f['ranges']:
                    cover |= ((1 << w) - 1) << lo
            for f in e.fields:
                if f['kind'] == 'fixed' and any((cover >> lo) & ((1 << w) - 1) for lo, w in f['ranges']):
                    f['kind'] = 'value'
            e.fields += added
    return entries + bar


# --- SM 2.x - 3.7: what the encoders take from the codegen tables ---------------------------------------------------------------------
#
# The unit's SM 2.x / 3.0 and SM 3.2 encoders take a few forms from the codegen (NVC0, GK110 emitter) tables of the same files where the
# NAK table has none or names its opcode only by a variable (see the encoders and the status file). The decoder accepts the same forms,
# with every value read from those codegen rows (each lookup below fails the generator if the row is missing or reads differently):
#   SM 2.x / 3.0
#     CCtl            NAK writes "opcode op": codegen's CCTL words give global 0x26 and shared 0x34; bit 58 (64-bit address) is possible.
#     Atom            NAK's opcodes 0x1 / 0x11 have the 64-bit address bit 58 set (NAK only emits A64): codegen's bit 58 is a possible field.
#     Ipa             codegen INTERP's saturate (5) and index register (25:20), where NAK writes false and RZ: possible fields.
#     SuLdGa, SuStGa  the c[] format rows (39:26, 44:40, 53 = true) read "always" in the document but contradict the GPR rows' 53 = false:
#                     they are taken as the "format is c[] constant" arm (as the encoder does).
#     LdSharedLock, StSCheckUnlock on SM 2.x: codegen's LOAD_LOCKED / STORE_UNLOCKED opcodes below GK104 (0x31, 0x33), the lock predicate
#                     of the load at 32 + 18 (52:50); NAK's forms (0x2a, 0x2e) stay for every model.
#     Bar             codegen BAR: the sub-operation in 8:5 (from its word-0 values), the result register 19:14, the id and count as
#                     registers or immediates (47, 46; the count's bits 11:6 at 37:32), the predicate 51:49 / 52 and the predicate result
#                     55:53. NAK's BAR.SYNC entry, with its constants, is kept.
#   SM 3.2 - 3.7
#     Ld, St          NAK writes "opcode opc" for local and shared memory: codegen LOAD / STORE give 0x7a0 / 0x7a4 and 0x7a8 / 0x7ac.
#     Ipa             codegen INTERP's saturate (50) and index register (17:10), where NAK writes false and RZ: possible fields.
#     Tld, Tmml, Txd  bound forms: codegen TEX's opcode, form selector and index position (45, 41, 41; 13 bits as NAK's other bound forms).
#     Bar             codegen BAR: the sub-operation in 39:35, the id 17:10 and count 30:23 as registers or immediates (47, 46; an immediate
#                     count's bits 8:0 at 31:23 and 11:9 at 34:32), the predicate 44:42 / 45. NAK's entry is kept.

def cg_row(cg_tables, table, condition, bits):
    found = [(p, b, r, f) for p, b, r, f in cg_tables[table] if '; '.join(p) == condition and b == bits]
    assert len(found) == 1, (table, condition, bits, len(found))
    return found[0][3]


def cg_hex(text):
    m = re.search(r'0x([0-9a-f]+)', text)
    assert m, text
    return int(m.group(1), 16)


def one_entry(entries, name, condition):
    found = [e for e in entries if e.name == name and e.condition == condition]
    assert len(found) == 1, (name, condition, len(found))
    return found[0]


def possible(e, text, ranges):
    """Adds a field whose bits are allowed and whose value is not checked; a NAK constant row under it is no longer checked."""
    cover = 0
    for lo, w in ranges:
        cover |= ((1 << w) - 1) << lo
    for f in e.fields:
        if f['kind'] == 'fixed' and any((cover >> lo) & ((1 << w) - 1) for lo, w in f['ranges']):
            f['kind'] = 'value'
    e.fields.append(dict(text=text, ranges=ranges, kind='value', value=0, definite=False, sm=e.sm, ugpr_wide=False))


def clone(e, name=None):
    c = Entry()
    c.__dict__.update(e.__dict__)
    c.fields = [dict(f) for f in e.fields]
    if name:
        c.name = name
    return c


def rewrite_rows(tables, name, rewrite):
    """Rewrites a NAK table before its entries are built: rewrite(rows) returns the new list."""
    tables[name] = rewrite(tables[name])


def enum_text(label, pairs):
    return '%s: %s' % (label, ', '.join('%s = %d' % (n, v) for n, v in pairs))


def fixup_sm20_tables(tables, cg_tables):
    # CCtl: the opcode by memory space, after the rows of the same chain (so both arms are this chain's).
    glob = cg_hex(cg_row(cg_tables, 'CCTL', 'if src0.getFile() == FILE_MEMORY_GLOBAL', '63:32')) >> 26
    shared = cg_hex(cg_row(cg_tables, 'CCTL', 'otherwise', '63:32')) >> 26

    def cctl(rows):
        out = [r for r in rows if r[3] != '**opcode op**']
        assert len(out) == len(rows) - 1
        at = max(i for i, r in enumerate(out) if r[0] == ['otherwise']) + 1
        out[at:at] = [(['if matches!(mem_space, Global(_))'], '63:58', [(58, 6)], '**opcode 0x%x**' % glob),
                      (['otherwise'], '63:58', [(58, 6)], '**opcode 0x%x**' % shared)]
        return out
    rewrite_rows(tables, 'CCtl', cctl)

    def surface(rows):
        out = []
        for path, bits, ranges, field in rows:
            if path == ['always'] and field in ('cb.offset >> 2', 'idx', 'true'):
                path = ['format is c[] constant']
            out.append((path, bits, ranges, field))
        return out
    rewrite_rows(tables, 'SuLdGa', surface)
    rewrite_rows(tables, 'SuStGa', surface)


def supplement_sm20(entries, cg_tables):
    a64 = 'codegen: 64-bit address (%s)' % cg_row(cg_tables, 'ATOM', 'if getIndirect(0, 0); if getIndirect(0, 0)->reg.size == 8', '58')
    for e in entries:
        if e.name == 'Atom':
            possible(e, a64, [(58, 1)])
        if e.name == 'CCtl':
            possible(e, 'codegen: 64-bit address (%s)' % cg_row(cg_tables, 'CCTL', 'if uses64bitAddress(i)', '58'), [(58, 1)])
    ipa = one_entry(entries, 'Ipa', 'always')
    possible(ipa, 'codegen INTERP saturate (%s)' % cg_row(cg_tables, 'INTERP', 'if encSize == 8; if saturate', '5'), [(5, 1)])
    possible(ipa, 'codegen INTERP index: %s' % cg_row(cg_tables, 'INTERP', 'if encSize == 8', '20+'), [(20, 6)])

    out = list(entries)
    # The SM 2.x lock forms.
    lock = clone(one_entry(entries, 'LdSharedLock', 'always'))
    lock.opcodes = [cg_hex(cg_row(cg_tables, 'LOAD', 'src0.getFile() is FILE_MEMORY_SHARED; if subOp == LOAD_LOCKED; otherwise', '-')) >> 26]
    lock.sm = (0, 30)
    pred = cg_row(cg_tables, 'LOAD', 'if p >= 0; otherwise', '32 + 18')
    lock.fields = [f for f in lock.fields if not f['text'].startswith('locked:')]
    lock.fields.append(dict(text='locked: predicate dst (codegen: %s)' % pred, ranges=[(32 + 18, 3)], kind='value', value=0, definite=True,
                            sm=lock.sm, ugpr_wide=False))
    unlock = clone(one_entry(entries, 'StSCheckUnlock', 'always'))
    unlock.opcodes = [cg_hex(cg_row(cg_tables, 'STORE', 'src0.getFile() is FILE_MEMORY_SHARED; if subOp == STORE_UNLOCKED; otherwise', '-')) >> 26]
    unlock.sm = (0, 30)
    unlock.fields = [f for f in unlock.fields if not f['text'].startswith('locked:')]
    for f in lock.fields + unlock.fields:
        f['sm'] = (0, 30)
    out += [lock, unlock]

    # BAR (codegen).
    bar = clone(one_entry(entries, 'Bar', 'always'))
    names = [('Sync', 'subOp is default'), ('RedPopc', 'subOp is BAR_RED_POPC'), ('RedAnd', 'subOp is BAR_RED_AND'),
             ('RedOr', 'subOp is BAR_RED_OR'), ('Arrive', 'subOp is BAR_ARRIVE')]
    pairs = [(n, (cg_hex(cg_row(cg_tables, 'BAR', c, '31:0')) >> 5) & 0xf) for n, c in names]
    assert all(cg_hex(cg_row(cg_tables, 'BAR', c, '31:0')) & 0x1f == 4 for n, c in names)   # unit Move
    bar.fields = [f for f in bar.fields if f['ranges'] not in ([(5, 2)], [(7, 2)])]
    for f in bar.fields:
        f['kind'] = 'value'
    bar.fields.append(dict(text=enum_text('codegen BAR subOp', pairs), ranges=[(5, 4)], kind='value', value=0, definite=True, sm=bar.sm,
                           ugpr_wide=False))
    rdef = cg_row(cg_tables, 'BAR', 'if rDef', '14+')
    bar.fields.append(dict(text='codegen BAR result: GPR (%s)' % rdef, ranges=[(14, 6)], kind='value', value=0, definite=False, sm=bar.sm,
                           ugpr_wide=False))
    high = cg_row(cg_tables, 'BAR', 'otherwise', '-')
    assert high.endswith('>> 6'), high
    bar.fields.append(dict(text='codegen BAR count bits 11:6 (%s)' % high, ranges=[(32, 6)], kind='value', value=0, definite=False, sm=bar.sm,
                           ugpr_wide=False))
    out.append(bar)
    return out


def fixup_sm32_tables(tables, cg_tables):
    def local_shared(table):
        local = cg_hex(cg_row(cg_tables, table, 'src0.getFile() is FILE_MEMORY_LOCAL', '63:32')) >> 20
        shared = cg_hex(cg_row(cg_tables, table, 'src0.getFile() is FILE_MEMORY_SHARED; otherwise', '63:32')) >> 20

        def fix(rows):
            out = []
            for path, bits, ranges, field in rows:
                if field == '**opcode opc**':
                    field = '**opcode if local { 0x%x } else { 0x%x }**' % (local, shared)
                out.append((path, bits, ranges, field))
            return out
        return fix
    rewrite_rows(tables, 'Ld', local_shared('LOAD'))
    rewrite_rows(tables, 'St', local_shared('STORE'))


def supplement_sm32(entries, cg_tables):
    ipa = one_entry(entries, 'Ipa', 'always')
    possible(ipa, 'codegen INTERP saturate (%s)' % cg_row(cg_tables, 'INTERP', 'if saturate', '50'), [(50, 1)])
    possible(ipa, 'codegen INTERP index: %s' % cg_row(cg_tables, 'INTERP', 'always', '10+'), [(10, 8)])
    # The bound TLD, TMML and TXD forms.
    for name, op in (('Tld', 'OP_TXF'), ('Tmml', 'OP_TXLQ'), ('Txd', 'OP_TXD')):
        e = one_entry(entries, name, 'tex is Bound(idx)')
        condition = 'otherwise; op is ' + op
        e.opcodes = [cg_hex(cg_row(cg_tables, 'TEX', condition, '63:32')) >> 20]
        e.fixed_bits = [(0, 2, cg_hex(cg_row(cg_tables, 'TEX', condition, '31:0')) & 3)]
        bits = [b for p, b, r, f in cg_tables['TEX'] if '; '.join(p) == condition and f == 'tex.r']
        assert len(bits) == 1 and bits[0].endswith('+'), (name, bits)
        idx = [f for f in e.fields if f['text'] == 'idx']
        assert len(idx) == 1 and idx[0]['ranges'][0][1] == 13
        idx[0]['ranges'] = [(int(bits[0][:-1]), 13)]
        idx[0]['text'] = 'idx (codegen TEX: from bit %s)' % bits[0]
    # BAR (codegen).
    out = list(entries)
    bar = clone(one_entry(entries, 'Bar', 'always'))
    names = [('Arrive', 'subOp is BAR_ARRIVE', '35'), ('RedPopc', 'subOp is BAR_RED_POPC', '36'), ('RedAnd', 'subOp is BAR_RED_AND', '36, 38'),
             ('RedOr', 'subOp is BAR_RED_OR', '36, 39')]
    pairs = [('Sync', 0)]
    for n, c, b in names:
        mask = 0
        for bit in b.split(','):
            mask |= 1 << (int(bit) - 35)
        word = cg_hex(cg_row(cg_tables, 'BAR', c, b))
        assert word << 32 == mask << 35, (n, word, mask)
        pairs.append((n, mask))
    bar.fields = [f for f in bar.fields if f['ranges'] not in ([(35, 3)], [(38, 2)])]
    for f in bar.fields:
        f['kind'] = 'value'
    bar.fields.append(dict(text=enum_text('codegen BAR subOp', pairs), ranges=[(35, 5)], kind='value', value=0, definite=True, sm=bar.sm,
                           ugpr_wide=False))
    for bit, cond in ((47, 'otherwise'), (46, 'otherwise')):
        assert cg_row(cg_tables, 'BAR', cond, str(bit)).startswith('set')
        bar.fields.append(dict(text='codegen BAR immediate flag (%d)' % bit, ranges=[(bit, 1)], kind='value', value=0, definite=False,
                               sm=bar.sm, ugpr_wide=False))
    low = cg_row(cg_tables, 'BAR', 'otherwise', '23+')
    bar.fields.append(dict(text='codegen BAR count bits 8:0 (%s at 23)' % low, ranges=[(23, 9)], kind='value', value=0, definite=False,
                           sm=bar.sm, ugpr_wide=False))
    high = cg_row(cg_tables, 'BAR', 'otherwise', '-')
    assert high.endswith('>> 9'), high
    bar.fields.append(dict(text='codegen BAR count bits 11:9 (%s)' % high, ranges=[(32, 3)], kind='value', value=0, definite=False, sm=bar.sm,
                           ugpr_wide=False))
    out.append(bar)
    return out


if __name__ == '__main__':
    doc70 = 'ShaderIsa.Sm70Volta.md'
    order, tables, entries = build(doc70, '## NAK encodings (SM70 to SM120)', '### Helper field encodings', '## Codegen encodings (GV100 emitter)')
    entries = supplement_sm70(entries, doc70)
    finish_entries(entries)
    print('NvIsaSm70DecodeRows.inc: %d entries, %d fields' % emit(doc70, entries, 'NvIsaSm70DecodeRows.inc'))
    doc50 = 'ShaderIsa.Sm50Maxwell.md'
    order, tables, entries = build(doc50, '## NAK encodings (SM50 to SM62)', '### Helper field encodings', '## Codegen encodings (GM107 emitter)')
    entries = supplement_sm50(entries, doc50)
    finish_entries(entries)
    print('NvIsaSm50DecodeRows.inc: %d entries, %d fields' % emit(doc50, entries, 'NvIsaSm50DecodeRows.inc'))
    doc32 = 'ShaderIsa.Sm32Kepler.md'
    cg_order, cg32 = read_tables(doc32, '## Codegen encodings (GK110 emitter)', None, lenient=True)
    order, tables, entries = build(doc32, '## NAK encodings (SM32 to SM37)', '### Helper field encodings', '## Codegen encodings (GK110 emitter)',
                                   old=True, fixup=lambda t: fixup_sm32_tables(t, cg32))
    entries = supplement_sm32(entries, cg32)
    finish_entries(entries)
    print('NvIsaSm32DecodeRows.inc: %d entries, %d fields' % emit(doc32, entries, 'NvIsaSm32DecodeRows.inc'))
    doc20 = 'ShaderIsa.Sm20Fermi.md'
    cg_order, cg20 = read_tables(doc20, '## Codegen encodings (NVC0 emitter, SM20 and SM30)', None, lenient=True)
    order, tables, entries = build(doc20, '## NAK encodings (SM20, also used for SM30)', '### Helper field encodings',
                                   '## Codegen encodings (NVC0 emitter, SM20 and SM30)', old=True, fixup=lambda t: fixup_sm20_tables(t, cg20))
    entries = supplement_sm20(entries, cg20)
    finish_entries(entries)
    print('NvIsaSm20DecodeRows.inc: %d entries, %d fields' % emit(doc20, entries, 'NvIsaSm20DecodeRows.inc'))
