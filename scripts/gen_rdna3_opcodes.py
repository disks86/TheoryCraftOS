#!/usr/bin/env python3
"""Generates src/Hardware/GraphicsProcessingUnit/AMD/Rdna3/Rdna3Opcodes.inc: the opcode numbers of the RDNA 3 / 3.5 (graphics 11, gfx1151 for Strix
Halo) instructions the shader compiler and the emulator use.

  gen_rdna3_opcodes.py [llvm-mc]

The numbers are not typed in: each instruction is assembled by LLVM's AMDGPU assembler (llvm-mc -triple=amdgcn -mcpu=gfx1151) and the opcode field of
its format is cut out of the encoding. The same assembler is the oracle of tests/Rdna3IsaTest.cpp (scripts/gen_rdna3_fixtures.py).
"""
import re
import subprocess
import sys

MC = sys.argv[1] if len(sys.argv) > 1 else 'llvm-mc-19'

SOP1 = ['s_mov_b32', 's_not_b32', 's_cmov_b32', 's_and_saveexec_b32', 's_or_saveexec_b32', 's_xor_saveexec_b32', 's_and_not1_saveexec_b32',
        's_wqm_b32']
SOP1_64 = ['s_mov_b64']
SOP2 = ['s_add_u32', 's_sub_u32', 's_add_i32', 's_sub_i32', 's_addc_u32', 's_subb_u32', 's_min_i32', 's_min_u32', 's_max_i32', 's_max_u32', 's_and_b32',
        's_or_b32', 's_xor_b32', 's_and_not1_b32', 's_or_not1_b32', 's_nand_b32', 's_nor_b32', 's_lshl_b32', 's_lshr_b32', 's_ashr_i32', 's_mul_i32',
        's_cselect_b32', 's_bfe_u32']
SOPK = ['s_movk_i32', 's_addk_i32', 's_mulk_i32', 's_cmovk_i32', 's_waitcnt_vscnt', 's_waitcnt_expcnt']
SOPC = ['s_cmp_eq_i32', 's_cmp_lg_i32', 's_cmp_gt_i32', 's_cmp_ge_i32', 's_cmp_lt_i32', 's_cmp_le_i32', 's_cmp_eq_u32', 's_cmp_lg_u32', 's_cmp_gt_u32',
        's_cmp_ge_u32', 's_cmp_lt_u32', 's_cmp_le_u32']
SOPP_NOARG = ['s_nop', 's_endpgm', 's_barrier']
SOPP_LABEL = ['s_branch', 's_cbranch_scc0', 's_cbranch_scc1', 's_cbranch_vccz', 's_cbranch_vccnz', 's_cbranch_execz', 's_cbranch_execnz']
SMEM = {'s_load_b32': 's0, s[4:5]', 's_load_b64': 's[0:1], s[4:5]', 's_load_b128': 's[0:3], s[4:5]', 's_load_b256': 's[0:7], s[4:5]',
        's_load_b512': 's[0:15], s[4:5]', 's_buffer_load_b32': 's0, s[4:7]', 's_buffer_load_b64': 's[0:1], s[4:7]',
        's_buffer_load_b128': 's[0:3], s[4:7]', 's_buffer_load_b256': 's[0:7], s[4:7]', 's_buffer_load_b512': 's[0:15], s[4:7]'}
VOP1 = ['v_nop', 'v_mov_b32', 'v_cvt_i32_f32', 'v_cvt_u32_f32', 'v_cvt_f32_i32', 'v_cvt_f32_u32', 'v_fract_f32', 'v_trunc_f32', 'v_ceil_f32',
        'v_rndne_f32', 'v_floor_f32', 'v_exp_f32', 'v_log_f32', 'v_rcp_f32', 'v_rsq_f32', 'v_sqrt_f32', 'v_sin_f32', 'v_cos_f32', 'v_not_b32',
        'v_readfirstlane_b32', 'v_rcp_iflag_f32']
