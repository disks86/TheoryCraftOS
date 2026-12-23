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

// The command-stream checker of R300-R500 (AMD/R300/AmdR300CsChecker) against docs/Hardware/AMD/R300.md 17.2-17.4: the whitelist and
// its limit, every specifically checked register, relocations with and without the keep-tiling flag, the vertical-line wait in both
// display styles, every accepted type-3 packet and the rejection of the rest, the draw-time size validation of colour, depth, resolve,
// textures, vertex arrays and index buffers, HyperZ and CMASK ownership (also from several threads), and every truncated prefix and
// every single-bit flip of a valid stream.
#include <stdint.h>
#include <stdio.h>
#include <atomic>
#include <thread>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300CsChecker.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Cp.hpp"

using namespace hardware;
using namespace hardware::amd_r300;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

AmdR300Chip chip(uint16_t id) {
  AmdR300Chip c;
  if (!AmdR300Chip::identify(id, BusFacts{}, &c)) CHECK(false);
  return c;
}
constexpr uint16_t kR300 = 0x4144, kRv350 = 0x4150, kR420 = 0x4A48, kRs690 = 0x791E, kRv515 = 0x7140, kRv530 = 0x71C0;

struct Stream {
  std::vector<uint32_t> words;
  void reg(uint32_t offset, uint32_t value) {
    words.push_back(packet::type0(offset, 1));
    words.push_back(value);
  }
  void regs(uint32_t offset, std::initializer_list<uint32_t> values) {
    words.push_back(packet::type0(offset, static_cast<uint32_t>(values.size())));
    for (uint32_t v : values) words.push_back(v);
  }
  void reloc(uint32_t record) {
    words.push_back(0xC0001000u);
    words.push_back(record * 4);
  }
  void p3(uint32_t opcode, std::initializer_list<uint32_t> params) {
    words.push_back(packet::type3(opcode, static_cast<uint32_t>(params.size())));
    for (uint32_t v : params) words.push_back(v);
  }
  uint32_t at(uint32_t i) const { return words[i]; }
};

struct Rig {
  explicit Rig(uint16_t id) : c(chip(id)), checker(c) {
    relocs.assign(4 * 8, 0);
    buffers.resize(8);
    for (uint32_t i = 0; i < 8; ++i) {
      buffers[i].present = true;
      buffers[i].gpu_address = 0x100000u * (i + 1);
      buffers[i].size = 1u << 20;
    }
  }
  CsCheckResult run(Stream& s) {
    return checker.check(ArrayView<uint32_t>(s.words.data(), s.words.size()), ArrayView<const uint32_t>(relocs.data(), relocs.size()),
                         ArrayView<const CsBuffer>(buffers.data(), buffers.size()), options);
  }
  AmdR300Chip c;
  AmdR300CsChecker checker;
  std::vector<uint32_t> relocs;
  std::vector<CsBuffer> buffers;
  CsCheckOptions options;
};

struct FakeDisplay final : IAmdR300CsDisplay {
  bool crtc_by_id(uint32_t id, uint32_t* crtc, bool* enabled) override {
    if (id == 7) { *crtc = 1; *enabled = true; return true; }
    if (id == 6) { *crtc = 0; *enabled = true; return true; }
    if (id == 5) { *crtc = 1; *enabled = false; return true; }
    if (id == 9) { *crtc = 2; *enabled = true; return true; }
    return false;
  }
};

// One colour buffer of 64 x 64 ARGB8888 in record 0, scissor to 64 rows (with the 1440 offset before RV515).
void color_state(Stream& s, const AmdR300Chip& c, uint32_t pitch = 64) {
  s.reg(0x4E00, 0);                         // RB3D_CCTL: one colour buffer
  s.reg(0x4E28, 0);                         // COLOROFFSET0
  s.reloc(0);
  s.reg(0x4E38, (6u << 21) | pitch);        // COLORPITCH0: ARGB8888
  s.reloc(0);
  s.reg(0x43E4, ((c.scissor_offset() + 63) << 13) | (c.scissor_offset() + 63));
}
// One vertex array (4 dwords per vertex) in `record`.
void array_state(Stream& s, uint32_t record) {
  s.p3(packet::kLoadVbpntr, {1u | 1u << 5, 4u | 4u << 8, 0});
  s.reloc(record);
}
constexpr uint32_t vf(uint32_t walk, uint32_t count, uint32_t prim = 4) { return count << 16 | walk << 4 | prim; }

