#!/usr/bin/env python3
# Writes AmdNavi3xRenderRegisters.hpp beside this script from docs/Hardware/AMD/Navi3x.Registers.md: the render-state, ring, preamble and
# descriptor-word registers that sections 11.3 to 11.7 and 16.3 of Navi3x.md program, with their byte offsets, PM4 register space, the
# dword index inside that space and every named field. Run from anywhere:
#   python3 -I src/Hardware/GraphicsProcessingUnit/AMD/Navi3x/generate_render_registers.py
#
# Rules:
# - "same fields as X" takes X's fields.
# - A register whose fields differ on GFX11.5 (the companion's "registers whose fields differ" table) also gets the GFX11.5 fields in a
#   nested `Gfx115` struct; a field of the same name and place in both is in both.
# - A register the companion says GFX11.5 does not have is refused: none of the registers below may be one.
# - The descriptor words (database offsets 0x8F00 and 0xA000) go into namespace `desc` with their word index, not a register space.
import os, re

root = os.path.dirname(os.path.abspath(__file__))
repo = os.path.normpath(os.path.join(root, '../../../../..'))
md = open(os.path.join(repo, 'docs/Hardware/AMD/Navi3x.Registers.md')).read()
LICENCE = open(os.path.join(root, 'AmdNavi3xGc.hpp')).read().split('*/', 1)[0] + '*/'

