#!/usr/bin/env python3
# Writes Nv50CtxprogBlocks.hpp from the structured listing of docs/Hardware/Nvidia/NV50Tesla.Context.md, and the ctxprog control words
# and flag numbers from the encoding table of docs/Hardware/Nvidia/NV50Tesla.md section 8.1. Run from anywhere:
#   python3 -I src/Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/generate_ctxprog.py
# Every `### name` block of the listing becomes one C++ function `block_<name>(Nv50CtxBuilder& c)` that walks the block over the builder
# of Nv50Ctxprog.hpp, which emits the program (program mode) or the initial image words (values mode). The layout language is the one
# the companion describes under "Listing"; this script translates it statement by statement and refuses anything it does not know, so
# the header cannot silently drift from the document. Do not edit the header: change the document and generate again.
#
# Names the translation maps (everything else that a `let` or `for` introduces is a local of the block's function):
#   chip, units, NVA3F, NVAAF      -> c.chip, c.units, c.nva3f, c.nvaaf (the generator's inputs)
#   ram_type != GDDR5              -> !c.gddr5 (the memory type of 5.5, an input as well)
#   pos, base_pos                  -> c.pos (the image position in words), c.base_pos (the start of transfer area 1, used by generate)
#   offset, size in xfer1 / xfer2  -> c.area_offset, c.area_size: the current transfer area. Its size is the longest strand in units
#                                     of 8 words, which the builder keeps up to date on every X (the companion: "The area size is
#                                     8 * max_strand_length words"); `strand s` moves to area_offset + s.
import os
import re

here = os.path.dirname(os.path.abspath(__file__))
repo = os.path.abspath(os.path.join(here, '..', '..', '..', '..', '..'))
doc_dir = os.path.join(repo, 'docs', 'Hardware', 'Nvidia')
listing = open(os.path.join(doc_dir, 'NV50Tesla.Context.md'), encoding='utf-8').read().splitlines()
main = open(os.path.join(doc_dir, 'NV50Tesla.md'), encoding='utf-8').read().splitlines()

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


def fail(message):
    raise SystemExit('generate_ctxprog.py: ' + message)


# ---- Section 8.1 of the main document: control words and flags.
def section_81():
    start = None
    for i, line in enumerate(main):
        if line.strip() == '### 8.1 Ctxprog encoding':
            start = i
            break
    if start is None:
        fail('section 8.1 not found')
    out = []
    for line in main[start + 1:]:
        if line.startswith('### '):
            break
        out.append(line)
    return out


OUT_WORDS = {}
FLAGS = {}
for line in section_81():
    m = re.match(r'^\| (0x0060000[0-9a-f]) \| ([A-Z_0-9]+)', line)
    if m:
        OUT_WORDS[m.group(2)] = int(m.group(1), 16)
        continue
    m = re.match(r'^\| (0x[0-9a-f]{8}) / (0x[0-9a-f]{8}) \| ([A-Z_0-9]+) / ([A-Z_0-9]+) \|', line)
    if m:
        OUT_WORDS[m.group(3)] = int(m.group(1), 16)
        OUT_WORDS[m.group(4)] = int(m.group(2), 16)
        continue
    m = re.search(r'(0x[0-9a-f]{8}) / (0x[0-9a-f]{8}) \((DISABLE1) / (DISABLE2)\)', line)
    if m:
        OUT_WORDS[m.group(3)] = int(m.group(1), 16)
        OUT_WORDS[m.group(4)] = int(m.group(2), 16)
    m = re.match(r'^\| (0x[0-9a-f]{2}) \| ([A-Z_0-9]+)', line)
    if m:
        FLAGS[m.group(2)] = int(m.group(1), 16)
    m = re.match(r'^\| (0x[0-9a-f]{2})-0x[0-9a-f]{2} \| ([A-Z_0-9]+),', line)
    if m:
        FLAGS[m.group(2)] = int(m.group(1), 16)

for needed in ('NEWCTX', 'NEXT_TO_SWAP', 'SET_CONTEXT_POINTER', 'SET_XFER_POINTER', 'ENABLE', 'END', 'NEXT_TO_CURRENT', 'XFER_1',
               'XFER_2', 'SEEK_1', 'SEEK_2', 'DISABLE1', 'DISABLE2'):
    if needed not in OUT_WORDS:
        fail('control word %s not found in section 8.1' % needed)

