#!/usr/bin/env python3
# Writes EthosURegisters.hpp and EthosUCommands.hpp from the generated tables of the Ethos-U document's companions:
#   docs/Hardware/Arm/EthosU.Registers.md  (U65 and U85 register maps, PMU events)
#   docs/Hardware/Arm/EthosU.Commands.md   (Arm's command definitions of U65 and U85)
#   docs/Hardware/Arm/EthosU.U55.md        (U55 register map and command set)
# Run from anywhere:  python3 src/Hardware/NeuralProcessingUnit/Arm/EthosU/generate_registers.py
# The headers are not edited by hand: change the document and generate again.
import os
import re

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


def read(name):
    with open(os.path.join(DOCS, name)) as f:
        return f.read()


def section(text, start, end):
    """The lines between a heading that starts with `start` and the next heading that starts with `end`."""
    lines = text.splitlines()
    out, inside = [], False
    for line in lines:
        if line.startswith(start):
            inside = True
            continue
        if inside and end and line.startswith(end):
            break
        if inside:
            out.append(line)
    assert out, start
    return out


def pascal(name):
    parts = re.split(r'[_\s]+', name)
    return ''.join(p[:1].upper() + p[1:].lower() if not p.isdigit() else p for p in parts if p)


FIELD = re.compile(r'`(\w+)` \[(\d+)(?::(\d+))?\]')
REG = re.compile(r'^\| (0x[0-9a-f]{4})(?: \+ (\d+)\*n)? \| `(\w+)(?:\[0\.\.(\d+)\])?` \| (\w+) \| (\d+) \| (0x[0-9a-f]+) \| (.*) \|$')

# Pages whose fields a driver uses; the debug and TSU pages get offsets and reset values only (EthosU.md 5.4: a driver needs none of them).
FIELD_PAGES = {'BASE', 'BASE_POINTERS', 'PMU', 'PMU_COUNTERS', 'ID'}


def registers(lines):
    rows = []
    for line in lines:
        m = REG.match(line)
        if not m:
            continue
        offset = int(m.group(1), 16)
        stride = int(m.group(2)) if m.group(2) else 0
        name = m.group(3)
        count = int(m.group(4)) + 1 if m.group(4) else 1
        page, width, reset = m.group(5), int(m.group(6)), int(m.group(7), 16)
        fields = []
        for f in FIELD.finditer(m.group(8)):
            hi = int(f.group(2))
            lo = int(f.group(3)) if f.group(3) else hi
            fields.append((f.group(1), lo, hi - lo + 1))
        rows.append(dict(offset=offset, stride=stride, name=name, count=count, page=page, width=width, reset=reset, fields=fields))
    return rows


CMD = re.compile(r'^\| (0x[0-9a-f]{4}) \| `(\w+)` \| (.*) \|$')
CMD_FIELD = re.compile(r'`(\w+)` ([pd])\[(\d+)(?::(\d+))?\]')


def commands(lines):
    rows = []
    for line in lines:
        m = CMD.match(line)
        if not m:
            continue
        fields = []
        for f in CMD_FIELD.finditer(m.group(3)):
            hi = int(f.group(3))
            lo = int(f.group(4)) if f.group(4) else hi
            fields.append((f.group(1), f.group(2), lo, hi - lo + 1))
        rows.append(dict(code=int(m.group(1), 16), name=m.group(2), fields=fields))
    return rows


def events(lines):
    u65, u85 = [], []
    for line in lines:
        m = re.match(r'^\| (\d+) \(0x[0-9a-f]+\) \| (\S+) \| (\S+) \|$', line)
        if not m:
            continue
        number = int(m.group(1))
        if m.group(2) != '-':
            u65.append(number)
        if m.group(3) != '-':
            u85.append(number)
    return u65, u85


reg_md = read('EthosU.Registers.md')
cmd_md = read('EthosU.Commands.md')
u55_md = read('EthosU.U55.md')

DEVICES = [
    ('u55', 'Ethos-U55', registers(section(u55_md, '## 6.', '## 7.')), commands(section(u55_md, '## 7.', '## 8.'))),
    ('u65', 'Ethos-U65', registers(section(reg_md, '## 1.', '## 2.')), commands(section(cmd_md, '### Ethos-U65', '### Ethos-U85'))),
    ('u85', 'Ethos-U85', registers(section(reg_md, '## 2.', '## 3.')), commands(section(cmd_md, '### Ethos-U85', '<!-- END'))),
]
EVENTS65, EVENTS85 = events(section(reg_md, '## 4.', None))

