#!/usr/bin/env python3
# Writes AmdVideoVcnEncodePackets.hpp and AmdVideoVcnEncodePackets.cpp from docs/Hardware/AMD/VideoCodecs.EncodeCommands.md. Run from anywhere:
#   python3 -I src/Hardware/VideoCodec/AMD/VideoCodecs/generate_vcn_encode_packets.py
#
# Input: the constants of ac_vcn_enc.h and the parameter identifiers of ac_vcn_enc.c (part 1), and the packet tables of the five VCN encode
# emitters radeon_vcn_enc_1_2.c, _2_0.c, _3_0.c, _4_0.c and _5_0.c (part 3). Each later emitter lists only the packets it changes; a
# generation uses the newest table at or below it (VCN 1 -> 1.2, VCN 2 -> 2.0, VCN 3 -> 3.0, VCN 4 -> 4.0, VCN 5 -> 5.0).
#
# One parameter structure per packet kind holds the fields of every generation's table (each field says which generations read it), and
# one emitter per kind writes [size][identifier][payload] in the table order of the context's generation and patches the size. The
# identifier comes from the per-generation identifier table, built by the selection rule of part 1 ("VCN encode parameter identifier
# selection"); an identifier a generation does not have makes the emitter refuse (the task builders check first_generation()).
#
# Facts the tables leave open were resolved once against the reference driver and are listed in the status file (open gaps):
#  - which consecutive loop items form one loop body (LOOP_BREAKS: an item that starts a new loop although its loop text repeats);
#  - the RENCODE_*_SLICE_INFO_VAR identifiers exist from VCN 4.0 on only (the selection paragraph names them under V4); the
#    rate-control-per-picture-ex identifier is not used on VCN 5, whose ENCODE_CONTEXT_BUFFER_OVERRIDE has the same value;
#  - the AV1 bitstream-instruction packet's payload: the tables list only its header, the instruction stream follows it.
import os, re, sys

root = os.path.dirname(os.path.abspath(__file__))
repo = os.path.abspath(os.path.join(root, '..', '..', '..', '..', '..'))
md = open(os.path.join(repo, 'docs/Hardware/AMD/VideoCodecs.EncodeCommands.md')).read().splitlines()
LICENSE = open(os.path.join(root, 'generate_registers.py')).read().split("LICENSE = '''", 1)[1].split("'''", 1)[0]


def pascal(name):
    return ''.join(p[:1].upper() + p[1:].lower() for p in re.split(r'[_\s]+', name) if p)

# --- part 1

def table_after(heading):
    rows = []
    active = False
    for line in md:
        if line.startswith('###'):
            active = line.startswith(heading)
            continue
        if not active:
            continue
        m = re.match(r'^\| ([A-Za-z0-9_]+) \| (.+?) \|$', line)
        if m and m.group(1) != 'Name':
            rows.append((m.group(1), m.group(2)))
    assert rows, heading
    return rows

constants = []
value_of = {}
for name, text in table_after('### Constants from `mesa/src/amd/common/ac_vcn_enc.h`'):
    if text in value_of:
        v = value_of[text]
    elif re.match(r'^\(?[0-9 *]+\)?$', text):
        v = 1
        for factor in text.strip('()').split('*'):
            v *= int(factor)
    else:
        v = int(text, 0)
    value_of[name] = v
    constants.append((name, v))

identifiers = []
for name, text in table_after('### VCN encode parameter identifiers from `mesa/src/amd/common/ac_vcn_enc.c`'):
    value_of[name] = int(text, 0)
    identifiers.append((name, int(text, 0)))

