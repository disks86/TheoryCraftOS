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

// The user GFX command stream checker of the R600/R700 unit (docs/Hardware/AMD/R600R700.md sections 10.2, 10.9, 17 and the
// SafeRegisters companion): the generated register bitmap, every packet rule, the relocation NOPs and the patching of address and
// tiling words, the draw-time surface checks of colour, depth, metadata and stream-out buffers, the scan-line wait rewrite, the
// per-family packet limits, and every prefix and every single-bit flip of a valid stream. Expected values are worked out by hand from
// the document.
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Cs.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Pm4.hpp"

using namespace hardware;
using namespace hardware::amd_r600;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

const AmdR600Tiling kTiling{4, 2, 256};

constexpr uint32_t kCbColor0Base = 0x28040, kCbColor0Size = 0x28060, kCbColor0View = 0x28080, kCbColor0Info = 0x280A0;
constexpr uint32_t kCbColor0Tile = 0x280C0, kCbColor0Frag = 0x280E0, kCbTargetMask = 0x28238, kPaScAaConfig = 0x28C04;
constexpr uint32_t kDbDepthSize = 0x28000, kDbDepthView = 0x28004, kDbDepthBase = 0x2800C, kDbDepthInfo = 0x28010;
constexpr uint32_t kDbHtileDataBase = 0x28014, kDbDepthControl = 0x28800, kDbHtileSurface = 0x28D24;
constexpr uint32_t kVgtStrmoutEn = 0x28AB0, kVgtStrmoutBufferEn = 0x28B20, kVgtStrmoutSize0 = 0x28AD0, kVgtStrmoutBase0 = 0x28AD8;
constexpr uint32_t kSqConfig = 0x8C00, kSqPgmStartPs = 0x28840;

// Relocation table: 0 a 64 x 64 32-bit 1D-tiled colour buffer above 4 GiB, 1 a 1 MiB linear buffer, 2 a 16-byte buffer.
const AmdR600CsRelocation kRelocations[] = {
    {0x100000000ull, 64 * 64 * 4, kCsTilingMicro},
    {0x40000000ull, 1 << 20, 0},
    {0x50000000ull, 16, 0},
    {0x60000000ull, 1 << 20, kCsTilingMacro},
};
ArrayView<const AmdR600CsRelocation> relocs() { return ArrayView<const AmdR600CsRelocation>(kRelocations, 4); }

const AmdR600CsCrtc kCrtcs[] = {{0x30, 0, true}, {0x31, 1, true}, {0x32, 1, false}};

struct Stream {
  std::vector<uint32_t> w;
  std::vector<size_t> boundaries{0};   // word counts at which the stream ends between packets (and their relocations)
  void add(std::initializer_list<uint32_t> words) { w.insert(w.end(), words); }
  void end() { boundaries.push_back(w.size()); }
  void reloc(uint32_t index) { add({pm4::type3(pm4::kNop, 1), index * 4}); }
  void context(uint32_t reg, std::initializer_list<uint32_t> values) {
    add({pm4::type3(0x69, static_cast<uint32_t>(values.size()) + 1), (reg - 0x28000) >> 2});
    add(values);
  }
  void config(uint32_t reg, std::initializer_list<uint32_t> values) {
    add({pm4::type3(0x68, static_cast<uint32_t>(values.size()) + 1), (reg - 0x8000) >> 2});
    add(values);
  }
  ArrayView<uint32_t> view() { return ArrayView<uint32_t>(w.data(), w.size()); }
};

AmdR600CsResult run(Stream& s, const AmdR600Chip& chip, bool keep_tiling = false) {
  AmdR600CsOptions options;
  options.keep_tiling = keep_tiling;
  options.crtcs = ArrayView<const AmdR600CsCrtc>(kCrtcs, 3);
  return check_cs_stream(chip, kTiling, s.view(), relocs(), options);
}

const AmdR600Chip kRv770 = AmdR600Chip::for_tests(Family::RV770, 0x9440);
const AmdR600Chip kR600 = AmdR600Chip::for_tests(Family::R600, 0x9400);
const AmdR600Chip kRv670 = AmdR600Chip::for_tests(Family::RV670, 0x9501);
const AmdR600Chip kRv610 = AmdR600Chip::for_tests(Family::RV610, 0x94C1);
const AmdR600Chip kRs780 = AmdR600Chip::for_tests(Family::RS780, 0x9610, true);

constexpr uint32_t kColour8888 = 0x1A << 2;            // CB_COLORn_INFO.FORMAT = COLOR_8_8_8_8
constexpr uint32_t kSize64x64 = 7 | (63u << 10);       // pitch 64, 64 rows

// The state a draw needs: colour 0 bound (relocation 0), the other targets masked off, depth off, stream-out off, 1 sample.
void framebuffer(Stream& s, uint32_t base_field = 0, uint32_t info_extra = 0) {
  s.context(kCbColor0Base, {base_field});
  s.reloc(0);
  s.end();
  s.context(kCbColor0Size, {kSize64x64});
  s.end();
  s.context(kCbColor0View, {0});
  s.end();
  s.context(kCbColor0Info, {kColour8888 | info_extra});
  s.end();   // the INFO relocation is optional: the stream may end here
  s.reloc(0);
  s.end();
  s.context(kCbTargetMask, {0xF});
  s.end();
  s.context(kPaScAaConfig, {0});
  s.end();
  s.context(kDbDepthControl, {0});
  s.end();
  s.context(kVgtStrmoutEn, {0});
  s.end();
}

void draw_auto(Stream& s) {
  s.add({pm4::type3(0x2D, 2), 3, 2});
  s.end();
}