void test_whitelist() {
  // None of the registers the checker handles is in a whitelist (or the check would be bypassed).
  for (SafeList list : {SafeList::R300, SafeList::R420, SafeList::Rs600, SafeList::Rv515}) {
    for (uint32_t reg : AmdR300CsChecker::handled_registers()) CHECK(!register_is_safe(list, reg));
    for (uint32_t unit = 0; unit < 16; ++unit) {
      for (uint32_t base : {0x4400u, 0x4480u, 0x44C0u, 0x4500u, 0x4540u}) CHECK(!register_is_safe(list, base + unit * 4));
    }
  }
  Rig rig(kRv515);
  Stream s;
  s.reg(0x1720, 0x8000);                        // WAIT_UNTIL: safe, copied
  s.regs(0x4E00, {0});                          // a multi-register form of a handled register
  CHECK(rig.run(s).ok() && s.at(1) == 0x8000);
  Stream bad;
  bad.reg(0x0000, 1);
  CsCheckResult r = rig.run(bad);
  CHECK(r.error == CsCheckError::ForbiddenRegister && r.reg == 0 && r.word == 1);
  Stream above;
  above.reg(0x6D44, 1);
  CHECK(rig.run(above).error == CsCheckError::RegisterAboveLimit);
  Rig r300(kR300);
  Stream above300;
  above300.reg(0x4F64, 1);
  CHECK(r300.run(above300).error == CsCheckError::RegisterAboveLimit);
  // One-register writes check the same register every time.
  Stream one;
  one.words.push_back(packet::type0_one_reg(0x0000, 2));
  one.words.push_back(1);
  one.words.push_back(2);
  CHECK(rig.run(one).error == CsCheckError::ForbiddenRegister);
  CHECK(cs_check_errno_class(CsCheckError::NoBuffer) == amd_radeon::CsError::NotFound);
  CHECK(cs_check_errno_class(CsCheckError::BadDraw) == amd_radeon::CsError::Invalid);
  CHECK(cs_check_errno_class(CsCheckError::Ok) == amd_radeon::CsError::Ok);
  for (uint32_t e = 0; e <= static_cast<uint32_t>(CsCheckError::BadVline); ++e) {
    CHECK(cs_check_error_name(static_cast<CsCheckError>(e))[0] != '?');
  }
}

void test_relocations() {
  Rig rig(kRv515);
  rig.buffers[0].tiling = gem_tiling::kMacro | gem_tiling::kMicro;
  Stream s;
  color_state(s, rig.c);
  CHECK(rig.run(s).ok());
  CHECK(s.at(3) == 0x100000u);                                   // offset 0 + the buffer address
  CHECK(s.at(7) == ((6u << 21) | 64u | 1u << 16 | 1u << 17));    // macro, micro
  CHECK(rig.checker.track().color[0].pitch == 64 && rig.checker.track().color[0].cpp == 4);
  // Square micro tiling, and the user's tiling bits replaced.
  rig.buffers[0].tiling = gem_tiling::kMicroSquare;
  Stream sq;
  sq.reg(0x4E38, (6u << 21) | 64u | 7u << 16);
  sq.reloc(0);
  CHECK(rig.run(sq).ok() && sq.at(1) == ((6u << 21) | 64u | 2u << 17));
  // Keep-tiling: no relocation after the pitch and the bits stay.
  rig.options.keep_tiling = true;
  Stream keep;
  keep.reg(0x4E38, (6u << 21) | 64u | 1u << 16);
  keep.reg(0x4E28, 0x40);
  keep.reloc(0);
  CHECK(rig.run(keep).ok() && keep.at(1) == ((6u << 21) | 64u | 1u << 16) && keep.at(3) == 0x100040u);
  rig.options.keep_tiling = false;
  // Missing relocation, relocation naming a record without a buffer, a record past the chunk, overflow.
  Stream missing;
  missing.reg(0x4E28, 0);
  CHECK(rig.run(missing).error == CsCheckError::MissingRelocation);
  Stream wrong;
  wrong.reg(0x4E28, 0);
  wrong.reg(0x1720, 0);   // not a NOP
  CHECK(rig.run(wrong).error == CsCheckError::MissingRelocation);
  rig.buffers[3].present = false;
  Stream absent;
  absent.reg(0x4E28, 0);
  absent.reloc(3);
  CHECK(rig.run(absent).error == CsCheckError::NoBuffer);
  Stream past;
  past.reg(0x4E28, 0);
  past.reloc(8);
  CHECK(rig.run(past).error == CsCheckError::MissingRelocation);
  rig.buffers.resize(2);   // records exist in the chunk but the caller resolved only two
  Stream unresolved;
  unresolved.reg(0x4E28, 0);
  unresolved.reloc(5);
  CHECK(rig.run(unresolved).error == CsCheckError::NoBuffer);
  rig.buffers[1].gpu_address = 0xFFFFF000u;
  Stream overflow;
  overflow.reg(0x4E28, 0x2000);
  overflow.reloc(1);
  CHECK(rig.run(overflow).error == CsCheckError::AddressOverflow);

  // Two relocated registers in one packet take two NOPs in order.
  Rig two(kRv515);
  Stream pair;
  pair.regs(0x4E28, {0x10, 0x20});
  pair.reloc(1);
  pair.reloc(2);
  CHECK(two.run(pair).ok() && pair.at(1) == 0x200010u && pair.at(2) == 0x300020u);
  CHECK(two.checker.track().color[0].buffer == 1 && two.checker.track().color[1].buffer == 2);

  // ZPASS and AA resolve addresses, 2D pitch/offset with its tiling.
  Stream misc;
  misc.reg(0x4F5C, 0x80);
  misc.reloc(2);
  misc.reg(0x4E80, 0x100);
  misc.reloc(3);
  two.buffers[4].tiling = gem_tiling::kMacro | gem_tiling::kMicro;
  misc.reg(0x142C, 64u << 22 | 0x4u);   // 4 KiB into the buffer
  misc.reloc(4);
  CHECK(two.run(misc).ok());
  CHECK(misc.at(1) == 0x300080u && misc.at(5) == 0x400100u);
  CHECK(misc.at(9) == (3u << 30 | 64u << 22 | ((0x500000u + 0x1000u) >> 10)));
  two.options.keep_tiling = true;
  Stream dst;
  dst.reg(0x1428, 1u << 30 | 64u << 22);
  dst.reloc(0);
  CHECK(two.run(dst).ok() && dst.at(1) == (1u << 30 | 64u << 22 | (0x100000u >> 10)));
}