VOP2 = ['v_cndmask_b32', 'v_add_f32', 'v_sub_f32', 'v_subrev_f32', 'v_mul_f32', 'v_min_f32', 'v_max_f32', 'v_min_i32', 'v_max_i32', 'v_min_u32',
        'v_max_u32', 'v_lshrrev_b32', 'v_ashrrev_i32', 'v_lshlrev_b32', 'v_and_b32', 'v_or_b32', 'v_xor_b32', 'v_fmac_f32', 'v_add_nc_u32',
        'v_sub_nc_u32', 'v_subrev_nc_u32', 'v_mul_i32_i24', 'v_mul_u32_u24', 'v_add_co_ci_u32', 'v_cvt_pk_rtz_f16_f32']
VOP2_LIT = ['v_fmamk_f32', 'v_fmaak_f32']
CMP_F = ['f', 'lt', 'eq', 'le', 'gt', 'lg', 'ge', 'o', 'u', 'nge', 'nlg', 'ngt', 'nle', 'neq', 'nlt', 't']
CMP_I = ['f', 'lt', 'eq', 'le', 'gt', 'ne', 'ge', 't']
VOP3 = ['v_fma_f32', 'v_mad_i32_i24', 'v_mad_u32_u24', 'v_min3_f32', 'v_max3_f32', 'v_med3_f32', 'v_bfe_u32', 'v_bfe_i32', 'v_bfi_b32',
        'v_cubeid_f32', 'v_cubesc_f32', 'v_cubetc_f32', 'v_cubema_f32']
VOP3_2 = ['v_mul_lo_u32', 'v_mul_hi_u32', 'v_mbcnt_lo_u32_b32', 'v_ldexp_f32']
VINTERP = ['v_interp_p10_f32', 'v_interp_p2_f32']
MUBUF = ['buffer_load_format_x', 'buffer_load_format_xy', 'buffer_load_format_xyz', 'buffer_load_format_xyzw', 'buffer_load_b32', 'buffer_load_b64',
         'buffer_load_b96', 'buffer_load_b128', 'buffer_store_b32', 'buffer_store_b64', 'buffer_store_b96', 'buffer_store_b128',
         'buffer_store_format_xyzw']
GLOBAL = ['global_load_b32', 'global_load_b64', 'global_load_b128', 'global_store_b32', 'global_store_b64', 'global_store_b128']
MIMG = ['image_load', 'image_sample', 'image_sample_l', 'image_sample_b', 'image_sample_lz', 'image_sample_d', 'image_sample_c',
        'image_get_resinfo']

lines = []   # (name, format, asm)
def add(name, fmt, asm): lines.append((name, fmt, asm))
for m in SOP1: add(m, 'SOP1', '%s s0, s1' % m)
for m in SOP1_64: add(m, 'SOP1', '%s s[0:1], s[2:3]' % m)
for m in SOP2: add(m, 'SOP2', '%s s0, s1, s2' % m)
for m in SOPK: add(m, 'SOPK', ('%s null, 0x0' % m) if m in ('s_waitcnt_vscnt', 's_waitcnt_expcnt') else '%s s0, 0x1234' % m)
for m in SOPC: add(m, 'SOPC', '%s s0, s1' % m)
for m in SOPP_NOARG: add(m, 'SOPP', 's_nop 0' if m == 's_nop' else m)
for m in SOPP_LABEL: add(m, 'SOPP', '%s 1' % m)
add('s_waitcnt', 'SOPP', 's_waitcnt vmcnt(0)')
add('s_sendmsg', 'SOPP', 's_sendmsg sendmsg(MSG_GS_ALLOC_REQ)')
add('s_setprio', 'SOPP', 's_setprio 2')
add('s_waitcnt_depctr', 'SOPP', 's_waitcnt_depctr 0xfff')
for m, a in SMEM.items(): add(m, 'SMEM', '%s %s, 0x10' % (m, a))
for m in VOP1:
    add(m, 'VOP1', m if m == 'v_nop' else ('%s s0, v1' % m if m == 'v_readfirstlane_b32' else '%s v0, v1' % m))
