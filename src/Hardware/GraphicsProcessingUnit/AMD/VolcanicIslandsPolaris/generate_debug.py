#!/usr/bin/env python3
# Writes AmdPolarisDebugTables.hpp from docs/Hardware/AMD/VolcanicIslandsPolaris.Debug.md section 2.1 (the performance-counter
# blocks: counters, scope, select, SELECT1 and counter registers, event counts) and docs/Hardware/AMD/VolcanicIslandsPolaris.PerfCounters.md
# (which event values are named in GFX 8.0 and in GFX 8.1, as bitmaps).
# Run from anywhere:  python3 -I src/Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/generate_debug.py
# The output is not to be edited by hand: change the documents and generate again.
import os
import re

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.abspath(os.path.join(HERE, '..', '..', '..', '..', '..'))
DEBUG = os.path.join(REPO, 'docs', 'Hardware', 'AMD', 'VolcanicIslandsPolaris.Debug.md')
EVENTS = os.path.join(REPO, 'docs', 'Hardware', 'AMD', 'VolcanicIslandsPolaris.PerfCounters.md')
OUT = os.path.join(HERE, 'AmdPolarisDebugTables.hpp')

with open(os.path.join(HERE, 'generate_packets.py')) as f:
    LICENSE = re.search(r"LICENSE = '''(.*?)'''", f.read(), re.S).group(1)

HEX = re.compile(r'0x[0-9A-Fa-f]+')


def pascal(name):
    return ''.join(p[:1].upper() + p[1:].lower() for p in re.split(r'[^A-Za-z0-9]+', name) if p)


def parse_selects(cell, counters):
    """The select registers of counters 0..n-1 and the SELECT1 registers (byte offsets)."""
    main = cell.split('(')[0]
    m = re.match(r'\s*(0x[0-9A-Fa-f]+) \+ 4 n, n = 0\.\.(\d+)', main)
    if m:
        base, last = int(m.group(1), 16), int(m.group(2))
        selects = [base + 4 * n for n in range(last + 1)]
    else:
        selects = [int(x, 16) for x in HEX.findall(main)]
    select1 = []
    paren = re.search(r'\((.*)\)', cell)
    if paren and 'SELECT1' in paren.group(1):
        text = paren.group(1)
        r = re.search(r'(0x[0-9A-Fa-f]+) to (0x[0-9A-Fa-f]+)', text)
        if r:
            a, b = int(r.group(1), 16), int(r.group(2), 16)
            select1 = list(range(a, b + 4, 4))
        else:
            select1 = [int(x, 16) for x in HEX.findall(text)]
    return selects, select1


def parse_counter(cell, counters):
    """LO byte offsets of each counter: +8 apart unless the cell lists counter 1."""
    values = [int(x, 16) for x in HEX.findall(cell)]
    if not values:
        return []
    lo = [values[0] + 8 * n for n in range(counters)]
    m = re.search(r'counter 1: (0x[0-9A-Fa-f]+)', cell)
    if m:
        lo[1] = int(m.group(1), 16)
        # Counters after counter 1 continue from it (none of the blocks that list counter 1 has more than two counters).
        for n in range(2, counters):
            lo[n] = lo[1] + 8 * (n - 1)
    return lo


def parse_blocks():
    blocks = []
    with open(DEBUG) as f:
        text = f.read()
    section = text.split('### 2.1 Blocks', 1)[1].split('###', 1)[0]
    for line in section.splitlines():
        if not line.startswith('| ') or line.startswith('| Block') or line.startswith('|---'):
            continue
        cells = [c.strip() for c in line.strip().strip('|').split('|')]
        name = cells[0]
        if name.startswith('MC'):
            continue   # placeholders that always read 0 (not offered)
        counters = int(re.match(r'(\d+)', cells[1]).group(1))
        per = cells[2]
        selects, select1 = parse_selects(cells[3], counters)
        counter_lo = parse_counter(cells[4], counters)
        events = int(re.match(r'(\d+)', cells[5]).group(1))
        if name == 'SQ':
            counters = 8   # Mesa uses 8 (select registers exist for 16)
            selects = selects[:16]
            counter_lo = [counter_lo[0] + 8 * n for n in range(16)] if counter_lo else []
        if len(selects) < counters or len(counter_lo) < counters:
            raise SystemExit('%s: %d counters, %d selects, %d counters' % (name, counters, len(selects), len(counter_lo)))
        blocks.append({
            'name': name,
            'counters': counters,
            'per_se': 'SE' in per and 'one counter per SE' not in per,
            'instances': 'instance' in per,
            'shader_window': 'shader window' in per,
            'stage_filtered': 'stage' in per,
            'selects': selects[:16],
            'select1': select1,
            'counter_lo': counter_lo[:16],
            'events': events,
        })
    return blocks