void test_state_registers() {
  Rig rig(kRv515);
  Stream s;
  s.reg(0x2084, 0x1234);
  s.reg(0x20B4, 0xFF);
  s.reg(0x2134, 0xFFFFFFFF);
  s.reg(0x2088, 0x1000005);
  s.reg(0x4E0C, 0xF);
  s.reg(0x4E04, 0x4);
  s.reg(0x4E84, 0xFFFF);
  s.reg(0x4E88, 0x5);
  s.reg(0x4E00, 3u << 5);
  CHECK(rig.run(s).ok());
  const CsTrack& t = rig.checker.track();
  CHECK(t.vf_cntl == 0x1234 && t.vtx_size == 0x7F && t.max_index == 0xFFFFFF && t.alt_num_vertices == 5);
  CHECK(t.color_channel_mask == 0xF && t.blend_cntl == 4 && t.resolve_pitch == 0x3FFE && t.resolve_ctl == 5 && t.color_count == 4);
  // Scissor: the 1440 offset before RV515, and a value below it means no rows.
  Rig r420(kR420);
  Stream sc;
  sc.reg(0x43E4, (1440u + 99) << 13);
  CHECK(r420.run(sc).ok() && r420.checker.track().max_y == 100);
  Stream sc0;
  sc0.reg(0x43E4, 100u << 13);
  CHECK(r420.run(sc0).ok() && r420.checker.track().max_y == 0);
  Stream sc515;
  sc515.reg(0x43E4, 99u << 13);
  CHECK(rig.run(sc515).ok() && rig.checker.track().max_y == 100);
  Rig rs690(kRs690);   // RS690 is before RV515 in this numbering: offset applies
  Stream scrs;
  scrs.reg(0x43E4, (1440u + 9) << 13);
  CHECK(rs690.run(scrs).ok() && rs690.checker.track().max_y == 10);
  // Family-limited registers.
  Rig r300(kR300);
  Stream alt;
  alt.reg(0x2088, 1);
  CHECK(r300.run(alt).error == CsCheckError::ForbiddenRegister);
  Stream zb;
  zb.reg(0x4BE8, 3);
  CHECK(rig.run(zb).error == CsCheckError::ForbiddenRegister);
  Rig rv530(kRv530);
  CHECK(rv530.run(zb).ok());
  // Formats: colour format 5 only on R500, unknown codes rejected; ZB_FORMAT 0..2.
  Stream f5;
  f5.reg(0x4E38, 5u << 21 | 64);
  f5.reloc(0);
  CHECK(rig.run(f5).ok() && rig.checker.track().color[0].cpp == 4);
  CHECK(r420.run(f5).error == CsCheckError::BadValue);
  Stream f8;
  f8.reg(0x4E38, 8u << 21 | 64);
  f8.reloc(0);
  CHECK(rig.run(f8).error == CsCheckError::BadValue);
  Stream zf;
  zf.reg(0x4F10, 3);
  CHECK(rig.run(zf).error == CsCheckError::BadValue);
  Stream zf1;
  zf1.reg(0x4F10, 1);
  CHECK(rig.run(zf1).ok() && rig.checker.track().z_cpp == 2);
}

void test_hyperz_cmask() {
  Rig rig(kRv515);
  Stream bw;
  bw.reg(0x4F1C, 1u << 0);
  CHECK(rig.run(bw).error == CsCheckError::NotOwner);
  for (uint32_t bit : {2u, 3u, 4u}) {
    Stream b;
    b.reg(0x4F1C, 1u << bit);
    CHECK(rig.run(b).error == CsCheckError::NotOwner);
  }
  Stream lines;
  lines.reg(0x4F1C, 1u << 5);
  CHECK(rig.run(lines).ok() && rig.checker.track().zb_clear_whole_lines);
  Stream hz;
  hz.reg(0x43A4, 0x7);
  CHECK(rig.run(hz).ok() && hz.at(1) == 0x6);   // bit 0 silently cleared
  for (uint32_t reg : {0x4F30u, 0x4F34u, 0x4F44u, 0x4F54u, 0x4028u}) {
    Stream z;
    z.reg(reg, 0);
    CHECK(rig.run(z).ok());
    Stream nz;
    nz.reg(reg, 1);
    CHECK(rig.run(nz).error == CsCheckError::NotOwner);
  }
  Stream clear;
  clear.p3(packet::kClearZmask, {0, 100, 0});
  CHECK(rig.run(clear).error == CsCheckError::NotOwner);
  Stream hiz;
  hiz.p3(packet::kClearHiz, {0, 100, 0});
  CHECK(rig.run(hiz).error == CsCheckError::NotOwner);
  Stream cctl;
  cctl.reg(0x4E00, 1u << 10);
  CHECK(rig.run(cctl).error == CsCheckError::NotOwner);
  Stream cm;
  cm.p3(packet::kClearCmask, {0, 100, 0});
  CHECK(rig.run(cm).error == CsCheckError::NotOwner);

  rig.options.hyperz_owner = true;
  CHECK(rig.run(bw).ok() && rig.run(clear).ok() && rig.run(hiz).ok());
  Stream hz2;
  hz2.reg(0x43A4, 0x7);
  CHECK(rig.run(hz2).ok() && hz2.at(1) == 0x7);
  Stream nz;
  nz.reg(0x4F34, 64);
  CHECK(rig.run(nz).ok());
  CHECK(rig.run(cctl).error == CsCheckError::NotOwner);   // HyperZ does not give CMASK
  rig.options.cmask_owner = true;
  CHECK(rig.run(cctl).ok() && rig.run(cm).ok());
  // GB_Z_PEQ_CONFIG exists from RV350 on.
  Rig r300(kR300);
  r300.options.hyperz_owner = true;
  Stream peq;
  peq.reg(0x4028, 1);
  CHECK(r300.run(peq).error == CsCheckError::ForbiddenRegister);
  Rig rv350(kRv350);
  rv350.options.hyperz_owner = true;
  CHECK(rv350.run(peq).ok());
}

