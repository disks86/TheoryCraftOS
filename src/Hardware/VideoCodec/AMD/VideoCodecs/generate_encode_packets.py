#!/usr/bin/env python3
# Writes AmdVideoEncodePackets.hpp and AmdVideoEncodePackets.cpp from docs/Hardware/AMD/VideoCodecs.EncodeCommands.md. Run from anywhere:
#   python3 -I src/Hardware/VideoCodec/AMD/VideoCodecs/generate_encode_packets.py
#
# Input: the constants of radeon_vce.h and radeon_uvd_enc.h (part 1) and the packet tables of the radeon_vce.c and radeon_uvd_enc.c emitters
# (part 3). Every packet becomes a parameter structure (one field per payload item, addresses as one 64-bit field, loops as arrays) and an
# emitter that writes the packet dword by dword in table order through DwordWriter, with the size dword patched at the end.
#
# The tables name the radeonsi expression each dword holds. The map below gives each such expression a field name where the last component
# of the expression is not a usable name, and how the dword is derived from it (align to 16, align to 16 then / 8). Where the table cannot say
# what the emitter does, the facts were resolved once from the reference driver and are listed in the status file, open gaps:
#  - which consecutive items of a `for` loop form one loop body (LOOP_BREAKS: an item that starts a new loop although its loop text repeats);
#  - the second L0 reference slot of the VCE encode packet (items 47 to 52), which radeonsi writes with fixed values, not the L0 fields again;
#  - the auxiliary-buffer offsets i x RVCE_MAX_BITSTREAM_OUTPUT_ROW_SIZE.
# The `sscreen->info.gfx_level < GFX9` branches name the same dwords (address, pitch, rows) worked out from two surface layouts; the
# kernel's callers pass the values, so both branches give one field and the script checks that they line up item for item.
import os, re, sys

root = os.path.dirname(os.path.abspath(__file__))
repo = os.path.abspath(os.path.join(root, '..', '..', '..', '..', '..'))
md = open(os.path.join(repo, 'docs/Hardware/AMD/VideoCodecs.EncodeCommands.md')).read().splitlines()

LICENSE = open(os.path.join(root, 'generate_registers.py')).read().split("LICENSE = '''", 1)[1].split("'''", 1)[0]

# --- part 1 constants

def constants_of(header):
    out = []
    active = False
    for line in md:
        if line.startswith('### Constants from'):
            active = header in line
            continue
        if active and line.startswith('#'):
            break
        if not active:
            continue
        m = re.match(r'^\| ([A-Z0-9_a-z]+) \| (.+?) \|$', line)
        if not m or m.group(1) == 'Name':
            continue
        text = m.group(2)
        eq = re.search(r'= (\d+)', text)
        value = int(eq.group(1)) if eq else int(text, 0)
        out.append((m.group(1), value))
    assert out, header
    return out

vce_constants = constants_of('radeon_vce.h')
uvd_constants = constants_of('radeon_uvd_enc.h')
uvd_value = dict(uvd_constants)

# --- part 3 packet tables

def emitter_sections(source):
    packets = []
    active = False
    current = None
    for line in md:
        if line.startswith('### Emitter'):
            active = source in line
            current = None
            continue
        if not active:
            continue
        if line.startswith('## '):
            break
        m = re.match(r'^#### (\w+): packet `([^`]+)`', line)
        if m:
            current = {'func': m.group(1), 'id': m.group(2), 'items': [], 'only_when': None}
            packets.append(current)
            continue
        if line.startswith('#### '):
            current = None          # a packet order: the task builders follow it by hand
            continue
        if current is None:
            continue
        m = re.match(r'^Emitted only when: (.+)\.$', line)
        if m:
            current['only_when'] = m.group(1)
            continue
        m = re.match(r'^\| (\d+) \| (.+) \| (.+) \|$', line)
        if m:
            current['items'].append((int(m.group(1)), m.group(2).strip(), m.group(3).strip()))
    return packets

vce_packets = emitter_sections('radeon_vce.c')
uvd_packets = emitter_sections('radeon_uvd_enc.c')