# The bit value of each named flag state, from the meanings in the flag table of 8.1 ("A state is the flag's bit value"): STATUS reads 1
# when PGRAPH is idle, so BUSY is 0; NEWCTX reads 1 when the bind is done, so BUSY is 0; XFER reads 1 while a transfer is busy;
# SWAP_DIRECTION is 0 for load and 1 for save; STATE (PM0) is 0 stopped, 1 running; XFER_SWITCH is 1 while transfers are enabled; the
# request flags read 1 while their request is pending; the UNK flags are plain set (1) / clear (0); ALWAYS is always 1.
STATES = {
    ('STATUS', 'BUSY'): 0, ('NEWCTX', 'BUSY'): 0, ('XFER', 'BUSY'): 1,
    ('SWAP_DIRECTION', 'LOAD'): 0, ('SWAP_DIRECTION', 'SAVE'): 1,
    ('STATE', 'STOPPED'): 0, ('STATE', 'RUNNING'): 1,
    ('XFER_SWITCH', 'DISABLE'): 0, ('XFER_SWITCH', 'ENABLE'): 1,
    ('AUTO_SAVE', 'PENDING'): 1, ('AUTO_LOAD', 'PENDING'): 1, ('USER_SAVE', 'PENDING'): 1, ('USER_LOAD', 'PENDING'): 1,
    ('USER_SAVE', 'NOT_PENDING'): 0, ('USER_LOAD', 'NOT_PENDING'): 0, ('INTR', 'PENDING'): 1,
    ('ALWAYS', 'TRUE'): 1,
}
for unk in ('UNK01', 'UNK03', 'UNK0B', 'UNK1D', 'UNK20'):
    STATES[(unk, 'SET')] = 1
    STATES[(unk, 'CLEAR')] = 0


def flag_state(flag, state):
    if flag not in FLAGS:
        fail('flag %s is not in the flag table of 8.1' % flag)
    if (flag, state) not in STATES:
        fail('state %s of flag %s has no bit value' % (state, flag))
    return FLAGS[flag], STATES[(flag, state)]


# ---- The listing.
blocks = {}
order = []
i = 0
while i < len(listing):
    m = re.match(r'^### ([a-z0-9_]+)$', listing[i])
    if m:
        name = m.group(1)
        j = i + 1
        while j < len(listing) and listing[j].strip() != '```':
            j += 1
        k = j + 1
        body = []
        while k < len(listing) and listing[k].strip() != '```':
            body.append(listing[k])
            k += 1
        if k >= len(listing):
            fail('block %s is not closed' % name)
        blocks[name] = body
        order.append(name)
        i = k + 1
        continue
    i += 1

if 'generate' not in blocks:
    fail('no generate block')

GLOBAL_NAMES = {'chip': 'c.chip', 'units': 'c.units', 'NVA3F': 'c.nva3f', 'NVAAF': 'c.nvaaf', 'pos': 'c.pos', 'base_pos': 'c.base_pos'}
KEYWORDS = {'not', 'and', 'or'}