void test_draws() {
  Rig rig(kRv515);
  rig.buffers[0].size = 64u * 4 * 64;   // exactly pitch x 4 x 64 rows
  rig.buffers[1].size = 4u * 4 * 2;     // stride 4 dwords x (3 - 1) vertices x 4
  auto build = [&](uint32_t count) {
    Stream s;
    color_state(s, rig.c);
    array_state(s, 1);
    s.p3(packet::kDrawVbuf2, {vf(2, count)});
    return s;
  };
  Stream ok = build(3);
  CHECK(rig.run(ok).ok());
  CHECK(ok.at(ok.words.size() - 5) == 0x200000u);   // array offset relocated
  Stream big = build(4);
  CHECK(rig.run(big).error == CsCheckError::BufferTooSmall);
  rig.buffers[0].size -= 1;
  Stream small = build(3);
  CHECK(rig.run(small).error == CsCheckError::BufferTooSmall);
  rig.buffers[0].size += 1;
  // Wrong walk, unbound colour buffer, no array.
  Stream walk;
  color_state(walk, rig.c);
  array_state(walk, 1);
  walk.p3(packet::kDrawVbuf2, {vf(1, 3)});
  CHECK(rig.run(walk).error == CsCheckError::BadDraw);
  Stream unbound;
  unbound.reg(0x4E00, 1u << 5);   // two colour buffers, only one bound
  unbound.reg(0x4E28, 0);
  unbound.reloc(0);
  unbound.reg(0x4E38, 6u << 21 | 64);
  unbound.reloc(0);
  unbound.reg(0x43E4, 63u << 13 | 63u);
  array_state(unbound, 1);
  unbound.p3(packet::kDrawVbuf2, {vf(2, 3)});
  CHECK(rig.run(unbound).error == CsCheckError::BadDraw);
  Stream noarray;
  color_state(noarray, rig.c);
  noarray.p3(packet::kDrawVbuf2, {vf(2, 3)});
  CHECK(rig.run(noarray).error == CsCheckError::BadDraw);
  // Defaults before any state: four colour buffers, none bound.
  Stream bare;
  array_state(bare, 1);
  bare.p3(packet::kDrawVbuf2, {vf(2, 3)});
  CHECK(rig.run(bare).error == CsCheckError::BadDraw);
  // The old form with its vertex-format word, and a VBUF with extra words.
  Stream old;
  color_state(old, rig.c);
  array_state(old, 1);
  old.p3(packet::kDrawVbuf, {0, vf(2, 3)});
  CHECK(rig.run(old).ok());
  Stream extra;
  color_state(extra, rig.c);
  array_state(extra, 1);
  extra.p3(packet::kDrawVbuf2, {vf(2, 3), 0});
  CHECK(rig.run(extra).error == CsCheckError::BadDraw);
  // R500 alternate vertex count.
  Stream alt;
  color_state(alt, rig.c);
  array_state(alt, 1);
  alt.reg(0x2088, 100);
  alt.p3(packet::kDrawVbuf2, {vf(2, 0) | 1u << 14});
  CHECK(rig.run(alt).error == CsCheckError::BufferTooSmall);
  Rig r420(kR420);
  Stream alt420;
  color_state(alt420, r420.c);
  array_state(alt420, 1);
  alt420.p3(packet::kDrawVbuf2, {vf(2, 3) | 1u << 14});
  CHECK(r420.run(alt420).error == CsCheckError::BadDraw);

  // Several arrays: pairs and a final odd one, each relocated in order.
  Rig three(kRv515);
  Stream arrays;
  color_state(arrays, three.c);
  arrays.p3(packet::kLoadVbpntr, {3, 2u | 2u << 8 | 3u << 16 | 3u << 24, 0x10, 0x20, 1u | 1u << 8, 0x30});
  arrays.reloc(1);
  arrays.reloc(2);
  arrays.reloc(3);
  arrays.p3(packet::kDrawVbuf2, {vf(2, 3)});
  CHECK(three.run(arrays).ok());
  const CsTrack& t = three.checker.track();
  CHECK(t.array_count == 3 && t.arrays[0].stride == 2 && t.arrays[1].stride == 3 && t.arrays[1].size == 3 && t.arrays[2].stride == 1);
  CHECK(t.arrays[2].buffer == 3 && t.arrays[1].offset == 0x20);
  const size_t base = arrays.words.size() - 2 - 6 - 7;   // the LOAD_VBPNTR header
  CHECK(arrays.at(base + 3) == 0x200010u && arrays.at(base + 4) == 0x300020u && arrays.at(base + 6) == 0x400030u);
  Stream badn;
  badn.p3(packet::kLoadVbpntr, {17});
  CHECK(three.run(badn).error == CsCheckError::BadValue);
  Stream badcount;
  badcount.p3(packet::kLoadVbpntr, {2, 0, 0});   // 2 arrays need 4 parameters
  CHECK(three.run(badcount).error == CsCheckError::BadValue);
  Stream fewrelocs;
  fewrelocs.p3(packet::kLoadVbpntr, {2, 0, 0, 0});
  fewrelocs.reloc(1);
  CHECK(three.run(fewrelocs).error == CsCheckError::MissingRelocation);
}