# The selection rule of part 1 as data: command name -> [(first generation, identifier name or None)].
SELECTION = {
    'session_info': [(1, 'RENCODE_IB_PARAM_SESSION_INFO')],
    'task_info': [(1, 'RENCODE_IB_PARAM_TASK_INFO')],
    'session_init': [(1, 'RENCODE_IB_PARAM_SESSION_INIT')],
    'layer_control': [(1, 'RENCODE_IB_PARAM_LAYER_CONTROL')],
    'layer_select': [(1, 'RENCODE_IB_PARAM_LAYER_SELECT')],
    'rc_session_init': [(1, 'RENCODE_IB_PARAM_RATE_CONTROL_SESSION_INIT')],
    'rc_layer_init': [(1, 'RENCODE_IB_PARAM_RATE_CONTROL_LAYER_INIT')],
    'rc_per_pic': [(1, 'RENCODE_IB_PARAM_RATE_CONTROL_PER_PICTURE')],
    'rc_per_pic_ex': [(1, 'RENCODE_IB_PARAM_RATE_CONTROL_PER_PICTURE_EX'), (5, None)],
    'quality_params': [(1, 'RENCODE_IB_PARAM_QUALITY_PARAMS')],
    'nalu': [(1, 'RENCODE_IB_PARAM_DIRECT_OUTPUT_NALU'), (2, 'RENCODE_V2_IB_PARAM_DIRECT_OUTPUT_NALU')],
    'slice_header': [(1, 'RENCODE_IB_PARAM_SLICE_HEADER'), (2, 'RENCODE_V2_IB_PARAM_SLICE_HEADER')],
    'enc_params': [(1, 'RENCODE_IB_PARAM_ENCODE_PARAMS'), (2, 'RENCODE_V2_IB_PARAM_ENCODE_PARAMS')],
    'intra_refresh': [(1, 'RENCODE_IB_PARAM_INTRA_REFRESH'), (2, 'RENCODE_V2_IB_PARAM_INTRA_REFRESH')],
    'ctx': [(1, 'RENCODE_IB_PARAM_ENCODE_CONTEXT_BUFFER'), (2, 'RENCODE_V2_IB_PARAM_ENCODE_CONTEXT_BUFFER')],
    'bitstream': [(1, 'RENCODE_IB_PARAM_VIDEO_BITSTREAM_BUFFER'), (2, 'RENCODE_V2_IB_PARAM_VIDEO_BITSTREAM_BUFFER')],
    'feedback': [(1, 'RENCODE_IB_PARAM_FEEDBACK_BUFFER'), (2, 'RENCODE_V2_IB_PARAM_FEEDBACK_BUFFER')],
    'slice_control_hevc': [(1, 'RENCODE_HEVC_IB_PARAM_SLICE_CONTROL')],
    'spec_misc_hevc': [(1, 'RENCODE_HEVC_IB_PARAM_SPEC_MISC')],
    'deblocking_filter_hevc': [(1, 'RENCODE_HEVC_IB_PARAM_DEBLOCKING_FILTER')],
    'slice_control_h264': [(1, 'RENCODE_H264_IB_PARAM_SLICE_CONTROL')],
    'spec_misc_h264': [(1, 'RENCODE_H264_IB_PARAM_SPEC_MISC')],
    'enc_params_h264': [(1, 'RENCODE_H264_IB_PARAM_ENCODE_PARAMS')],
    'deblocking_filter_h264': [(1, 'RENCODE_H264_IB_PARAM_DEBLOCKING_FILTER')],
    'enc_statistics': [(1, 'RENCODE_IB_PARAM_ENCODE_STATISTICS'), (2, 'RENCODE_V2_IB_PARAM_ENCODE_STATISTICS'),
                       (4, 'RENCODE_V4_IB_PARAM_ENCODE_STATISTICS')],
    'enc_qp_map': [(1, 'RENCODE_IB_PARAM_QP_MAP'), (2, 'RENCODE_V2_IB_PARAM_QP_MAP')],
    'enc_latency': [(1, 'RENCODE_IB_PARAM_ENCODE_LATENCY'), (2, 'RENCODE_V2_IB_PARAM_ENCODE_LATENCY')],
    'input_format': [(1, None), (2, 'RENCODE_V2_IB_PARAM_INPUT_FORMAT')],
    'output_format': [(1, None), (2, 'RENCODE_V2_IB_PARAM_OUTPUT_FORMAT')],
    'cdf_default_table_av1': [(1, None), (4, 'RENCODE_V4_IB_PARAM_CDF_DEFAULT_TABLE_BUFFER')],
    'spec_misc_av1': [(1, None), (4, 'RENCODE_V4_AV1_IB_PARAM_SPEC_MISC')],
    'bitstream_instruction_av1': [(1, None), (4, 'RENCODE_V4_AV1_IB_PARAM_BITSTREAM_INSTRUCTION'),
                                  (5, 'RENCODE_V5_AV1_IB_PARAM_BITSTREAM_INSTRUCTION')],
    'slice_info_h264': [(1, None), (4, 'RENCODE_H264_IB_PARAM_SLICE_INFO_VAR')],
    'slice_info_hevc': [(1, None), (4, 'RENCODE_HEVC_IB_PARAM_SLICE_INFO_VAR'), (5, 'RENCODE_V5_HEVC_IB_PARAM_SLICE_INFO_VAR')],
    'metadata': [(1, None), (5, 'RENCODE_V5_IB_PARAM_METADATA_BUFFER')],
    'ctx_override': [(1, None), (5, 'RENCODE_V5_IB_PARAM_ENCODE_CONTEXT_BUFFER_OVERRIDE')],
    'enc_params_hevc': [(1, None), (5, 'RENCODE_V5_HEVC_IB_PARAM_ENCODE_PARAMS')],
    'tile_config_av1': [(1, None), (5, 'RENCODE_V5_AV1_IB_PARAM_TILE_CONFIG')],
    'enc_params_av1': [(1, None), (5, 'RENCODE_V5_AV1_IB_PARAM_ENCODE_PARAMS')],
}
GENERATIONS = [1, 2, 3, 4, 5]