VCE_NAMES = {
    '0x00000001': 'VceSession', '0x00000002': 'VceTaskInfo', '0x01000001': 'VceCreate', '0x02000001': 'VceDestroy',
    '0x03000001': 'VceEncode', '0x04000001': 'VceConfigExtension', '0x04000002': 'VcePicControl', '0x04000005': 'VceRateControl',
    '0x04000007': 'VceMotionEstimation', '0x04000008': 'VceRdo', '0x05000001': 'VceContextBuffer', '0x05000002': 'VceAuxBuffer',
    '0x05000004': 'VceBitstreamBuffer', '0x05000005': 'VceFeedbackBuffer',
}

def uvd_name(func):
    base = func.replace('radeon_uvd_enc_', '')
    base = re.sub(r'_hevc$', '', base)
    return 'UvdEnc' + ''.join(p[:1].upper() + p[1:] for p in base.split('_'))

# Expression -> (field, transform). Transforms: None (the value), 'align16', 'align16_div8'.
EXPRESSIONS = {
    'align(base.width, 16)': ('width', 'align16'),
    'align(base.height, 16)': ('height', 'align16'),
    'luma->u.legacy.level[0].nblk_x * luma->bpe': ('luma_pitch', None),
    'luma->u.gfx9.surf_pitch * luma->bpe': ('luma_pitch', None),
    'chroma->u.legacy.level[0].nblk_x * chroma->bpe': ('chroma_pitch', None),
    'chroma->u.gfx9.surf_pitch * chroma->bpe': ('chroma_pitch', None),
    'align(luma->u.legacy.level[0].nblk_y, 16) / 8': ('luma_rows', 'align16_div8'),
    'align(luma->u.gfx9.surf_height, 16) / 8': ('luma_rows', 'align16_div8'),
    'align(luma->u.legacy.level[0].nblk_y, 16)': ('luma_rows', 'align16'),
    'align(luma->u.gfx9.surf_height, 16)': ('luma_rows', 'align16'),
    'bs_size - bs_offset': ('bitstream_size', None),
    'picture_type == PIPE_H2645_ENC_PICTURE_TYPE_IDR': ('idr', None),
    '!not_referenced': ('referenced', None),
    'pic.seq.profile_idc': ('profile_idc', None),
    'pic.seq.level_idc': ('level_idc', None),
}
ADDRESSES = {
    'dpb->buf': 'context_address', 'bs_handle + bs_offset': 'bitstream_address', 'bs_handle': 'bitstream_address',
    'fb->res->buf': 'feedback_address', 'si->buf': 'session_address',
    'handle + (uint64_t)luma->u.legacy.level[0].offset_256B * 256': 'luma_address', 'handle + luma->u.gfx9.surf_offset': 'luma_address',
    'handle + (uint64_t)chroma->u.legacy.level[0].offset_256B * 256': 'chroma_address', 'handle + chroma->u.gfx9.surf_offset': 'chroma_address',
}
LOOP_COUNTS = {'8': 8, '4': 4, 'RENC_UVD_MAX_NUM_RECONSTRUCTED_PICTURES': 34, 'RENC_UVD_SLICE_HEADER_TEMPLATE_MAX_NUM_INSTRUCTIONS': 16}
LOOP_BREAKS = {('0x03000001', 36), ('0x03000001', 39), ('0x05000002', 3)}
# Items replaced outright: (packet, item) -> ('field', name, default) | ('computed', C++ expression of i) | ('const', C++ expression) | ('skip',)
#   | ('template', name, dwords).
SLOT_L0_1 = ['picture_structure', 'enc_pic_type', 'frame_number', 'picture_order_count', 'luma_offset', 'chroma_offset']
ITEM_OVERRIDES = {
    ('0x05000002', 2): ('computed', 'i * kRvceMaxBitstreamOutputRowSize'),
    ('0x05000002', 3): ('const', 'kRvceMaxBitstreamOutputRowSize'),
    ('RENC_UVD_IB_PARAM_SLICE_HEADER', 2): ('template', 'header_template', 'kRencUvdSliceHeaderTemplateMaxTemplateSizeInDwords'),
    ('RENC_UVD_IB_PARAM_SLICE_HEADER', 3): ('skip',),
}
for k, f in enumerate(SLOT_L0_1):
    ITEM_OVERRIDES[('0x03000001', 47 + k)] = ('field', 'l0_1_' + f, '0xFFFFFFFFu' if f.endswith('offset') else '0')