void test_indexed_and_immediate() {
  Rig rig(kRv515);
  rig.buffers[1].size = 4u * 4 * 5;   // stride 4 dwords x max index 5 x 4
  rig.buffers[2].size = 12;           // three dwords of indices
  auto build = [&](uint32_t max_index, uint32_t port, uint32_t dwords) {
    Stream s;
    color_state(s, rig.c);
    array_state(s, 1);
    s.reg(0x2134, max_index);
    s.p3(packet::kDrawIndx2, {vf(1, 6)});
    s.p3(packet::kIndxBuffer, {port, 0, dwords});
    s.reloc(2);
    return s;
  };
  const uint32_t port = 1u << 31 | (0x2040u >> 2);
  Stream ok = build(5, port, 3);
  CHECK(rig.run(ok).ok() && ok.at(ok.words.size() - 4) == 0x300000u);
  Stream max = build(6, port, 3);
  CHECK(rig.run(max).error == CsCheckError::BufferTooSmall);
  Stream size = build(5, port, 4);
  CHECK(rig.run(size).error == CsCheckError::BufferTooSmall);
  Stream other_port = build(5, 1u << 31 | (0x2044u >> 2), 3);
  CHECK(rig.run(other_port).error == CsCheckError::BadValue);
  Stream no_one = build(5, 0x2040u >> 2, 3);
  CHECK(rig.run(no_one).error == CsCheckError::BadValue);
  Stream short_ib;
  short_ib.p3(packet::kIndxBuffer, {port, 0});
  CHECK(rig.run(short_ib).error == CsCheckError::BadValue);
  Stream odd;
  odd.p3(packet::kIndxBuffer, {port, 2, 1});
  odd.reloc(2);
  CHECK(rig.run(odd).error == CsCheckError::BadValue);
  // Inline 16-bit and 32-bit indices.
  Stream inl;
  color_state(inl, rig.c);
  array_state(inl, 1);
  inl.reg(0x2134, 2);
  inl.p3(packet::kDrawIndx2, {vf(1, 3), 0x00010000, 2});
  CHECK(rig.run(inl).ok());
  Stream inl_bad;
  color_state(inl_bad, rig.c);
  array_state(inl_bad, 1);
  inl_bad.p3(packet::kDrawIndx2, {vf(1, 3), 0, 0, 0});
  CHECK(rig.run(inl_bad).error == CsCheckError::BadDraw);
  Stream inl32;
  color_state(inl32, rig.c);
  array_state(inl32, 1);
  inl32.p3(packet::kDrawIndx2, {vf(1, 3) | 1u << 11, 0, 1, 2});
  CHECK(rig.run(inl32).ok());

  // Immediate vertices: data must be exactly vertex size x count.
  Stream immd;
  color_state(immd, rig.c);
  immd.reg(0x20B4, 2);
  immd.p3(packet::kDrawImmd2, {vf(3, 2), 1, 2, 3, 4});
  CHECK(rig.run(immd).ok());
  Stream immd_bad;
  color_state(immd_bad, rig.c);
  immd_bad.reg(0x20B4, 2);
  immd_bad.p3(packet::kDrawImmd2, {vf(3, 2), 1, 2, 3});
  CHECK(rig.run(immd_bad).error == CsCheckError::BadDraw);
  Stream immd_walk;
  color_state(immd_walk, rig.c);
  immd_walk.reg(0x20B4, 2);
  immd_walk.p3(packet::kDrawImmd2, {vf(2, 2), 1, 2, 3, 4});
  CHECK(rig.run(immd_walk).error == CsCheckError::BadDraw);
  Stream immd_old;
  color_state(immd_old, rig.c);
  immd_old.reg(0x20B4, 1);
  immd_old.p3(packet::kDrawImmd, {0, vf(3, 2), 1, 2});
  CHECK(rig.run(immd_old).ok());
  // Accepted and rejected opcodes.
  Stream nop;
  nop.p3(packet::kNop, {1, 2, 3});
  CHECK(rig.run(nop).ok());
  for (uint32_t opcode : {packet::kBitbltMulti, packet::kDraw128, 0x2Bu, 0x10u + 1}) {
    Stream s;
    s.p3(opcode, {0});
    CHECK(rig.run(s).error == CsCheckError::BadOpcode);
  }
}