def identifier(cmd, gen):
    chosen = None
    for first, name in SELECTION[cmd]:
        if first <= gen:
            chosen = name
    return value_of[chosen] if chosen else 0

for name, _ in identifiers:
    assert any(name in [n for _, n in v] for v in SELECTION.values()), 'identifier not selected: ' + name

# --- part 3

EMITTERS = [('radeon_vcn_enc_1_2.c', 1), ('radeon_vcn_enc_2_0.c', 2), ('radeon_vcn_enc_3_0.c', 3), ('radeon_vcn_enc_4_0.c', 4),
            ('radeon_vcn_enc_5_0.c', 5)]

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
            current = {'func': m.group(1), 'id': m.group(2), 'items': []}
            packets.append(current)
            continue
        if line.startswith('#### '):
            current = None
            continue
        if current is None:
            continue
        m = re.match(r'^\| (\d+) \| (.+) \| (.+) \|$', line)
        if m:
            current['items'].append((int(m.group(1)), m.group(2).strip().replace('\\|', '|'), m.group(3).strip().replace('\\|', '|')))
    assert packets, source
    return packets

KIND_OF_FUNC = {
    ('radeon_enc_slice_control', 'cmd.slice_control_h264'): 'slice_control_h264',
    ('radeon_enc_slice_control', 'cmd.slice_info_h264'): 'slice_info_h264',
    ('radeon_enc_slice_control_hevc', 'cmd.slice_control_hevc'): 'slice_control_hevc',
    ('radeon_enc_slice_control_hevc', 'cmd.slice_info_hevc'): 'slice_info_hevc',
    'radeon_enc_loop_filter_hevc': 'deblocking_filter_hevc',
    'radeon_enc_av1_encode_params': 'encode_params',
    'radeon_enc_slice_header_hevc': 'slice_header',
}

def kind_of(func, cmd):
    if (func, cmd) in KIND_OF_FUNC:
        return KIND_OF_FUNC[(func, cmd)]
    if func in KIND_OF_FUNC:
        return KIND_OF_FUNC[func]
    return func.replace('radeon_enc_', '')

LOOP_BREAKS = {(5, 'radeon_enc_spec_misc_av1', 8), (5, 'radeon_enc_spec_misc_av1', 9), (5, 'radeon_enc_spec_misc_av1', 10),
               (5, 'radeon_enc_ctx_override', 5), (5, 'radeon_enc_ctx_tier2', 27)}
PICTURE_LOOP_PREFIXES = ['reconstructed_pictures_', 'pre_encode_reconstructed_pictures_']