WANTED = [
    # 11.3 / 11.4 colour target 0 (target n adds 0x3C x n, or 4 x n for the _EXT, ATTRIB2 and ATTRIB3 registers).
    'CB_COLOR0_BASE', 'CB_COLOR0_VIEW', 'CB_COLOR0_INFO', 'CB_COLOR0_ATTRIB', 'CB_COLOR0_FDCC_CONTROL', 'CB_COLOR0_DCC_BASE',
    'CB_COLOR0_BASE_EXT', 'CB_COLOR0_DCC_BASE_EXT', 'CB_COLOR0_ATTRIB2', 'CB_COLOR0_ATTRIB3', 'CB_COLOR1_BASE', 'CB_COLOR1_BASE_EXT',
    # 11.4 depth / stencil.
    'DB_Z_INFO', 'DB_STENCIL_INFO', 'DB_DEPTH_VIEW', 'DB_DEPTH_SIZE_XY', 'DB_Z_READ_BASE', 'DB_Z_WRITE_BASE', 'DB_STENCIL_READ_BASE',
    'DB_STENCIL_WRITE_BASE', 'DB_Z_READ_BASE_HI', 'DB_Z_WRITE_BASE_HI', 'DB_STENCIL_READ_BASE_HI', 'DB_STENCIL_WRITE_BASE_HI',
    'DB_HTILE_DATA_BASE', 'DB_HTILE_DATA_BASE_HI', 'DB_HTILE_SURFACE',
    # 16.3 export conflict.
    'DB_SHADER_CONTROL',
    # 11.5 rings.
    'SPI_GS_THROTTLE_CNTL1', 'SPI_GS_THROTTLE_CNTL2', 'SPI_ATTRIBUTE_RING_BASE', 'SPI_ATTRIBUTE_RING_SIZE', 'VGT_TF_RING_SIZE',
    'VGT_HS_OFFCHIP_PARAM', 'VGT_TF_MEMORY_BASE', 'VGT_TF_MEMORY_BASE_HI', 'SPI_TMPRING_SIZE', 'COMPUTE_TMPRING_SIZE',
    'COMPUTE_DISPATCH_SCRATCH_BASE_LO', 'COMPUTE_DISPATCH_SCRATCH_BASE_HI',
    # 11.7 compute preamble (SE0..3 are COMPUTE_DESTINATION_EN_SE0..3 in the companion).
    'COMPUTE_PGM_HI', 'COMPUTE_DESTINATION_EN_SE0', 'COMPUTE_DESTINATION_EN_SE1', 'COMPUTE_DESTINATION_EN_SE2',
    'COMPUTE_DESTINATION_EN_SE3', 'COMPUTE_STATIC_THREAD_MGMT_SE4', 'COMPUTE_STATIC_THREAD_MGMT_SE5', 'COMPUTE_STATIC_THREAD_MGMT_SE6',
    'COMPUTE_STATIC_THREAD_MGMT_SE7', 'COMPUTE_USER_ACCUM_0', 'COMPUTE_USER_ACCUM_1', 'COMPUTE_USER_ACCUM_2', 'COMPUTE_USER_ACCUM_3',
    'COMPUTE_DISPATCH_INTERLEAVE', 'COMPUTE_DISPATCH_TUNNEL', 'TA_CS_BC_BASE_ADDR', 'TA_CS_BC_BASE_ADDR_HI',
    # 11.7 graphics preamble.
    'SPI_SHADER_PGM_RSRC3_PS', 'SPI_SHADER_REQ_CTRL_PS', 'PA_SC_SCREEN_SCISSOR_TL', 'PA_SC_SCREEN_SCISSOR_BR',
    'PA_SC_GENERIC_SCISSOR_TL', 'PA_SC_GENERIC_SCISSOR_BR', 'PA_SC_TILE_STEERING_OVERRIDE', 'SX_PS_DOWNCONVERT_CONTROL',
    'VGT_HOS_MAX_TESS_LEVEL', 'VGT_HOS_MIN_TESS_LEVEL', 'VGT_ESGS_RING_ITEMSIZE', 'VGT_TESS_DISTRIBUTION', 'PA_SC_BINNER_CNTL_1',
    'PA_SC_BINNER_CNTL_2', 'PA_SC_NGG_MODE_CNTL', 'GE_MIN_VTX_INDX', 'GE_INDX_OFFSET', 'GE_MAX_VTX_INDX', 'GE_MULTI_PRIM_IB_RESET_EN',
    'DB_RMI_L2_CACHE_CONTROL', 'CB_RMI_GL2_CACHE_CONTROL',
    # The GFX10.3 preamble part GFX11 keeps (Navi1x.md 11.6).
    'SPI_SHADER_USER_ACCUM_PS_0', 'SPI_SHADER_USER_ACCUM_PS_1', 'SPI_SHADER_USER_ACCUM_PS_2', 'SPI_SHADER_USER_ACCUM_PS_3',
    'SPI_SHADER_USER_ACCUM_ESGS_0', 'SPI_SHADER_USER_ACCUM_ESGS_1', 'SPI_SHADER_USER_ACCUM_ESGS_2', 'SPI_SHADER_USER_ACCUM_ESGS_3',
    'SPI_SHADER_USER_ACCUM_LSHS_0', 'SPI_SHADER_USER_ACCUM_LSHS_1', 'SPI_SHADER_USER_ACCUM_LSHS_2', 'SPI_SHADER_USER_ACCUM_LSHS_3',
    'SPI_SHADER_PGM_HI_ES', 'SPI_SHADER_PGM_HI_LS', 'SPI_SHADER_PGM_RSRC3_HS', 'TA_BC_BASE_ADDR', 'TA_BC_BASE_ADDR_HI',
    'PA_SU_SMALL_PRIM_FILTER_CNTL', 'VGT_INSTANCE_BASE_ID', 'GE_STEREO_CNTL', 'GE_USER_VGPR_EN', 'PA_SU_LINE_STIPPLE_VALUE',
    'PA_SC_LINE_STIPPLE_STATE', 'SPI_GFX_SCRATCH_BASE_LO', 'SPI_GFX_SCRATCH_BASE_HI',
    # The 3D device (G8): the NGG primitive shader and pixel shader program registers (Navi1x.md 11.1 to 11.3, the GFX10.3 model of
    # Navi3x.md 11), their user data (register n of a stage is the _0 register + 4 n), the pixel-shader interface.
    'SPI_SHADER_PGM_LO_ES', 'SPI_SHADER_PGM_RSRC1_GS', 'SPI_SHADER_PGM_RSRC2_GS', 'SPI_SHADER_PGM_RSRC3_GS', 'SPI_SHADER_PGM_RSRC4_GS',
    'SPI_SHADER_USER_DATA_GS_0', 'SPI_SHADER_PGM_LO_PS', 'SPI_SHADER_PGM_HI_PS', 'SPI_SHADER_PGM_RSRC1_PS', 'SPI_SHADER_PGM_RSRC2_PS',
    'SPI_SHADER_PGM_RSRC4_PS', 'SPI_SHADER_USER_DATA_PS_0', 'VGT_SHADER_STAGES_EN', 'GE_CNTL', 'GE_MAX_OUTPUT_PER_SUBGROUP',
    'GE_NGG_SUBGRP_CNTL', 'GE_PC_ALLOC', 'VGT_PRIMITIVEID_EN', 'VGT_GS_MAX_VERT_OUT', 'VGT_GS_INSTANCE_CNT', 'VGT_GS_OUT_PRIM_TYPE',
    'VGT_PRIMITIVE_TYPE', 'VGT_INDEX_TYPE', 'VGT_DRAW_INITIATOR', 'VGT_REUSE_OFF', 'SPI_VS_OUT_CONFIG', 'SPI_SHADER_IDX_FORMAT',
    'SPI_SHADER_POS_FORMAT', 'PA_CL_VS_OUT_CNTL', 'PA_CL_NGG_CNTL', 'SPI_PS_INPUT_ENA', 'SPI_PS_INPUT_ADDR', 'SPI_PS_IN_CONTROL',
    'SPI_PS_INPUT_CNTL_0', 'SPI_BARYC_CNTL', 'SPI_INTERP_CONTROL_0', 'SPI_SHADER_COL_FORMAT', 'SPI_SHADER_Z_FORMAT',
    # Navi1x.md 11.14: viewport, guard band, scissors, rasteriser, depth / stencil, colour and blend (blend n: _0 + 4 n; SX_MRTn: + 4 n).
    'PA_CL_VPORT_XSCALE', 'PA_CL_VPORT_XOFFSET', 'PA_CL_VPORT_YSCALE', 'PA_CL_VPORT_YOFFSET', 'PA_CL_VPORT_ZSCALE',
    'PA_CL_VPORT_ZOFFSET', 'PA_SC_VPORT_ZMIN_0', 'PA_SC_VPORT_ZMAX_0', 'PA_CL_VTE_CNTL', 'PA_SU_VTX_CNTL',
    'PA_SU_HARDWARE_SCREEN_OFFSET', 'PA_CL_GB_VERT_CLIP_ADJ', 'PA_CL_GB_VERT_DISC_ADJ', 'PA_CL_GB_HORZ_CLIP_ADJ',
    'PA_CL_GB_HORZ_DISC_ADJ', 'PA_SC_VPORT_SCISSOR_0_TL', 'PA_SC_VPORT_SCISSOR_0_BR', 'PA_SC_WINDOW_SCISSOR_TL',
    'PA_SC_WINDOW_SCISSOR_BR', 'PA_SC_WINDOW_OFFSET', 'PA_SC_CLIPRECT_RULE', 'PA_SC_MODE_CNTL_0', 'PA_SC_MODE_CNTL_1',
    'PA_SC_AA_CONFIG', 'PA_SC_AA_MASK_X0Y0_X1Y0', 'PA_SC_AA_MASK_X0Y1_X1Y1', 'PA_SC_EDGERULE', 'PA_SU_SC_MODE_CNTL', 'PA_CL_CLIP_CNTL',
    'PA_SU_POINT_SIZE', 'PA_SU_POINT_MINMAX', 'PA_SU_LINE_CNTL', 'PA_SC_LINE_CNTL', 'DB_DEPTH_CONTROL', 'DB_STENCIL_CONTROL',
    'DB_STENCILREFMASK', 'DB_STENCILREFMASK_BF', 'DB_RENDER_CONTROL', 'DB_RENDER_OVERRIDE', 'DB_COUNT_CONTROL', 'DB_EQAA',
    'DB_ALPHA_TO_MASK', 'CB_TARGET_MASK', 'CB_SHADER_MASK', 'CB_COLOR_CONTROL', 'CB_BLEND0_CONTROL', 'CB_BLEND_RED', 'CB_BLEND_GREEN',
    'CB_BLEND_BLUE', 'CB_BLEND_ALPHA', 'SX_PS_DOWNCONVERT', 'SX_BLEND_OPT_EPSILON', 'SX_BLEND_OPT_CONTROL', 'SX_MRT0_BLEND_OPT',
]
DESCRIPTORS = ['SQ_BUF_RSRC_WORD%d' % i for i in range(4)] + ['SQ_IMG_SAMP_WORD%d' % i for i in range(4)] + \
              ['SQ_IMG_RSRC_WORD%d' % i for i in range(8)]