void test_depth_resolve_textures() {
  Rig rig(kRv515);
  // Depth: 64 x 64 at 4 bytes.
  rig.buffers[3].size = 64u * 4 * 64;
  auto depth = [&](uint32_t format) {
    Stream s;
    color_state(s, rig.c);
    s.reg(0x4F00, 2);
    s.reg(0x4F10, format);
    s.reg(0x4F20, 0);
    s.reloc(3);
    s.reg(0x4F24, 64);
    s.reloc(3);
    s.reg(0x20B4, 1);
    s.p3(packet::kDrawImmd2, {vf(3, 1), 0});
    return s;
  };
  Stream d24 = depth(2);
  CHECK(rig.run(d24).ok());
  rig.buffers[3].size -= 4;
  Stream d24small = depth(2);
  CHECK(rig.run(d24small).error == CsCheckError::BufferTooSmall);
  Stream d16 = depth(0);
  CHECK(rig.run(d16).ok());
  Stream zonly;
  color_state(zonly, rig.c);
  zonly.reg(0x4F00, 2);
  zonly.reg(0x20B4, 1);
  zonly.p3(packet::kDrawImmd2, {vf(3, 1), 0});
  CHECK(rig.run(zonly).error == CsCheckError::BadDraw);

  // Resolve: CB0's format, resolve pitch.
  rig.buffers[4].size = 64u * 4 * 64;
  auto resolve = [&](uint32_t pitch) {
    Stream s;
    color_state(s, rig.c);
    s.reg(0x4E80, 0);
    s.reloc(4);
    s.reg(0x4E84, pitch);
    s.reg(0x4E88, 5);
    s.reg(0x20B4, 1);
    s.p3(packet::kDrawImmd2, {vf(3, 1), 0});
    return s;
  };
  Stream rs = resolve(64);
  CHECK(rig.run(rs).ok());
  Stream rbig = resolve(66);
  CHECK(rig.run(rbig).error == CsCheckError::BufferTooSmall);

  // Textures: a 64 x 64 ARGB8888 chain of 7 levels = 4 x (4096 + 1024 + 256 + 64 + 16 + 4 + 1) bytes.
  auto tex = [&](uint32_t format0, uint32_t format1, uint32_t format2, uint32_t record) {
    Stream s;
    color_state(s, rig.c);
    s.reg(0x4104, 1u << 5);
    s.reg(0x4480 + 20, format0);
    s.reg(0x44C0 + 20, format1);
    s.reg(0x4500 + 20, format2);
    s.reg(0x4400 + 20, 2u << 13 | 6u << 17);
    s.reg(0x4540 + 20, 0x3);   // endian bits from the user
    s.reloc(record);
    s.reg(0x20B4, 1);
    s.p3(packet::kDrawImmd2, {vf(3, 1), 0});
    return s;
  };
  rig.buffers[5].size = 4u * 5461;
  rig.buffers[5].tiling = gem_tiling::kMacro | gem_tiling::kMicro;
  Stream t = tex(63u | 63u << 11 | 6u << 26, 0x0C, 0, 5);
  CHECK(rig.run(t).ok());
  CHECK(t.at(t.words.size() - 8) == ((0x600000u + 0x3u) | (1u << 2 | 1u << 3)));
  CHECK(rig.checker.track().texture[5].mip_filter == 2 && rig.checker.track().texture[5].max_level == 6);
  rig.buffers[5].size -= 1;
  Stream tsmall = tex(63u | 63u << 11 | 6u << 26, 0x0C, 0, 5);
  CHECK(rig.run(tsmall).error == CsCheckError::BufferTooSmall);
  // DXT1 64 x 64, one level: 16 x 16 blocks of 8 bytes. As a cube map, six times that.
  rig.buffers[6].size = 2048;
  Stream dxt = tex(63u | 63u << 11, 0x0F, 0, 6);
  CHECK(rig.run(dxt).ok() && rig.checker.track().texture[5].compressed);
  Stream cube = tex(63u | 63u << 11, 0x0F | 2u << 25, 0, 6);
  CHECK(rig.run(cube).error == CsCheckError::BufferTooSmall);
  rig.buffers[6].size = 2048 * 6;
  Stream cube_ok = tex(63u | 63u << 11, 0x0F | 2u << 25, 0, 6);
  CHECK(rig.run(cube_ok).ok());
  // 3D: 16 x 16 x 8 (log2 depth 3) at 4 bytes = 8192.
  rig.buffers[7].size = 8192;
  Stream vol = tex(15u | 15u << 11 | 3u << 22, 0x0C | 1u << 25, 0, 7);
  CHECK(rig.run(vol).ok());
  rig.buffers[7].size = 8191;
  Stream vol_small = tex(15u | 15u << 11 | 3u << 22, 0x0C | 1u << 25, 0, 7);
  CHECK(rig.run(vol_small).error == CsCheckError::BufferTooSmall);
  // Explicit pitch: 100 wide with pitch 128 x 50 rows x 4.
  rig.buffers[7].size = 128u * 50 * 4;
  Stream pitched = tex(99u | 49u << 11 | 1u << 31, 0x0C, 127, 7);
  CHECK(rig.run(pitched).ok());
  Stream pitched_big = tex(99u | 49u << 11 | 1u << 31, 0x0C, 128, 7);
  CHECK(rig.run(pitched_big).error == CsCheckError::BufferTooSmall);
  // R500 bit 11: a 2049-wide one-level texture.
  rig.buffers[7].size = 2049u * 4;
  Stream wide = tex(0u, 0x0C, 1u << 15, 7);
  CHECK(rig.run(wide).ok());
  rig.buffers[7].size = 2049u * 4 - 1;
  Stream wide_small = tex(0u, 0x0C, 1u << 15, 7);
  CHECK(rig.run(wide_small).error == CsCheckError::BufferTooSmall);
  // Format rules: second table only on R500, ATI2N not before R400, coordinate type 3, an enabled unit without a buffer.
  Rig rv350(kRv350);
  Stream msb;
  msb.reg(0x4500, 1u << 14);
  CHECK(rv350.run(msb).error == CsCheckError::BadValue);
  CHECK(rig.run(msb).ok() && rig.checker.track().texture[0].second_table);
  Stream ati2n;
  ati2n.reg(0x44C0, 0x1F);
  CHECK(rv350.run(ati2n).error == CsCheckError::BadValue);
  Rig r420(kR420);
  CHECK(r420.run(ati2n).ok());
  Stream coord;
  coord.reg(0x44C0, 3u << 25);
  CHECK(rig.run(coord).error == CsCheckError::BadValue);
  Stream nobuf;
  color_state(nobuf, rig.c);
  nobuf.reg(0x4104, 1);
  nobuf.reg(0x20B4, 1);
  nobuf.p3(packet::kDrawImmd2, {vf(3, 1), 0});
  CHECK(rig.run(nobuf).error == CsCheckError::BadDraw);
  Stream badfmt;
  color_state(badfmt, rig.c);
  badfmt.reg(0x4104, 1);
  badfmt.reg(0x4500, 1u << 14);
  badfmt.reg(0x44C0, 9);   // second-table code 9 does not exist
  badfmt.reg(0x4540, 0);
  badfmt.reloc(5);
  badfmt.reg(0x20B4, 1);
  badfmt.p3(packet::kDrawImmd2, {vf(3, 1), 0});
  CHECK(rig.run(badfmt).error == CsCheckError::BadDraw);
  // Keep-tiling keeps the low five bits of TX_OFFSET.
  rig.options.keep_tiling = true;
  Stream keep;
  keep.reg(0x4540, 0x105);
  keep.reloc(1);
  CHECK(rig.run(keep).ok() && keep.at(1) == (0x200100u | 0x5u));
}