void test_tables() {
  CHECK(cs_safe_register_count() == 755);
  CHECK(cs_checked_register_count() == 157);
  CHECK(cs_register_safe(0x8040));     // WAIT_UNTIL
  CHECK(cs_register_safe(0x3CFF4));    // SQ_VTX_START_INST_LOC, the highest listed offset
  CHECK(cs_register_safe(0x8490));     // CP_STRMOUT_CNTL
  CHECK(!cs_register_safe(kCbColor0Base));
  CHECK(cs_register_checked(kCbColor0Base));
  CHECK(cs_register_checked(0x28D24));  // DB_HTILE_SURFACE, the last checked register
  CHECK(!cs_register_checked(0x8040));
  CHECK(!cs_register_safe(0x8010));    // GRBM_STATUS: neither list
  CHECK(!cs_register_checked(0x8010));
  CHECK(!cs_register_safe(0x3D000));   // past the bitmap
  CHECK(!cs_register_safe(0x8042));    // unaligned
  CHECK(cs_status_name(AmdR600CsStatus::BadVline)[0] != '\0');
}

void test_draw_and_patching() {
  Stream s;
  s.add({pm4::type3(0x28, 2), 0x80000000u, 0x80000000u});   // CONTEXT_CONTROL
  s.add({pm4::kType2});
  framebuffer(s, 0x10);
  draw_auto(s);
  // The base needs 0x10 << 8 + 16 KiB: relocation 0 holds exactly 16 KiB, so offset 0x10 must fail; use offset 0.
  AmdR600CsResult r = run(s, kRv770);
  CHECK(r.status == AmdR600CsStatus::BadSurface);
  CHECK(r.reg == kCbColor0Base);

  Stream ok;
  framebuffer(ok, 0);
  draw_auto(ok);
  r = run(ok, kRv770);
  CHECK(r.status == AmdR600CsStatus::Ok);
  CHECK(r.draws == 1);
  CHECK(r.relocations == 2);
  CHECK(ok.w[2] == 0x01000000u);                                         // base: 0 + (0x100000000 >> 8)
  CHECK(ok.w[11 + 2] == (kColour8888 | 2u << 8));                       // INFO: ARRAY_MODE 1D tiled from the micro flag

  // Keep tiling flags: the 2D mode the stream wrote stays. 2D thin with B = 4, P = 2, bpe 4: pitch alignment max(32, 256 * 4 / 32)
  // = 32, height 16, base max(4 * 2 * 64 * 4, 32 * 4 * 16) = 2048; 64 x 64 x 4 = 16 KiB fits.
  Stream keep;
  framebuffer(keep, 0, 4u << 8);
  draw_auto(keep);
  CHECK(run(keep, kRv770, true).status == AmdR600CsStatus::Ok);
  CHECK(keep.w[13] == (kColour8888 | 4u << 8));
  // The same 2D surface with 60 rows (SLICE_TILE_MAX 59: 64 x 60 / 64) is not a multiple of the height alignment 16.
  Stream rows;
  framebuffer(rows, 0, 4u << 8);
  rows.context(kCbColor0Size, {7 | (59u << 10)});
  draw_auto(rows);
  CHECK(run(rows, kRv770, true).status == AmdR600CsStatus::BadSurface);
}

void test_unknown_state() {
  Stream s;
  s.context(kCbColor0Info, {kColour8888});
  draw_auto(s);
  // CB_TARGET_MASK never written: every target counts as enabled and target 1 has no INFO.
  AmdR600CsResult r = run(s, kRv770);
  CHECK(r.status == AmdR600CsStatus::UnknownState);
  CHECK(r.reg == kCbColor0Info + 4);

  Stream no_aa;
  no_aa.context(kCbColor0Base, {0});
  no_aa.reloc(0);
  no_aa.context(kCbColor0Size, {kSize64x64});
  no_aa.context(kCbColor0View, {0});
  no_aa.context(kCbColor0Info, {kColour8888});
  no_aa.context(kCbTargetMask, {0xF});
  no_aa.context(kDbDepthControl, {0});
  no_aa.context(kVgtStrmoutEn, {0});
  draw_auto(no_aa);
  r = run(no_aa, kRv770);
  CHECK(r.status == AmdR600CsStatus::UnknownState);
  CHECK(r.reg == kPaScAaConfig);

  // Depth control unknown: the depth buffer counts as used.
  Stream no_depth;
  no_depth.context(kCbTargetMask, {0});
  draw_auto(no_depth);
  r = run(no_depth, kRv770);
  CHECK(r.status == AmdR600CsStatus::UnknownState);
  CHECK(r.reg == kDbDepthInfo);

  // Stream-out enable unknown and no buffer mask.
  Stream no_so;
  no_so.context(kCbTargetMask, {0});
  no_so.context(kDbDepthControl, {0});
  draw_auto(no_so);
  r = run(no_so, kRv770);
  CHECK(r.status == AmdR600CsStatus::UnknownState);
  CHECK(r.reg == kVgtStrmoutBufferEn);

  // Everything off: nothing to check.
  Stream off;
  off.context(kCbTargetMask, {0});
  off.context(kDbDepthControl, {0});
  off.context(kVgtStrmoutBufferEn, {0});
  draw_auto(off);
  CHECK(run(off, kRv770).status == AmdR600CsStatus::Ok);

  // A target with format INVALID is off even when the mask enables it.
  Stream invalid;
  invalid.context(kCbTargetMask, {0xF});
  invalid.context(kCbColor0Info, {0});
  invalid.context(kDbDepthControl, {0});
  invalid.context(kVgtStrmoutEn, {0});
  draw_auto(invalid);
  CHECK(run(invalid, kRv770).status == AmdR600CsStatus::Ok);
}