for m in VOP2:
    if m == 'v_cndmask_b32': a = '%s v0, v1, v2, vcc_lo' % m
    elif m == 'v_add_co_ci_u32': a = '%s v0, vcc_lo, v1, v2, vcc_lo' % m
    else: a = '%s v0, v1, v2' % m
    add(m, 'VOP2', a)
add('v_fmamk_f32', 'VOP2', 'v_fmamk_f32 v0, v1, 0x3f800000, v2')
add('v_fmaak_f32', 'VOP2', 'v_fmaak_f32 v0, v1, v2, 0x3f800000')
for c in CMP_F: add('v_cmp_%s_f32' % c, 'VOPC', 'v_cmp_%s_f32 vcc_lo, v1, v2' % c)
add('v_cmp_class_f32', 'VOPC', 'v_cmp_class_f32 vcc_lo, v1, v2')
for c in CMP_I:
    add('v_cmp_%s_i32' % c, 'VOPC', 'v_cmp_%s_i32 vcc_lo, v1, v2' % c)
    add('v_cmp_%s_u32' % c, 'VOPC', 'v_cmp_%s_u32 vcc_lo, v1, v2' % c)
for m in VOP3: add(m, 'VOP3', '%s v0, v1, v2, v3' % m)
for m in VOP3_2: add(m, 'VOP3', '%s v0, v1, v2' % m)
add('v_add_co_u32', 'VOP3', 'v_add_co_u32 v0, s2, v1, v2')
add('v_mad_u64_u32', 'VOP3', 'v_mad_u64_u32 v[0:1], s2, v1, v2, v[4:5]')
for m in VINTERP: add(m, 'VINTERP', '%s v0, v1, v2, v3' % m)
add('lds_param_load', 'LDSDIR', 'lds_param_load v0, attr0.x')
add('lds_direct_load', 'LDSDIR', 'lds_direct_load v0')
for m in MUBUF:
    suffix = m.split('_')[-1]
    n = {'x': 1, 'xy': 2, 'xyz': 3, 'xyzw': 4, 'b32': 1, 'b64': 2, 'b96': 3, 'b128': 4}[suffix]
    data = 'v0' if n == 1 else 'v[0:%d]' % (n - 1)
    add(m, 'MUBUF', '%s %s, v4, s[8:11], 0 idxen' % (m, data))
for m in GLOBAL:
    n = {'b32': 1, 'b64': 2, 'b128': 4}[m.split('_')[-1]]
    data = 'v0' if n == 1 else 'v[0:%d]' % (n - 1)
    add(m, 'GLOBAL', ('%s %s, v[4:5], off' % (m, data)) if 'load' in m else ('%s v[4:5], %s, off' % (m, data)))
for m in MIMG:
    if m == 'image_load': a = '%s v[0:3], v[4:5], s[8:15] dmask:0xf dim:SQ_RSRC_IMG_2D' % m
    elif m == 'image_get_resinfo': a = 'image_get_resinfo v[0:3], v4, s[8:15] dmask:0xf dim:SQ_RSRC_IMG_2D'
    else:
        regs = {'image_sample_l': 'v[4:6]', 'image_sample_b': 'v[4:6]', 'image_sample_c': 'v[4:6]', 'image_sample_d': 'v[4:9]'}.get(m, 'v[4:5]')
        a = '%s v[0:3], %s, s[8:15], s[12:15] dmask:0xf dim:SQ_RSRC_IMG_2D' % (m, regs)
    add(m, 'MIMG', a)

src = '\n'.join(a for _, _, a in lines) + '\n'
out = subprocess.run([MC, '-triple=amdgcn', '-mcpu=gfx1151', '-show-encoding'], input=src, capture_output=True, text=True)
if out.returncode != 0:
    sys.exit(out.stderr)