void test_vline() {
  FakeDisplay display;
  Rig legacy(kR300);
  legacy.options.display = &display;
  auto build = [](uint32_t range_reg, uint32_t crtc_id) {
    Stream s;
    s.reg(range_reg, 100u | 200u << 16);
    s.reg(0x1720, 1u << 3);
    s.p3(packet::kNop, {crtc_id});
    return s;
  };
  Stream second = build(0x0218, 7);
  CHECK(legacy.run(second).ok());
  CHECK(second.at(0) == packet::type0(0x0318, 1) && second.at(3) == (1u << 3 | 1u << 31));
  Stream first = build(0x0218, 6);
  CHECK(legacy.run(first).ok() && first.at(0) == packet::type0(0x0218, 1) && first.at(3) == 1u << 3);
  Stream off = build(0x0218, 5);
  CHECK(legacy.run(off).ok());
  for (uint32_t w : off.words) CHECK(w == packet::kType2);
  Stream unknown = build(0x0218, 1);
  CHECK(legacy.run(unknown).error == CsCheckError::BadVline);
  Stream third = build(0x0218, 9);
  CHECK(legacy.run(third).error == CsCheckError::BadVline);
  Stream no_wait;
  no_wait.reg(0x0218, 0);
  no_wait.reg(0x1720, 1u << 15);   // no vline bit
  no_wait.p3(packet::kNop, {6});
  CHECK(legacy.run(no_wait).error == CsCheckError::BadVline);
  Stream no_nop;
  no_nop.reg(0x0218, 0);
  no_nop.reg(0x1720, 1u << 1);
  CHECK(legacy.run(no_nop).error == CsCheckError::BadVline);
  Stream two_regs;
  two_regs.regs(0x0218, {0, 0});
  CHECK(legacy.run(two_regs).error == CsCheckError::BadVline);
  Rig nodisplay(kR300);
  Stream nd = build(0x0218, 6);
  CHECK(nodisplay.run(nd).error == CsCheckError::BadVline);
  // AVIVO: the D2 register, WAIT_UNTIL unchanged; the legacy register is not the vline register there.
  Rig avivo(kRv515);
  avivo.options.display = &display;
  Stream av = build(0x6538, 7);
  CHECK(avivo.run(av).ok() && av.at(0) == packet::type0(0x6D38, 1) && av.at(3) == 1u << 3);
  Stream av_legacy = build(0x0218, 7);
  CHECK(avivo.run(av_legacy).error == CsCheckError::ForbiddenRegister);
}

