#!/usr/bin/env python3
# TheoryCraftOS - a minimal UEFI x86_64 operating system.
# Copyright (C) 2026 Christopher Schaefer
#
# This program is free software: you can redistribute it and/or modify it under the terms of the GNU Affero General Public License as
# published by the Free Software Foundation, either version 3 of the License, or (at your option) any later version. See
# <https://www.gnu.org/licenses/>.
#
# Writes IntelXe2WorkaroundTables.hpp from docs/Hardware/Intel/Xe2Xe3.Workarounds.md (the register workarounds, tunings and
# whitelists of section 16), with the bit names resolved through docs/Hardware/Intel/Xe2Xe3.Registers.md. Run from anywhere:
#   python3 -I src/Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/generate_workarounds.py
#
# Every row of the seven tables before "User-space workarounds known to Mesa" becomes one rule: its identifier, the table it belongs
# to, its alternatives (each a list of conditions that must all hold) and its actions. The script stops with an error on any condition
# or action it cannot read, and on a bit name it cannot resolve, so the table can never lose an entry silently.
import os, re, sys

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.abspath(os.path.join(HERE, '..', '..', '..', '..', '..'))
SOURCE = os.path.join(REPO, 'docs/Hardware/Intel/Xe2Xe3.Workarounds.md')
REGISTERS = os.path.join(REPO, 'docs/Hardware/Intel/Xe2Xe3.Registers.md')
TARGET = os.path.join(HERE, 'IntelXe2WorkaroundTables.hpp')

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

TABLES = {
    'GT workarounds (plain MMIO, once per GT, re-applied after reset and resume)': 'GtWorkaround',
    'Engine workarounds (MMIO, per engine, re-applied after reset and resume)': 'EngineWorkaround',
    'Context workarounds (written into the default context image of the engine class)': 'ContextWorkaround',
    'GT tunings (recommended settings, plain MMIO)': 'GtTuning',
    'Engine tunings': 'EngineTuning',
    'Context tunings': 'ContextTuning',
    'Registers whitelisted for unprivileged batches': 'Whitelist',
    'Performance-counter trigger whitelist': 'OaWhitelist',
}
CLASSES = {'render': 'Render', 'compute': 'Compute', 'copy': 'Copy', 'video decode': 'Video', 'video enhance': 'VideoEnhance'}
OA_GROUPS = {'OAG': 'Oag', 'OAM': 'Oam', 'MERT OA': 'Mert'}
LATER = 0xFFFF


def fail(message):
    sys.exit('generate_workarounds.py: ' + message)


# --- the register companion: register name -> {field name: ('mask', m) | ('value', v)}

def eval_bits(text):
    """A field cell of the register companion as (kind, number): a mask for a bit or a bit range, a value for a named value."""
    text = text.strip()
    m = re.match(r'^bits (\d+):(\d+)$', text)
    if m:
        hi, lo = int(m.group(1)), int(m.group(2))
        return ('mask', ((1 << (hi - lo + 1)) - 1) << lo)
    m = re.match(r'^bit (\d+)$', text)
    if m:
        return ('mask', 1 << int(m.group(1)))
    m = re.match(r'^REG_BIT\((\d+)(?: - (\d+))?\)$', text)
    if m:
        return ('mask', 1 << (int(m.group(1)) - int(m.group(2) or 0)))
    m = re.match(r'^REG_GENMASK\((\d+)(?: - (\d+))?, (\d+)(?: - (\d+))?\)$', text)
    if m:
        hi = int(m.group(1)) - int(m.group(2) or 0)
        lo = int(m.group(3)) - int(m.group(4) or 0)
        return ('mask', ((1 << (hi - lo + 1)) - 1) << lo)
    m = re.match(r'^(0x[0-9A-Fa-f]+|\d+) in ([A-Za-z0-9_]+)$', text)
    if m:
        return ('in', (int(m.group(1), 0), m.group(2)))
    m = re.match(r'^value in ([A-Za-z0-9_]+)$', text)
    if m:
        return ('macro', m.group(1))
    return None