void test_registers_and_ranges() {
  Stream forbidden;
  forbidden.config(0x8010, {0});
  AmdR600CsResult r = run(forbidden, kRv770);
  CHECK(r.status == AmdR600CsStatus::ForbiddenRegister);
  CHECK(r.reg == 0x8010);

  Stream safe;
  safe.config(0x8040, {0});            // WAIT_UNTIL
  safe.context(0x28E34, {0, 0, 0});    // PA_CL_UCP_1_Y.. W
  CHECK(run(safe, kRv770).status == AmdR600CsStatus::Ok);

  // A range that crosses the end of the context space.
  Stream past;
  past.add({pm4::type3(0x69, 3), (0x28FFC - 0x28000) >> 2, 0, 0});
  CHECK(run(past, kRv770).status == AmdR600CsStatus::BadRange);
  Stream huge;
  huge.add({pm4::type3(0x68, 2), 0xFFFFFFFFu, 0});
  CHECK(run(huge, kRv770).status == AmdR600CsStatus::BadRange);
  Stream bare;
  bare.add({pm4::type3(0x68, 1), 0});
  CHECK(run(bare, kRv770).status == AmdR600CsStatus::BadCount);

  // A multi-register write consumes one relocation per relocated register, in register order.
  Stream pgm;
  pgm.context(kSqPgmStartPs, {0x2});
  pgm.reloc(1);
  CHECK(run(pgm, kRv770).status == AmdR600CsStatus::Ok);
  CHECK(pgm.w[2] == 0x400002u);
  Stream pgm_past;
  pgm_past.context(kSqPgmStartPs, {0x1000});   // 1 MiB: the offset is at the end of relocation 1
  pgm_past.reloc(1);
  CHECK(run(pgm_past, kRv770).status == AmdR600CsStatus::OutOfBounds);

  // HTILE surface forced to 8 x 8 blocks.
  Stream htile;
  htile.context(kDbHtileSurface, {0x8});
  CHECK(run(htile, kRv770).status == AmdR600CsStatus::Ok);
  CHECK(htile.w[2] == 0xBu);

  // SET_ALU_CONST: range checked while DX9_CONSTS may be set, not at all once SQ_CONFIG clears it.
  Stream alu;
  alu.add({pm4::type3(0x6A, 5), (0x32000 - 0x30000) >> 2, 0, 0, 0, 0});
  CHECK(run(alu, kRv770).status == AmdR600CsStatus::BadRange);
  Stream alu_off;
  alu_off.config(kSqConfig, {0});
  alu_off.add({pm4::type3(0x6A, 5), (0x32000 - 0x30000) >> 2, 0, 0, 0, 0});
  CHECK(run(alu_off, kRv770).status == AmdR600CsStatus::Ok);

  Stream loop;
  loop.add({pm4::type3(0x6C, 2), 0, 0x01000FFF});
  loop.add({pm4::type3(0x6B, 2), 0, 1});
  loop.add({pm4::type3(0x6F, 3), 0, 0, 0});
  CHECK(run(loop, kRv770).status == AmdR600CsStatus::Ok);
  Stream loop_past;
  loop_past.add({pm4::type3(0x6C, 2), (0x3E380 - 0x3E200) >> 2, 0});
  CHECK(run(loop_past, kRv770).status == AmdR600CsStatus::BadRange);

  Stream sampler;
  sampler.add({pm4::type3(0x6E, 4), 3, 0, 0, 0x80000000u});
  CHECK(run(sampler, kRv770).status == AmdR600CsStatus::Ok);
  Stream sampler_bad;
  sampler_bad.add({pm4::type3(0x6E, 4), 1, 0, 0, 0});
  CHECK(run(sampler_bad, kRv770).status == AmdR600CsStatus::BadRange);
}