def parse_events():
    """Per block: (named values in 8.0, named values in 8.1)."""
    out = {}
    current = None
    in_diff = False
    with open(EVENTS) as f:
        for line in f:
            m = re.match(r'^## \d+\. (\w+) \(', line)
            if m:
                current = m.group(1)
                out[current] = [set(), set(), set()]   # 8.0, added in 8.1, absent in 8.1
                in_diff = False
                continue
            if current is None:
                continue
            if line.startswith('GFX 8.1'):
                in_diff = True
                continue
            m = re.match(r'^\| (0x[0-9A-Fa-f]+) \| `(\w+)` \|(.*)$', line)
            if not m:
                continue
            value = int(m.group(1), 16)
            if not in_diff:
                out[current][0].add(value)
            else:
                difference = m.group(3)
                if 'only in 8.1' in difference:
                    out[current][1].add(value)
                elif 'not in 8.1' in difference:
                    out[current][2].add(value)
                elif 'renumbered' in difference:
                    out[current][1].add(value)
                else:
                    raise SystemExit('%s: unknown difference %r' % (current, difference))
    result = {}
    for name, (base, added, absent) in out.items():
        result[name] = (sorted(base), sorted((base | added) - absent))
    return result


def bitmap(values, words):
    bits = [0] * words
    for v in values:
        bits[v // 32] |= 1 << (v % 32)
    return bits


def main():
    blocks = parse_blocks()
    events = parse_events()
    lines = [LICENSE.rstrip('\n'), '',
             '// Generated by generate_debug.py from docs/Hardware/AMD/VolcanicIslandsPolaris.Debug.md (section 2.1) and',
             '// docs/Hardware/AMD/VolcanicIslandsPolaris.PerfCounters.md. Do not edit.',
             '#pragma once', '#include <stdint.h>', '',
             'namespace hardware::amd_polaris::tables {', '',
             'inline constexpr uint32_t kPerfEventWords = 16;   // bitmaps of 512 event values',
             '',
             '// One performance-counter block. Register offsets are byte offsets in the user-config space (dword index = offset / 4).',
             '// `events`: the Debug companion\'s event count (Mesa\'s limit). `named80` / `named81`: the values the GFX 8.0 and GFX 8.1',
             '// headers name (bit v of word v / 32); `has_named`: false for SX and GDS, which have no enumeration.',
             'struct PerfBlock {',
             '  const char* name;',
             '  uint8_t counters;',
             '  bool per_se, instances, shader_window, stage_filtered;',
             '  uint32_t select[16];',
             '  uint8_t select1_count;',
             '  uint32_t select1[4];',
             '  uint32_t counter_lo[16];',
             '  uint16_t events;',
             '  bool has_named;',
             '  uint32_t named80[kPerfEventWords];',
             '  uint32_t named81[kPerfEventWords];',
             '};', '']
    names = []
    lines.append('inline constexpr PerfBlock kPerfBlocks[] = {')
    for b in blocks:
        key = b['name']
        ev = events.get(key)
        if ev is None:
            ev = ([], [])
            has = False
        else:
            has = True
        for v in ev[0] + ev[1]:
            if v >= 512:
                raise SystemExit('%s: event 0x%X above the bitmap' % (key, v))
        if len(b['select1']) > 4:
            raise SystemExit('%s: too many SELECT1 registers' % key)

        def arr(values, n):
            values = list(values) + [0] * (n - len(values))
            return '{' + ', '.join('0x%X' % v for v in values) + '}'
        lines.append('    {"%s", %d, %s, %s, %s, %s,' % (key, b['counters'], str(b['per_se']).lower(), str(b['instances']).lower(),
                                                    str(b['shader_window']).lower(), str(b['stage_filtered']).lower()))
        lines.append('     %s,' % arr(b['selects'], 16))
        lines.append('     %d, %s,' % (len(b['select1']), arr(b['select1'], 4)))
        lines.append('     %s,' % arr(b['counter_lo'], 16))
        lines.append('     %d, %s,' % (b['events'], str(has).lower()))
        lines.append('     %s,' % arr(bitmap(ev[0], 16), 16))
        lines.append('     %s},' % arr(bitmap(ev[1], 16), 16))
        names.append(key)
    lines.append('};')
    lines.append('')
    lines.append('enum class PerfBlockId : uint8_t {')
    for i, n in enumerate(names):
        lines.append('  %s = %d,' % (pascal(n), i))
    lines.append('  Count = %d,' % len(names))
    lines.append('};')
    lines.append('')
    lines.append('}  // namespace hardware::amd_polaris::tables')
    lines.append('')
    with open(OUT, 'w') as f:
        f.write('\n'.join(lines))


if __name__ == '__main__':
    main()