ADDRESS_SCALARS = {
    'si->buf': 'session_address', 'dpb->buf': 'context_address', 'bs_handle': 'bitstream_address', 'fb->res->buf': 'feedback_address',
    'stats': 'statistics_address', 'roi->buf': 'qp_map_address', 'cdf->buf': 'cdf_address', 'meta->buf': 'metadata_address',
    'handle + luma_offset': 'input_luma_address', 'handle + luma->u.gfx9.surf_offset': 'input_luma_address',
    'handle + chroma_offset': 'input_chroma_address',
    'handle + chroma ? chroma->u.gfx9.surf_offset : luma->u.gfx9.surf_pitch': 'input_chroma_address',
}
ADDRESS_PER_PICTURE = {
    'luma->buffer.buf + luma->surface.u.gfx9.surf_offset': 'luma_address',
    'chroma->buffer.buf + chroma->surface.u.gfx9.surf_offset': 'chroma_address',
    'fcb->buf': 'fcb_address',
}
PER_PICTURE_VALUES = {
    'luma->surface.u.gfx9.surf_pitch': 'luma_pitch', 'chroma->surface.u.gfx9.surf_pitch': 'chroma_pitch',
    'luma->surface.u.gfx9.swizzle_mode': 'swizzle_mode',
}
CONDITIONS = {
    'is_av1': 'ctx.standard == kRencodeEncodeStandardAv1',
    'is_h264': 'ctx.standard == kRencodeEncodeStandardH264',
    'dpb': 'p.context_address != 0',
    'enc_qp_map.qp_map_type != RENCODE_QP_MAP_TYPE_NONE': 'p.qp_map_type != kRencodeQpMapTypeNone',
    '!dpb_bufs[i]': 'p.reconstructed_pictures_luma_address[i] == 0',
    '!quality_modes.pre_encode_mode || !dpb_bufs[i]': 'p.pre_encode_mode == 0 || p.reconstructed_pictures_luma_address[i] == 0',
}
# Fields a condition reads that no item writes.
CONDITION_FIELDS = {'!quality_modes.pre_encode_mode || !dpb_bufs[i]': ('uint32_t', 'pre_encode_mode', 0)}

LOOP_RE = re.compile(r'^for \((?:(?:u?int(?:32_t)?) )?([ij]) = (\d+); \1 < ([^;]+); \1\+\+\)')

def loop_bound(text):
    text = text.strip()
    if text.endswith('- cdw_filled'):
        return None
    total = 1
    for part in text.split('*'):
        part = part.strip()
        total *= value_of[part] if part in value_of else int(part)
    return total

def parse_branch(text):
    m = re.match(r'^if \((.+)\)$', text)
    if m:
        return ('if', m.group(1))
    m = re.match(r'^else of \((?:else )?if \((.+)\)\)$', text)
    if m:
        return ('else', m.group(1))
    m = re.match(r'^else if \((.+)\)$', text)
    if m:
        return ('elif', m.group(1))
    sys.exit('unhandled branch: ' + text)

def parse_condition(cond):
    """(loop, branch, skip15): loop = (key, count, start) or None."""
    if cond == 'always':
        return None, None, None
    m = LOOP_RE.match(cond)
    if not m:
        return None, parse_branch(cond), None
    key = m.group(0)
    count = loop_bound(m.group(3))
    start = int(m.group(2))
    rest = cond[len(key):]
    loop = (key, count, start)
    if not rest:
        return loop, None, None
    assert rest.startswith('; '), cond
    rest = rest[2:]
    m2 = re.match(r'^if \((.+)\); for \(int j = 0; j < 15; j\+\+\)$', rest)
    if m2:
        return loop, None, m2.group(1)
    return loop, parse_branch(rest), None

class Packet:
    def __init__(self, kind):
        self.kind = kind
        self.fields = []            # [ctype, name, count, gens]
        self.index = {}
        self.variants = []          # (generation, body lines, cmd)
        self.payload_view = False

    def field(self, ctype, name, count, gen):
        assert re.match(r'^[a-z_][a-z0-9_]*$', name), (self.kind, name)
        if name in self.index:
            f = self.index[name]
            assert (f[0], f[2]) == (ctype, count), (self.kind, name, f, ctype, count)
            f[3].add(gen)
            return
        f = [ctype, name, count, {gen}]
        self.index[name] = f
        self.fields.append(f)

def value_name(expr, prefix, in_loop):
    """A dword item's field name and whether it is indexed by the loop variable."""
    for k, v in PER_PICTURE_VALUES.items():
        if expr == k:
            return prefix + v, True
    if expr.startswith('pic->'):
        return prefix + expr[5:].replace('.', '_'), True
    keep_first = expr.startswith('p_config->')
    if keep_first:
        expr = expr[len('p_config->'):]
    indexed = bool(re.search(r'\[[ij]\]', expr))
    expr = re.sub(r'\[[ij]\]', '', expr)
    expr = re.sub(r'\[(\d+)\]', r'_\1', expr)
    parts = expr.split('.')
    if len(parts) > 1 and parts[0] != 'fcb_offset' and not keep_first:
        parts = parts[1:]
    name = '_'.join(parts).lower()
    if not in_loop:
        indexed = False
    return name, indexed