void test_malformed() {
  Rig rig(kRv515);
  Stream type1;
  type1.words.push_back(1u << 30);
  CHECK(rig.run(type1).error == CsCheckError::BadPacket);
  Stream cut;
  cut.words.push_back(packet::type0(0x1720, 2));
  cut.words.push_back(0);
  CHECK(rig.run(cut).error == CsCheckError::BadPacket);
  Stream cut3;
  cut3.words.push_back(packet::type3(packet::kNop, 4));
  CHECK(rig.run(cut3).error == CsCheckError::BadPacket);
  Stream empty;
  CHECK(rig.run(empty).ok());
  Stream fill;
  fill.words.push_back(packet::kType2);
  CHECK(rig.run(fill).ok());
}

// A stream that uses every path, for the truncation and bit-flip runs.
Stream full_stream(const AmdR300Chip& c) {
  Stream s;
  color_state(s, c);
  s.reg(0x4F00, 2);
  s.reg(0x4F10, 2);
  s.reg(0x4F20, 0);
  s.reloc(3);
  s.reg(0x4F24, 64);
  s.reloc(3);
  s.reg(0x4104, 1);
  s.reg(0x4480, 15u | 15u << 11);
  s.reg(0x44C0, 0x0C);
  s.reg(0x4540, 0);
  s.reloc(4);
  array_state(s, 1);
  s.reg(0x2134, 5);
  s.p3(packet::kDrawIndx2, {vf(1, 6)});
  s.p3(packet::kIndxBuffer, {1u << 31 | (0x2040u >> 2), 0, 3});
  s.reloc(2);
  s.reg(0x20B4, 2);
  s.p3(packet::kDrawImmd2, {vf(3, 2), 1, 2, 3, 4});
  s.p3(packet::kDrawVbuf2, {vf(2, 3)});
  return s;
}

void test_truncation_and_flips() {
  Rig rig(kRv515);
  const Stream good = full_stream(rig.c);
  {
    Stream copy = good;
    CHECK(rig.run(copy).ok());
  }
  uint32_t rejected_prefixes = 0;
  for (size_t n = 0; n < good.words.size(); ++n) {
    Stream prefix;
    prefix.words.assign(good.words.begin(), good.words.begin() + static_cast<long>(n));
    const CsCheckResult r = rig.run(prefix);
    if (!r.ok()) ++rejected_prefixes;
    CHECK(r.word <= n);
  }
  CHECK(rejected_prefixes > good.words.size() / 2);   // most cuts split a packet or a relocation
  uint32_t rejected = 0, total = 0;
  for (size_t i = 0; i < good.words.size(); ++i) {
    for (uint32_t bit = 0; bit < 32; ++bit) {
      Stream flipped = good;
      flipped.words[i] ^= 1u << bit;
      const CsCheckResult r = rig.run(flipped);
      ++total;
      if (!r.ok()) ++rejected;
      CHECK(r.word < flipped.words.size() || r.ok());
      // A flip in a packet header's type field always breaks the stream.
      const bool header = i == 0;
      if (header && bit >= 30) CHECK(!r.ok());
    }
  }
  CHECK(rejected > 0 && rejected < total);
}

void test_ownership_threads() {
  AmdR300HyperZOwnership own;
  CHECK(own.want_hyperz(1, true) && !own.want_hyperz(2, true) && own.want_hyperz(1, true));
  CHECK(own.owns_hyperz(1) && !own.owns_hyperz(2) && !own.owns_hyperz(0));
  CHECK(!own.want_hyperz(2, false) && own.owns_hyperz(1));   // a non-owner's release changes nothing
  CHECK(!own.want_hyperz(1, false) && !own.owns_hyperz(1));
  CHECK(own.want_cmask(2, true) && own.want_hyperz(3, true));
  own.release_all(2);
  CHECK(!own.owns_cmask(2) && own.owns_hyperz(3));
  own.release_all(3);
  CHECK(!own.want_hyperz(0, true) && !own.owns_hyperz(0));

  AmdR300HyperZOwnership shared;
  std::atomic<int> holders{0}, grants{0};
  std::vector<std::thread> threads;
  for (uint32_t t = 0; t < 8; ++t) {
    threads.emplace_back([&, t] {
      const uint32_t client = t + 1;
      for (int i = 0; i < 20000; ++i) {
        if (shared.want_hyperz(client, true)) {
          if (holders.fetch_add(1) != 0) CHECK(false);
          grants.fetch_add(1);
          CHECK(shared.owns_hyperz(client));
          holders.fetch_sub(1);
          if (i & 1) (void)shared.want_hyperz(client, false);
          else shared.release_all(client);
        }
        (void)shared.want_cmask(client, (i & 3) == 0);
      }
    });
  }
  for (std::thread& t : threads) t.join();
  CHECK(grants.load() > 0 && holders.load() == 0);
}

}  // namespace

int main() {
  test_whitelist();
  test_relocations();
  test_state_registers();
  test_hyperz_cmask();
  test_draws();
  test_indexed_and_immediate();
  test_depth_resolve_textures();
  test_vline();
  test_malformed();
  test_truncation_and_flips();
  test_ownership_threads();
  if (g_failed) {
    printf("AmdR300CsCheckerTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdR300CsCheckerTest: all passed\n");
  return 0;
}