void test_relocations() {
  Stream none;
  none.context(kSqPgmStartPs, {0});
  CHECK(run(none, kRv770).status == AmdR600CsStatus::NoRelocation);
  Stream odd;
  odd.context(kSqPgmStartPs, {0});
  odd.add({pm4::type3(pm4::kNop, 1), 5});
  CHECK(run(odd, kRv770).status == AmdR600CsStatus::NoRelocation);
  Stream past;
  past.context(kSqPgmStartPs, {0});
  past.reloc(4);
  CHECK(run(past, kRv770).status == AmdR600CsStatus::NoRelocation);
  Stream wrong;
  wrong.context(kSqPgmStartPs, {0});
  wrong.add({pm4::type3(pm4::kNop, 2), 0, 0});   // a NOP of two words is not a relocation
  CHECK(run(wrong, kRv770).status == AmdR600CsStatus::NoRelocation);

  // MEM_WRITE: 8-byte aligned, 8 bytes (4 with bit 18), the address above 4 GiB reaches bits 39:32.
  Stream write;
  write.add({pm4::type3(pm4::kMemWrite, 4), 0x8, 0, 1, 2});
  write.reloc(0);
  CHECK(run(write, kRv770).status == AmdR600CsStatus::Ok);
  CHECK(write.w[1] == 0x8 && write.w[2] == 1);
  Stream write_end;
  write_end.add({pm4::type3(pm4::kMemWrite, 4), 8, 1u << 18, 1, 0});
  write_end.reloc(2);
  CHECK(run(write_end, kRv770).status == AmdR600CsStatus::Ok);
  CHECK(write_end.w[1] == 0x50000008u && write_end.w[2] == 1u << 18);
  Stream write_past;
  write_past.add({pm4::type3(pm4::kMemWrite, 4), 16, 0, 1, 0});
  write_past.reloc(2);
  CHECK(run(write_past, kRv770).status == AmdR600CsStatus::OutOfBounds);
  Stream write_odd;
  write_odd.add({pm4::type3(pm4::kMemWrite, 4), 4, 0, 1, 0});
  write_odd.reloc(1);
  CHECK(run(write_odd, kRv770).status == AmdR600CsStatus::BadAlignment);

  // EVENT_WRITE: 1-word plain events; ZPASS_DONE pairs over the chip's backends (RV770: 4 -> 56 bytes).
  Stream event;
  event.add({pm4::type3(pm4::kEventWrite, 1), 0x10 | 4u << 8});
  event.add({pm4::type3(pm4::kEventWrite, 3), 0x15 | 1u << 8, 0, 0});
  event.reloc(1);
  CHECK(run(event, kRv770).status == AmdR600CsStatus::Ok);
  CHECK(event.w[4] == 0x40000000u);
  Stream zpass_small;
  zpass_small.add({pm4::type3(pm4::kEventWrite, 3), 0x15 | 1u << 8, 0, 0});
  zpass_small.reloc(2);
  CHECK(run(zpass_small, kRv770).status == AmdR600CsStatus::OutOfBounds);
  Stream event_two;
  event_two.add({pm4::type3(pm4::kEventWrite, 2), 0, 0});
  CHECK(run(event_two, kRv770).status == AmdR600CsStatus::BadCount);

  // EVENT_WRITE_EOP keeps the data and interrupt select bits.
  Stream eop;
  eop.add({pm4::type3(pm4::kEventWriteEop, 5), 0x28 | 5u << 8, 4, 3u << 29 | 2u << 24, 0, 0});
  eop.reloc(2);
  CHECK(run(eop, kRv770).status == AmdR600CsStatus::Ok);   // 8 bytes at 4 in a 16-byte buffer
  Stream eop2;
  eop2.add({pm4::type3(pm4::kEventWriteEop, 5), 0x28 | 5u << 8, 12, 3u << 29 | 2u << 24, 0, 0});
  eop2.reloc(2);
  CHECK(run(eop2, kRv770).status == AmdR600CsStatus::OutOfBounds);
  Stream eop3;
  eop3.add({pm4::type3(pm4::kEventWriteEop, 5), 0x28 | 5u << 8, 12, 1u << 29, 0, 0});
  eop3.reloc(2);
  CHECK(run(eop3, kRv770).status == AmdR600CsStatus::Ok);
  CHECK(eop3.w[2] == 0x5000000Cu && eop3.w[3] == 1u << 29);

  // SURFACE_SYNC: no relocation for the whole-memory form.
  Stream sync;
  sync.add({pm4::type3(pm4::kSurfaceSync, 4), 0x02000000u, 0xFFFFFFFFu, 0, 10});
  sync.add({pm4::type3(pm4::kSurfaceSync, 4), 0x02000000u, 0x10, 0x2, 10});
  sync.reloc(1);
  CHECK(run(sync, kRv770).status == AmdR600CsStatus::Ok);
  CHECK(sync.w[5 + 3] == 0x400002u);
  Stream sync_past;
  sync_past.add({pm4::type3(pm4::kSurfaceSync, 4), 0, 0x1000, 0x1, 10});
  sync_past.reloc(1);
  CHECK(run(sync_past, kRv770).status == AmdR600CsStatus::OutOfBounds);

  // SET_PREDICATION: no address for "clear", 16-byte aligned otherwise.
  Stream predicate;
  predicate.add({pm4::type3(0x20, 2), 0, 0});
  predicate.add({pm4::type3(0x20, 2), 0x10, 1u << 16 | 1u << 8});
  predicate.reloc(1);
  CHECK(run(predicate, kRv770).status == AmdR600CsStatus::Ok);
  CHECK(predicate.w[4] == 0x40000010u && predicate.w[5] == (1u << 16 | 1u << 8));
  Stream predicate_odd;
  predicate_odd.add({pm4::type3(0x20, 2), 0x8, 1u << 16});
  predicate_odd.reloc(1);
  CHECK(run(predicate_odd, kRv770).status == AmdR600CsStatus::BadAlignment);

  // A 256-byte word needs a 256-byte aligned buffer.
  const AmdR600CsRelocation odd_buffer[] = {{0x40000080ull, 4096, 0}};
  Stream shifted;
  shifted.context(kSqPgmStartPs, {0});
  shifted.reloc(0);
  AmdR600CsOptions options;
  CHECK(check_cs_stream(kRv770, kTiling, shifted.view(), ArrayView<const AmdR600CsRelocation>(odd_buffer, 1), options).status ==
        AmdR600CsStatus::BadAlignment);
  // An address past 40 bits after patching.
  const AmdR600CsRelocation high[] = {{0xFFFFFFFF00ull, 4096, 0}};
  Stream far;
  far.add({pm4::type3(pm4::kMemWrite, 4), 0x100, 0, 0, 0});
  far.reloc(0);
  CHECK(check_cs_stream(kRv770, kTiling, far.view(), ArrayView<const AmdR600CsRelocation>(high, 1), options).status ==
        AmdR600CsStatus::OutOfBounds);
}