class Block:
    def __init__(self, name, lines):
        self.name = name
        self.area = any(re.match(r'^\s*let size = 0\s*$', l) for l in lines)
        self.locals = []
        self.lines = []
        for raw in lines:
            text = raw.rstrip()
            if not text.strip():
                continue
            indent = len(text) - len(text.lstrip(' '))
            if indent % 2:
                fail('%s: odd indentation: %r' % (name, raw))
            code, comment = text.strip(), ''
            if ';' in code:
                at = code.index(';')
                code, comment = code[:at].strip(), code[at + 1:].strip()
            self.lines.append((indent // 2, code, comment))

    def name_of(self, ident):
        if self.area and ident == 'offset':
            return 'c.area_offset'
        if self.area and ident == 'size':
            return 'c.area_size'
        if ident in GLOBAL_NAMES:
            return GLOBAL_NAMES[ident]
        if ident not in self.locals:
            self.locals.append(ident)
        return ident

    def expr(self, text):
        text = text.strip()
        text = re.sub(r'ram_type\s*!=\s*GDDR5', ' !c.gddr5 ', text)
        text = re.sub(r'ram_type\s*==\s*GDDR5', ' c.gddr5 ', text)
        if re.search(r'MMIO\[|ram_type|GDDR5', text):
            fail('%s: cannot translate %r' % (self.name, text))

        def word(m):
            w = m.group(0)
            if w == 'not':
                return '!'
            if w == 'and':
                return '&&'
            if w == 'or':
                return '||'
            if w.startswith('c.'):
                return w
            return self.name_of(w)
        out = re.sub(r'c\.[a-z_]+|(?<![0-9a-fA-Fx])[A-Za-z_][A-Za-z_0-9]*', word, text)
        if not re.fullmatch(r"[A-Za-z_0-9.\s()+\-*/&|!<>=~?:^%]*", out):
            fail('%s: unexpected characters in %r' % (self.name, text))
        return re.sub(r'\s+', ' ', out).strip()

    def cond(self, text):
        return self.expr(text)


label_names = []


def label_id(name):
    if name not in label_names:
        label_names.append(name)
    return 'k' + ''.join(p.capitalize() for p in name.split('_'))


def translate(block):
    out = []
    lines = block.lines
    pos = 0

    def emit(depth, text):
        out.append('  ' * (depth + 1) + text)

    def statement(depth, code, comment):
        tail = ('  // ' + comment) if comment else ''
        m = re.fullmatch(r'X (.+?) x (.+)', code)
        if m:
            emit(depth, 'c.xfer(%s, %s);%s' % (block.expr(m.group(1)), block.expr(m.group(2)), tail))
            return
        m = re.fullmatch(r'D (.+?) x (.+)', code)
        if m:
            emit(depth, 'c.ddata(%s, %s);%s' % (block.expr(m.group(1)), block.expr(m.group(2)), tail))
            return
        m = re.fullmatch(r'DEF (.+?) = (.+)', code)
        if m:
            emit(depth, 'c.def(%s, %s);%s' % (block.expr(m.group(1)), block.expr(m.group(2)), tail))
            return
        m = re.fullmatch(r'MMIO (.+) \+(\S+)', code)
        if m:
            emit(depth, 'c.mmio(%s, %s);%s' % (block.expr(m.group(1)), block.expr(m.group(2)), tail))
            return
        m = re.fullmatch(r'strand (.+)', code)
        if m:
            emit(depth, 'c.strand(%s);%s' % (block.expr(m.group(1)), tail))
            return
        m = re.fullmatch(r'call ([a-z0-9_]+)', code)
        if m:
            if m.group(1) not in blocks:
                fail('%s calls unknown block %s' % (block.name, m.group(1)))
            emit(depth, 'block_%s(c);%s' % (m.group(1), tail))
            return
        if code == 'units = MMIO[0x001540]':
            emit(depth, '// units = 0x1540, the generator input c.units')
            return
        m = re.fullmatch(r'let pos \+= (.+)', code)
        if m:
            emit(depth, 'c.pos += %s;%s' % (block.expr(m.group(1)), tail))
            return
        m = re.fullmatch(r'let (.+)', code)
        if m:
            for item in m.group(1).split(','):
                item = item.strip()
                mm = re.fullmatch(r'([a-z_][a-z_0-9]*)(?: = (.+))?', item)
                if not mm:
                    fail('%s: bad let %r' % (block.name, code))
                target = block.name_of(mm.group(1))
                if mm.group(2) is not None:
                    if target == 'c.area_offset':
                        emit(depth, 'c.begin_area(%s);%s' % (block.expr(mm.group(2)), tail))
                    else:
                        emit(depth, '%s = %s;%s' % (target, block.expr(mm.group(2)), tail))
            return
        m = re.fullmatch(r'PROG (.+)', code)
        if m:
            prog(depth, m.group(1), tail)
            return
        fail('%s: unknown statement %r' % (block.name, code))

    def prog(depth, text, tail):
        m = re.fullmatch(r'(set|wait) ([A-Z0-9_]+), ([A-Z_]+)', text)
        if m:
            flag, value = flag_state(m.group(2), m.group(3))
            emit(depth, 'c.prog_%s(0x%02x, %d);  // %s %s, %s%s' % (m.group(1), flag, value, m.group(1), m.group(2), m.group(3), tail))
            return
        m = re.fullmatch(r'bra ([A-Z0-9_]+), ([A-Z_]+), ([a-z0-9_]+)', text)
        if m:
            flag, value = flag_state(m.group(1), m.group(2))
            emit(depth, 'c.prog_bra(0x%02x, %d, %s);  // bra %s, %s, %s' % (flag, value, label_id(m.group(3)), m.group(1), m.group(2),
                                                                           m.group(3)))
            return
        m = re.fullmatch(r'name ([a-z0-9_]+)', text)
        if m:
            emit(depth, 'c.prog_label(%s);' % label_id(m.group(1)))
            return
        m = re.fullmatch(r'out ([A-Z0-9_]+)', text)
        if m:
            if m.group(1) not in OUT_WORDS:
                fail('control word %s is not in 8.1' % m.group(1))
            emit(depth, 'c.prog_out(0x%08x);  // %s' % (OUT_WORDS[m.group(1)], m.group(1)))
            return
        m = re.fullmatch(r'lsr (.+)', text)
        if m:
            emit(depth, 'c.prog_lsr(%s);' % block.expr(m.group(1)))
            return
        m = re.fullmatch(r'pos (.+)', text)
        if m:
            emit(depth, 'c.prog_pos(%s);' % block.expr(m.group(1)))
            return
        fail('%s: unknown PROG %r' % (block.name, text))

    def body(depth):
        nonlocal pos
        while pos < len(lines):
            level, code, comment = lines[pos]
            if level < depth:
                return
            if level > depth:
                fail('%s: unexpected indentation at %r' % (block.name, code))
            if code == '':
                emit(depth, '// ' + comment)
                pos += 1
                continue
            m = re.fullmatch(r'if (.+): skip', code)
            if m:
                emit(depth, 'if (%s) continue;' % block.cond(m.group(1)))
                pos += 1
                continue
            m = re.fullmatch(r'if (.+):', code)
            if m:
                emit(depth, 'if (%s) {' % block.cond(m.group(1)))
                pos += 1
                body(depth + 1)
                while pos < len(lines) and lines[pos][0] == depth:
                    m2 = re.fullmatch(r'elif (.+):', lines[pos][1])
                    if m2:
                        emit(depth, '} else if (%s) {' % block.cond(m2.group(1)))
                        pos += 1
                        body(depth + 1)
                        continue
                    if lines[pos][1] == 'else:':
                        emit(depth, '} else {')
                        pos += 1
                        body(depth + 1)
                    break
                emit(depth, '}')
                continue
            if code.startswith('elif ') or code == 'else:':
                fail('%s: %r without if' % (block.name, code))
            m = re.fullmatch(r'for ([a-z]) in (.+?) \.\. (.+)-1:', code)
            if m:
                var = block.name_of(m.group(1))
                emit(depth, 'for (%s = %s; %s < (%s); ++%s) {' % (var, block.expr(m.group(2)), var, block.expr(m.group(3)), var))
                pos += 1
                body(depth + 1)
                emit(depth, '}')
                continue
            if code.startswith('for '):
                fail('%s: loop form %r' % (block.name, code))
            m = re.fullmatch(r'select (.+):', code)
            if m:
                emit(depth, 'switch (%s) {' % block.expr(m.group(1)))
                pos += 1
                while pos < len(lines) and lines[pos][0] == depth + 1:
                    mc = re.fullmatch(r'case (0x[0-9a-f]+):', lines[pos][1])
                    if mc:
                        emit(depth + 1, 'case 0x%s:' % mc.group(1)[2:])
                    elif lines[pos][1] == 'default:':
                        emit(depth + 1, 'default:')
                    else:
                        fail('%s: bad case %r' % (block.name, lines[pos][1]))
                    pos += 1
                    if pos < len(lines) and lines[pos][0] == depth + 2:
                        emit(depth + 1, '{')
                        body(depth + 2)
                        emit(depth + 2, 'break;')
                        emit(depth + 1, '}')
                emit(depth, '}')
                continue
            statement(depth, code, comment)
            pos += 1

    body(0)
    if pos != len(lines):
        fail('%s: trailing lines from %r' % (block.name, lines[pos][1]))
    return out


translated = {}
for name in order:
    block = Block(name, blocks[name])
    translated[name] = (block, translate(block))

text = [LICENSE, '',
        '// Generated by generate_ctxprog.py from docs/Hardware/Nvidia/NV50Tesla.Context.md (the listing) and NV50Tesla.md 8.1 (control words',
        '// and flags). Do not edit: change the document and run the script again. Included by Nv50Ctxprog.cpp only.',
        '#pragma once',
        '#include <stdint.h>',
        '#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50Ctxprog.hpp"',
        '',
        'namespace hardware::nv_nv50::ctxgen {',
        '',
        '// Branch targets of the generate block.']
for n, name in enumerate(label_names):
    text.append('inline constexpr uint8_t %s = %d;  // %s' % (label_id(name), n, name))
text.append('inline constexpr uint8_t kLabelCount = %d;' % len(label_names))
text.append('static_assert(kLabelCount <= Nv50CtxBuilder::kMaxLabels);')
text.append('')
for name in order:
    text.append('inline void block_%s(Nv50CtxBuilder& c);' % name)
text.append('')
for name in order:
    block, body = translated[name]
    text.append('// ### %s' % name)
    text.append('inline void block_%s(Nv50CtxBuilder& c) {' % name)
    for local in block.locals:
        text.append('  [[maybe_unused]] uint32_t %s = 0;' % local)
    text.extend(body)
    text.append('}')
    text.append('')
text.append('}  // namespace hardware::nv_nv50::ctxgen')
text.append('')
with open(os.path.join(here, 'Nv50CtxprogBlocks.hpp'), 'w', encoding='utf-8') as f:
    f.write('\n'.join(text))
print('Nv50CtxprogBlocks.hpp: %d blocks, %d labels, %d control words, %d flags' % (len(order), len(label_names), len(OUT_WORDS),
                                                                                  len(FLAGS)))