def read_registers():
    registers = {}
    for line in open(REGISTERS, encoding='utf-8'):
        m = re.match(r'^\| `([^`]+)` \| (.*?) \| (.*?) \| (.*) \|$', line.rstrip('\n'))
        if not m:
            continue
        name = re.sub(r'\(.*\)$', '', m.group(1))
        fields = registers.setdefault(name, {})
        for part in m.group(4).split('<br>'):
            f = re.match(r'^`([^`]+)` = (.*)$', part.strip())
            if not f:
                continue
            value = eval_bits(f.group(2))
            if value is not None:
                fields[re.sub(r'\(value\)$', '(value)', f.group(1))] = value
    # Resolve "v in FIELD" against the field's mask in the same register.
    for fields in registers.values():
        for key, (kind, data) in list(fields.items()):
            if kind == 'in':
                number, field = data
                if field not in fields or fields[field][0] != 'mask':
                    continue
                mask = fields[field][1]
                shift = (mask & -mask).bit_length() - 1
                fields[key] = ('value', ((number << shift) & mask, mask))
    return registers


def lookup(registers, register, name):
    """The definition of bit name `name` for `register`: its own row first, else the one definition every row agrees on."""
    own = registers.get(register, {})
    if name in own and own[name][0] in ('mask', 'value', 'macro'):
        return own[name]
    found = {repr(fields[name]): fields[name] for fields in registers.values()
             if name in fields and fields[name][0] in ('mask', 'value', 'macro')}
    if len(found) != 1:
        fail('bit name %s of %s: %d definitions in the register companion' % (name, register, len(found)))
    return next(iter(found.values()))


def field_mask(registers, register, name):
    d = lookup(registers, register, name)
    if d[0] != 'mask':
        fail('%s of %s is not a field' % (name, register))
    return d[1]


def place(mask, number):
    shift = (mask & -mask).bit_length() - 1
    if (number << shift) & ~mask:
        fail('value 0x%x does not fit the field mask 0x%x' % (number, mask))
    return number << shift


def value_bits(registers, register, text):
    """A value of a "replace field" action: NAME (a named value), NAME=0x7f (a number in a field), NAME(1) (a macro of a field)."""
    m = re.match(r'^([A-Za-z0-9_]+)=(0x[0-9A-Fa-f]+|\d+)$', text)
    if m:
        return place(field_mask(registers, register, m.group(1)), int(m.group(2), 0))
    m = re.match(r'^([A-Za-z0-9_]+)\((0x[0-9A-Fa-f]+|\d+)\)$', text)
    if m:
        d = lookup(registers, register, m.group(1) + '(value)')
        if d[0] != 'macro':
            fail('%s of %s is not a field macro' % (m.group(1), register))
        return place(field_mask(registers, register, d[1]), int(m.group(2), 0))
    d = lookup(registers, register, text)
    if d[0] == 'value':
        return d[1][0]
    if d[0] == 'mask':
        return d[1]
    fail('cannot read the value %s of %s' % (text, register))


# --- conditions

def version(text):
    m = re.match(r'^(\d+)\.(\d+)$', text)
    if not m:
        fail('bad version ' + text)
    return int(m.group(1)) * 100 + int(m.group(2))


def stepping(text):
    m = re.match(r'^([A-Z])(\d)$', text)
    if not m:
        fail('bad stepping ' + text)
    return (ord(m.group(1)) - ord('A')) * 4 + int(m.group(2))


def condition(clause):
    clause = clause.strip()
    m = re.match(r'^(graphics|media) IP (\d+\.\d+)(?: (to) (\d+\.\d+)| (and later))?$', clause)
    if m:
        first = version(m.group(2))
        last = version(m.group(4)) if m.group(3) else (LATER if m.group(5) else first)
        return ('GraphicsVersion' if m.group(1) == 'graphics' else 'MediaVersion', first, last)
    m = re.match(r'^device whose media IP is (\d+\.\d+)$', clause)
    if m:
        return ('DeviceMediaVersion', version(m.group(1)), version(m.group(1)))
    m = re.match(r'^(graphics|media) stepping ([A-Z]\d) UPTO ([A-Z]\d)$', clause)
    if m:
        return ('GraphicsStep' if m.group(1) == 'graphics' else 'MediaStep', stepping(m.group(2)), stepping(m.group(3)))
    m = re.match(r'^(render|compute|copy|video decode|video enhance) engines(?: \(applied once per matching engine\))?$', clause)
    if m:
        return ('EngineClass', 'EngineClass::' + CLASSES[m.group(1)], 0)
    fixed = {'FIRSTRC': 'FirstRenderOrCompute', 'enabled DSS groups are not contiguous': 'DiscontiguousDss',
             'device has flat CCS': 'FlatCcs', 'integrated devices only': 'Integrated',
             'engine class supports multi-queue': 'MultiQueueClass', 'device has MERT': 'Mert'}
    if clause in fixed:
        return (fixed[clause], 0, 0)
    fail('cannot read the condition "%s"' % clause)