# The VCE create/encode fields an absent reference keeps (radeonsi writes 0xffffffff for a reference slot that is not used).
DEFAULTS = {'l0_luma_offset': '0xFFFFFFFFu', 'l0_chroma_offset': '0xFFFFFFFFu', 'l1_luma_offset': '0xFFFFFFFFu',
            'l1_chroma_offset': '0xFFFFFFFFu', 'interface_version': 'kUvdEncFwInterfaceVersion'}

def field_name(expr):
    expr = re.sub(r'\[[ij]\]', '', expr)
    parts = expr.split('.')
    name = '_'.join(parts[1:]) if len(parts) > 1 else parts[0]
    assert re.match(r'^[a-z_][a-z0-9_]*$', name), expr
    return name

def parse_condition(cond):
    if cond == 'always':
        return ('always',)
    m = re.match(r'^if \(fw_version >= (\d+)\)$', cond)
    if m:
        return ('fw', int(m.group(1)))
    if cond == 'if (sscreen->info.gfx_level < GFX9)':
        return ('gfx_legacy',)
    if cond == 'else of (if (sscreen->info.gfx_level < GFX9))':
        return ('gfx9',)
    m = re.match(r'^for \(.*?< (\w+)[^;]*; .*\)$', cond)
    if m:
        bound = m.group(1)
        if bound in LOOP_COUNTS:
            return ('loop', LOOP_COUNTS[bound], cond)
        if bound.startswith('RENC_UVD') and bound in uvd_value:
            return ('loop', uvd_value[bound], cond)
    sys.exit('unhandled condition: ' + cond)

