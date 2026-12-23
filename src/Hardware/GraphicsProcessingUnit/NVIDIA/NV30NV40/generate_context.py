#!/usr/bin/env python3
# Writes Nv30Context.generated.hpp from the context companions of docs/Hardware/Nvidia/NV30NV40.md: the Curie context programs and the
# default values of their images (NV30NV40.ContextNV40.md) and the Rankine context-image defaults (NV30NV40.ContextNV30.md), so that the
# driver's tables and the documents cannot drift. Run from anywhere:
#   python3 -I src/Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/generate_context.py
# Change the documents and generate again; never edit the generated header.
#
# Checks made while generating (a failure stops the script): every program word's decoded CTX register and count agree with the
# document's "Operation" column, the largest image pointer a linear walk of the program reaches equals the image size of the chip
# summary, the program length equals the summary's word count, and every default lies inside the image and inside its transfer.
import os
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.abspath(os.path.join(HERE, '..', '..', '..', '..', '..'))
DOCS = os.path.join(REPO, 'docs', 'Hardware', 'Nvidia')
OUT = os.path.join(HERE, 'Nv30Context.generated.hpp')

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
    sys.stderr.write('generate_context.py: ' + message + '\n')
    sys.exit(1)


def read(name):
    with open(os.path.join(DOCS, name), encoding='utf-8') as f:
        return f.read()


def cells(line):
    # An escaped pipe (`\|`) inside a cell is part of the cell.
    marker = '\x00'
    parts = line.replace('\\|', marker).strip().strip('|').split('|')
    return [c.strip().replace(marker, '|') for c in parts]


def chipsets_of(title):
    # "NV41, NV42" -> [0x41, 0x42]
    return [int(name[2:], 16) for name in re.findall(r'NV[0-9A-F]{2}', title)]


def sections(text, prefix):
    out = []
    parts = re.split(r'^### ', text, flags=re.M)
    for part in parts[1:]:
        title, _, body = part.partition('\n')
        if title.startswith(prefix):
            out.append((title[len(prefix):].strip(), body))
    return out


# ---- Curie (NV30NV40.ContextNV40.md) ----

def curie_summary(text):
    start = text.index('## Chip summary')
    end = text.index('## Context programs')
    sizes = {}
    for line in text[start:end].splitlines():
        m = re.match(r'\| NV([0-9A-F]{2}) \| (\d+) \(0x[0-9a-f]+\) \| (\d+) \|', line)
        if m:
            sizes[int(m.group(1), 16)] = (int(m.group(2)), int(m.group(3)))
    if len(sizes) != 16:
        fail('chip summary: %d rows, expected 16' % len(sizes))
    return sizes


def check_ctx_word(word, operation, index, title):
    op = (word >> 20) & 0xf
    if op != 1 or (word & 0xff000000) != 0:
        return
    reg = 0x400000 + (word & 0x3fff) * 4
    count = (word >> 14) & 0x3f
    m = re.match(r'CTX\s+reg 0x([0-9a-f]+) count (\d+)', operation)
    if not m:
        fail('%s word %d: CTX word without a CTX operation' % (title, index))
    if int(m.group(1), 16) != reg:
        fail('%s word %d: register 0x%x, the document says 0x%s' % (title, index, reg, m.group(1)))
    if count != 0 and int(m.group(2)) != count:
        fail('%s word %d: count %d, the document says %s' % (title, index, count, m.group(2)))


def walk_image_words(words):
    # Linear walk: SR, the pointer, and the largest pointer reached (CTX moves it by its count or SR, LOAD_MAGIC by SR, SET_CONTEXT_POINTER
    # loads it from SR).
    sr = 0
    pointer = 0
    top = 0
    for w in words:
        op = (w >> 20) & 0xf
        if (w & 0xff000000) == 0 and op == 1:
            count = (w >> 14) & 0x3f
            pointer += count if count else sr
        elif (w & 0xff000000) == 0 and op == 2:
            sr = w & 0xfffff
        elif w == 0x0060000a:
            pointer = sr
        elif (w & 0xfffff000) == 0x00800000:
            pointer += sr
        top = max(top, pointer)
    return top


def curie_programs(text, sizes):
    programs = []
    for title, body in sections(text, 'Program for '):
        words = []
        for line in body.splitlines():
            m = re.match(r'\| (\d+) \| `([0-9a-f]{8})` \| (.*) \|$', line)
            if not m:
                continue
            index = int(m.group(1))
            if index != len(words):
                fail('%s: word %d out of order' % (title, index))
            word = int(m.group(2), 16)
            check_ctx_word(word, m.group(3), index, title)
            words.append(word)
        chips = chipsets_of(title)
        if not words or not chips:
            fail('program %s: no words or no chipset' % title)
        image_words = walk_image_words(words)
        for chip in chips:
            size, count = sizes[chip]
            if count != len(words):
                fail('%s: %d words, the summary says %d for NV%02X' % (title, len(words), count, chip))
            if image_words * 4 != size:
                fail('%s: the program reaches byte 0x%x, the summary says 0x%x for NV%02X' % (title, image_words * 4, size, chip))
        programs.append((chips, words, sizes[chips[0]][0]))
    return programs