def build_variant(pk, packet, gen):
    items = packet['items']
    assert items[0][1].startswith('packet size') and items[1][1].startswith('command id'), packet['func']
    cmd = items[1][1][len('command id '):]
    rest = items[2:]
    body = []
    if not rest and cmd.startswith('cmd.') and pk.kind == 'obu_instruction':
        pk.payload_view = True
        body.append('  for (uint32_t v : p.instructions) w.put(v);')
        return body, cmd
    # Group items into top-level statements and loops.
    i = 0
    picture_loops = 0
    open_branch = None
    def close(lines, indent):
        nonlocal open_branch
        if open_branch is not None:
            lines.append(indent + '}')
            open_branch = None
    def branch_open(lines, indent, branch):
        nonlocal open_branch
        if branch == open_branch:
            return
        kind, text = branch
        expr = CONDITIONS[text]
        if text in CONDITION_FIELDS:
            ct, fn, cnt = CONDITION_FIELDS[text]
            pk.field(ct, fn, cnt, gen)
        if kind == 'if':
            close(lines, indent)
            lines.append(indent + 'if (%s) {' % expr)
        elif kind == 'elif':
            assert open_branch is not None, packet['func']
            lines.append(indent + '} else if (%s) {' % expr)
        else:
            assert open_branch is not None and open_branch[1] == text, (packet['func'], branch, open_branch)
            lines.append(indent + '} else {')
        open_branch = branch
    def statement(content, prefix, in_loop, count, j, group):
        """Lines writing one item; may consume the next item (an address's second half). Returns (lines, consumed)."""
        m = re.match(r'^address bits (63:32|31:0) of (.+?)(?: \((?:read|written|read and written) by the engine\))?$', content)
        if m:
            first_half, expr = m.group(1), m.group(2)
            nxt = group[j + 1][1]
            other = '31:0' if first_half == '63:32' else '63:32'
            assert nxt == 'address bits %s of %s' % (other, expr), (packet['func'], nxt)
            if expr in ADDRESS_SCALARS:
                fname = ADDRESS_SCALARS[expr]
                pk.field('uint64_t', fname, 0, gen)
                value = 'p.%s' % fname
            elif expr in ADDRESS_PER_PICTURE:
                assert in_loop, expr
                fname = prefix + ADDRESS_PER_PICTURE[expr]
                pk.field('uint64_t', fname, count, gen)
                value = 'p.%s[i]' % fname
            else:
                m2 = re.match(r'^meta->buf \+ (pic->\w+)$', expr)
                assert m2 and in_loop, (packet['func'], expr)
                pk.field('uint64_t', 'metadata_address', 0, gen)
                off, _ = value_name(m2.group(1), prefix, True)
                pk.field('uint32_t', off, count, gen)
                value = '(p.metadata_address + p.%s[i])' % off
            hi = 'w.put(uint32_t(%s >> 32));' % value
            lo = 'w.put(uint32_t(%s));' % value
            return ([hi, lo] if first_half == '63:32' else [lo, hi]), 2
        if content.startswith('total size in bytes of all packets of this task'):
            return ['w.put(0);   // the task size: patched by the task builder'], 1
        if content.startswith('header template bits'):
            pk.field('uint32_t', 'header_template', value_of['RENCODE_SLICE_HEADER_TEMPLATE_MAX_TEMPLATE_SIZE_IN_DWORDS'], gen)
            return ['for (uint32_t v : p.header_template) w.put(v);'], 1
        if re.match(r'^(0x[0-9A-Fa-f]+|\d+)$', content):
            return ['w.put(0x%08Xu);' % int(content, 0)], 1
        if re.match(r'^[A-Z][A-Z0-9_]+$', content):
            return ['w.put(k%s);' % pascal(content)], 1
        name, indexed = value_name(content, prefix, in_loop)
        pk.field('uint32_t', name, count if indexed else 0, gen)
        return ['w.put(p.%s%s);' % (name, '[i]' if indexed else '')], 1

    while i < len(rest):
        number, content, cond = rest[i]
        loop, branch, skip = parse_condition(cond)
        if loop is None:
            if branch is None:
                close(body, '  ')
            else:
                branch_open(body, '  ', branch)
            ind = '    ' if branch else '  '
            lines, used = statement(content, '', False, 0, i, rest)
            body.extend(ind + l for l in lines)
            i += used
            continue
        close(body, '  ')
        key, count, start = loop
        if count is None:      # the zero dwords after a slice-header template: the template field already has its full size
            i += 1
            continue
        group = [rest[i]]
        j = i + 1
        while j < len(rest):
            l2, _, _ = parse_condition(rest[j][2])
            if l2 is None or l2[0] != key or (gen, packet['func'], rest[j][0]) in LOOP_BREAKS:
                break
            group.append(rest[j])
            j += 1
        prefix = ''
        if 'RECONSTRUCTED_PICTURES' in key:
            prefix = PICTURE_LOOP_PREFIXES[picture_loops]
            picture_loops += 1
        body.append('  for (uint32_t i = %d; i < %d; ++i) {' % (start, count))
        k = 0
        while k < len(group):
            gnum, gcontent, gcond = group[k]
            _, gbranch, gskip = parse_condition(gcond)
            if gskip is not None:
                close(body, '    ')
                assert gcontent == '0', packet['func']
                body.append('    if (%s) {' % CONDITIONS[gskip])
                if gskip in CONDITION_FIELDS:
                    ct, fn, cnt = CONDITION_FIELDS[gskip]
                    pk.field(ct, fn, cnt, gen)
                body.append('      for (uint32_t j = 0; j < 15; ++j) w.put(0);')
                body.append('      continue;')
                body.append('    }')
                k += 1
                continue
            if gbranch is None:
                close(body, '    ')
            else:
                branch_open(body, '    ', gbranch)
            ind = '      ' if gbranch else '    '
            lines, used = statement(gcontent, prefix, True, count, k, group)
            body.extend(ind + l for l in lines)
            k += used
        close(body, '    ')
        body.append('  }')
        i = j
    close(body, '  ')
    return body, cmd

