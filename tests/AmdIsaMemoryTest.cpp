/*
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
 */

// The AmdIsa memory, interpolation, export and matrix encoders (GcnShaderIsa.md 5.2.5-5.2.10, 5.7, 5.8, 5.9.2, 5.9.3) and the cache-policy
// helpers. Expectations marked "LLVM" are llvm-mc encodings: the GFX8 and GFX11.5 ones as recorded in tests/GcnIsaFixtures.inc and
// tests/Rdna3IsaFixtures.inc, the CDNA, GFX12, GFX12.5 and GFX13 ones from LLVM's MC tests (mai.s, gfx90a_ldst_acc.s, gfx950 and gfx1250
// WMMA tests, gfx12_asm_vbuffer_mubuf.s, gfx12_asm_vflat.s, gfx12_asm_vimage.s, gfx12_asm_vsample.s, gfx12_asm_ds.s, gfx12_asm_exp.s,
// gfx12_asm_vdsdir.s and the GFX13 indexed-resource tests). The others are worked out by hand from the document's field tables, with
// the arithmetic next to them. Then every failure path of the encoders.
#include "FakeAmdIsaHost.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/GcnIsa/AmdIsaAssembler.hpp"

using namespace hardware::amd_isa;
using amdisatest::level;
using amdisatest::TestAllocator;