ENUMS = ['VGT_EVENT_TYPE', 'GFX11_FORMAT', 'ColorFormat', 'SurfaceNumber', 'SurfaceSwap', 'ZFormat', 'StencilFormat', 'WritePolicy',
         'ReadPolicy', 'SQ_BUF_RSRC_WORD3__OOB_SELECT', 'SQ_IMG_RSRC_WORD3__BC_SWIZZLE',
         # The 3D device (G8).
         'VGT_STAGES_ES_EN', 'SPI_SHADER_FORMAT', 'SPI_SHADER_EX_FORMAT', 'ZOrder', 'CBMode', 'BlendOp', 'CombFunc', 'CompareFrag',
         'StencilOp', 'VGT_DI_PRIM_TYPE', 'VGT_GS_OUTPRIM_TYPE', 'VGT_INDEX_TYPE_MODE', 'VGT_DI_SOURCE_SELECT', 'SX_BLEND_OPT',
         'SX_OPT_COMB_FCN', 'SX_DOWNCONVERT_FORMAT', 'SX_BLEND_OPT_EPSILON__MRT0_EPSILON', 'QUANT_MODE', 'PA_SU_VTX_CNTL__ROUND_MODE',
         'OreoMode']

sections = {}
for chunk in re.split(r'^## ', md, flags=re.M)[1:]:
    sections[chunk.split('\n', 1)[0].strip()] = chunk