encs = []
for l in out.stdout.splitlines():
    m = re.search(r'encoding: \[([^\]]*)\]', l)
    if m: encs.append(bytes(int(x, 16) for x in m.group(1).split(',')))
if len(encs) != len(lines):
    sys.exit('got %d encodings for %d lines' % (len(encs), len(lines)))

def w(b, i=0): return int.from_bytes(b[i:i + 4], 'little')
# The opcode field and the bits that name the format in word 0 (mask, value), for graphics 11.
fields = {
    'SOP1': lambda x: (x >> 8) & 0xFF, 'SOP2': lambda x: (x >> 23) & 0x7F, 'SOPK': lambda x: (x >> 23) & 0x1F, 'SOPC': lambda x: (x >> 16) & 0x7F,
    'SOPP': lambda x: (x >> 16) & 0x7F, 'SMEM': lambda x: (x >> 18) & 0xFF, 'VOP1': lambda x: (x >> 9) & 0xFF, 'VOP2': lambda x: (x >> 25) & 0x3F,
    'VOPC': lambda x: (x >> 17) & 0xFF, 'VOP3': lambda x: (x >> 16) & 0x3FF, 'VINTERP': lambda x: (x >> 16) & 0x7F, 'LDSDIR': lambda x: (x >> 20) & 0x3,
    'MUBUF': lambda x: (x >> 18) & 0xFF, 'GLOBAL': lambda x: (x >> 18) & 0x7F, 'MIMG': lambda x: (x >> 18) & 0xFF,
}
tops = {
    'SOP1': (0xFF800000, 0xBE800000), 'SOP2': (0xC0000000, 0x80000000), 'SOPK': (0xF0000000, 0xB0000000), 'SOPC': (0xFF800000, 0xBF000000),
    'SOPP': (0xFF800000, 0xBF800000), 'SMEM': (0xFC000000, 0xF4000000), 'VOP1': (0xFE000000, 0x7E000000), 'VOP2': (0x80000000, 0x00000000),
    'VOPC': (0xFE000000, 0x7C000000), 'VOP3': (0xFC000000, 0xD4000000), 'VINTERP': (0xFF800000, 0xCD000000), 'LDSDIR': (0xFFC00000, 0xCE000000),
    'MUBUF': (0xFC000000, 0xE0000000), 'GLOBAL': (0xFC000000, 0xDC000000), 'MIMG': (0xFC000000, 0xF0000000),
}
groups = {}
for (name, fmt, asm), e in zip(lines, encs):
    x = w(e)
    mask, val = tops[fmt]
    if (x & mask) != val:
        sys.exit('%s (%s) assembled to %08x, not %s' % (name, asm, x, fmt))
    if fmt == 'GLOBAL' and ((x >> 16) & 3) != 2:
        sys.exit('%s is not a global instruction (seg %d)' % (name, (x >> 16) & 3))
    groups.setdefault(fmt, []).append((name, fields[fmt](x)))
with open('src/Hardware/GraphicsProcessingUnit/AMD/Rdna3/Rdna3Opcodes.inc', 'w') as f:
    f.write('// Generated by scripts/gen_rdna3_opcodes.py from the encodings of llvm-mc (-triple=amdgcn -mcpu=gfx1151). Do not edit.\n')
    for fmt in ['SOP1', 'SOP2', 'SOPK', 'SOPC', 'SOPP', 'SMEM', 'VOP1', 'VOP2', 'VOPC', 'VOP3', 'VINTERP', 'LDSDIR', 'MUBUF', 'GLOBAL', 'MIMG']:
        f.write('enum class %s : uint16_t {\n' % fmt.capitalize() + ''.join('  %s = 0x%X,\n' % (n, v) for n, v in groups.get(fmt, [])) + '};\n')
print('gen_rdna3_opcodes: %d instructions' % len(lines))