void test_draw_index() {
  Stream s;
  s.context(kCbTargetMask, {0});
  s.context(kDbDepthControl, {0});
  s.context(kVgtStrmoutEn, {0});
  s.add({pm4::type3(0x2A, 1), 0});   // 16-bit indices
  s.add({pm4::type3(0x2B, 4), 0, 0, 8, 0});
  s.reloc(2);                        // 8 x 2 = 16 bytes: fits
  s.add({pm4::type3(0x2F, 1), 2});   // NUM_INSTANCES
  s.add({pm4::type3(0x2E, 4), 3, 1, 0x00010000u, 2});   // three 16-bit indices in two words
  AmdR600CsResult r = run(s, kRv770);
  CHECK(r.status == AmdR600CsStatus::Ok);
  CHECK(r.draws == 2);
  CHECK(s.w[12] == 0x50000000u);

  Stream wide;
  wide.context(kCbTargetMask, {0});
  wide.context(kDbDepthControl, {0});
  wide.context(kVgtStrmoutEn, {0});
  wide.add({pm4::type3(0x2A, 1), 1});   // 32-bit: 32 bytes do not fit 16
  wide.add({pm4::type3(0x2B, 4), 0, 0, 8, 0});
  wide.reloc(2);
  CHECK(run(wide, kRv770).status == AmdR600CsStatus::OutOfBounds);

  // Unknown index type: 32-bit assumed, so three immediate indices need three words.
  Stream immd;
  immd.context(kCbTargetMask, {0});
  immd.context(kDbDepthControl, {0});
  immd.context(kVgtStrmoutEn, {0});
  immd.add({pm4::type3(0x2E, 4), 3, 1, 0, 0});
  CHECK(run(immd, kRv770).status == AmdR600CsStatus::BadCount);
  Stream auto_bad;
  auto_bad.add({pm4::type3(0x2D, 3), 3, 2, 0});
  CHECK(run(auto_bad, kRv770).status == AmdR600CsStatus::BadCount);
}

void test_packets_per_family() {
  Stream start;
  start.add({pm4::type3(0x24, 1), 0});
  CHECK(run(start, kR600).status == AmdR600CsStatus::Ok);
  CHECK(run(start, kRv770).status == AmdR600CsStatus::NotOnThisChip);

  Stream surface_base;
  surface_base.add({pm4::type3(0x73, 1), 0x3});
  CHECK(run(surface_base, kRv610).status == AmdR600CsStatus::Ok);
  CHECK(run(surface_base, kRs780).status == AmdR600CsStatus::Ok);
  CHECK(run(surface_base, kR600).status == AmdR600CsStatus::NotOnThisChip);
  CHECK(run(surface_base, kRv770).status == AmdR600CsStatus::NotOnThisChip);

  Stream so_base;
  so_base.add({pm4::type3(0x72, 2), 1, 0x10});
  so_base.reloc(1);
  CHECK(run(so_base, kRs780).status == AmdR600CsStatus::Ok);
  CHECK(so_base.w[2] == 0x400010u);
  Stream so_base2;
  so_base2.add({pm4::type3(0x72, 2), 1, 0x10});
  so_base2.reloc(1);
  CHECK(run(so_base2, kRv670).status == AmdR600CsStatus::NotOnThisChip);
  Stream so_base_bad;
  so_base_bad.add({pm4::type3(0x72, 2), 4, 0});
  so_base_bad.reloc(1);
  CHECK(run(so_base_bad, kRv770).status == AmdR600CsStatus::BadPacket);

  // Kernel-only packets and unknown opcodes.
  for (uint32_t opcode : {0x32u, 0x39u, 0x44u, 0x11u, 0xFFu}) {
    Stream k;
    k.add({pm4::type3(opcode, 3), 0, 0, 0});
    CHECK(run(k, kRv770).status == AmdR600CsStatus::BadPacket);
  }
  Stream type1;
  type1.add({1u << 30});
  CHECK(run(type1, kRv770).status == AmdR600CsStatus::BadPacket);
  Stream trunc;
  trunc.add({pm4::type3(pm4::kMemWrite, 4), 0, 0});
  CHECK(run(trunc, kRv770).status == AmdR600CsStatus::Truncated);
  Stream empty;
  CHECK(run(empty, kRv770).status == AmdR600CsStatus::Ok);
}