def parse_fields(text):
    fields = []
    for f in re.finditer(r'`(\w+)` \[(\d+)(?::(\d+))?\]', text):
        hi = int(f.group(2))
        lo = int(f.group(3)) if f.group(3) is not None else hi
        fields.append((f.group(1), lo, hi - lo + 1))
    return fields


def parse_table(chunk):
    regs = {}
    for line in chunk.split('\n'):
        m = re.match(r'^\| (0x[0-9A-F]+) \| ([A-Z0-9_]+) \| (.*) \|$', line)
        if m:
            regs[m.group(2)] = (int(m.group(1), 16), m.group(3))
    return regs


main = {}
for title, chunk in sections.items():
    if title.startswith('GFX11.5 differences') or title.startswith('Enumerations'):
        continue
    main.update(parse_table(chunk))
differ = parse_table(sections['GFX11.5 differences: registers whose fields differ'])
missing115 = set(re.findall(r'^\| 0x[0-9A-F]+ \| ([A-Z0-9_]+) \|$', sections['GFX11.5 differences: registers of GFX11 that GFX11.5 does not have'],
                            flags=re.M))


def fields_of(name, table):
    offset, text = table[name]
    m = re.match(r'same fields as ([A-Z0-9_]+)', text)
    if m:
        return fields_of(m.group(1), main)
    return parse_fields(text)


def camel(name):
    return ''.join(p[:1].upper() + p[1:].lower() for p in name.split('_'))


# A field named like one of the register constants (SPI_PS_INPUT_CNTL_n.OFFSET) takes a `Field` suffix.
RESERVED = {'kOffset', 'kSpace', 'kIndex', 'kWord'}


def kname(field):
    name = 'k' + camel(field)
    return name + 'Field' if name in RESERVED else name