kinds = {}
order = []
for source, gen in EMITTERS:
    seen = set()
    for packet in emitter_sections(source):
        kind = kind_of(packet['func'], packet['id'])
        if kind == 'ctx_tier2':
            kind = 'ctx_tier2'
        if kind not in kinds:
            kinds[kind] = Packet(kind)
            order.append(kind)
        pk = kinds[kind]
        body, cmd = build_variant(pk, packet, gen)
        if kind in seen:
            # A second table for the same kind in one emitter (the HEVC slice header): it must be the same packet.
            assert pk.variants[-1][1] == body, (source, kind)
            continue
        seen.add(kind)
        if pk.variants and pk.variants[-1][1] == body and pk.variants[-1][2] == cmd:
            continue     # same packet as the previous generation's (the VCN 4 AV1 encode params)
        pk.variants.append((gen, body, cmd))

def command_of(cmd):
    if cmd.startswith('cmd.'):
        name = cmd[4:]
        assert name in SELECTION, name
        return name
    return None

def first_generation(pk):
    first = pk.variants[0][0]
    cmd = command_of(pk.variants[0][2])
    if cmd:
        for g in GENERATIONS:
            if g >= first and identifier(cmd, g) != 0:
                return g
        sys.exit('no generation for ' + pk.kind)
    return first

def last_generation(pk):
    cmd = command_of(pk.variants[0][2])
    last = 0
    for g in GENERATIONS:
        if g >= first_generation(pk) and (cmd is None or identifier(cmd, g) != 0):
            last = g
    return last

def struct_name(kind):
    return 'VcnEnc' + pascal(kind)

def gens_text(gens):
    gens = sorted(gens)
    return ', '.join('VCN %d' % g for g in gens)