void test_copies_and_waits() {
  Stream copy;
  copy.add({pm4::type3(0x3B, 5), 1, 0x4, 0, 0x28B2C >> 2, 0});   // memory -> VGT_STRMOUT_DRAW_OPAQUE_BUFFER_FILLED_SIZE
  copy.reloc(1);
  CHECK(run(copy, kRv770).status == AmdR600CsStatus::Ok);
  CHECK(copy.w[2] == 0x40000004u);
  Stream copy_bad;
  copy_bad.add({pm4::type3(0x3B, 5), 1, 0x4, 0, kCbColor0Base >> 2, 0});
  copy_bad.reloc(1);
  AmdR600CsResult r = run(copy_bad, kRv770);
  CHECK(r.status == AmdR600CsStatus::ForbiddenRegister);
  CHECK(r.reg == kCbColor0Base);
  Stream copy_mem;
  copy_mem.add({pm4::type3(0x3B, 5), 3, 0x0, 0, 0x8, 0});
  copy_mem.reloc(1);
  copy_mem.reloc(2);
  CHECK(run(copy_mem, kRv770).status == AmdR600CsStatus::Ok);
  CHECK(copy_mem.w[2] == 0x40000000u && copy_mem.w[4] == 0x50000008u);

  Stream wait;
  wait.add({pm4::type3(0x3C, 6), 3 | 1u << 4, 0x10, 0, 1, 1, 10});
  wait.reloc(1);
  wait.add({pm4::type3(0x3C, 6), 3, 0x8490 >> 2, 0, 1, 1, 4});   // stream-out flush wait on a safe register
  CHECK(run(wait, kRv770).status == AmdR600CsStatus::Ok);
  CHECK(wait.w[2] == 0x40000010u);
  Stream wait_bad;
  wait_bad.add({pm4::type3(0x3C, 6), 3, 0x8010 >> 2, 0, 1, 1, 4});
  CHECK(run(wait_bad, kRv770).status == AmdR600CsStatus::ForbiddenRegister);

  Stream dma;
  dma.add({pm4::type3(pm4::kCpDma, 5), 0, 0, 0, 0, 16});
  dma.reloc(1);
  dma.reloc(2);
  CHECK(run(dma, kRv770).status == AmdR600CsStatus::Ok);
  CHECK(dma.w[1] == 0x40000000u && dma.w[3] == 0x50000000u);
  Stream dma_past;
  dma_past.add({pm4::type3(pm4::kCpDma, 5), 0, 0, 0, 0, 17});
  dma_past.reloc(1);
  dma_past.reloc(2);
  CHECK(run(dma_past, kRv770).status == AmdR600CsStatus::OutOfBounds);
  Stream dma_fixed;   // a fixed destination address is one word, whatever the count
  dma_fixed.add({pm4::type3(pm4::kCpDma, 5), 0, 0, 0, 0, 1024 | 1u << 29});
  dma_fixed.reloc(1);
  dma_fixed.reloc(2);
  CHECK(run(dma_fixed, kRv770).status == AmdR600CsStatus::Ok);
  Stream dma_reg;
  dma_reg.add({pm4::type3(pm4::kCpDma, 5), 0, 0, 0, 0, 4 | 1u << 27});
  CHECK(run(dma_reg, kRv770).status == AmdR600CsStatus::ForbiddenRegister);

  Stream so_update;
  so_update.add({pm4::type3(0x34, 5), 1 | 2u << 1, 0x8, 0, 0x4, 0});
  so_update.reloc(1);
  so_update.reloc(2);
  CHECK(run(so_update, kRv770).status == AmdR600CsStatus::Ok);
  CHECK(so_update.w[2] == 0x40000008u && so_update.w[4] == 0x50000004u);
  Stream so_update_none;
  so_update_none.add({pm4::type3(0x34, 5), 0, 0, 0, 5, 0});   // offset from the packet, nothing stored
  CHECK(run(so_update_none, kRv770).status == AmdR600CsStatus::Ok);
  CHECK(run(so_update_none, kRv770).relocations == 0);
}

void test_resources() {
  // Buffer resource: word 0 offset, word 1 size - 1, word 2 bits 7:0 address high.
  Stream buffer;
  buffer.add({pm4::type3(0x6D, 8), 320 * 7, 0x10, 0xFF, 16u << 8, 0, 0, 0, 0xC0000000u});
  buffer.reloc(0);
  CHECK(run(buffer, kRv770).status == AmdR600CsStatus::Ok);
  CHECK(buffer.w[2] == 0x10 && (buffer.w[4] & 0xFF) == 1 && (buffer.w[4] >> 8) == 16);
  Stream buffer_past;
  buffer_past.add({pm4::type3(0x6D, 8), 0, 0x10, 64 * 64 * 4 - 0x10, 0, 0, 0, 0, 0xC0000000u});
  buffer_past.reloc(0);
  CHECK(run(buffer_past, kRv770).status == AmdR600CsStatus::OutOfBounds);

  // Texture: 64 x 64 COLOR_8_8_8_8 2D, one level; base and mip relocations; TILE_MODE from the macro flag.
  const uint32_t w0 = 1 | ((64 / 8 - 1) << 8) | ((64 - 1) << 19);
  const uint32_t w1 = (64 - 1) | (0x1Au << 26);
  Stream tex;
  tex.add({pm4::type3(0x6D, 8), 7, w0, w1, 0, 0, 0, 0, 0x80000000u});
  tex.reloc(3);
  tex.reloc(3);
  CHECK(run(tex, kRv770).status == AmdR600CsStatus::Ok);
  CHECK(((tex.w[2] >> 3) & 0xF) == 4);
  CHECK(tex.w[4] == 0x600000u && tex.w[5] == 0x600000u);
  // Two relocations are needed.
  Stream tex_one;
  tex_one.add({pm4::type3(0x6D, 8), 7, w0, w1, 0, 0, 0, 0, 0x80000000u});
  tex_one.reloc(3);
  CHECK(run(tex_one, kRv770).status == AmdR600CsStatus::NoRelocation);
  // Too small: 16 KiB of texels into the 16-byte buffer.
  Stream tex_small;
  tex_small.add({pm4::type3(0x6D, 8), 7, w0 & ~(0xFu << 3), w1, 0, 0, 0, 0, 0x80000000u});
  tex_small.reloc(2);
  tex_small.reloc(2);
  CHECK(run(tex_small, kRv770).status == AmdR600CsStatus::BadSurface);
  // A mip chain that does not fit the mip buffer: 7 levels, mip offset at the end of relocation 2.
  Stream tex_mips;
  tex_mips.add({pm4::type3(0x6D, 8), 7, w0, w1, 0, 0, 0, 6, 0x80000000u});
  tex_mips.reloc(3);
  tex_mips.reloc(2);
  CHECK(run(tex_mips, kRv770).status == AmdR600CsStatus::BadSurface);
  // A format with no element size.
  Stream tex_format;
  tex_format.add({pm4::type3(0x6D, 8), 7, w0, (64 - 1) | (0x04u << 26), 0, 0, 0, 0, 0x80000000u});
  tex_format.reloc(3);
  tex_format.reloc(3);
  CHECK(run(tex_format, kRv770).status == AmdR600CsStatus::BadFormat);
  // Invalid resources take no relocation; a count that is not 7k is refused.
  Stream invalid;
  invalid.add({pm4::type3(0x6D, 8), 14, 0, 0, 0, 0, 0, 0, 0});
  CHECK(run(invalid, kRv770).status == AmdR600CsStatus::Ok);
  Stream partial;
  partial.add({pm4::type3(0x6D, 7), 0, 0, 0, 0, 0, 0, 0});
  CHECK(run(partial, kRv770).status == AmdR600CsStatus::BadRange);
  Stream misplaced;
  misplaced.add({pm4::type3(0x6D, 8), 3, 0, 0, 0, 0, 0, 0, 0});
  CHECK(run(misplaced, kRv770).status == AmdR600CsStatus::BadRange);
  Stream last;
  last.add({pm4::type3(0x6D, 8), 584 * 7, 0, 0, 0, 0, 0, 0, 0});
  CHECK(run(last, kRv770).status == AmdR600CsStatus::Ok);
}