RANGE = re.compile(r'^0x([0-9a-f]+)\.\.0x([0-9a-f]+) \((\d+)\) = 0x([0-9a-f]+)$')
SINGLE = re.compile(r'^0x([0-9a-f]+) = 0x([0-9a-f]+)$')
OPAQUE = re.compile(r'^\+0x([0-9a-f]+)\.\.\+0x([0-9a-f]+) step 0x([0-9a-f]+) \((\d+)\) = 0x([0-9a-f]+)$')


def curie_images(text, sizes):
    images = []
    for title, body in sections(text, 'Image for '):
        chips = chipsets_of(title)
        size = sizes[chips[0]][0]
        fills = []
        for line in body.splitlines():
            if not re.match(r'\| 0x[0-9a-f]{5} \|', line):
                continue
            offset_text, registers, count_text, defaults = cells(line)
            offset = int(offset_text, 16)
            count = int(count_text)
            if offset + 4 * count > size:
                fail('%s: transfer at 0x%x runs past the image' % (title, offset))
            if defaults == '-':
                continue
            opaque = registers.startswith('opaque')
            first = None if opaque else int(re.match(r'0x([0-9a-f]+)', registers).group(1), 16)
            for item in defaults.split(';'):
                item = item.strip()
                if opaque:
                    m = OPAQUE.match(item)
                    if not m:
                        fail('%s: cannot read "%s"' % (title, item))
                    start, end, step, n, value = (int(m.group(1), 16), int(m.group(2), 16), int(m.group(3), 16), int(m.group(4)),
                                                  int(m.group(5), 16))
                    rel = start
                else:
                    m = RANGE.match(item)
                    if m:
                        start, end, n, value = int(m.group(1), 16), int(m.group(2), 16), int(m.group(3)), int(m.group(4), 16)
                        step = 4
                    else:
                        m = SINGLE.match(item)
                        if not m:
                            fail('%s: cannot read "%s"' % (title, item))
                        start = end = int(m.group(1), 16)
                        value = int(m.group(2), 16)
                        n, step = 1, 4
                    rel = start - first
                if (end - start) != step * (n - 1):
                    fail('%s: "%s" does not hold %d words' % (title, item, n))
                if rel < 0 or rel % 4 or rel + step * (n - 1) + 4 > 4 * count:
                    fail('%s: "%s" lies outside its transfer at 0x%x' % (title, item, offset))
                fills.append((offset + rel, n, step, value))
        images.append((chips, size, sorted(fills)))
    return images


# ---- Rankine (NV30NV40.ContextNV30.md) ----