# Sanity: the counts the documents state, so that a table that failed to parse is noticed here.
assert len(EVENTS65) == 74 and max(EVENTS65) == 433, (len(EVENTS65), max(EVENTS65))
assert len(EVENTS85) == 171 and max(EVENTS85) == 671, (len(EVENTS85), max(EVENTS85))
for tag, _, regs, cmds in DEVICES:
    assert len(regs) > 100 and len(cmds) > 80, (tag, len(regs), len(cmds))
    assert regs[0]['name'] == 'ID'

# ---------------------------------------------------------------------------------------------------------------------- registers
out = [LICENSE, '',
       '// The register maps of the Ethos-U55, U65 and U85 (docs/Hardware/Arm/EthosU.md section 5): every register of EthosU.Registers.md sections 1-2 and',
       '// EthosU.U55.md section 6, with its reset value, and the fields of the pages a driver uses (BASE, BASE_POINTERS, PMU, ID). Generated by',
       '// generate_registers.py beside this file, so that the tables and the code cannot drift: change the document and generate again; do not edit.',
       '//',
       '// Offsets are bytes from the start of the register block (the U85 PMU block lies at +0x1000, which the U85 offsets already include). An array',
       '// register NAME[n] is k<Name> + k<Name>Stride * n for n < k<Name>Count. A 64-bit register is two 32-bit words, low word first.',
       '#pragma once', '#include <stdint.h>', '#include "Hardware/Driver/RegisterSpace.hpp"', '',
       'namespace hardware::ethos_u::reg {', '', 'using Field = driver::RegisterField;', '',
       '// One register of a map: for dumps and for a device model that wants every register with its reset value.',
       'struct RegisterInfo {',
       '  uint32_t offset;',
       '  uint32_t reset;      // the reset value of the (low) word',
       '  uint16_t count;      // array length (1 for a plain register)',
       '  uint8_t width;       // 32 or 64',
       '  uint8_t stride;      // bytes between array entries',
       '  const char* name;',
       '};', '']
for tag, title, regs, _ in DEVICES:
    out.append('// ---------------------------------------------------------------- %s' % title)
    out.append('namespace %s {' % tag)
    for r in regs:
        pn = pascal(r['name'])
        out.append('inline constexpr uint32_t k%s = 0x%04X;' % (pn, r['offset']))
        if r['count'] > 1:
            out.append('inline constexpr uint32_t k%sStride = %d, k%sCount = %d;' % (pn, r['stride'], pn, r['count']))
        out.append('inline constexpr uint32_t k%sReset = 0x%08X;' % (pn, r['reset'] & 0xFFFFFFFF))
        if r['page'] in FIELD_PAGES:
            seen = set()
            for name, lo, bits in r['fields']:
                if lo >= 32:
                    continue   # the bits of the high word of a 64-bit register: read as the word at offset + 4
                if lo == 0 and bits == 32:
                    continue
                fn = pascal(name)
                if fn in seen:
                    continue
                seen.add(fn)
                out.append('inline constexpr Field k%s_%s{%d, %d};' % (pn, fn, lo, bits))
    out.append('inline constexpr RegisterInfo kRegisters[] = {')
    for r in regs:
        out.append('    {0x%04X, 0x%08X, %d, %d, %d, "%s"},' % (r['offset'], r['reset'] & 0xFFFFFFFF, r['count'], r['width'], r['stride'], r['name']))
    out.append('};')
    out.append('inline constexpr uint32_t kRegisterCount = %d;' % len(regs))
    out.append('static_assert(sizeof(kRegisters) / sizeof(kRegisters[0]) == kRegisterCount);')
    out.append('}  // namespace %s' % tag)
    out.append('')