void test_metadata_depth_streamout() {
  // TILE and FRAG without a relocation point at the colour buffer itself.
  Stream tile;
  framebuffer(tile, 0);
  tile.context(kCbColor0Tile, {0x123});
  tile.context(kCbColor0Frag, {0x456});
  draw_auto(tile);
  CHECK(run(tile, kRv770).status == AmdR600CsStatus::Ok);
  const size_t end = tile.w.size();
  CHECK(tile.w[end - 7] == 0x01000000u && tile.w[end - 4] == 0x01000000u);   // TILE and FRAG values, before the draw
  Stream tile_first;
  tile_first.context(kCbColor0Tile, {0});
  CHECK(run(tile_first, kRv770).status == AmdR600CsStatus::NoRelocation);

  // CLEAR_ENABLE: the CMASK must fit its buffer (P = 2: 2 x 256 = 512 bytes per slice at least): relocation 2 holds 16.
  Stream cmask;
  framebuffer(cmask, 0, 1u << 18);
  cmask.context(kCbColor0Tile, {0});
  cmask.reloc(2);
  draw_auto(cmask);
  AmdR600CsResult r = run(cmask, kRv770, true);
  CHECK(r.status == AmdR600CsStatus::BadSurface);
  CHECK(r.reg == kCbColor0Tile);
  Stream cmask_ok;
  framebuffer(cmask_ok, 0, 1u << 18);
  cmask_ok.context(kCbColor0Tile, {0});
  cmask_ok.reloc(1);
  draw_auto(cmask_ok);
  CHECK(run(cmask_ok, kRv770).status == AmdR600CsStatus::Ok);
  // FRAG_ENABLE with one sample is refused (FMASK exists only for MSAA).
  Stream frag;
  framebuffer(frag, 0, 2u << 18);
  frag.context(kCbColor0Tile, {0});
  frag.reloc(1);
  frag.context(kCbColor0Frag, {0});
  frag.reloc(1);
  draw_auto(frag);
  r = run(frag, kRv770);
  CHECK(r.status == AmdR600CsStatus::BadSurface);
  CHECK(r.reg == kCbColor0Frag);

  // Depth: 64 x 64 DEPTH_16 1D tiled with HTILE.
  auto depth = [](Stream& s, uint32_t base_reloc, uint32_t htile_reloc, bool htile) {
    s.context(kCbTargetMask, {0});
    s.context(kVgtStrmoutEn, {0});
    s.context(kPaScAaConfig, {0});
    s.context(kDbDepthControl, {0x2});   // Z_ENABLE
    s.context(kDbDepthSize, {kSize64x64});
    s.context(kDbDepthView, {0});
    s.context(kDbDepthBase, {0});
    s.reloc(base_reloc);
    s.context(kDbDepthInfo, {1u | 2u << 15 | (htile ? 1u << 25 : 0u)});
    s.context(kDbHtileDataBase, {0});
    s.reloc(htile_reloc);
    draw_auto(s);
  };
  Stream d;
  depth(d, 1, 1, true);
  CHECK(run(d, kRv770).status == AmdR600CsStatus::Ok);
  Stream d_small;
  depth(d_small, 2, 1, false);
  r = run(d_small, kRv770);
  CHECK(r.status == AmdR600CsStatus::BadSurface);
  CHECK(r.reg == kDbDepthBase);
  Stream d_htile;
  depth(d_htile, 1, 2, true);
  r = run(d_htile, kRv770);
  CHECK(r.status == AmdR600CsStatus::BadSurface);
  CHECK(r.reg == kDbHtileDataBase);
  Stream d_no_htile;
  depth(d_no_htile, 1, 2, false);
  CHECK(run(d_no_htile, kRv770).status == AmdR600CsStatus::Ok);
  // DB_DEPTH_INFO with a relocation takes ARRAY_MODE from the tiling flags (macro -> 2D).
  Stream d_tiling;
  d_tiling.context(kDbDepthInfo, {1});
  d_tiling.reloc(3);
  CHECK(run(d_tiling, kRv770).status == AmdR600CsStatus::Ok);
  CHECK(d_tiling.w[2] == (1u | 4u << 15));

  // Stream-out buffer 0: 16 bytes = 4 words fit relocation 2, 5 words do not.
  auto streamout = [](Stream& s, uint32_t words) {
    s.context(kCbTargetMask, {0});
    s.context(kDbDepthControl, {0});
    s.context(kVgtStrmoutEn, {1});
    s.context(kVgtStrmoutBufferEn, {1});
    s.context(kVgtStrmoutSize0, {words});
    s.context(kVgtStrmoutBase0, {0});
    s.reloc(2);
    draw_auto(s);
  };
  Stream so;
  streamout(so, 4);
  CHECK(run(so, kRv770).status == AmdR600CsStatus::Ok);
  Stream so_past;
  streamout(so_past, 5);
  r = run(so_past, kRv770);
  CHECK(r.status == AmdR600CsStatus::BadSurface);
  CHECK(r.reg == kVgtStrmoutBase0);
  Stream so_unbound;
  so_unbound.context(kCbTargetMask, {0});
  so_unbound.context(kDbDepthControl, {0});
  so_unbound.context(kVgtStrmoutBufferEn, {2});
  draw_auto(so_unbound);
  CHECK(run(so_unbound, kRv770).status == AmdR600CsStatus::UnknownState);
}