def alternatives(cell):
    out = []
    for alt in cell.split('<br>or '):
        alt = re.sub(r'stepping ([A-Z]\d) up to, not including, ([A-Z]\d)', r'stepping \1 UPTO \2', alt)
        alt = alt.replace('programmed once, through the first render or compute engine', 'FIRSTRC')
        out.append([condition(c) for c in alt.split(', ')])
    return out


# --- actions

def register_info(text):
    """`NAME(arg)` ((base) + 0x3f1c, MCR, masked) -> (name, engine_relative, offset, flags)."""
    m = re.match(r'^`([A-Za-z0-9_]+)(?:\(([A-Za-z0-9_]+)\))?` \((.*)\)$', text.strip())
    if not m:
        fail('cannot read the register "%s"' % text)
    parts = [p.strip() for p in m.group(3).split(', ')]
    expr, flags = parts[0], parts[1:]
    for f in flags:
        if f not in ('MCR', 'masked'):
            fail('unknown register flag %s in %s' % (f, text))
    engine_relative = False
    if expr.startswith('(base) + '):
        engine_relative = True
        expr = expr[len('(base) + '):]
    terms = [t.strip() for t in expr.split('+')]
    if not all(re.match(r'^(0x[0-9A-Fa-f]+|\d+)$', t) for t in terms):
        fail('cannot read the offset of %s' % text)
    offset = sum(int(t, 0) for t in terms)
    return m.group(1), engine_relative, offset, ('MCR' in flags), ('masked' in flags)


def names(text):
    return [n.strip().strip('`') for n in text.split(', ')]


def action(registers, text):
    text = re.sub(r' \(offset is relative to the engine MMIO base\)$', '', text.strip())
    m = re.match(r'^whitelist the (OAG|OAM|MERT OA) MMIO-trigger registers$', text)
    if m:
        return {'kind': 'OaGroup', 'group': OA_GROUPS[m.group(1)]}
    m = re.match(r'^whitelist (`.*?` \(.*?\)) for user batches, (read-only|read-write)(?: \(default\))?$', text)
    if m:
        name, rel, offset, mcr, masked = register_info(m.group(1))
        return {'kind': 'Whitelist', 'register': name, 'engine_relative': rel, 'offset': offset, 'mcr': mcr, 'masked': masked,
                'access': 'ReadOnly' if m.group(2) == 'read-only' else 'ReadWrite'}
    m = re.match(r'^(set|clear) (.*?) in (`.*?` \(.*?\))$', text)
    if m:
        name, rel, offset, mcr, masked = register_info(m.group(3))
        bits = 0
        for n in names(m.group(2)):
            bits |= value_bits(registers, name, n)
        clear, set_ = (bits, bits) if m.group(1) == 'set' else (bits, 0)
        return {'kind': 'Modify', 'register': name, 'engine_relative': rel, 'offset': offset, 'mcr': mcr, 'masked': masked,
                'clear': clear, 'set': set_}
    m = re.match(r'^in (`.*?` \(.*?\)) replace field (.*?) with (.*)$', text)
    if m:
        name, rel, offset, mcr, masked = register_info(m.group(1))
        fields, values = names(m.group(2)), names(m.group(3))
        if len(fields) != len(values):
            fail('field and value counts differ in "%s"' % text)
        clear = set_ = 0
        for f, v in zip(fields, values):
            mask = field_mask(registers, name, f)
            bits = value_bits(registers, name, v)
            if bits & ~mask:
                fail('value %s does not lie in field %s of %s' % (v, f, name))
            clear |= mask
            set_ |= bits
        return {'kind': 'Modify', 'register': name, 'engine_relative': rel, 'offset': offset, 'mcr': mcr, 'masked': masked,
                'clear': clear, 'set': set_}
    fail('cannot read the action "%s"' % text)