def space(offset):
    if 0x8000 <= offset < 0xB000:
        return 'kConfig', 0x8000
    if 0xB000 <= offset < 0xC000:
        return 'kSh', 0xB000
    if 0x28000 <= offset < 0x30000:
        return 'kContext', 0x28000
    if 0x30000 <= offset < 0x40000:
        return 'kUconfig', 0x30000
    raise SystemExit('register outside the PM4 spaces: 0x%X' % offset)


def emit_fields(out, fields, indent):
    seen = set()
    for name, lo, bits in fields:
        assert name not in seen, name
        seen.add(name)
        out.append('%sstatic constexpr Field %s{%d, %d};' % (indent, kname(name), lo, bits))


lines = [LICENCE, '',
         '// The render-state, ring, preamble and descriptor-word registers of Navi3x.md sections 11.3 to 11.7 and 16.3, from',
         '// docs/Hardware/AMD/Navi3x.Registers.md. Generated by generate_render_registers.py beside this file; do not edit.',
         '// `kOffset` is the byte address, `kSpace` the PM4 register space and `kIndex` the dword index inside it (what SET_*_REG takes).',
         '// A register whose fields differ on GFX11.5 carries those in a nested `Gfx115`.',
         '#pragma once', '#include <stdint.h>', '#include "Hardware/Driver/RegisterSpace.hpp"',
         '#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCorePm4.hpp"', '',
         'namespace hardware::amd_navi3x::reg::render {', '', 'using Field = driver::RegisterField;',
         'using Space = amd_core::pm4::RegisterSpace;', '']
for name in WANTED:
    assert name in main, name
    assert name not in missing115, name
    offset, _ = main[name]
    sp, base = space(offset)
    lines.append('struct %s {' % camel(name))
    lines.append('  static constexpr uint32_t kOffset = 0x%05X;' % offset)
    lines.append('  static constexpr Space kSpace = Space::%s;' % sp)
    lines.append('  static constexpr uint32_t kIndex = 0x%X;' % ((offset - base) // 4))
    emit_fields(lines, fields_of(name, main), '  ')
    if name in differ:
        assert differ[name][0] == offset, name
        lines.append('  struct Gfx115 {')
        emit_fields(lines, fields_of(name, differ), '    ')
        lines.append('  };')
    lines.append('};')
lines += ['', 'namespace desc {']
for name in DESCRIPTORS:
    assert name in main, name
    offset, _ = main[name]
    base = 0x8F30 if name.startswith('SQ_IMG_SAMP') else (0x8F00 if name.startswith('SQ_BUF') else 0xA000)
    lines.append('struct %s {' % camel(name))
    lines.append('  static constexpr uint32_t kWord = %d;' % ((offset - base) // 4))
    emit_fields(lines, fields_of(name, main), '  ')
    lines.append('};')
lines.append('}  // namespace desc')

# Enumerations (VGT_EVENT_TYPE: the event numbers of EVENT_WRITE and RELEASE_MEM).
enum_chunk = sections['Enumerations']
lines += ['', 'namespace enums {']
for enum in ENUMS:
    m = re.search(r'^\| %s \| (.*) \|$' % enum, enum_chunk, flags=re.M)
    assert m, enum
    space_name = enum if '_' not in enum else camel(enum.replace('__', '_'))
    lines.append('namespace %s {' % space_name)
    names = set()
    for item in m.group(1).split('; '):
        value, label = item.split(' = ')
        label = label.strip()
        if label.upper().startswith('RESERVED'):
            continue
        assert kname(label) not in names, label
        names.add(kname(label))
        lines.append('inline constexpr uint32_t %s = %s;' % (kname(label), value))
    lines.append('}  // namespace %s' % space_name)
lines.append('}  // namespace enums')
lines += ['', '}  // namespace hardware::amd_navi3x::reg::render', '']
open(os.path.join(root, 'AmdNavi3xRenderRegisters.hpp'), 'w').write('\n'.join(lines))
print('AmdNavi3xRenderRegisters.hpp: %d registers, %d descriptor words' % (len(WANTED), len(DESCRIPTORS)))