def rankine_images(text):
    sizes = {}
    for line in text.splitlines():
        m = re.match(r'\| (NV[0-9]{2}.*) \| 0x([0-9a-f]+) \((\d+)\) \|', line)
        if m:
            sizes[m.group(1)] = int(m.group(2), 16)
    images = []
    parts = re.split(r'^## ', text, flags=re.M)
    for part in parts[1:]:
        title, _, body = part.partition('\n')
        m = re.match(r'(.*) \(class 0x([0-9a-f]{4})\)$', title.strip())
        if not m:
            continue
        cls = int(m.group(2), 16)
        size = None
        for key, value in sizes.items():
            if key.startswith(m.group(1)):
                size = value
        if size is None:
            fail('Rankine %s: no size in the table' % title)
        fills = []
        channel_word = None
        for line in body.splitlines():
            if not re.match(r'\| 0x[0-9a-f]{4}', line):
                continue
            where, value = cells(line)
            if 'channel << 24' in value:
                base = int(re.match(r'0x([0-9a-f]+)', value).group(1), 16)
                channel_word = (int(where, 16), base)
                continue
            m2 = re.match(r'^0x([0-9a-f]+)-0x([0-9a-f]+)$', where)
            if m2:
                start, end = int(m2.group(1), 16), int(m2.group(2), 16)
                each = re.match(r'^0x([0-9a-f]+) \(each word\)$', value)
                pattern = re.match(r'^every 0x([0-9a-f]+) bytes from 0x([0-9a-f]+): (.*)$', value)
                if each:
                    if (end - start) % 4:
                        fail('Rankine %s: range %s' % (title, where))
                    fills.append((start, (end - start) // 4 + 1, 4, int(each.group(1), 16)))
                elif pattern:
                    step = int(pattern.group(1), 16)
                    if int(pattern.group(2), 16) != start:
                        fail('Rankine %s: pattern start %s' % (title, where))
                    values = [int(v.strip(), 16) for v in pattern.group(3).split(',')]
                    span = end - start - 4 * (len(values) - 1)
                    if span % step:
                        fail('Rankine %s: pattern %s does not end on a group' % (title, where))
                    groups = span // step + 1
                    for k, v in enumerate(values):
                        fills.append((start + 4 * k, groups, step, v))
                else:
                    fail('Rankine %s: cannot read "%s"' % (title, value))
            else:
                fills.append((int(where, 16), 1, 4, int(value, 16)))
        for offset, n, step, _ in fills:
            if offset + step * (n - 1) + 4 > size:
                fail('Rankine %s: default at 0x%x runs past the image' % (title, offset))
        if channel_word is None:
            fail('Rankine %s: no channel word' % title)
        images.append((cls, size, channel_word, sorted(fills)))
    if len(images) != 3:
        fail('Rankine: %d images, expected 3' % len(images))
    return images


def hex32(v):
    return '0x%08x' % v


def emit_fills(lines, name, fills):
    lines.append('inline constexpr Nv30ContextFill %s[] = {' % name)
    for offset, n, step, value in fills:
        lines.append('    {0x%05x, %d, 0x%x, %s},' % (offset, n, step, hex32(value)))
    lines.append('};')


def main():
    curie = read('NV30NV40.ContextNV40.md')
    sizes = curie_summary(curie)
    programs = curie_programs(curie, sizes)
    images = curie_images(curie, sizes)
    rankine = rankine_images(read('NV30NV40.ContextNV30.md'))

    lines = [LICENSE, '',
             '// The PGRAPH context companions of docs/Hardware/Nvidia/NV30NV40.md: the Curie context programs and the default words of their',
             '// images (NV30NV40.ContextNV40.md), and the Rankine image defaults (NV30NV40.ContextNV30.md). Generated by generate_context.py',
             '// beside this file; do not edit: change the documents and generate again.',
             '#pragma once', '#include <stdint.h>', '', 'namespace hardware::nv_nv30 {', '',
             '// `count` words of value `value`, the first at byte `offset` of the image, the next ones `step` bytes apart.',
             'struct Nv30ContextFill {', '  uint32_t offset;', '  uint32_t count;', '  uint32_t step;', '  uint32_t value;', '};', '']
    lines.append('// ---- Curie context programs ----')
    for chips, words, size in programs:
        name = 'kNv30CurieProgram' + '_'.join('%02x' % c for c in chips)
        lines.append('// %s: %d words, image 0x%x bytes.' % (', '.join('NV%02X' % c for c in chips), len(words), size))
        lines.append('inline constexpr uint32_t %s[] = {' % name)
        for k in range(0, len(words), 8):
            lines.append('    ' + ', '.join(hex32(w) for w in words[k:k + 8]) + ',')
        lines.append('};')
    lines.append('')
    lines.append('// ---- Curie image defaults ----')
    for chips, size, fills in images:
        emit_fills(lines, 'kNv30CurieImage' + '_'.join('%02x' % c for c in chips), fills)
    lines.append('')
    lines.append('// ---- Rankine image defaults ----')
    for cls, size, channel_word, fills in rankine:
        emit_fills(lines, 'kNv30RankineImage%04x' % cls, fills)
    lines.append('')
    lines.append('struct Nv30CurieContext {')
    lines.append('  uint8_t chipset;')
    lines.append('  uint32_t image_bytes;')
    lines.append('  const uint32_t* program;')
    lines.append('  uint32_t program_words;')
    lines.append('  const Nv30ContextFill* fills;')
    lines.append('  uint32_t fill_count;')
    lines.append('};')
    lines.append('inline constexpr Nv30CurieContext kNv30CurieContexts[] = {')
    for chip in sorted(sizes):
        program = next(p for p in programs if chip in p[0])
        image = next(i for i in images if chip in i[0])
        pname = 'kNv30CurieProgram' + '_'.join('%02x' % c for c in program[0])
        iname = 'kNv30CurieImage' + '_'.join('%02x' % c for c in image[0])
        lines.append('    {0x%02x, 0x%x, %s, %d, %s, %d},' % (chip, sizes[chip][0], pname, len(program[1]), iname, len(image[2])))
    lines.append('};')
    lines.append('')
    lines.append('struct Nv30RankineContext {')
    lines.append('  uint16_t class_3d;')
    lines.append('  uint32_t image_bytes;')
    lines.append('  uint32_t channel_offset;   // the word that holds channel_base | channel << 24')
    lines.append('  uint32_t channel_base;')
    lines.append('  const Nv30ContextFill* fills;')
    lines.append('  uint32_t fill_count;')
    lines.append('};')
    lines.append('inline constexpr Nv30RankineContext kNv30RankineContexts[] = {')
    for cls, size, (where, base), fills in rankine:
        lines.append('    {0x%04x, 0x%x, 0x%x, 0x%x, kNv30RankineImage%04x, %d},' % (cls, size, where, base, cls, len(fills)))
    lines.append('};')
    lines.append('')
    lines.append('}  // namespace hardware::nv_nv30')
    with open(OUT, 'w', encoding='utf-8') as f:
        f.write('\n'.join(lines) + '\n')


if __name__ == '__main__':
    main()