def parse(registers):
    rules = []
    table = None
    for line in open(SOURCE, encoding='utf-8'):
        line = line.rstrip('\n')
        if line.startswith('## '):
            title = line[3:].strip()
            if title.startswith('User-space workarounds'):
                break
            table = TABLES.get(title)
            if table is None:
                fail('unknown table "%s"' % title)
            continue
        if not table or not line.startswith('| ') or line.startswith('| Identifier') or line.startswith('|---'):
            continue
        cells = [c.strip() for c in line.strip('|').split(' | ')]
        if len(cells) != 3:
            fail('a row without three cells: ' + line)
        acts = [action(registers, a) for a in cells[2].split('<br>')]
        for a in acts:
            if a['kind'] == 'Modify' and a['masked'] and ((a['clear'] | a['set']) >> 16):
                fail('%s: masked register %s with bits above 15' % (cells[0], a['register']))
        rules.append({'name': cells[0], 'table': table, 'alternatives': alternatives(cells[1]), 'actions': acts})
    return rules


def emit(rules):
    conditions, alts, actions, out_rules = [], [], [], []
    for r in rules:
        first_alt = len(alts)
        for alt in r['alternatives']:
            alts.append((len(conditions), len(alt)))
            conditions.extend(alt)
        first_action = len(actions)
        actions.extend(r['actions'])
        out_rules.append((r['name'], r['table'], first_alt, len(r['alternatives']), first_action, len(r['actions'])))

    def cond_text(c):
        kind, a, b = c
        if kind == 'EngineClass':
            return '{Cond::EngineClass, static_cast<uint16_t>(%s), 0}' % a
        return '{Cond::%s, 0x%X, 0x%X}' % (kind, a, b)

    def action_text(a):
        if a['kind'] == 'OaGroup':
            return '{Act::OaGroup, 0, false, 0, 0, 0, WhitelistAccess::ReadWrite, OaTrigger::%s},' % a['group']
        flags = ' | '.join((['kSaveMasked'] if a['masked'] else []) + (['kSaveMcr'] if a['mcr'] else [])) or '0'
        if a['kind'] == 'Whitelist':
            return '{Act::Whitelist, %s, %s, 0x%X, 0, 0, WhitelistAccess::%s, OaTrigger::None},   // %s' % (
                flags, 'true' if a['engine_relative'] else 'false', a['offset'], a['access'], a['register'])
        return '{Act::Modify, %s, %s, 0x%X, 0x%X, 0x%X, WhitelistAccess::ReadWrite, OaTrigger::None},   // %s' % (
            flags, 'true' if a['engine_relative'] else 'false', a['offset'], a['clear'], a['set'], a['register'])

    out = [LICENSE, '',
           '// The register workarounds, tunings and whitelists of docs/Hardware/Intel/Xe2Xe3.Workarounds.md (Xe2Xe3.md section 16).',
           '// Generated by generate_workarounds.py beside this file, with the bit names resolved through Xe2Xe3.Registers.md: change the',
           '// documents and generate again; do not edit this file. Included only by IntelXe2Workarounds.cpp and the unit\'s tests.',
           '//',
           '// %d rules, %d alternatives, %d conditions, %d actions.' % (len(out_rules), len(alts), len(conditions), len(actions)),
           '#pragma once',
           '#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Workarounds.hpp"', '',
           'namespace hardware::intel_xe2::wa {', '',
           'inline constexpr Condition kConditions[] = {']
    out += ['    %s,' % cond_text(c) for c in conditions]
    out += ['};', '', 'inline constexpr Alternative kAlternatives[] = {']
    out += ['    {%d, %d},' % a for a in alts]
    out += ['};', '', 'inline constexpr Action kActions[] = {']
    out += ['    %s' % action_text(a) for a in actions]
    out += ['};', '', 'inline constexpr Rule kRules[] = {']
    out += ['    {"%s", Table::%s, %d, %d, %d, %d},' % r for r in out_rules]
    out += ['};', '', '}  // namespace hardware::intel_xe2::wa', '']
    with open(TARGET, 'w', encoding='utf-8') as handle:
        handle.write('\n'.join(out))
    print('generate_workarounds.py: wrote %s (%d rules, %d actions)' % (os.path.relpath(TARGET, REPO), len(out_rules), len(actions)))


def main():
    emit(parse(read_registers()))


if __name__ == '__main__':
    main()