def build(packet, key, name):
    """Returns (fields, body lines, checks) for one packet."""
    fields = []          # (c type, name, count, default)
    known = {}
    body = []
    checks = []
    items = packet['items']
    assert items[0][1].startswith('packet size') and items[1][1].startswith('command id'), name
    command = items[1][1][len('command id '):]
    if command == 'preset_mode':
        fields.append(('uint32_t', 'command', 0, '0'))
        command_expr = 'p.command'
    elif command.startswith('0x'):
        command_expr = '0x%08Xu' % int(command, 16)
    else:
        command_expr = 'k' + pascal(command)
    def add_field(ctype, fname, count, default='0'):
        if fname in known:
            assert known[fname] == (ctype, count), (name, fname)
            return
        known[fname] = (ctype, count)
        fields.append((ctype, fname, count, DEFAULTS.get(fname, default)))
    # Collapse the GFX9 branch into the legacy one after checking they carry the same fields in the same order.
    rest = items[2:]
    legacy = [it for it in rest if it[2] == 'if (sscreen->info.gfx_level < GFX9)']
    gfx9 = [it for it in rest if it[2] == 'else of (if (sscreen->info.gfx_level < GFX9))']
    def sig(it):
        c = it[1]
        m = re.match(r'^address bits (63:32|31:0) of (.+?)(?: \((?:read|written|read and written) by the engine\))?$', c)
        if m:
            return ('addr', m.group(1), ADDRESSES[m.group(2)])
        return EXPRESSIONS[c] if c in EXPRESSIONS else (field_name(c), None)
    assert [sig(i) for i in legacy] == [sig(i) for i in gfx9], name
    rest = [it for it in rest if it not in gfx9]
    i = 0
    indent = '  '
    open_fw = None
    while i < len(rest):
        number, content, cond = rest[i]
        c = parse_condition(cond)
        fw = c[1] if c[0] == 'fw' else None
        if fw != open_fw:
            if open_fw is not None:
                body.append('  }')
            if fw is not None:
                body.append('  if (ctx.firmware_major >= %d) {' % fw)
            open_fw = fw
        ind = '    ' if open_fw is not None else '  '
        override = ITEM_OVERRIDES.get((packet['id'], number))
        if override and override[0] == 'skip':
            i += 1
            continue
        if override and override[0] == 'template':
            add_field('uint32_t', override[1], override[2])
            body.append(ind + 'for (uint32_t v : p.%s) w.put(v);' % override[1])
            i += 1
            continue
        if c[0] == 'loop':
            group = [rest[i]]
            j = i + 1
            while j < len(rest) and rest[j][2] == cond and (packet['id'], rest[j][0]) not in LOOP_BREAKS:
                group.append(rest[j])
                j += 1
            count = c[1]
            body.append(ind + 'for (uint32_t i = 0; i < %d; ++i) {' % count)
            for gnum, gcontent, _ in group:
                ov = ITEM_OVERRIDES.get((packet['id'], gnum))
                if ov and ov[0] == 'computed':
                    body.append(ind + '  w.put(%s);' % ov[1])
                elif ov and ov[0] == 'const':
                    body.append(ind + '  w.put(%s);' % ov[1])
                else:
                    fname = re.sub(r'\[[ij]\]', '', gcontent)
                    fname = '_'.join(fname.split('.')[1:]) if '.' in fname else fname
                    add_field('uint32_t', fname, count)
                    body.append(ind + '  w.put(p.%s[i]);' % fname)
            body.append(ind + '}')
            i = j
            continue
        if override and override[0] == 'field':
            add_field('uint32_t', override[1], 0, override[2])
            body.append(ind + 'w.put(p.%s);' % override[1])
            i += 1
            continue
        if override and override[0] == 'const':
            body.append(ind + 'w.put(%s);' % override[1])
            i += 1
            continue
        if re.match(r'^0x[0-9A-Fa-f]{8}$', content):
            body.append(ind + 'w.put(0x%08Xu);' % int(content, 16))
            i += 1
            continue
        m = re.match(r'^address bits 63:32 of (.+?)(?: \((?:read|written|read and written) by the engine\))?$', content)
        if m:
            nxt = rest[i + 1][1]
            assert nxt == 'address bits 31:0 of ' + m.group(1), (name, nxt)
            fname = ADDRESSES[m.group(1)]
            add_field('uint64_t', fname, 0)
            body.append(ind + 'w.put(uint32_t(p.%s >> 32));' % fname)
            body.append(ind + 'w.put(uint32_t(p.%s));' % fname)
            i += 2
            continue
        if content.startswith('total size in bytes of all packets of this task'):
            body.append(ind + 'w.put(0);   // the task size: patched by the task builder once the task is complete')
            i += 1
            continue
        fname, transform = EXPRESSIONS.get(content, (None, None))
        if fname is None:
            fname = field_name(content)
        add_field('uint32_t', fname, 0)
        if transform == 'align16':
            checks.append('p.%s > 0xFFFFFFF0u' % fname)
            body.append(ind + 'w.put((p.%s + 15u) & ~15u);' % fname)
        elif transform == 'align16_div8':
            checks.append('p.%s > 0xFFFFFFF0u' % fname)
            body.append(ind + 'w.put(((p.%s + 15u) & ~15u) / 8u);' % fname)
        else:
            body.append(ind + 'w.put(p.%s);' % fname)
        i += 1
    if open_fw is not None:
        body.append('  }')
    return fields, body, sorted(set(checks)), command_expr

def pascal(name):
    return ''.join(p[:1].upper() + p[1:].lower() for p in re.split(r'[_\s]+', name) if p)

def describe(packet):
    return 'packet %s (%s%s)' % (packet['id'], packet['func'], ', emitted only when ' + packet['only_when'] if packet['only_when'] else '')

hpp = [LICENSE.strip(), '',
       '// The VCE and UVD-ENC encoder IB packets of docs/Hardware/AMD/VideoCodecs.EncodeCommands.md (part 3, the radeon_vce.c and',
       '// radeon_uvd_enc.c emitters) and the constants of part 1. Generated by generate_encode_packets.py beside this file from those tables:',
       '// change the document and generate again; do not edit this file.',
       '//',
       '// Each packet has a parameter structure (fields in emission order; an address is one 64-bit field written hi then lo; a loop is an',
       '// array) and an emitter. An emitter writes [size in bytes][command id][payload] through the DwordWriter and patches the size dword; it',
       '// returns false when the view is too short (the writer\'s error) or when a value cannot be aligned without wrapping (then it writes',
       '// nothing). The task builders of AmdVideoEncodeTasks put the packets in the order of each task.',
       '#pragma once', '#include <stdint.h>', '#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoPackets.hpp"', '',
       'namespace hardware::amd_video::encode {', '']