# PMU events.
def bitmap(numbers, limit):
    words = [0] * ((limit + 32) // 32)
    for n in numbers:
        words[n // 32] |= 1 << (n % 32)
    return words

for tag, numbers in (('U65', EVENTS65), ('U85', EVENTS85)):
    words = bitmap(numbers, max(numbers))
    out.append('// The PMU event numbers the %s defines (EthosU.Registers.md section 4%s): bit n of word n / 32.' %
               (tag, '; the U55 has the same list, EthosU.U55.md section 8' if tag == 'U65' else ''))
    out.append('inline constexpr uint32_t k%sEventLast = %d;' % (tag, max(numbers)))
    out.append('inline constexpr uint32_t k%sEventCount = %d;' % (tag, len(numbers)))
    out.append('inline constexpr uint32_t k%sEvents[%d] = {' % (tag, len(words)))
    for i in range(0, len(words), 8):
        out.append('    ' + ', '.join('0x%08X' % w for w in words[i:i + 8]) + ',')
    out.append('};')
    out.append('')
out += ['}  // namespace hardware::ethos_u::reg', '']
with open(os.path.join(HERE, 'EthosURegisters.hpp'), 'w') as f:
    f.write('\n'.join(out))

# ---------------------------------------------------------------------------------------------------------------------- commands
codes = {}
for tag, _, _, cmds in DEVICES:
    for c in cmds:
        if c['name'] in codes:
            assert codes[c['name']] == c['code'], c['name']
        codes[c['name']] = c['code']

out = [LICENSE, '',
       '// The command-stream opcodes and fields of the Ethos-U55, U65 and U85 (docs/Hardware/Arm/EthosU.md section 10): Arm\'s command definitions of',
       '// EthosU.Commands.md and EthosU.U55.md section 7. Generated by generate_registers.py beside this file; do not edit.',
       '//',
       '// A command starts with a header word: opcode in bits 9:0, bits 13:10 zero, bits 15:14 control (0 = CMD0, 1 = CMD1), parameter in bits 31:16;',
       '// the codes below are the low half-word (CMD1 codes carry 0x4000). Field constants named _<Field> lie in the 16-bit parameter (word 0 bits',
       '// 31:16) when the table says p[...], in the 32-bit payload of a CMD1 when it says d[...]; the per-device tables give the masks of both.',
       '#pragma once', '#include <stdint.h>', '#include "Hardware/Driver/RegisterSpace.hpp"', '',
       'namespace hardware::ethos_u::cmd {', '', 'using Field = driver::RegisterField;', '',
       '// Every opcode by its name in any of the three devices (the same code may have two names: U65 NPU_SET_OPA_SCALE is U85 NPU_SET_IFM_SCALE).']
for name, code in sorted(codes.items(), key=lambda x: (x[1], x[0])):
    out.append('inline constexpr uint16_t k%s = 0x%04X;' % (pascal(name), code))
out += ['',
        '// One command a device accepts: the masks of the parameter and payload bits its fields use (the rest is reserved and must be 0).',
        'struct CommandInfo {',
        '  uint16_t code;',
        '  uint16_t param_mask;',
        '  uint32_t payload_mask;   // 0 for a CMD0',
        '  const char* name;',
        '};', '']
for tag, title, _, cmds in DEVICES:
    out.append('// ---------------------------------------------------------------- %s' % title)
    out.append('namespace %s {' % tag)
    for c in cmds:
        pn = pascal(c['name'])
        for name, where, lo, bits in c['fields']:
            if (where == 'p' and lo == 0 and bits == 16) or (where == 'd' and lo == 0 and bits == 32):
                continue
            out.append('inline constexpr Field k%s_%s{%d, %d};   // %s' % (pn, pascal(name), lo, bits, 'parameter' if where == 'p' else 'payload'))
    out.append('inline constexpr CommandInfo kCommands[] = {')
    for c in sorted(cmds, key=lambda c: c['code']):
        pm = dm = 0
        for name, where, lo, bits in c['fields']:
            mask = ((1 << bits) - 1) << lo
            if where == 'p':
                pm |= mask
            else:
                dm |= mask
        out.append('    {0x%04X, 0x%04X, 0x%08X, "%s"},' % (c['code'], pm, dm, c['name']))
    out.append('};')
    out.append('inline constexpr uint32_t kCommandCount = %d;' % len(cmds))
    out.append('static_assert(sizeof(kCommands) / sizeof(kCommands[0]) == kCommandCount);')
    out.append('}  // namespace %s' % tag)
    out.append('')
out += ['}  // namespace hardware::ethos_u::cmd', '']
with open(os.path.join(HERE, 'EthosUCommands.hpp'), 'w') as f:
    f.write('\n'.join(out))
print('EthosURegisters.hpp, EthosUCommands.hpp: %s' % ', '.join('%s %d registers %d commands' % (t, len(r), len(c)) for t, _, r, c in DEVICES))