namespace {

struct Case {
  const char* what;
  IsaTarget target;
  void (*run)(AmdIsaAssembler&);
  uint32_t words[5];
  uint32_t count;
};

IsaTarget lv(GfxLevel l) { return level(l); }
IsaTarget cdna(Cdna c) { return cdna_target(c); }
IsaTarget gfx1251() {
  IsaTarget t = level(GfxLevel::Gfx12_5);
  t.quirks |= kQuirkGfx1251;
  return t;
}

BufferArgs buf(const Operand& vdata, const Operand& vaddr, uint32_t srsrc, const Operand& soffset, uint32_t offset) {
  BufferArgs b;
  b.vdata = vdata;
  b.vaddr = vaddr;
  b.srsrc = srsrc;
  b.soffset = soffset;
  b.offset = offset;
  return b;
}
FlatArgs fl(const Operand& vdst, const Operand& addr, const Operand& data, const Operand& saddr, int32_t offset) {
  FlatArgs f;
  f.vdst = vdst;
  f.addr = addr;
  f.data = data;
  f.saddr = saddr;
  f.offset = offset;
  return f;
}
DsArgs dsa(const Operand& vdst, const Operand& addr, const Operand& data0, const Operand& data1, uint8_t off0, uint8_t off1) {
  DsArgs d;
  d.vdst = vdst;
  d.addr = addr;
  d.data0 = data0;
  d.data1 = data1;
  d.offset0 = off0;
  d.offset1 = off1;
  return d;
}
ExportArgs ex(uint8_t target, uint8_t enable, uint32_t v0, uint32_t v1, uint32_t v2, uint32_t v3) {
  ExportArgs e;
  e.target = target;
  e.enable = enable;
  const uint32_t v[4] = {v0, v1, v2, v3};
  for (uint32_t i = 0; i < 4; ++i)
    if ((enable >> i) & 1u) e.src[i] = vgpr(v[i]);
  return e;
}

// Image address lists (they must outlive the call: the runs below use static arrays).
const Operand kV4V5[] = {vgpr(4), vgpr(5)};
const Operand kV5V6[] = {vgpr(5), vgpr(6)};
const Operand kV5V6V7[] = {vgpr(5), vgpr(6), vgpr(7)};
const Operand kV4V5V6[] = {vgpr(4), vgpr(5), vgpr(6)};
const Operand kV4V9V7[] = {vgpr(4), vgpr(9), vgpr(7)};
const Operand kV16V17[] = {vgpr(16), vgpr(17)};
const Operand kNsa6[] = {vgpr(1), vgpr(9), vgpr(3), vgpr(12), vgpr(5), vgpr(20)};
const Operand kNsa5[] = {vgpr(1), vgpr(9), vgpr(3), vgpr(12), vgpr(5)};
const Operand kV4[] = {vgpr(4)};

ImageArgs img(const Operand& vdata, ArrayView<const Operand> vaddr, uint32_t srsrc, uint32_t ssamp, uint8_t dmask) {
  ImageArgs i;
  i.vdata = vdata;
  i.vaddr = vaddr;
  i.srsrc = srsrc;
  i.ssamp = ssamp;
  i.dmask = dmask;
  return i;
}

const Case kCases[] = {
    // ---- GFX8 (LLVM, polaris10)
    {"buffer_load_format_xyzw v[0:3], v4, s[8:11], 0 idxen", lv(GfxLevel::Gfx8),
     [](AmdIsaAssembler& a) {
       BufferArgs b = buf(vgpr(0), vgpr(4), 8, Operand(), 0);
       b.idxen = true;
       a.mubuf(Mubuf::buffer_load_format_xyzw, b);
     },
     {0xE00C2000u, 0x80020004u}, 2},
    {"buffer_load_format_xyz v[4:6], v0, s[12:15], 0 idxen offset:16", lv(GfxLevel::Gfx8),
     [](AmdIsaAssembler& a) {
       BufferArgs b = buf(vgpr(4), vgpr(0), 12, inline_int(0), 16);
       b.idxen = true;
       a.mubuf(Mubuf::buffer_load_format_xyz, b);
     },
     {0xE0082010u, 0x80030400u}, 2},
    {"buffer_load_dwordx4 v[0:3], v4, s[8:11], s3 offen", lv(GfxLevel::Gfx8),
     [](AmdIsaAssembler& a) {
       BufferArgs b = buf(vgpr(0), vgpr(4), 8, sgpr(3), 0);
       b.offen = true;
       a.mubuf(Mubuf::buffer_load_dwordx4, b);
     },
     {0xE05C1000u, 0x03020004u}, 2},
    {"buffer_load_dword v0, off, s[8:11], 0 offset:4092", lv(GfxLevel::Gfx8),
     [](AmdIsaAssembler& a) { a.mubuf(Mubuf::buffer_load_dword, buf(vgpr(0), Operand(), 8, Operand(), 4092)); }, {0xE0500FFCu, 0x80020000u}, 2},
    {"buffer_load_dword v0, v[1:2], s[8:11], 0 idxen offen glc slc", lv(GfxLevel::Gfx8),
     [](AmdIsaAssembler& a) {
       BufferArgs b = buf(vgpr(0), vgpr(1), 8, Operand(), 0);
       b.idxen = b.offen = true;
       b.cache.glc = b.cache.slc = true;
       a.mubuf(Mubuf::buffer_load_dword, b);
     },
     {0xE0527000u, 0x80020001u}, 2},
    {"buffer_store_dwordx4 v[0:3], v4, s[8:11], 0 offen", lv(GfxLevel::Gfx8),
     [](AmdIsaAssembler& a) {
       BufferArgs b = buf(vgpr(0), vgpr(4), 8, Operand(), 0);
       b.offen = true;
       a.mubuf(Mubuf::buffer_store_dwordx4, b);
     },
     {0xE07C1000u, 0x80020004u}, 2},
    {"image_sample v[0:3], v[4:5], s[8:15], s[12:15] dmask:0xf", lv(GfxLevel::Gfx8),
     [](AmdIsaAssembler& a) { a.mimg(Mimg::image_sample, img(vgpr(0), kV4V5, 8, 12, 0xF)); }, {0xF0800F00u, 0x00620004u}, 2},
    {"image_sample_l v[0:3], v[4:7], s[8:15], s[12:15] dmask:0xf", lv(GfxLevel::Gfx8),
     [](AmdIsaAssembler& a) { a.mimg(Mimg::image_sample_l, img(vgpr(0), kV4, 8, 12, 0xF)); }, {0xF0900F00u, 0x00620004u}, 2},
    {"image_load v[0:3], v[4:5], s[8:15] dmask:0xf unorm", lv(GfxLevel::Gfx8),
     [](AmdIsaAssembler& a) {
       ImageArgs i = img(vgpr(0), kV4V5, 8, 0, 0xF);
       i.unrm = true;
       a.mimg(Mimg::image_load, i);
     },
     {0xF0001F00u, 0x00020004u}, 2},
    {"exp mrt0 v0, v1, v2, v3 done vm", lv(GfxLevel::Gfx8),
     [](AmdIsaAssembler& a) {
       ExportArgs e = ex(exp_target::kMrt0, 0xF, 0, 1, 2, 3);
       e.done = e.vm = true;
       a.exp(e);
     },
     {0xC400180Fu, 0x03020100u}, 2},
    {"exp mrt0 v4, off, off, off", lv(GfxLevel::Gfx8), [](AmdIsaAssembler& a) { a.exp(ex(exp_target::kMrt0, 1, 4, 0, 0, 0)); },
     {0xC4000001u, 0x00000004u}, 2},
    {"exp mrtz v0, off, off, off", lv(GfxLevel::Gfx8), [](AmdIsaAssembler& a) { a.exp(ex(exp_target::kMrtz, 1, 0, 0, 0, 0)); },
     {0xC4000081u, 0x00000000u}, 2},
    {"exp pos0 v4, v5, v6, v7 done", lv(GfxLevel::Gfx8),
     [](AmdIsaAssembler& a) {
       ExportArgs e = ex(exp_target::kPos0, 0xF, 4, 5, 6, 7);
       e.done = true;
       a.exp(e);
     },
     {0xC40008CFu, 0x07060504u}, 2},
    {"exp param3 v0, v1, v2, v3", lv(GfxLevel::Gfx8), [](AmdIsaAssembler& a) { a.exp(ex(exp_target::kParam0 + 3, 0xF, 0, 1, 2, 3)); },
     {0xC400023Fu, 0x03020100u}, 2},
    {"exp mrt0 v0, v0, v1, v1 done compr vm", lv(GfxLevel::Gfx8),
     [](AmdIsaAssembler& a) {
       ExportArgs e;
       e.target = exp_target::kMrt0;
       e.enable = 0xF;
       e.src[0] = vgpr(0);
       e.src[1] = vgpr(1);
       e.done = e.compr = e.vm = true;
       a.exp(e);
     },
     {0xC4001C0Fu, 0x00000100u}, 2},
    {"v_interp_p1_f32 v0, v1, attr0.x", lv(GfxLevel::Gfx8), [](AmdIsaAssembler& a) { a.vintrp(Vintrp::v_interp_p1_f32, vgpr(0), vgpr(1), 0, 0); },
     {0xD4000001u}, 1},
    {"v_interp_p2_f32 v4, v2, attr3.w", lv(GfxLevel::Gfx8), [](AmdIsaAssembler& a) { a.vintrp(Vintrp::v_interp_p2_f32, vgpr(4), vgpr(2), 3, 3); },
     {0xD4110F02u}, 1},
    {"v_interp_p1_f32 v9, v0, attr31.y", lv(GfxLevel::Gfx8), [](AmdIsaAssembler& a) { a.vintrp(Vintrp::v_interp_p1_f32, vgpr(9), vgpr(0), 31, 1); },
     {0xD4247D00u}, 1},
    {"v_interp_mov_f32 v0, p0, attr2.z", lv(GfxLevel::Gfx8), [](AmdIsaAssembler& a) { a.vintrp_mov(vgpr(0), 2, 2, 2); }, {0xD4020A02u}, 1},
    // GFX8 VOP3 form of v_interp_p2_f32 (VINTRP op 1 + 0x270 = 0x271) with neg on slot 1: w0 0xD0000000 | 0x271 << 16 | 4;
    // w1 2 << 29 | 0x102 << 9 | chan 3 << 6 | attr 3.
    {"v_interp_p2_f32 (VOP3) v4, -v2, attr3.w", lv(GfxLevel::Gfx8),
     [](AmdIsaAssembler& a) {
       Vop3Mods m;
       m.neg = 2;
       a.vintrp_vop3(vop3_op(Vintrp::v_interp_p2_f32), vgpr(4), vgpr(2), Operand(), 3, 3, false, m);
     },
     {0xD2710004u, 0x400204C3u}, 2},
    // GFX8 MTBUF: op 7 at [18:15], format 0x2E at [25:19], slc in w1 [22]: 0xE8000000 | 0x1700000 | 0x38000 | offen 0x1000.
    {"tbuffer_store_format_xyzw v[1:4], v5, s[8:11], 0 offen slc format:0x2e", lv(GfxLevel::Gfx8),
     [](AmdIsaAssembler& a) {
       BufferArgs b = buf(vgpr(1), vgpr(5), 8, Operand(), 0);
       b.offen = true;
       b.cache.slc = true;
       b.format = 0x2E;
       a.mtbuf(Mtbuf::tbuffer_store_format_xyzw, b);
     },
     {0xE9739000u, 0x80420105u}, 2},
    // GFX8 DS: op 0xe at [24:17], gds [16]: 0xD8000000 | 0x1C0000 | 0x10000 | offset1 2 << 8 | offset0 1.
    {"ds_write2_b32 v1, v2, v3 offset0:1 offset1:2 gds", lv(GfxLevel::Gfx8),
     [](AmdIsaAssembler& a) {
       DsArgs d = dsa(Operand(), vgpr(1), vgpr(2), vgpr(3), 1, 2);
       d.gds = true;
       a.ds(Ds::ds_write2_b32, d);
     },
     {0xD81D0201u, 0x00030201u}, 2},
    // GFX7 FLAT: op 0xc at [24:18], glc [16]; no offset.
    {"flat_load_dword v1, v[2:3] glc", lv(GfxLevel::Gfx7),
     [](AmdIsaAssembler& a) {
       FlatArgs f = fl(vgpr(1), vgpr(2), Operand(), Operand(), 0);
       f.cache.glc = true;
       a.flat(Flat::flat_load_dword, f);
     },
     {0xDC310000u, 0x01000002u}, 2},

    // ---- GFX6 (by hand)
    // MUBUF addr64 [15], op 0xc: 0xE0000000 | 0x300000 | 0x8000; w1 inline 0 | srsrc 4/4 | vdata 1 | vaddr 2.
    {"buffer_load_dword v1, v[2:3], s[4:7], 0 addr64", lv(GfxLevel::Gfx6),
     [](AmdIsaAssembler& a) {
       BufferArgs b = buf(vgpr(1), vgpr(2), 4, Operand(), 0);
       b.addr64 = true;
       a.mubuf(Mubuf::buffer_load_dword, b);
     },
     {0xE0308000u, 0x80010102u}, 2},
    // MTBUF: format 0x74 at [25:19], op 0 at [18:16], idxen [13].
    {"tbuffer_load_format_x v1, v2, s[4:7], 0 idxen format:0x74", lv(GfxLevel::Gfx6),
     [](AmdIsaAssembler& a) {
       BufferArgs b = buf(vgpr(1), vgpr(2), 4, Operand(), 0);
       b.idxen = true;
       b.format = 0x74;
       a.mtbuf(Mtbuf::tbuffer_load_format_x, b);
     },
     {0xEBA02000u, 0x80010102u}, 2},
    {"v_interp_p1_f32 v0, v1, attr0.x (prefix 0b110010)", lv(GfxLevel::Gfx6),
     [](AmdIsaAssembler& a) { a.vintrp(Vintrp::v_interp_p1_f32, vgpr(0), vgpr(1), 0, 0); }, {0xC8000001u}, 1},
    {"exp mrt0 v0, v1, v2, v3 done vm (prefix 0b111110)", lv(GfxLevel::Gfx6),
     [](AmdIsaAssembler& a) {
       ExportArgs e = ex(exp_target::kMrt0, 0xF, 0, 1, 2, 3);
       e.done = e.vm = true;
       a.exp(e);
     },
     {0xF800180Fu, 0x03020100u}, 2},

    // ---- GFX9 (by hand)
    // GLOBAL: op 0x14, seg 2 at [15:14], 13-bit offset; saddr 0x7F = none.
    {"global_load_dword v1, v[2:3], off offset:-16", lv(GfxLevel::Gfx9),
     [](AmdIsaAssembler& a) { a.global(Global::global_load_dword, fl(vgpr(1), vgpr(2), Operand(), Operand(), -16)); }, {0xDC509FF0u, 0x017F0002u}, 2},
    {"scratch_load_dword v1, off, s5 offset:8", lv(GfxLevel::Gfx9),
     [](AmdIsaAssembler& a) { a.scratch(Scratch::scratch_load_dword, fl(vgpr(1), Operand(), Operand(), sgpr(5), 8)); }, {0xDC504008u, 0x01050000u}, 2},

    // ---- GFX10 / GFX10.3 (by hand)
    // MUBUF: op 0xc, dlc [15], glc [14], offen [12]; w1 soffset s3, srsrc 4/4.
    {"buffer_load_dword v1, v2, s[4:7], s3 offen offset:16 glc dlc", lv(GfxLevel::Gfx10),
     [](AmdIsaAssembler& a) {
       BufferArgs b = buf(vgpr(1), vgpr(2), 4, sgpr(3), 16);
       b.offen = true;
       b.cache.glc = b.cache.dlc = true;
       a.mubuf(Mubuf::buffer_load_dword, b);
     },
     {0xE030D010u, 0x03010102u}, 2},
    // Opcode 0x80: bits 6:0 = 0 at [24:18], bit 7 at [25].
    {"buffer_load_format_d16_x v1, v2, s[4:7], 0 idxen", lv(GfxLevel::Gfx10),
     [](AmdIsaAssembler& a) {
       BufferArgs b = buf(vgpr(1), vgpr(2), 4, Operand(), 0);
       b.idxen = true;
       a.mubuf(Mubuf::buffer_load_format_d16_x, b);
     },
     {0xE2002000u, 0x80010102u}, 2},
    // MTBUF op 8: low bits 0 at [18:16], bit 3 at w1 [21]; format 22 at [25:19].
    {"tbuffer_load_format_d16_x v1, v2, s[4:7], 0 idxen format:22", lv(GfxLevel::Gfx10),
     [](AmdIsaAssembler& a) {
       BufferArgs b = buf(vgpr(1), vgpr(2), 4, Operand(), 0);
       b.idxen = true;
       b.format = 22;
       a.mtbuf(Mtbuf::tbuffer_load_format_d16_x, b);
     },
     {0xE8B02000u, 0x80210102u}, 2},
    // NSA: one extra dword (nsa [2:1] = 1) holding v9 and v7; dim 3D (2) at [5:3].
    {"image_sample v[0:3], [v4, v9, v7], s[8:15], s[12:15] dmask:0xf dim:3D", lv(GfxLevel::Gfx10_3),
     [](AmdIsaAssembler& a) {
       ImageArgs i = img(vgpr(0), kV4V9V7, 8, 12, 0xF);
       i.dim = 2;
       a.mimg(Mimg::image_sample, i);
     },
     {0xF0800F12u, 0x00620004u, 0x00000709u}, 3},
    // GFX10.3: six addresses, two NSA dwords (nsa = 2): v9 v3 v12 v5 | v20.
    {"image_load v0, [v1, v9, v3, v12, v5, v20], s[8:15] dmask:0x1", lv(GfxLevel::Gfx10_3),
     [](AmdIsaAssembler& a) { a.mimg(Mimg::image_load, img(vgpr(0), kNsa6, 8, 0, 0x1)); }, {0xF0000104u, 0x00020001u, 0x050C0309u, 0x00000014u}, 4},
    // GLOBAL: op 0xc, seg 2 at [15:14], 12-bit offset, saddr NULL (125).
    {"global_load_dword v1, v[2:3], off offset:-16", lv(GfxLevel::Gfx10),
     [](AmdIsaAssembler& a) { a.global(Global::global_load_dword, fl(vgpr(1), vgpr(2), Operand(), Operand(), -16)); }, {0xDC308FF0u, 0x017D0002u}, 2},
    // DS: op 0 at [25:18], gds [17].
    {"ds_add_u32 v1, v2 offset:4 gds", lv(GfxLevel::Gfx10),
     [](AmdIsaAssembler& a) {
       DsArgs d = dsa(Operand(), vgpr(1), vgpr(2), Operand(), 0, 0);
       d.set_offset(4);
       d.gds = true;
       a.ds(Ds::ds_add_u32, d);
     },
     {0xD8020004u, 0x00000201u}, 2},
    // 16-bit interpolation in VOP3 form: v_interp_p1ll_f16 0x342, prefix 0b110101; w1 src0 0x102 << 9 | high | chan 1 << 6 | attr 3.
    {"v_interp_p1ll_f16 v1, v2, attr3.y high", lv(GfxLevel::Gfx10),
     [](AmdIsaAssembler& a) { a.vintrp_vop3(vop3_op(Vop3::v_interp_p1ll_f16), vgpr(1), vgpr(2), Operand(), 3, 1, true); }, {0xD7420001u, 0x00020543u}, 2},

    // ---- GFX11.5 (LLVM, gfx1151)
    {"buffer_load_format_xyzw v[0:3], v4, s[8:11], 0 idxen", lv(GfxLevel::Gfx11_5),
     [](AmdIsaAssembler& a) {
       BufferArgs b = buf(vgpr(0), vgpr(4), 8, Operand(), 0);
       b.idxen = true;
       a.mubuf(Mubuf::buffer_load_format_xyzw, b);
     },
     {0xE00C0000u, 0x80820004u}, 2},
    {"buffer_load_format_xyzw v[1:4], v5, s[12:15], s3 idxen offset:16", lv(GfxLevel::Gfx11_5),
     [](AmdIsaAssembler& a) {
       BufferArgs b = buf(vgpr(1), vgpr(5), 12, sgpr(3), 16);
       b.idxen = true;
       a.mubuf(Mubuf::buffer_load_format_xyzw, b);
     },
     {0xE00C0010u, 0x03830105u}, 2},
    {"buffer_load_b128 v[0:3], v4, s[8:11], s3 offen", lv(GfxLevel::Gfx11_5),
     [](AmdIsaAssembler& a) {
       BufferArgs b = buf(vgpr(0), vgpr(4), 8, sgpr(3), 0);
       b.offen = true;
       a.mubuf(Mubuf::buffer_load_dwordx4, b);
     },
     {0xE05C0000u, 0x03420004u}, 2},
    {"buffer_store_b32 v1, v5, s[8:11], 0 offen offset:4 glc slc", lv(GfxLevel::Gfx11_5),
     [](AmdIsaAssembler& a) {
       BufferArgs b = buf(vgpr(1), vgpr(5), 8, Operand(), 4);
       b.offen = true;
       b.cache.glc = b.cache.slc = true;
       a.mubuf(Mubuf::buffer_store_dword, b);
     },
     {0xE0685004u, 0x80420105u}, 2},
    {"buffer_store_b128 v[1:4], v5, s[8:11], s5 offen offset:4095", lv(GfxLevel::Gfx11_5),
     [](AmdIsaAssembler& a) {
       BufferArgs b = buf(vgpr(1), vgpr(5), 8, sgpr(5), 4095);
       b.offen = true;
       a.mubuf(Mubuf::buffer_store_dwordx4, b);
     },
     {0xE0740FFFu, 0x05420105u}, 2},
    {"global_load_b32 v1, v[2:3], off offset:-16", lv(GfxLevel::Gfx11_5),
     [](AmdIsaAssembler& a) { a.global(Global::global_load_dword, fl(vgpr(1), vgpr(2), Operand(), Operand(), -16)); }, {0xDC521FF0u, 0x017C0002u}, 2},
    {"global_load_b128 v[10:13], v[7:8], off", lv(GfxLevel::Gfx11_5),
     [](AmdIsaAssembler& a) { a.global(Global::global_load_dwordx4, fl(vgpr(10), vgpr(7), Operand(), Operand(), 0)); }, {0xDC5E0000u, 0x0A7C0007u}, 2},
    {"global_store_b128 v[2:3], v[4:7], off offset:64", lv(GfxLevel::Gfx11_5),
     [](AmdIsaAssembler& a) { a.global(Global::global_store_dwordx4, fl(Operand(), vgpr(2), vgpr(4), Operand(), 64)); }, {0xDC760040u, 0x007C0402u}, 2},
    {"global_store_b32 v1, v2, s[2:3] offset:-4096", lv(GfxLevel::Gfx11_5),
     [](AmdIsaAssembler& a) { a.global(Global::global_store_dword, fl(Operand(), vgpr(1), vgpr(2), sgpr(2), -4096)); }, {0xDC6A1000u, 0x00020201u}, 2},
    {"global_load_b32 v1, v2, s[4:5] offset:8", lv(GfxLevel::Gfx11_5),
     [](AmdIsaAssembler& a) { a.global(Global::global_load_dword, fl(vgpr(1), vgpr(2), Operand(), sgpr(4), 8)); }, {0xDC520008u, 0x01040002u}, 2},
    {"image_sample v[1:4], v[5:6], s[8:15], s[16:19] dmask:0xf dim:2D", lv(GfxLevel::Gfx11_5),
     [](AmdIsaAssembler& a) {
       ImageArgs i = img(vgpr(1), kV5V6, 8, 16, 0xF);
       i.dim = 1;
       a.mimg(Mimg::image_sample, i);
     },
     {0xF06C0F04u, 0x10020105u}, 2},
    {"image_sample v[1:4], v[5:7], s[8:15], s[16:19] dmask:0xf dim:CUBE", lv(GfxLevel::Gfx11_5),
     [](AmdIsaAssembler& a) {
       ImageArgs i = img(vgpr(1), kV5V6V7, 8, 16, 0xF);
       i.dim = 3;
       a.mimg(Mimg::image_sample, i);
     },
     {0xF06C0F0Cu, 0x10020105u}, 2},
    {"image_load v[1:4], v[5:6], s[8:15] dmask:0xf dim:2D unorm", lv(GfxLevel::Gfx11_5),
     [](AmdIsaAssembler& a) {
       ImageArgs i = img(vgpr(1), kV5V6, 8, 0, 0xF);
       i.dim = 1;
       i.unrm = true;
       a.mimg(Mimg::image_load, i);
     },
     {0xF0000F84u, 0x00020105u}, 2},
    {"exp mrt0 v0, v1, v2, v3 done", lv(GfxLevel::Gfx11_5),
     [](AmdIsaAssembler& a) {
       ExportArgs e = ex(exp_target::kMrt0, 0xF, 0, 1, 2, 3);
       e.done = true;
       a.exp(e);
     },
     {0xF800080Fu, 0x03020100u}, 2},
    {"exp prim v0, off, off, off done", lv(GfxLevel::Gfx11_5),
     [](AmdIsaAssembler& a) {
       ExportArgs e = ex(exp_target::kPrim, 1, 0, 0, 0, 0);
       e.done = true;
       a.exp(e);
     },
     {0xF8000941u, 0x00000000u}, 2},
    {"lds_param_load v1, attr0.x", lv(GfxLevel::Gfx11_5), [](AmdIsaAssembler& a) { a.ldsdir(Ldsdir::lds_param_load, vgpr(1), 0, 0); }, {0xCE000001u}, 1},
    {"lds_param_load v3, attr5.w wait_vdst:2", lv(GfxLevel::Gfx11_5),
     [](AmdIsaAssembler& a) { a.ldsdir(Ldsdir::lds_param_load, vgpr(3), 5, 3, 2); }, {0xCE021703u}, 1},
    {"v_interp_p10_f32 v1, v2, v3, v2", lv(GfxLevel::Gfx11_5),
     [](AmdIsaAssembler& a) { a.vinterp(Vinterp::v_interp_p10_f32_inreg, vgpr(1), vgpr(2), vgpr(3), vgpr(2)); }, {0xCD000001u, 0x040A0702u}, 2},
    {"v_interp_p2_f32 v1, -v2, v3, v4 clamp", lv(GfxLevel::Gfx11_5),
     [](AmdIsaAssembler& a) {
       VinterpMods m;
       m.neg = 1;
       m.clamp = true;
       a.vinterp(Vinterp::v_interp_p2_f32_inreg, vgpr(1), vgpr(2), vgpr(3), vgpr(4), m);
     },
     {0xCD018001u, 0x24120702u}, 2},
    {"v_interp_p10_f32 v5, v6, v1, v6 wait_exp:7", lv(GfxLevel::Gfx11_5),
     [](AmdIsaAssembler& a) {
       VinterpMods m;
       m.wait_exp = 7;
       a.vinterp(Vinterp::v_interp_p10_f32_inreg, vgpr(5), vgpr(6), vgpr(1), vgpr(6), m);
     },
     {0xCD000705u, 0x041A0306u}, 2},
    // GFX11 by hand. MTBUF: op 0 at [18:15], format 22; idxen at w1 [23].
    {"tbuffer_load_format_x v1, v2, s[4:7], s3 idxen format:22", lv(GfxLevel::Gfx11),
     [](AmdIsaAssembler& a) {
       BufferArgs b = buf(vgpr(1), vgpr(2), 4, sgpr(3), 0);
       b.idxen = true;
       b.format = 22;
       a.mtbuf(Mtbuf::tbuffer_load_format_x, b);
     },
     {0xE8B00000u, 0x03810102u}, 2},
    // SCRATCH with a VGPR address: seg 1 at [17:16], sve at w1 [23], saddr NULL (124).
    {"scratch_load_b32 v5, v2, off offset:64", lv(GfxLevel::Gfx11),
     [](AmdIsaAssembler& a) { a.scratch(Scratch::scratch_load_dword, fl(vgpr(5), vgpr(2), Operand(), Operand(), 64)); }, {0xDC510040u, 0x05FC0002u}, 2},
    // NSA (nsa [0]) with three addresses, one extra dword.
    {"image_sample v[0:3], [v4, v9, v7], s[8:15], s[12:15] dmask:0xf dim:3D", lv(GfxLevel::Gfx11),
     [](AmdIsaAssembler& a) {
       ImageArgs i = img(vgpr(0), kV4V9V7, 8, 12, 0xF);
       i.dim = 2;
       a.mimg(Mimg::image_sample, i);
     },
     {0xF06C0F09u, 0x0C020004u, 0x00000709u}, 3},

    // ---- GFX12 (LLVM, gfx1200)
    {"buffer_load_b32 v5, off, s[8:11], s3 offset:8388607", lv(GfxLevel::Gfx12),
     [](AmdIsaAssembler& a) { a.mubuf(Mubuf::buffer_load_dword, buf(vgpr(5), Operand(), 8, sgpr(3), 0x7FFFFF)); },
     {0xC4050003u, 0x00801005u, 0x7FFFFF00u}, 3},
    {"buffer_load_b32 v5, off, s[8:11], s3 offset:8388607 th:TH_LOAD_NT_HT scope:SCOPE_DEV", lv(GfxLevel::Gfx12),
     [](AmdIsaAssembler& a) {
       BufferArgs b = buf(vgpr(5), Operand(), 8, sgpr(3), 0x7FFFFF);
       b.cache.th = kThNtHt;
       b.cache.scope = kScopeDevice;
       a.mubuf(Mubuf::buffer_load_dword, b);
     },
     {0xC4050003u, 0x00E81005u, 0x7FFFFF00u}, 3},
    {"buffer_atomic_add_u32 v5, off, s[8:11], s3 offset:8388607 th:TH_ATOMIC_RETURN", lv(GfxLevel::Gfx12),
     [](AmdIsaAssembler& a) {
       BufferArgs b = buf(vgpr(5), Operand(), 8, sgpr(3), 0x7FFFFF);
       b.cache = *cache_policy(level(GfxLevel::Gfx12), MemAccess::AtomicReturn, MemScope::Cu);
       a.mubuf(Mubuf::buffer_atomic_add, b);
     },
     {0xC40D4003u, 0x00901005u, 0x7FFFFF00u}, 3},
    {"ds_add_u32 v1, v2 offset:65535", lv(GfxLevel::Gfx12),
     [](AmdIsaAssembler& a) {
       DsArgs d = dsa(Operand(), vgpr(1), vgpr(2), Operand(), 0, 0);
       d.set_offset(0xFFFF);
       a.ds(Ds::ds_add_u32, d);
     },
     {0xD800FFFFu, 0x00000201u}, 2},
    {"ds_store_2addr_b32 v1, v2, v3 offset0:127 offset1:255", lv(GfxLevel::Gfx12),
     [](AmdIsaAssembler& a) { a.ds(Ds::ds_write2_b32, dsa(Operand(), vgpr(1), vgpr(2), vgpr(3), 127, 255)); }, {0xD838FF7Fu, 0x00030201u}, 2},
    {"ds_direct_load v1 wait_va_vdst:15 wait_vm_vsrc:1", lv(GfxLevel::Gfx12),
     [](AmdIsaAssembler& a) { a.ldsdir(Ldsdir::lds_direct_load, vgpr(1), 0, 0, 15, true); }, {0xCE9F0001u}, 1},
    {"flat_load_b32 v1, v[3:4] offset:-4", lv(GfxLevel::Gfx12),
     [](AmdIsaAssembler& a) { a.flat(Flat::flat_load_dword, fl(vgpr(1), vgpr(3), Operand(), Operand(), -4)); },
     {0xEC05007Cu, 0x00000001u, 0xFFFFFC03u}, 3},
    {"global_load_b32 v1, v3, s[2:3] offset:2047", lv(GfxLevel::Gfx12),
     [](AmdIsaAssembler& a) { a.global(Global::global_load_dword, fl(vgpr(1), vgpr(3), Operand(), sgpr(2), 2047)); },
     {0xEE050002u, 0x00000001u, 0x0007FF03u}, 3},
    {"image_load v[0:3], [v4, v5, v6], s[8:15] dmask:0xf dim:SQ_RSRC_IMG_2D_ARRAY", lv(GfxLevel::Gfx12),
     [](AmdIsaAssembler& a) {
       ImageArgs i = img(vgpr(0), kV4V5V6, 8, 0, 0xF);
       i.dim = 5;
       a.mimg(Mimg::image_load, i);
     },
     {0xD3C00005u, 0x00001000u, 0x00060504u}, 3},
    {"image_gather4 v[0:3], [v4, v5], s[0:7], s[100:103] dmask:0x8 dim:SQ_RSRC_IMG_2D unorm", lv(GfxLevel::Gfx12),
     [](AmdIsaAssembler& a) {
       ImageArgs i = img(vgpr(0), kV4V5, 0, 100, 0x8);
       i.dim = 1;
       i.unrm = true;
       a.mimg(Mimg::image_gather4, i);
     },
     {0xE60BE001u, 0x32000000u, 0x00000504u}, 3},
    {"image_gather4 v[12:15], [v16, v17], s[16:23], s[92:95] dmask:0x2 dim:SQ_RSRC_IMG_2D", lv(GfxLevel::Gfx12),
     [](AmdIsaAssembler& a) {
       ImageArgs i = img(vgpr(12), kV16V17, 16, 92, 0x2);
       i.dim = 1;
       a.mimg(Mimg::image_gather4, i);
     },
     {0xE48BC001u, 0x2E00200Cu, 0x00001110u}, 3},
    {"export dual_src_blend0, v0, v0, v0, v0 done", lv(GfxLevel::Gfx12),
     [](AmdIsaAssembler& a) {
       ExportArgs e = ex(exp_target::kDualSrc0, 0xF, 0, 0, 0, 0);
       e.done = true;
       a.exp(e);
     },
     {0xF800095Fu, 0x00000000u}, 2},

    // ---- GFX12.5 (by hand: nv w0 [7], scale_offset w1 [16]; op 0x14 at [21:14], seg 2 at [25:24])
    {"global_load_b32 v1, v2, s[2:3] offset:8 nv scale_offset", lv(GfxLevel::Gfx12_5),
     [](AmdIsaAssembler& a) {
       FlatArgs f = fl(vgpr(1), vgpr(2), Operand(), sgpr(2), 8);
       f.cache.nv = true;
       f.scale_offset = true;
       a.global(Global::global_load_dword, f);
     },
     {0xEE050082u, 0x00010001u, 0x00000802u}, 3},
    // GFX12.5 scaled WMMA (LLVM gfx1250).
    {"v_wmma_scale_f32_16x16x128_f8f6f4 v[0:7], v[8:23], v[24:35], v[40:47], v1, v2 BF8 FP6 ROW1 ROW1 neg_lo/hi:[0,0,1]", lv(GfxLevel::Gfx12_5),
     [](AmdIsaAssembler& a) {
       WmmaScaleMods m;
       m.a_format = 1;
       m.b_format = 2;
       m.a_scale = m.b_scale = 1;
       m.neg_lo = m.neg_hi = 4;
       a.wmma_scaled(Vop3p::v_wmma_scale_f32_16x16x128_f8f6f4, vgpr(0), vgpr(8), vgpr(24), vgpr(40), vgpr(1), vgpr(2), m);
     },
     {0xCC350800u, 0x0A020501u, 0xCC330C00u, 0x94A23108u}, 4},
    {"v_wmma_scale_f32_16x16x128_f8f6f4 ... s1, s2 ... matrix_a_reuse matrix_b_reuse", lv(GfxLevel::Gfx12_5),
     [](AmdIsaAssembler& a) {
       WmmaScaleMods m;
       m.a_format = 1;
       m.b_format = 2;
       m.a_scale = m.b_scale = 1;
       m.a_reuse = m.b_reuse = true;
       m.neg_lo = m.neg_hi = 4;
       a.wmma_scaled(Vop3p::v_wmma_scale_f32_16x16x128_f8f6f4, vgpr(0), vgpr(8), vgpr(24), vgpr(40), sgpr(1), sgpr(2), m);
     },
     {0xCC356800u, 0x0A000401u, 0xCC330C00u, 0x94A23108u}, 4},
    {"v_wmma_scale_f32_32x16x128_f4 v[0:15], v[8:23], v[24:31], v[40:55], v1, v2 ROW1 ROW1 neg_lo/hi:[0,0,1]", lv(GfxLevel::Gfx12_5),
     [](AmdIsaAssembler& a) {
       WmmaScaleMods m;
       m.a_scale = m.b_scale = 1;
       m.neg_lo = m.neg_hi = 4;
       a.wmma_scaled(Vop3p::v_wmma_scale_f32_32x16x128_f4, vgpr(0), vgpr(8), vgpr(24), vgpr(40), vgpr(1), vgpr(2), m);
     },
     {0xCC350800u, 0x0A020501u, 0xCC884400u, 0x9CA23108u}, 4},
    {"v_wmma_scale16_f32_16x16x128_f8f6f4 v[0:7], v[8:23], v[24:39], v[40:47], v[2:3], v[4:5]", lv(GfxLevel::Gfx12_5),
     [](AmdIsaAssembler& a) {
       a.wmma_scaled(Vop3p::v_wmma_scale16_f32_16x16x128_f8f6f4, vgpr(0), vgpr(8), vgpr(24), vgpr(40), vgpr(2), vgpr(4));
     },
     {0xCC3A0000u, 0x02020902u, 0xCC330000u, 0x04A23108u}, 4},
    // gfx1251 DPALU_DPP: v_fma_f64 (VOP3 0x214) with DPP16 row_share:1; w1 src0 = the DPP marker 250, the DPP dword carries v2.
    {"v_fma_f64 v[0:1], v[2:3], v[4:5], v[6:7] row_share:1 (gfx1251)", gfx1251(),
     [](AmdIsaAssembler& a) {
       VopExtension e;
       e.kind = VopExtension::Kind::Dpp16;
       e.dpp16.ctrl = dpp::row_share(1);
       a.vop3(vop3_op(Vop3::v_fma_f64), vgpr(0), vgpr(2), vgpr(4), vgpr(6), Vop3Mods(), Operand(), e);
     },
     {0xD6140000u, 0x041A08FAu, 0xFF015102u}, 3},

    // ---- GFX13 (LLVM gfx1310 indexed resources; the rest by hand)
    {"tbuffer_load_d16_format_x v4, off, rsrcidx(s8), s3 offset:8388607", lv(GfxLevel::Gfx13),
     [](AmdIsaAssembler& a) {
       BufferArgs b = buf(vgpr(4), Operand(), 0, sgpr(3), 0x7FFFFF);
       b.rsrc_index = sgpr(8);
       b.format = 1;
       a.mtbuf(Mtbuf::tbuffer_load_format_d16_x, b);
     },
     {0xC43A0003u, 0x00811004u, 0x7FFFFF00u}, 3},
    {"tbuffer_load_d16_format_x v4, off, rsrcidx(v8), s3 offset:8388607", lv(GfxLevel::Gfx13),
     [](AmdIsaAssembler& a) {
       BufferArgs b = buf(vgpr(4), Operand(), 0, sgpr(3), 0x7FFFFF);
       b.rsrc_index = vgpr(8);
       b.format = 1;
       a.mtbuf(Mtbuf::tbuffer_load_format_d16_x, b);
     },
     {0xC43A0003u, 0x00821004u, 0x7FFFFF00u}, 3},
    {"tbuffer_load_d16_format_xy v4, v[1:2], rsrcidx(s8), s0 format:[BUF_FMT_16_USCALED] idxen offen offset:52", lv(GfxLevel::Gfx13),
     [](AmdIsaAssembler& a) {
       BufferArgs b = buf(vgpr(4), vgpr(1), 0, sgpr(0), 52);
       b.rsrc_index = sgpr(8);
       b.idxen = b.offen = true;
       b.format = 9;
       a.mtbuf(Mtbuf::tbuffer_load_format_d16_xy, b);
     },
     {0xC43A4000u, 0xC4811004u, 0x00003401u}, 3},
    // VBUFFER cache fill size 3 at w0 [9:8]: op 0xc at [21:14].
    {"buffer_load_b32 v5, off, s[8:11], s3 cfs:3", lv(GfxLevel::Gfx13),
     [](AmdIsaAssembler& a) {
       BufferArgs b = buf(vgpr(5), Operand(), 8, sgpr(3), 0);
       b.cache.fill_size = 3;
       a.mubuf(Mubuf::buffer_load_dword, b);
     },
     {0xC4030303u, 0x00801005u, 0x00000000u}, 3},
    // VSAMPLE with cache fill size 2, scope 1, th 1: op 0x20 at [21:14], ssamp 12 at w1 [31:23].
    {"image_sample v[0:3], [v4, v5], s[8:15], s[12:15] dmask:0xf dim:2D th:1 scope:1 cfs:2", lv(GfxLevel::Gfx13),
     [](AmdIsaAssembler& a) {
       ImageArgs i = img(vgpr(0), kV4V5, 8, 12, 0xF);
       i.dim = 1;
       i.cache.fill_size = 2;
       i.cache.th = 1;
       i.cache.scope = 1;
       a.mimg(Mimg::image_sample, i);
     },
     {0xE7C80201u, 0x06141000u, 0x00000504u}, 3},
    // VIMAGE with an indexed resource in v3: rsrc field 0x103.
    {"image_load v[0:3], [v4, v5], rsrcidx(v3) dmask:0xf dim:2D", lv(GfxLevel::Gfx13),
     [](AmdIsaAssembler& a) {
       ImageArgs i = img(vgpr(0), kV4V5, 0, 0, 0xF);
       i.dim = 1;
       i.rsrc_index = vgpr(3);
       a.mimg(Mimg::image_load, i);
     },
     {0xD3C00001u, 0x00020600u, 0x00000504u}, 3},

    // ---- CDNA (LLVM mai.s, gfx90a_ldst_acc.s, gfx950 tests)
    {"v_mfma_f32_4x4x1f32 a[0:3], v0, v1, a[1:4] (gfx908)", cdna(Cdna::Gfx908),
     [](AmdIsaAssembler& a) { a.mfma(0x42, agpr(0), vgpr(0), vgpr(1), agpr(1)); }, {0xD3C20000u, 0x04060300u}, 2},
    {"v_mfma_f32_4x4x1f32 a[0:3], v0, v1, a[1:4] cbsz:3 abid:2 blgp:7 (gfx908)", cdna(Cdna::Gfx908),
     [](AmdIsaAssembler& a) {
       MaiMods m;
       m.cbsz = 3;
       m.abid = 2;
       m.blgp = 7;
       a.mfma(0x42, agpr(0), vgpr(0), vgpr(1), agpr(1), m);
     },
     {0xD3C21300u, 0xE4060300u}, 2},
    {"v_mfma_f32_4x4x1f32 a[0:3], a0, a1, a[1:4] (gfx908)", cdna(Cdna::Gfx908),
     [](AmdIsaAssembler& a) { a.mfma(0x42, agpr(0), agpr(0), agpr(1), agpr(1)); }, {0xD3C20000u, 0x1C060300u}, 2},
    {"v_mfma_f32_4x4x1f32 a[0:3], a0, a1, -2.0 (gfx90a)", cdna(Cdna::Gfx90a),
     [](AmdIsaAssembler& a) { a.mfma(0x42, agpr(0), agpr(0), agpr(1), inline_float(5)); }, {0xD3C28000u, 0x1BD60300u}, 2},
    {"v_mfma_f32_4x4x1f32 a[0:3], a0, a1, a[2:5] cbsz:3 abid:2 blgp:7 (gfx90a)", cdna(Cdna::Gfx90a),
     [](AmdIsaAssembler& a) {
       MaiMods m;
       m.cbsz = 3;
       m.abid = 2;
       m.blgp = 7;
       a.mfma(0x42, agpr(0), agpr(0), agpr(1), agpr(2), m);
     },
     {0xD3C29300u, 0xFC0A0300u}, 2},
    {"v_accvgpr_read_b32 v2, a10 (gfx90a)", cdna(Cdna::Gfx90a), [](AmdIsaAssembler& a) { a.accvgpr_read(vgpr(2), agpr(10)); },
     {0xD3D84002u, 0x1800010Au}, 2},
    {"v_accvgpr_write_b32 a2, -2.0 (gfx908)", cdna(Cdna::Gfx908), [](AmdIsaAssembler& a) { a.accvgpr_write(agpr(2), inline_float(5)); },
     {0xD3D94002u, 0x180000F5u}, 2},
    {"v_accvgpr_write_b32 a2, v1 (gfx908)", cdna(Cdna::Gfx908), [](AmdIsaAssembler& a) { a.accvgpr_write(agpr(2), vgpr(1)); },
     {0xD3D94002u, 0x18000101u}, 2},
    {"v_mfma_scale_f32_16x16x128_f8f6f4 v[0:3], v[4:11], v[12:19], v[20:23], v24, v25 op_sel_hi:[0,0,0] (gfx950)", cdna(Cdna::Gfx950),
     [](AmdIsaAssembler& a) {
       MfmaScale s;
       s.src0 = vgpr(24);
       s.src1 = vgpr(25);
       a.mfma_scaled(0x2D, vgpr(0), vgpr(4), vgpr(12), vgpr(20), s);
     },
     {0xD3AC0000u, 0x00023318u, 0xD3AD0800u, 0x04521904u}, 4},
    {"v_mfma_scale_f32_16x16x128_f8f6f4 a[0:3], a[4:11], a[12:17], a[20:23], v24, v25 cbsz:2 blgp:4 (gfx950)", cdna(Cdna::Gfx950),
     [](AmdIsaAssembler& a) {
       MfmaScale s;
       s.src0 = vgpr(24);
       s.src1 = vgpr(25);
       MaiMods m;
       m.cbsz = 2;
       m.blgp = 4;
       a.mfma_scaled(0x2D, agpr(0), agpr(4), agpr(12), agpr(20), s, m);
     },
     {0xD3AC0000u, 0x00023318u, 0xD3AD8A00u, 0x9C521904u}, 4},
    {"buffer_atomic_add a5, off, s[8:11], s3 offset:4095 (gfx90a)", cdna(Cdna::Gfx90a),
     [](AmdIsaAssembler& a) { a.mubuf(Mubuf::buffer_atomic_add, buf(agpr(5), Operand(), 8, sgpr(3), 4095)); }, {0xE1080FFFu, 0x03820500u}, 2},
    {"ds_read_b32 a5, v1 (gfx90a)", cdna(Cdna::Gfx90a),
     [](AmdIsaAssembler& a) { a.ds(Ds::ds_read_b32, dsa(agpr(5), vgpr(1), Operand(), Operand(), 0, 0)); }, {0xDA6C0000u, 0x05000001u}, 2},
    {"ds_write_b32 v1, a2 (gfx90a)", cdna(Cdna::Gfx90a),
     [](AmdIsaAssembler& a) { a.ds(Ds::ds_write_b32, dsa(Operand(), vgpr(1), agpr(2), Operand(), 0, 0)); }, {0xDA1A0000u, 0x00000201u}, 2},
    // gfx90a GLOBAL with an AGPR destination: the acc bit at w1 [23] (by hand from 5.8).
    {"global_load_dword a5, v[2:3], off (gfx90a)", cdna(Cdna::Gfx90a),
     [](AmdIsaAssembler& a) { a.global(Global::global_load_dword, fl(agpr(5), vgpr(2), Operand(), Operand(), 0)); }, {0xDC508000u, 0x05FF0002u}, 2},
    // Packed f32 (gfx90a+): v_pk_fma_f32 0x30 as GFX9 VOP3P with the default opsel_hi = 7.
    {"v_pk_fma_f32 v[0:1], v[2:3], v[4:5], v[6:7] (gfx90a)", cdna(Cdna::Gfx90a),
     [](AmdIsaAssembler& a) { a.cdna_pk_f32(CdnaPackedF32::v_pk_fma_f32, vgpr(0), vgpr(2), vgpr(4), vgpr(6)); }, {0xD3B04000u, 0x1C1A0902u}, 2},
};

void test_cases() {
  for (const Case& c : kCases) {
    TestAllocator alloc;
    {
      AmdIsaAssembler a(alloc, c.target);
      c.run(a);
      const EncodeStatus st = a.finish();
      bool same = st == EncodeStatus::Ok && a.size() == c.count;
      for (uint32_t i = 0; same && i < c.count; ++i) same = a.words()[i] == c.words[i];
      if (!same) {
        printf("FAILED %s (%s): status %s, %u words:", c.what, level_name(c.target.level), encode_status_name(st), a.size());
        for (const uint32_t w : a.words()) printf(" %08X", w);
        printf("\n");
        ++amdisatest::g_failed;
      }
    }
    CHECK(alloc.live == 0);
  }
}

EncodeStatus status_on(const IsaTarget& t, void (*run)(AmdIsaAssembler&)) {
  TestAllocator alloc;
  AmdIsaAssembler a(alloc, t);
  run(a);
  CHECK(a.status() != EncodeStatus::Ok ? a.size() == 0 : true);   // a failing instruction writes nothing
  return a.status();
}

void test_buffer_failures() {
  using S = EncodeStatus;
  CHECK(status_on(lv(GfxLevel::Gfx8), [](AmdIsaAssembler& a) { a.mubuf(Mubuf::buffer_load_dword, buf(vgpr(0), Operand(), 8, Operand(), 0x1000)); }) ==
        S::FieldRange);
  CHECK(status_on(lv(GfxLevel::Gfx12), [](AmdIsaAssembler& a) { a.mubuf(Mubuf::buffer_load_dword, buf(vgpr(0), Operand(), 8, Operand(), 0x1000000)); }) ==
        S::FieldRange);
  CHECK(status_on(lv(GfxLevel::Gfx8), [](AmdIsaAssembler& a) { a.mubuf(Mubuf::buffer_load_dword, buf(vgpr(0), Operand(), 6, Operand(), 0)); }) ==
        S::BadOperand);   // descriptor not on a 4-SGPR boundary
  CHECK(status_on(lv(GfxLevel::Gfx8), [](AmdIsaAssembler& a) { a.mubuf(Mubuf::buffer_load_dword, buf(vgpr(0), Operand(), 8, literal(5), 0)); }) ==
        S::LiteralNotAllowed);   // soffset takes no literal
  CHECK(status_on(lv(GfxLevel::Gfx12), [](AmdIsaAssembler& a) { a.mubuf(Mubuf::buffer_load_dword, buf(vgpr(0), Operand(), 8, inline_int(0), 0)); }) ==
        S::BadOperand);   // VBUFFER soffset is a 7-bit SGPR field
  CHECK(status_on(lv(GfxLevel::Gfx6), [](AmdIsaAssembler& a) {
          BufferArgs b = buf(vgpr(0), vgpr(1), 8, Operand(), 0);
          b.addr64 = true;
          a.mtbuf(Mtbuf::tbuffer_load_format_x, b);
        }) == S::NotOnTarget);
  CHECK(status_on(lv(GfxLevel::Gfx8), [](AmdIsaAssembler& a) {
          BufferArgs b = buf(vgpr(0), vgpr(1), 8, Operand(), 0);
          b.addr64 = true;
          a.mubuf(Mubuf::buffer_load_dword, b);
        }) == S::NotOnTarget);
  CHECK(status_on(lv(GfxLevel::Gfx12), [](AmdIsaAssembler& a) {
          BufferArgs b = buf(vgpr(0), Operand(), 8, Operand(), 0);
          b.lds = true;
          a.mubuf(Mubuf::buffer_load_dword, b);
        }) == S::NotOnTarget);
  CHECK(status_on(lv(GfxLevel::Gfx8), [](AmdIsaAssembler& a) {
          BufferArgs b = buf(vgpr(0), Operand(), 8, Operand(), 0);
          b.lds = true;
          a.mtbuf(Mtbuf::tbuffer_load_format_x, b);
        }) == S::NotOnTarget);
  CHECK(status_on(lv(GfxLevel::Gfx8), [](AmdIsaAssembler& a) {
          BufferArgs b = buf(vgpr(0), Operand(), 8, Operand(), 0);
          b.format = 3;   // untyped instructions have no format
          a.mubuf(Mubuf::buffer_load_dword, b);
        }) == S::FieldRange);
  CHECK(status_on(lv(GfxLevel::Gfx8), [](AmdIsaAssembler& a) {
          BufferArgs b = buf(vgpr(0), Operand(), 8, Operand(), 0);
          b.format = 0x80;
          a.mtbuf(Mtbuf::tbuffer_load_format_x, b);
        }) == S::FieldRange);
  CHECK(status_on(lv(GfxLevel::Gfx12), [](AmdIsaAssembler& a) {
          BufferArgs b = buf(vgpr(0), Operand(), 8, Operand(), 0);
          b.rsrc_index = sgpr(8);   // indexed resources: GFX13 only
          a.mubuf(Mubuf::buffer_load_dword, b);
        }) == S::NotOnTarget);
  CHECK(status_on(lv(GfxLevel::Gfx13), [](AmdIsaAssembler& a) {
          BufferArgs b = buf(vgpr(0), Operand(), 8, Operand(), 0);
          b.rsrc_index = inline_int(1);
          a.mubuf(Mubuf::buffer_load_dword, b);
        }) == S::BadOperand);
  CHECK(status_on(lv(GfxLevel::Gfx12_5), [](AmdIsaAssembler& a) { a.mtbuf(Mtbuf::tbuffer_load_format_x, buf(vgpr(0), Operand(), 8, Operand(), 0)); }) ==
        S::NotOnTarget);   // GFX12.5 has no typed buffers
  // Cache-policy bits the level lacks.
  const auto with_cache = [](GfxLevel l, CachePolicy c) {
    TestAllocator alloc;
    AmdIsaAssembler a(alloc, level(l));
    BufferArgs b = buf(vgpr(0), Operand(), 8, sgpr(3), 0);
    b.cache = c;
    a.mubuf(Mubuf::buffer_load_dword, b);
    return a.status();
  };
  CachePolicy c;
  c.dlc = true;
  CHECK(with_cache(GfxLevel::Gfx9, c) == S::NotOnTarget);
  CHECK(with_cache(GfxLevel::Gfx10, c) == S::Ok);
  c = CachePolicy();
  c.th = 1;
  CHECK(with_cache(GfxLevel::Gfx11, c) == S::NotOnTarget);
  c = CachePolicy();
  c.glc = true;
  CHECK(with_cache(GfxLevel::Gfx12, c) == S::NotOnTarget);
  c = CachePolicy();
  c.nv = true;
  CHECK(with_cache(GfxLevel::Gfx12, c) == S::NotOnTarget);
  CHECK(with_cache(GfxLevel::Gfx12_5, c) == S::Ok);
  c = CachePolicy();
  c.fill_size = 1;
  CHECK(with_cache(GfxLevel::Gfx12_5, c) == S::NotOnTarget);
  CHECK(with_cache(GfxLevel::Gfx13, c) == S::Ok);
  c.fill_size = 4;
  CHECK(with_cache(GfxLevel::Gfx13, c) == S::FieldRange);
  c = CachePolicy();
  c.th = 8;
  CHECK(with_cache(GfxLevel::Gfx12, c) == S::FieldRange);
  c = CachePolicy();
  c.scope = 4;
  CHECK(with_cache(GfxLevel::Gfx12, c) == S::FieldRange);
}

void test_image_failures() {
  using S = EncodeStatus;
  CHECK(status_on(lv(GfxLevel::Gfx9), [](AmdIsaAssembler& a) { a.mimg(Mimg::image_sample, img(vgpr(0), kV4V9V7, 8, 12, 0xF)); }) ==
        S::NotOnTarget);   // no NSA before GFX10
  CHECK(status_on(lv(GfxLevel::Gfx9), [](AmdIsaAssembler& a) {
          ImageArgs i = img(vgpr(0), kV4V5, 8, 12, 0xF);
          i.dim = 1;
          a.mimg(Mimg::image_sample, i);
        }) == S::NotOnTarget);
  CHECK(status_on(lv(GfxLevel::Gfx10), [](AmdIsaAssembler& a) {
          ImageArgs i = img(vgpr(0), kV4V5, 8, 12, 0xF);
          i.da = true;
          a.mimg(Mimg::image_sample, i);
        }) == S::NotOnTarget);
  CHECK(status_on(lv(GfxLevel::Gfx9), [](AmdIsaAssembler& a) {
          ImageArgs i = img(vgpr(0), kV4V5, 8, 12, 0xF);
          i.r128 = true;   // w0 [15] is a16 on GFX9
          a.mimg(Mimg::image_sample, i);
        }) == S::NotOnTarget);
  CHECK(status_on(lv(GfxLevel::Gfx8), [](AmdIsaAssembler& a) {
          ImageArgs i = img(vgpr(0), kV4V5, 8, 12, 0xF);
          i.a16 = true;
          a.mimg(Mimg::image_sample, i);
        }) == S::NotOnTarget);
  CHECK(status_on(lv(GfxLevel::Gfx7), [](AmdIsaAssembler& a) {
          ImageArgs i = img(vgpr(0), kV4V5, 8, 12, 0xF);
          i.d16 = true;
          a.mimg(Mimg::image_sample, i);
        }) == S::NotOnTarget);
  CHECK(status_on(lv(GfxLevel::Gfx10), [](AmdIsaAssembler& a) { a.mimg(Mimg::image_load, img(vgpr(0), kNsa6, 8, 0, 1)); }) == S::FieldRange);
  CHECK(status_on(lv(GfxLevel::Gfx10), [](AmdIsaAssembler& a) { a.mimg(Mimg::image_load, img(vgpr(0), kNsa5, 8, 0, 1)); }) == S::Ok);
  CHECK(status_on(lv(GfxLevel::Gfx11), [](AmdIsaAssembler& a) { a.mimg(Mimg::image_load, img(vgpr(0), kNsa5, 8, 0, 1)); }) == S::FieldRange);
  CHECK(status_on(lv(GfxLevel::Gfx12), [](AmdIsaAssembler& a) { a.mimg(Mimg::image_sample, img(vgpr(0), kNsa5, 8, 12, 1)); }) == S::BadOperand);
  CHECK(status_on(lv(GfxLevel::Gfx12), [](AmdIsaAssembler& a) { a.mimg(Mimg::image_load, img(vgpr(0), kNsa5, 8, 0, 1)); }) == S::Ok);   // VIMAGE: vaddr4
  CHECK(status_on(lv(GfxLevel::Gfx12), [](AmdIsaAssembler& a) {
          ImageArgs i = img(vgpr(0), kV4V5, 8, 0, 0xF);
          i.lwe = true;   // VIMAGE has no lwe
          a.mimg(Mimg::image_load, i);
        }) == S::NotOnTarget);
  CHECK(status_on(lv(GfxLevel::Gfx12_5), [](AmdIsaAssembler& a) { a.mimg(Mimg::image_load, img(vgpr(0), kV4V5, 8, 0, 0xF)); }) == S::NotOnTarget);
  CHECK(status_on(lv(GfxLevel::Gfx8), [](AmdIsaAssembler& a) { a.mimg(Mimg::image_load, img(vgpr(0), ArrayView<const Operand>(), 8, 0, 0xF)); }) ==
        S::BadOperand);
  CHECK(status_on(lv(GfxLevel::Gfx8), [](AmdIsaAssembler& a) { a.mimg(Mimg::image_load, img(vgpr(0), kV4V5, 8, 0, 0x1F)); }) == S::FieldRange);
  CHECK(status_on(lv(GfxLevel::Gfx8), [](AmdIsaAssembler& a) { a.mimg(Mimg::image_sample, img(vgpr(0), kV4V5, 8, 13, 0xF)); }) == S::BadOperand);
  CHECK(status_on(lv(GfxLevel::Gfx10), [](AmdIsaAssembler& a) {
          ImageArgs i = img(vgpr(0), kV4V5, 8, 12, 0xF);
          i.dim = 8;
          a.mimg(Mimg::image_sample, i);
        }) == S::FieldRange);
  CHECK(status_on(lv(GfxLevel::Gfx10), [](AmdIsaAssembler& a) {
          ImageArgs i = img(agpr(0), kV4V5, 8, 12, 0xF);
          a.mimg(Mimg::image_sample, i);
        }) == S::BadOperand);
}

void test_flat_failures() {
  using S = EncodeStatus;
  CHECK(status_on(lv(GfxLevel::Gfx8), [](AmdIsaAssembler& a) { a.global(Global::global_load_dword, fl(vgpr(1), vgpr(2), Operand(), Operand(), 0)); }) ==
        S::NotOnTarget);
  CHECK(status_on(lv(GfxLevel::Gfx6), [](AmdIsaAssembler& a) { a.flat(Flat::flat_load_dword, fl(vgpr(1), vgpr(2), Operand(), Operand(), 0)); }) ==
        S::NotOnTarget);
  CHECK(status_on(lv(GfxLevel::Gfx8), [](AmdIsaAssembler& a) { a.flat(Flat::flat_load_dword, fl(vgpr(1), vgpr(2), Operand(), Operand(), 4)); }) ==
        S::FieldRange);
  CHECK(status_on(lv(GfxLevel::Gfx9), [](AmdIsaAssembler& a) { a.flat(Flat::flat_load_dword, fl(vgpr(1), vgpr(2), Operand(), sgpr(2), 0)); }) ==
        S::BadOperand);
  CHECK(status_on(lv(GfxLevel::Gfx9), [](AmdIsaAssembler& a) { a.flat(Flat::flat_load_dword, fl(vgpr(1), vgpr(2), Operand(), Operand(), -4)); }) ==
        S::FieldRange);
  CHECK(status_on(lv(GfxLevel::Gfx9), [](AmdIsaAssembler& a) { a.global(Global::global_load_dword, fl(vgpr(1), vgpr(2), Operand(), sgpr(2), -4)); }) ==
        S::FieldRange);   // negative offsets are broken with saddr
  CHECK(status_on(lv(GfxLevel::Gfx9), [](AmdIsaAssembler& a) { a.global(Global::global_load_dword, fl(vgpr(1), vgpr(2), Operand(), Operand(), 4096)); }) ==
        S::FieldRange);
  CHECK(status_on(lv(GfxLevel::Gfx10), [](AmdIsaAssembler& a) { a.flat(Flat::flat_load_dword, fl(vgpr(1), vgpr(2), Operand(), Operand(), 4)); }) ==
        S::FieldRange);   // FlatSegmentOffsetBug
  CHECK(status_on(lv(GfxLevel::Gfx10), [](AmdIsaAssembler& a) { a.global(Global::global_load_dword, fl(vgpr(1), vgpr(2), Operand(), Operand(), 2048)); }) ==
        S::FieldRange);
  CHECK(status_on(lv(GfxLevel::Gfx11), [](AmdIsaAssembler& a) { a.global(Global::global_load_dword, fl(vgpr(1), vgpr(2), Operand(), Operand(), 4096)); }) ==
        S::FieldRange);
  CHECK(status_on(lv(GfxLevel::Gfx12), [](AmdIsaAssembler& a) {
          a.global(Global::global_load_dword, fl(vgpr(1), vgpr(2), Operand(), Operand(), 0x800000));
        }) == S::FieldRange);
  CHECK(status_on(lv(GfxLevel::Gfx12), [](AmdIsaAssembler& a) {
          a.global(Global::global_load_dword, fl(vgpr(1), vgpr(2), Operand(), Operand(), -0x800000));
        }) == S::Ok);
  CHECK(status_on(lv(GfxLevel::Gfx9), [](AmdIsaAssembler& a) { a.scratch(Scratch::scratch_load_dword, fl(vgpr(1), vgpr(2), Operand(), sgpr(4), 0)); }) ==
        S::BadOperand);   // an SGPR or a VGPR address before GFX11, not both
  CHECK(status_on(lv(GfxLevel::Gfx11), [](AmdIsaAssembler& a) { a.scratch(Scratch::scratch_load_dword, fl(vgpr(1), vgpr(2), Operand(), sgpr(4), 0)); }) ==
        S::Ok);
  CHECK(status_on(lv(GfxLevel::Gfx11), [](AmdIsaAssembler& a) {
          FlatArgs f = fl(vgpr(1), vgpr(2), Operand(), Operand(), 0);
          f.lds = true;
          a.global(Global::global_load_dword, f);
        }) == S::NotOnTarget);
  CHECK(status_on(lv(GfxLevel::Gfx9), [](AmdIsaAssembler& a) {
          FlatArgs f = fl(vgpr(1), vgpr(2), Operand(), Operand(), 0);
          f.lds = true;
          a.flat(Flat::flat_load_dword, f);
        }) == S::BadOperand);
  CHECK(status_on(lv(GfxLevel::Gfx12), [](AmdIsaAssembler& a) {
          FlatArgs f = fl(vgpr(1), vgpr(2), Operand(), Operand(), 0);
          f.scale_offset = true;
          a.global(Global::global_load_dword, f);
        }) == S::NotOnTarget);
  CHECK(status_on(lv(GfxLevel::Gfx9), [](AmdIsaAssembler& a) { a.global(Global::global_load_dword, fl(vgpr(1), vgpr(2), Operand(), literal(1), 0)); }) ==
        S::BadOperand);
  // GFX12.5 VGPR MSBs: vdst follows the destination MSBs, addr src0, data src1.
  {
    TestAllocator alloc;
    AmdIsaAssembler a(alloc, level(GfxLevel::Gfx12_5));
    a.set_vgpr_msb(1, 0, 2, 0);
    a.global(Global::global_load_dword, fl(vgpr(257), vgpr(2), Operand(), Operand(), 0));
    a.global(Global::global_store_dword, fl(Operand(), vgpr(2), vgpr(515), Operand(), 0));
    CHECK(a.finish() == EncodeStatus::Ok);
    CHECK(a.size() == 7);
    CHECK((a.words()[2] & 0xFFu) == 1);              // v257: low byte 1 in vdst
    CHECK(((a.words()[5] >> 23) & 0xFFu) == 3);      // v515: low byte 3 in data
    a.global(Global::global_load_dword, fl(vgpr(1), vgpr(2), Operand(), Operand(), 0));   // v1 with dst MSB 1 names v257
    CHECK(a.status() == EncodeStatus::VgprMsb);
  }
}

void test_ds_export_interp_failures() {
  using S = EncodeStatus;
  CHECK(status_on(lv(GfxLevel::Gfx12), [](AmdIsaAssembler& a) {
          DsArgs d = dsa(Operand(), vgpr(1), vgpr(2), Operand(), 0, 0);
          d.gds = true;
          a.ds(Ds::ds_add_u32, d);
        }) == S::NotOnTarget);
  CHECK(status_on(lv(GfxLevel::Gfx9), [](AmdIsaAssembler& a) { a.ds(Ds::ds_read_b32, dsa(agpr(5), vgpr(1), Operand(), Operand(), 0, 0)); }) ==
        S::NotOnTarget);   // AGPRs on a graphics chip
  CHECK(status_on(cdna(Cdna::Gfx908), [](AmdIsaAssembler& a) { a.ds(Ds::ds_read_b32, dsa(agpr(5), vgpr(1), Operand(), Operand(), 0, 0)); }) ==
        S::NotOnTarget);   // gfx908 memory instructions cannot reach AGPRs
  CHECK(status_on(cdna(Cdna::Gfx90a), [](AmdIsaAssembler& a) { a.ds(Ds::ds_write2_b32, dsa(Operand(), vgpr(1), agpr(2), vgpr(3), 0, 1)); }) ==
        S::BadOperand);   // one acc bit for all data operands
  CHECK(status_on(cdna(Cdna::Gfx90a), [](AmdIsaAssembler& a) { a.ds(Ds::ds_read_b32, dsa(vgpr(5), agpr(1), Operand(), Operand(), 0, 0)); }) ==
        S::BadOperand);   // addresses are VGPRs
  CHECK(status_on(cdna(Cdna::Gfx90a), [](AmdIsaAssembler& a) {
          BufferArgs b = buf(agpr(5), Operand(), 8, sgpr(3), 0);
          b.tfe = true;
          a.mubuf(Mubuf::buffer_load_dword, b);
        }) == S::NotOnTarget);
  CHECK(status_on(lv(GfxLevel::Gfx12), [](AmdIsaAssembler& a) { a.ds(Ds::ds_add_u32, dsa(Operand(), sgpr(1), vgpr(2), Operand(), 0, 0)); }) ==
        S::BadOperand);
  // EXP.
  CHECK(status_on(lv(GfxLevel::Gfx12_5), [](AmdIsaAssembler& a) { a.exp(ex(exp_target::kMrt0, 1, 0, 0, 0, 0)); }) == S::NotOnTarget);
  CHECK(status_on(lv(GfxLevel::Gfx13), [](AmdIsaAssembler& a) { a.exp(ex(exp_target::kMrt0, 1, 0, 0, 0, 0)); }) == S::Ok);
  CHECK(status_on(lv(GfxLevel::Gfx11), [](AmdIsaAssembler& a) { a.exp(ex(exp_target::kParam0, 1, 0, 0, 0, 0)); }) == S::NotOnTarget);
  CHECK(status_on(lv(GfxLevel::Gfx11), [](AmdIsaAssembler& a) { a.exp(ex(exp_target::kNull, 0, 0, 0, 0, 0)); }) == S::NotOnTarget);
  CHECK(status_on(lv(GfxLevel::Gfx10_3), [](AmdIsaAssembler& a) { a.exp(ex(exp_target::kNull, 0, 0, 0, 0, 0)); }) == S::Ok);
  CHECK(status_on(lv(GfxLevel::Gfx8), [](AmdIsaAssembler& a) { a.exp(ex(10, 1, 0, 0, 0, 0)); }) == S::FieldRange);
  CHECK(status_on(lv(GfxLevel::Gfx8), [](AmdIsaAssembler& a) { a.exp(ex(64, 1, 0, 0, 0, 0)); }) == S::FieldRange);
  CHECK(status_on(lv(GfxLevel::Gfx9), [](AmdIsaAssembler& a) { a.exp(ex(exp_target::kPrim, 1, 0, 0, 0, 0)); }) == S::NotOnTarget);
  CHECK(status_on(lv(GfxLevel::Gfx10_3), [](AmdIsaAssembler& a) { a.exp(ex(exp_target::kDualSrc0, 1, 0, 0, 0, 0)); }) == S::NotOnTarget);
  CHECK(status_on(lv(GfxLevel::Gfx11), [](AmdIsaAssembler& a) {
          ExportArgs e = ex(exp_target::kMrt0, 1, 0, 0, 0, 0);
          e.vm = true;
          a.exp(e);
        }) == S::NotOnTarget);
  CHECK(status_on(lv(GfxLevel::Gfx10), [](AmdIsaAssembler& a) {
          ExportArgs e = ex(exp_target::kPos0, 1, 0, 0, 0, 0);
          e.row_en = true;
          a.exp(e);
        }) == S::NotOnTarget);
  CHECK(status_on(lv(GfxLevel::Gfx8), [](AmdIsaAssembler& a) {
          ExportArgs e = ex(exp_target::kMrt0, 3, 0, 0, 0, 0);
          e.src[1] = Operand();   // enabled channel without a register
          a.exp(e);
        }) == S::BadOperand);
  CHECK(status_on(lv(GfxLevel::Gfx8), [](AmdIsaAssembler& a) {
          ExportArgs e = ex(exp_target::kMrt0, 0xF, 0, 1, 2, 3);
          e.compr = true;   // compressed exports use vsrc0 and vsrc1 only
          a.exp(e);
        }) == S::BadOperand);
  CHECK(status_on(lv(GfxLevel::Gfx8), [](AmdIsaAssembler& a) { a.exp(ex(exp_target::kMrt0, 0x10, 0, 0, 0, 0)); }) == S::FieldRange);
  {
    // Tahiti: MRT exports must enable channel 0 (section 16).
    const IsaTarget tahiti = *target_for_chip(Chip::Tahiti);
    CHECK(status_on(tahiti, [](AmdIsaAssembler& a) { a.exp(ex(exp_target::kMrt0, 2, 0, 1, 0, 0)); }) == S::FieldRange);
    CHECK(status_on(tahiti, [](AmdIsaAssembler& a) { a.exp(ex(exp_target::kMrt0, 3, 0, 1, 0, 0)); }) == S::Ok);
    CHECK(status_on(tahiti, [](AmdIsaAssembler& a) { a.exp(ex(exp_target::kPos0, 2, 0, 1, 0, 0)); }) == S::Ok);
    CHECK(status_on(*target_for_chip(Chip::Oland), [](AmdIsaAssembler& a) { a.exp(ex(exp_target::kMrt0, 2, 0, 1, 0, 0)); }) == S::Ok);
  }
  // Interpolation.
  CHECK(status_on(lv(GfxLevel::Gfx11), [](AmdIsaAssembler& a) { a.vintrp(Vintrp::v_interp_p1_f32, vgpr(0), vgpr(1), 0, 0); }) == S::NotOnTarget);
  CHECK(status_on(lv(GfxLevel::Gfx8), [](AmdIsaAssembler& a) { a.vintrp(Vintrp::v_interp_p1_f32, vgpr(0), vgpr(1), 64, 0); }) == S::FieldRange);
  CHECK(status_on(lv(GfxLevel::Gfx8), [](AmdIsaAssembler& a) { a.vintrp(Vintrp::v_interp_p1_f32, vgpr(0), vgpr(1), 0, 4); }) == S::FieldRange);
  CHECK(status_on(lv(GfxLevel::Gfx8), [](AmdIsaAssembler& a) { a.vintrp(Vintrp::v_interp_mov_f32, vgpr(0), vgpr(1), 0, 0); }) == S::BadOperand);
  CHECK(status_on(lv(GfxLevel::Gfx8), [](AmdIsaAssembler& a) { a.vintrp(Vintrp::v_interp_p1_f32, vgpr(0), sgpr(1), 0, 0); }) == S::BadOperand);
  CHECK(status_on(lv(GfxLevel::Gfx8), [](AmdIsaAssembler& a) { a.vintrp_mov(vgpr(0), 3, 0, 0); }) == S::FieldRange);
  CHECK(status_on(lv(GfxLevel::Gfx7), [](AmdIsaAssembler& a) {
          a.vintrp_vop3(vop3_op(Vintrp::v_interp_p1_f32), vgpr(0), vgpr(1), Operand(), 0, 0, false);
        }) == S::NotOnTarget);
  CHECK(status_on(lv(GfxLevel::Gfx8), [](AmdIsaAssembler& a) {
          a.vintrp_vop3(vop3_op(Vop3::v_mad_u32_u24), vgpr(0), vgpr(1), Operand(), 0, 0, false);
        }) == S::BadOperand);
  CHECK(status_on(lv(GfxLevel::Gfx8), [](AmdIsaAssembler& a) {
          a.vintrp_vop3(vop3_op(Vop3::v_interp_p2_f16), vgpr(0), vgpr(1), vgpr(2), 0, 0, false);
        }) == S::NotOnTarget);   // v_interp_p2_f16 has no GFX8 cell
  CHECK(status_on(lv(GfxLevel::Gfx9), [](AmdIsaAssembler& a) {
          a.vintrp_vop3(vop3_op(Vop3::v_interp_p2_f16), vgpr(0), vgpr(1), vgpr(2), 0, 0, false);
        }) == S::Ok);
  CHECK(status_on(lv(GfxLevel::Gfx10), [](AmdIsaAssembler& a) {
          a.vinterp(Vinterp::v_interp_p10_f32_inreg, vgpr(1), vgpr(2), vgpr(3), vgpr(2));
        }) == S::NotOnTarget);
  CHECK(status_on(lv(GfxLevel::Gfx12_5), [](AmdIsaAssembler& a) {
          a.vinterp(Vinterp::v_interp_p10_f32_inreg, vgpr(1), vgpr(2), vgpr(3), vgpr(2));
        }) == S::NotOnTarget);
  CHECK(status_on(lv(GfxLevel::Gfx11), [](AmdIsaAssembler& a) {
          VinterpMods m;
          m.wait_exp = 8;
          a.vinterp(Vinterp::v_interp_p10_f32_inreg, vgpr(1), vgpr(2), vgpr(3), vgpr(2), m);
        }) == S::FieldRange);
  CHECK(status_on(lv(GfxLevel::Gfx11), [](AmdIsaAssembler& a) {
          a.vinterp(Vinterp::v_interp_p10_f32_inreg, vgpr(1), literal(7), vgpr(3), vgpr(2));
        }) == S::LiteralNotAllowed);
  CHECK(status_on(lv(GfxLevel::Gfx11), [](AmdIsaAssembler& a) { a.ldsdir(Ldsdir::lds_param_load, vgpr(1), 0, 0, 0, true); }) == S::NotOnTarget);
  CHECK(status_on(lv(GfxLevel::Gfx11), [](AmdIsaAssembler& a) { a.ldsdir(Ldsdir::lds_param_load, vgpr(1), 0, 0, 16); }) == S::FieldRange);
  CHECK(status_on(lv(GfxLevel::Gfx11), [](AmdIsaAssembler& a) { a.ldsdir(Ldsdir::lds_direct_load, vgpr(1), 1, 0); }) == S::BadOperand);
  CHECK(status_on(lv(GfxLevel::Gfx12_5), [](AmdIsaAssembler& a) { a.ldsdir(Ldsdir::lds_param_load, vgpr(1), 0, 0); }) == S::NotOnTarget);
  CHECK(status_on(lv(GfxLevel::Gfx10_3), [](AmdIsaAssembler& a) { a.ldsdir(Ldsdir::lds_param_load, vgpr(1), 0, 0); }) == S::NotOnTarget);
}

void test_matrix_failures() {
  using S = EncodeStatus;
  CHECK(status_on(lv(GfxLevel::Gfx9), [](AmdIsaAssembler& a) { a.mfma(0x42, agpr(0), vgpr(0), vgpr(1), agpr(1)); }) == S::NotOnTarget);
  CHECK(status_on(cdna(Cdna::Gfx908), [](AmdIsaAssembler& a) { a.mfma(0x35, agpr(0), vgpr(0), vgpr(1), agpr(1)); }) == S::NotOnTarget);   // gfx950 only
  CHECK(status_on(cdna(Cdna::Gfx908), [](AmdIsaAssembler& a) { a.mfma(0x42, vgpr(0), vgpr(0), vgpr(1), vgpr(4)); }) == S::BadOperand);
  CHECK(status_on(cdna(Cdna::Gfx90a), [](AmdIsaAssembler& a) { a.mfma(0x42, vgpr(0), vgpr(0), vgpr(1), vgpr(4)); }) == S::Ok);
  CHECK(status_on(cdna(Cdna::Gfx90a), [](AmdIsaAssembler& a) { a.mfma(0x42, agpr(0), vgpr(0), vgpr(1), vgpr(4)); }) == S::BadOperand);
  CHECK(status_on(cdna(Cdna::Gfx90a), [](AmdIsaAssembler& a) { a.mfma(0x42, agpr(0), sgpr(0), vgpr(1), agpr(4)); }) == S::BadOperand);
  CHECK(status_on(cdna(Cdna::Gfx90a), [](AmdIsaAssembler& a) { a.mfma(0x42, agpr(0), vgpr(0), vgpr(1), literal(1)); }) == S::BadOperand);
  CHECK(status_on(cdna(Cdna::Gfx90a), [](AmdIsaAssembler& a) { a.mfma(0x42, agpr(256), vgpr(0), vgpr(1), agpr(4)); }) == S::BadOperand);
  CHECK(status_on(cdna(Cdna::Gfx90a), [](AmdIsaAssembler& a) { a.mfma(0x58, vgpr(0), agpr(0), vgpr(1), vgpr(4)); }) == S::BadOperand);
  CHECK(status_on(cdna(Cdna::Gfx90a), [](AmdIsaAssembler& a) {
          MaiMods m;
          m.cbsz = 8;
          a.mfma(0x42, agpr(0), vgpr(0), vgpr(1), agpr(4), m);
        }) == S::FieldRange);
  CHECK(status_on(cdna(Cdna::Gfx90a), [](AmdIsaAssembler& a) {
          MaiMods m;
          m.abid = 16;
          a.mfma(0x42, agpr(0), vgpr(0), vgpr(1), agpr(4), m);
        }) == S::FieldRange);
  CHECK(status_on(cdna(Cdna::Gfx942), [](AmdIsaAssembler& a) {
          MfmaScale s;
          s.src0 = vgpr(24);
          s.src1 = vgpr(25);
          a.mfma_scaled(0x2D, vgpr(0), vgpr(4), vgpr(12), vgpr(20), s);
        }) == S::NotOnTarget);
  CHECK(status_on(cdna(Cdna::Gfx950), [](AmdIsaAssembler& a) {
          MfmaScale s;
          s.src0 = vgpr(24);
          s.src1 = vgpr(25);
          a.mfma_scaled(0x35, vgpr(0), vgpr(4), vgpr(12), vgpr(20), s);   // not a scaled form
        }) == S::NotOnTarget);
  CHECK(status_on(cdna(Cdna::Gfx950), [](AmdIsaAssembler& a) {
          MfmaScale s;
          s.src0 = vgpr(24);
          s.src1 = vgpr(25);
          MaiMods m;
          m.abid = 1;
          a.mfma_scaled(0x2D, vgpr(0), vgpr(4), vgpr(12), vgpr(20), s, m);
        }) == S::BadOperand);
  CHECK(status_on(cdna(Cdna::Gfx950), [](AmdIsaAssembler& a) {
          MfmaScale s;
          s.src0 = vgpr(24);
          s.src1 = vgpr(25);
          s.opsel = 4;
          a.mfma_scaled(0x2D, vgpr(0), vgpr(4), vgpr(12), vgpr(20), s);
        }) == S::FieldRange);
  CHECK(status_on(cdna(Cdna::Gfx908), [](AmdIsaAssembler& a) { a.accvgpr_write(agpr(2), sgpr(1)); }) == S::BadOperand);
  CHECK(status_on(cdna(Cdna::Gfx908), [](AmdIsaAssembler& a) { a.accvgpr_read(agpr(2), agpr(1)); }) == S::BadOperand);
  CHECK(status_on(lv(GfxLevel::Gfx9), [](AmdIsaAssembler& a) { a.accvgpr_read(vgpr(2), agpr(1)); }) == S::NotOnTarget);
  CHECK(status_on(cdna(Cdna::Gfx908), [](AmdIsaAssembler& a) {
          a.cdna_pk_f32(CdnaPackedF32::v_pk_fma_f32, vgpr(0), vgpr(2), vgpr(4), vgpr(6));
        }) == S::NotOnTarget);
  CHECK(status_on(cdna(Cdna::Gfx90a), [](AmdIsaAssembler& a) {
          a.cdna_pk_f32(CdnaPackedF32::v_pk_mov_b32, vgpr(0), vgpr(2), vgpr(4), vgpr(6));
        }) == S::BadOperand);
  // The AGPR kind is refused by the ordinary VALU encoders.
  CHECK(status_on(cdna(Cdna::Gfx90a), [](AmdIsaAssembler& a) { a.vop1(Vop1::v_mov_b32, vgpr(0), agpr(1)); }) == S::BadOperand);
  // GFX12.5 scaled WMMA.
  CHECK(status_on(lv(GfxLevel::Gfx12), [](AmdIsaAssembler& a) {
          a.wmma_scaled(Vop3p::v_wmma_scale_f32_16x16x128_f8f6f4, vgpr(0), vgpr(8), vgpr(24), vgpr(40), vgpr(1), vgpr(2));
        }) == S::NotOnTarget);
  CHECK(status_on(lv(GfxLevel::Gfx12_5), [](AmdIsaAssembler& a) {
          a.wmma_scaled(Vop3p::v_wmma_f32_16x16x128_f8f6f4, vgpr(0), vgpr(8), vgpr(24), vgpr(40), vgpr(1), vgpr(2));
        }) == S::BadOperand);
  CHECK(status_on(lv(GfxLevel::Gfx12_5), [](AmdIsaAssembler& a) {
          WmmaScaleMods m;
          m.a_format = 1;   // the f4 shape has no format field
          a.wmma_scaled(Vop3p::v_wmma_scale_f32_32x16x128_f4, vgpr(0), vgpr(8), vgpr(24), vgpr(40), vgpr(1), vgpr(2), m);
        }) == S::BadOperand);
  CHECK(status_on(lv(GfxLevel::Gfx12_5), [](AmdIsaAssembler& a) {
          WmmaScaleMods m;
          m.a_scale = 2;
          a.wmma_scaled(Vop3p::v_wmma_scale_f32_16x16x128_f8f6f4, vgpr(0), vgpr(8), vgpr(24), vgpr(40), vgpr(1), vgpr(2), m);
        }) == S::FieldRange);
  CHECK(status_on(lv(GfxLevel::Gfx12_5), [](AmdIsaAssembler& a) {
          a.wmma_scaled(Vop3p::v_wmma_scale_f32_16x16x128_f8f6f4, vgpr(0), vgpr(8), vgpr(24), vgpr(40), vgpr(257), vgpr(2));
        }) == S::VgprMsb);   // the scale sources address v0-v255 only
  CHECK(status_on(lv(GfxLevel::Gfx12_5), [](AmdIsaAssembler& a) {
          a.wmma_scaled(Vop3p::v_wmma_scale_f32_16x16x128_f8f6f4, vgpr(0), vgpr(8), vgpr(24), literal(3), vgpr(1), vgpr(2));
        }) == S::LiteralNotAllowed);
  // gfx1251 DPALU_DPP.
  const auto fma_dpp = [](const IsaTarget& t, VopExtension e) {
    TestAllocator alloc;
    AmdIsaAssembler a(alloc, t);
    a.vop3(vop3_op(Vop3::v_fma_f64), vgpr(0), vgpr(2), vgpr(4), vgpr(6), Vop3Mods(), Operand(), e);
    return a.status();
  };
  VopExtension e;
  e.kind = VopExtension::Kind::Dpp16;
  e.dpp16.ctrl = dpp::row_share(3);
  CHECK(fma_dpp(level(GfxLevel::Gfx12_5), e) == S::NotOnTarget);   // gfx1250 refuses DPP on 64-bit VALU
  CHECK(fma_dpp(gfx1251(), e) == S::Ok);
  e.dpp16.ctrl = dpp::quad_perm(1, 0, 3, 2);
  CHECK(fma_dpp(gfx1251(), e) == S::NotOnTarget);
  e.kind = VopExtension::Kind::Dpp8;
  CHECK(fma_dpp(gfx1251(), e) == S::NotOnTarget);
  {
    TestAllocator alloc;
    AmdIsaAssembler a(alloc, gfx1251());
    VopExtension r;
    r.kind = VopExtension::Kind::Dpp16;
    r.dpp16.ctrl = dpp::row_share(2);
    a.vop1(Vop1::v_cvt_f64_f32, vgpr(0), vgpr(1), r);
    CHECK(a.status() == S::Ok);
    r.dpp16.ctrl = dpp::row_shl(1);
    a.vop1(Vop1::v_cvt_f64_f32, vgpr(0), vgpr(1), r);
    CHECK(a.status() == S::NotOnTarget);
  }
  {
    // A 32-bit instruction outside the list keeps the ordinary DPP rules on gfx1250.
    TestAllocator alloc;
    AmdIsaAssembler a(alloc, level(GfxLevel::Gfx12_5));
    VopExtension r;
    r.kind = VopExtension::Kind::Dpp16;
    r.dpp16.ctrl = dpp::row_shl(1);
    a.vop1(Vop1::v_mov_b32, vgpr(0), vgpr(1), r);
    CHECK(a.status() == S::Ok);
  }
}

void test_cache_policy() {
  const auto pol = [](GfxLevel l, MemAccess acc, MemScope sc, MemTemporal tmp) { return cache_policy(level(l), acc, sc, tmp); };
  const MemTemporal R = MemTemporal::Regular, NT = MemTemporal::NonTemporal;
  Optional<CachePolicy> p = pol(GfxLevel::Gfx9, MemAccess::Load, MemScope::Device, R);
  CHECK(p && p->glc && !p->slc && !p->dlc);
  p = pol(GfxLevel::Gfx9, MemAccess::Load, MemScope::Cu, R);
  CHECK(p && !p->glc);
  p = pol(GfxLevel::Gfx10, MemAccess::Load, MemScope::Device, R);
  CHECK(p && p->glc && p->dlc);
  p = pol(GfxLevel::Gfx10_3, MemAccess::Load, MemScope::ShaderEngine, R);
  CHECK(p && p->glc && !p->dlc);
  p = pol(GfxLevel::Gfx11, MemAccess::Load, MemScope::Device, NT);
  CHECK(p && p->glc && p->slc && p->dlc);
  p = pol(GfxLevel::Gfx10, MemAccess::Load, MemScope::Cu, NT);
  CHECK(p && !p->glc && p->slc && !p->dlc);
  p = pol(GfxLevel::Gfx8, MemAccess::AtomicReturn, MemScope::Cu, R);
  CHECK(p && p->glc);
  p = pol(GfxLevel::Gfx8, MemAccess::Atomic, MemScope::Device, R);
  CHECK(p && !p->glc);
  p = pol(GfxLevel::Gfx6, MemAccess::Store, MemScope::Device, R);
  CHECK(p && p->glc);
  p = pol(GfxLevel::Gfx8, MemAccess::Store, MemScope::Device, R);
  CHECK(p && !p->glc);
  p = pol(GfxLevel::Gfx10, MemAccess::Store, MemScope::ShaderEngine, R);
  CHECK(p && p->glc && !p->dlc);   // GFX10: dlc never on stores (section 16)
  p = pol(GfxLevel::Gfx11, MemAccess::Store, MemScope::Device, R);
  CHECK(p && !p->glc);
  CHECK(!pol(GfxLevel::Gfx7, MemAccess::ScalarLoad, MemScope::Device, R));
  p = pol(GfxLevel::Gfx7, MemAccess::ScalarLoad, MemScope::Cu, R);
  CHECK(p && !p->glc);
  p = pol(GfxLevel::Gfx8, MemAccess::ScalarLoad, MemScope::Device, R);
  CHECK(p && p->glc);
  p = pol(GfxLevel::Gfx10, MemAccess::ScalarLoad, MemScope::Device, R);
  CHECK(p && p->glc && p->dlc);
  CHECK(!pol(GfxLevel::Gfx11, MemAccess::ScalarLoad, MemScope::Cu, NT));
  p = pol(GfxLevel::Gfx11, MemAccess::Load, MemScope::Cu, MemTemporal::HighTemporal);
  CHECK(p && !p->glc && !p->slc && !p->dlc);
  // GFX12 cpol.
  p = pol(GfxLevel::Gfx12, MemAccess::Load, MemScope::Device, NT);
  CHECK(p && p->scope == kScopeDevice && p->th == kThNonTemporal && !p->glc);
  p = pol(GfxLevel::Gfx12, MemAccess::Load, MemScope::System, MemTemporal::LastUse);
  CHECK(p && is_bypass(*p));
  p = pol(GfxLevel::Gfx12, MemAccess::ScalarLoad, MemScope::ShaderEngine, MemTemporal::HighTemporal);
  CHECK(p && p->scope == kScopeShaderEngine && p->th == kThHighTemporal);
  CHECK(!pol(GfxLevel::Gfx12, MemAccess::Store, MemScope::Cu, MemTemporal::LastUse));
  p = pol(GfxLevel::Gfx12, MemAccess::Store, MemScope::Cu, MemTemporal::HighTemporal);
  CHECK(p && p->th == kThHighTemporal);
  p = pol(GfxLevel::Gfx12, MemAccess::AtomicReturn, MemScope::Device, NT);
  CHECK(p && p->th == (kThAtomicReturn | kThAtomicNonTemporal));
  p = pol(GfxLevel::Gfx13, MemAccess::Atomic, MemScope::Cu, R);
  CHECK(p && p->th == 0);
  CHECK(!pol(GfxLevel::Gfx12, MemAccess::Atomic, MemScope::Cu, MemTemporal::HighTemporal));
  CHECK(!prefetch_policy(level(GfxLevel::Gfx12), PrefetchHint::HtSpeculative, MemScope::Cu));
  p = prefetch_policy(level(GfxLevel::Gfx12_5), PrefetchHint::NtHtSpeculative, MemScope::Device);
  CHECK(p && p->th == 6 && p->scope == 2);
  CHECK(narrow_store_policy(level(GfxLevel::Gfx6), CachePolicy()).glc);
  CHECK(!narrow_store_policy(level(GfxLevel::Gfx7), CachePolicy()).glc);
  // Every policy the helper returns is accepted by the assembler on its level.
  for (const GfxLevel l : amdisatest::kAllLevels) {
    for (uint32_t acc = 0; acc < 4; ++acc) {
      for (uint32_t sc = 0; sc < 4; ++sc) {
        for (uint32_t tm = 0; tm < 4; ++tm) {
          const Optional<CachePolicy> c = cache_policy(level(l), static_cast<MemAccess>(acc), static_cast<MemScope>(sc), static_cast<MemTemporal>(tm));
          if (!c) continue;
          TestAllocator alloc;
          AmdIsaAssembler a(alloc, level(l));
          BufferArgs b = buf(vgpr(0), Operand(), 8, sgpr(3), 0);
          b.cache = *c;
          a.mubuf(Mubuf::buffer_load_dword, b);
          if (a.status() != EncodeStatus::Ok) {
            printf("FAILED policy %u/%u/%u refused on %s: %s\n", acc, sc, tm, level_name(l), encode_status_name(a.status()));
            ++amdisatest::g_failed;
          }
        }
      }
    }
  }
}

void test_out_of_memory_and_stickiness() {
  TestAllocator alloc;
  {
    AmdIsaAssembler a(alloc, level(GfxLevel::Gfx12));
    alloc.fail_after = 0;
    a.mubuf(Mubuf::buffer_load_dword, buf(vgpr(5), Operand(), 8, sgpr(3), 0));
    CHECK(a.status() == EncodeStatus::OutOfMemory);
    alloc.fail_after = -1;
    a.ds(Ds::ds_add_u32, dsa(Operand(), vgpr(1), vgpr(2), Operand(), 0, 0));   // sticky: nothing more is written
    CHECK(a.size() == 0 && a.status() == EncodeStatus::OutOfMemory);
  }
  CHECK(alloc.live == 0);
  {
    AmdIsaAssembler a(alloc, level(GfxLevel::Gfx11));
    a.exp(ex(exp_target::kMrt0, 1, 0, 0, 0, 0));
    a.exp(ex(exp_target::kParam0, 1, 0, 0, 0, 0));   // fails at dword 2
    a.exp(ex(exp_target::kMrt0, 1, 0, 0, 0, 0));
    CHECK(a.status() == EncodeStatus::NotOnTarget && a.error_at() == 2 && a.size() == 2);
  }
  CHECK(alloc.live == 0);
}

}  // namespace

int main() {
  test_cases();
  test_buffer_failures();
  test_image_failures();
  test_flat_failures();
  test_ds_export_interp_failures();
  test_matrix_failures();
  test_cache_policy();
  test_out_of_memory_and_stickiness();
  if (amdisatest::g_failed != 0) {
    printf("AmdIsaMemoryTest: %d failed\n", amdisatest::g_failed);
    return 1;
  }
  printf("AmdIsaMemoryTest: all passed (%u encodings)\n", static_cast<uint32_t>(sizeof(kCases) / sizeof(kCases[0])));
  return 0;
}