// The scan-line wait (10.9).
void vline(Stream& s, uint32_t crtc, uint32_t function = 3) {
  s.add({pm4::type0(0x6538, 1), 0x00100020});
  s.add({pm4::type3(0x3C, 6), function, 0x653C >> 2, 0, 1u << 12, 1u << 12, 10});
  s.add({pm4::type3(pm4::kNop, 1), crtc});
}

void test_vline() {
  Stream d1;
  vline(d1, 0x30);
  CHECK(run(d1, kRv770).status == AmdR600CsStatus::Ok);
  CHECK(d1.w[0] == pm4::type0(0x6538, 1) && d1.w[4] == 0x653C >> 2);
  Stream d2;
  vline(d2, 0x31);
  CHECK(run(d2, kRv770).status == AmdR600CsStatus::Ok);
  CHECK(d2.w[0] == pm4::type0(0x6D38, 1) && d2.w[4] == 0x6D3C >> 2 && d2.w[1] == 0x00100020);
  Stream off;
  vline(off, 0x32);
  CHECK(run(off, kRv770).status == AmdR600CsStatus::Ok);
  bool filler = true;
  for (size_t i = 2; i < 9; ++i) filler = filler && off.w[i] == pm4::kType2;
  CHECK(filler);
  CHECK(off.w[0] == pm4::type0(0x6538, 1));
  Stream unknown;
  vline(unknown, 0x99);
  CHECK(run(unknown, kRv770).status == AmdR600CsStatus::BadVline);
  Stream shape;
  vline(shape, 0x30, 5);
  CHECK(run(shape, kRv770).status == AmdR600CsStatus::BadVline);
  Stream cut;
  vline(cut, 0x30);
  cut.w.pop_back();
  CHECK(run(cut, kRv770).status == AmdR600CsStatus::BadVline);
  Stream other;
  other.add({pm4::type0(0x6540, 1), 0});
  CHECK(run(other, kRv770).status == AmdR600CsStatus::ForbiddenRegister);
  Stream two;
  two.add({pm4::type0(0x6538, 2), 0, 0});
  CHECK(run(two, kRv770).status == AmdR600CsStatus::ForbiddenRegister);
}

Stream valid_stream() {
  Stream s;
  s.add({pm4::type3(0x28, 2), 0x80000000u, 0x80000000u});
  s.end();
  framebuffer(s, 0);
  s.add({pm4::type3(pm4::kMemWrite, 4), 0x8, 0, 1, 2});
  s.reloc(1);
  s.end();
  s.add({pm4::type3(0x6D, 8), 320 * 7, 0x10, 0xFF, 16u << 8, 0, 0, 0, 0xC0000000u});
  s.reloc(1);
  s.end();
  s.add({pm4::type3(0x2A, 1), 0});
  s.end();
  s.add({pm4::type3(0x2B, 4), 0, 0, 8, 0});
  s.reloc(1);
  s.end();
  vline(s, 0x31);
  s.end();
  s.add({pm4::kType2});
  s.end();
  return s;
}

void test_prefixes_and_bit_flips() {
  Stream full = valid_stream();
  {
    Stream copy = full;
    CHECK(run(copy, kRv770).status == AmdR600CsStatus::Ok);
  }
  int ok_at_boundaries = 0, wrong_ok = 0;
  for (size_t n = 0; n <= full.w.size(); ++n) {
    Stream prefix;
    prefix.w.assign(full.w.begin(), full.w.begin() + static_cast<long>(n));
    const AmdR600CsStatus status = run(prefix, kRv770).status;
    bool boundary = false;
    for (size_t b : full.boundaries) boundary = boundary || b == n;
    if (boundary) ok_at_boundaries += status == AmdR600CsStatus::Ok;
    else wrong_ok += status == AmdR600CsStatus::Ok;
  }
  CHECK(ok_at_boundaries == static_cast<int>(full.boundaries.size()));
  CHECK(wrong_ok == 0);
  // Every single-bit flip: never a crash or an access outside the IB (ASan / UBSan); flips of header type bits are refused or
  // reparsed, and any accepted stream still has every relocated word inside its buffer (checked by the checker itself).
  int refused = 0;
  for (size_t i = 0; i < full.w.size(); ++i) {
    for (uint32_t bit = 0; bit < 32; ++bit) {
      Stream flipped = full;
      flipped.w[i] ^= 1u << bit;
      refused += run(flipped, kRv770).status != AmdR600CsStatus::Ok;
    }
  }
  CHECK(refused > 0);
}

}  // namespace

int main() {
  test_tables();
  test_draw_and_patching();
  test_unknown_state();
  test_registers_and_ranges();
  test_relocations();
  test_draw_index();
  test_packets_per_family();
  test_copies_and_waits();
  test_resources();
  test_metadata_depth_streamout();
  test_vline();
  test_prefixes_and_bit_flips();
  if (g_failed) {
    printf("AmdR600CsTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdR600CsTest: all passed\n");
  return 0;
}