hpp = [LICENSE.strip(), '',
       '// The VCN encoder IB packets of docs/Hardware/AMD/VideoCodecs.EncodeCommands.md (part 3, the radeon_vcn_enc_1_2.c to _5_0.c emitters),',
       '// the ac_vcn_enc.h constants and the per-generation parameter identifiers (part 1). Generated by generate_vcn_encode_packets.py beside',
       '// this file from those tables: change the document and generate again; do not edit this file.',
       '//',
       '// One structure per packet kind carries the fields of every generation (each field names the generations whose table reads it; an',
       '// address is one 64-bit field written hi then lo, or lo then hi where the table swaps it; a loop is an array). emit() writes the packet',
       '// in the table of the context\'s generation (the newest emitter at or below it) and patches the size dword; it returns false when the',
       '// generation has no such packet (see first_generation / last_generation) or the view is too short. The task builders of',
       '// AmdVideoVcnEncode put the packets in the order of each task.',
       '#pragma once', '#include <stdint.h>', '#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoPackets.hpp"', '#include "Utility/ArrayView.hpp"', '',
       'namespace hardware::amd_video::encode {', '',
       '// ac_vcn_enc.h']
for n, v in constants:
    hpp.append('inline constexpr uint32_t k%s = 0x%08Xu;' % (pascal(n), v))
hpp.append('')
hpp.append('// ac_vcn_enc.c parameter identifiers')
for n, v in identifiers:
    hpp.append('inline constexpr uint32_t k%s = 0x%08Xu;' % (pascal(n), v))
hpp.append('')
hpp.append('// The encoder generation: the emitter a VCN version uses (VCN 1.0 -> 1.2, 2.x -> 2.0, 3.x -> 3.0, 4.x -> 4.0, 5.x -> 5.0).')
hpp.append('enum class VcnEncodeGeneration : uint8_t { Vcn1 = 1, Vcn2 = 2, Vcn3 = 3, Vcn4 = 4, Vcn5 = 5 };')
hpp.append('')
hpp.append('// What every packet depends on besides its fields: the generation and the stream\'s encode standard (RENCODE_ENCODE_STANDARD_*).')
hpp.append('struct VcnEncodeContext {')
hpp.append('  VcnEncodeGeneration generation = VcnEncodeGeneration::Vcn1;')
hpp.append('  uint32_t standard = kRencodeEncodeStandardH264;')
hpp.append('};')
hpp.append('')
hpp.append('// The parameter identifiers of one generation (0: the generation has no such parameter).')
hpp.append('struct VcnEncodeCommands {')
for cmd in SELECTION:
    hpp.append('  uint32_t %s = 0;' % cmd)
hpp.append('};')
hpp.append('// The identifiers of `generation`; all zero for a value outside VCN 1 to 5.')
hpp.append('VcnEncodeCommands vcn_encode_commands(VcnEncodeGeneration generation);')
hpp.append('')

cpp = [LICENSE.strip(), '',
       '// Generated by generate_vcn_encode_packets.py from docs/Hardware/AMD/VideoCodecs.EncodeCommands.md; do not edit.',
       '#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoVcnEncodePackets.hpp"', '',
       'namespace hardware::amd_video::encode {', '',
       'namespace {',
       '// The size dword of the packet that starts at `start`: bytes from the size dword to the writer\'s position.',
       'bool finish_packet(DwordWriter& w, uint64_t start) {',
       '  if (!w.ok()) [[unlikely]] return false;',
       '  return w.patch(start, uint32_t((w.position() - start) * 4u));',
       '}',
       'constexpr uint8_t gen_of(const VcnEncodeContext& ctx) { return static_cast<uint8_t>(ctx.generation); }',
       '}  // namespace', '',
       'VcnEncodeCommands vcn_encode_commands(VcnEncodeGeneration generation) {',
       '  VcnEncodeCommands c;',
       '  switch (generation) {']
for g in GENERATIONS:
    cpp.append('    case VcnEncodeGeneration::Vcn%d:' % g)
    for cmd in SELECTION:
        v = identifier(cmd, g)
        if v:
            cpp.append('      c.%s = 0x%08Xu;' % (cmd, v))
    cpp.append('      return c;')
cpp.append('  }')
cpp.append('  return c;')
cpp.append('}')
cpp.append('')