hpp.append('// radeon_vce.h')
for n, v in vce_constants:
    hpp.append('inline constexpr uint32_t k%s = %du;' % (pascal(n), v))
hpp.append('')
hpp.append('// radeon_uvd_enc.h')
for n, v in uvd_constants:
    hpp.append('inline constexpr uint32_t k%s = 0x%08Xu;' % (pascal(n), v))
hpp.append('inline constexpr uint32_t kUvdEncFwInterfaceVersion =')
hpp.append('    (kRencUvdFwInterfaceMajorVersion << kRencUvdIfMajorVersionShift) | (kRencUvdFwInterfaceMinorVersion << kRencUvdIfMinorVersionShift);')
hpp.append('')
hpp.append('// What the VCE packets depend on besides their fields: the firmware major version (the fw_version >= 50 / 52 items).')
hpp.append('struct VcePacketContext {')
hpp.append('  uint32_t firmware_major = 0;')
hpp.append('};')
hpp.append('')

cpp = [LICENSE.strip(), '',
       '// Generated by generate_encode_packets.py from docs/Hardware/AMD/VideoCodecs.EncodeCommands.md; do not edit.',
       '#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoEncodePackets.hpp"', '',
       'namespace hardware::amd_video::encode {', '',
       'namespace {',
       '// The size dword of the packet that starts at `start`: bytes from the size dword to the writer\'s position.',
       'bool finish_packet(DwordWriter& w, uint64_t start) {',
       '  if (!w.ok()) [[unlikely]] return false;',
       '  return w.patch(start, uint32_t((w.position() - start) * 4u));',
       '}',
       '}  // namespace', '']

count = 0
for family, packets in (('vce', vce_packets), ('uvd', uvd_packets)):
    seen = set()
    for packet in packets:
        if family == 'vce':
            name = VCE_NAMES[packet['id']]
        else:
            name = uvd_name(packet['func'])
        assert name not in seen, name
        seen.add(name)
        fields, body, checks, command_expr = build(packet, packet['id'], name)
        hpp.append('// %s' % describe(packet))
        hpp.append('struct %s {' % name)
        for ctype, fname, n, default in fields:
            if n:
                hpp.append('  %s %s[%s] = {};' % (ctype, fname, n))
            else:
                hpp.append('  %s %s = %s;' % (ctype, fname, default))
        hpp.append('};')
        ctx = ', const VcePacketContext& ctx' if family == 'vce' else ''
        uses_ctx = any('ctx.' in b for b in body)
        hpp.append('[[nodiscard]] bool emit(DwordWriter& w, const %s& p%s);' % (name, ctx))
        hpp.append('')
        sig = 'bool emit(DwordWriter& w, const %s& p%s) {' % (name, ctx if uses_ctx else (', const VcePacketContext&' if family == 'vce' else ''))
        cpp.append(sig)
        if checks:
            cpp.append('  if (%s) [[unlikely]] return false;' % ' || '.join(checks))
        if not fields:
            cpp.append('  (void)p;')
        cpp.append('  const uint64_t start = w.position();')
        cpp.append('  w.put(0);')
        cpp.append('  w.put(%s);' % command_expr)
        cpp.extend(body)
        cpp.append('  return finish_packet(w, start);')
        cpp.append('}')
        cpp.append('')
        count += 1

hpp.append('inline constexpr uint32_t kGeneratedPacketCount = %d;' % count)
hpp.append('')
hpp.append('}  // namespace hardware::amd_video::encode')
hpp.append('')
cpp.append('}  // namespace hardware::amd_video::encode')
cpp.append('')
open(os.path.join(root, 'AmdVideoEncodePackets.hpp'), 'w').write('\n'.join(hpp))
open(os.path.join(root, 'AmdVideoEncodePackets.cpp'), 'w').write('\n'.join(cpp))
print('AmdVideoEncodePackets: %d VCE and %d UVD-ENC packets' % (len(vce_packets), len(uvd_packets)))