for kind in order:
    pk = kinds[kind]
    name = struct_name(kind)
    first, last = first_generation(pk), last_generation(pk)
    hpp.append('// %s: %s' % (name, '; '.join('VCN %d+: %s' % (g, c) for g, _, c in pk.variants)))
    hpp.append('struct %s {' % name)
    if pk.payload_view:
        hpp.append('  ArrayView<const uint32_t> instructions;   // the instruction stream that follows the header')
    for ctype, fname, count, gens in pk.fields:
        note = '   // %s' % gens_text(g for g in GENERATIONS if any(v[0] <= g for v in pk.variants) and
                                    max(v[0] for v in pk.variants if v[0] <= g) in gens and first <= g <= last)
        if count:
            hpp.append('  %s %s[%d] = {};%s' % (ctype, fname, count, note))
        else:
            default = '0xFFFFFFFFu' if fname == 'reconstructed_picture_index_unused' else '0'
            hpp.append('  %s %s = %s;%s' % (ctype, fname, default, note))
    hpp.append('};')
    hpp.append('inline constexpr VcnEncodeGeneration first_generation(const %s&) { return VcnEncodeGeneration::Vcn%d; }' % (name, first))
    hpp.append('inline constexpr VcnEncodeGeneration last_generation(const %s&) { return VcnEncodeGeneration::Vcn%d; }' % (name, last))
    hpp.append('[[nodiscard]] bool emit(DwordWriter& w, const %s& p, const VcnEncodeContext& ctx);' % name)
    hpp.append('')

    uses_p = any('p.' in l for _, b, _ in pk.variants for l in b) or pk.payload_view or pk.variants[0][2] == 'preset_mode'
    uses_ctx_std = any('ctx.standard' in l for _, b, _ in pk.variants for l in b)
    cpp.append('bool emit(DwordWriter& w, const %s& p, const VcnEncodeContext& ctx) {' % name)
    if not uses_p:
        cpp.append('  (void)p;')
    cpp.append('  const uint8_t gen = gen_of(ctx);')
    cpp.append('  if (gen < %d || gen > %d) [[unlikely]] return false;' % (first, last))
    cmd = pk.variants[0][2]
    assert all(v[2] == cmd for v in pk.variants), kind
    c = command_of(cmd)
    if c:
        cpp.append('  const uint32_t command = vcn_encode_commands(ctx.generation).%s;' % c)
    elif cmd == 'preset_mode':
        pk_field = '  const uint32_t command = p.preset_mode;'
        hpp_index = hpp.index('struct %s {' % name)
        hpp.insert(hpp_index + 1, '  uint32_t preset_mode = kRencodeIbOpSetBalanceEncodingMode;   // RENCODE_IB_OP_SET_*_ENCODING_MODE')
        cpp.append(pk_field)
        cpp.append('  if (p.preset_mode < kRencodeIbOpSetSpeedEncodingMode || p.preset_mode > kRencodeIbOpSetHighQualityEncodingMode) [[unlikely]] {')
        cpp.append('    return false;')
        cpp.append('  }')
    else:
        cpp.append('  const uint32_t command = k%s;' % pascal(cmd))
    cpp.append('  const uint64_t start = w.position();')
    cpp.append('  w.put(0);')
    cpp.append('  w.put(command);')
    variants = list(reversed(pk.variants))
    if len(variants) == 1:
        cpp.extend(variants[0][1])
    else:
        for n, (g, body, _) in enumerate(variants):
            if n == 0:
                cpp.append('  if (gen >= %d) {' % g)
            elif n < len(variants) - 1:
                cpp.append('  } else if (gen >= %d) {' % g)
            else:
                cpp.append('  } else {')
            cpp.extend('  ' + l for l in body)
        cpp.append('  }')
    cpp.append('  return finish_packet(w, start);')
    cpp.append('}')
    cpp.append('')

hpp.append('inline constexpr uint32_t kVcnEncodeGeneratedKinds = %d;' % len(order))
hpp.append('')
hpp.append('}  // namespace hardware::amd_video::encode')
hpp.append('')
cpp.append('}  // namespace hardware::amd_video::encode')
cpp.append('')
open(os.path.join(root, 'AmdVideoVcnEncodePackets.hpp'), 'w').write('\n'.join(hpp))
open(os.path.join(root, 'AmdVideoVcnEncodePackets.cpp'), 'w').write('\n'.join(cpp))
print('AmdVideoVcnEncodePackets: %d packet kinds, %d tables' % (len(order), sum(len(kinds[k].variants) for k in order)))
