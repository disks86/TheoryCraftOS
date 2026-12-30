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

// Host test of the GFX12 3D state encoders (docs/Hardware/AMD/Navi4x.md 11.2 to 11.7, Navi4x.Commands.md): register lists emitted as
// SET_*_REG packets and decoded back by a small PM4 reader, the 11.2 preamble values worked out by hand from the table, the geometry
// ring layout and registers for 4 shader engines, the colour and depth targets, the viewport floats, the descriptors, the draw packets,
// and the failure paths (bad addresses, sizes, an allocator that fails, a writer without room).
#include <stdio.h>
#include <map>
#include <vector>
#include "DmaArena.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xGdState.hpp"

using namespace hardware::amd_navi4x;
using namespace hardware::amd_navi4x::gd;
namespace pm4 = hardware::amd_core::pm4;
using hardware::amd_core::AmdCorePm4Writer;
using hardware::amd_core::CpGeneration;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

// Register byte offset -> value, decoded from SET_SH/CONTEXT/UCONFIG_REG packets; false on any other packet or a short buffer.
bool decode_registers(const std::vector<uint32_t>& words, uint32_t count, std::map<uint32_t, uint32_t>& regs, uint32_t* packets = nullptr) {
  uint32_t i = 0, n = 0;
  while (i < count) {
    const pm4::Header h = pm4::decode_header(words[i]);
    if (h.type != 3) return false;
    const uint32_t body = h.count + 1;
    if (i + 1 + body > count || body < 2) return false;
    bool known = false;
    for (pm4::RegisterSpace space : {pm4::RegisterSpace::kSh, pm4::RegisterSpace::kContext, pm4::RegisterSpace::kUconfig}) {
      const pm4::RegisterRange r = pm4::register_range(space);
      if (r.opcode != h.opcode) continue;
      known = true;
      const uint32_t first = r.start + words[i + 1];
      for (uint32_t k = 0; k + 1 < body; ++k) regs[(first + k) * 4] = words[i + 2 + k];
    }
    if (!known) return false;
    i += 1 + body;
    ++n;
  }
  if (packets != nullptr) *packets = n;
  return true;
}

bool emit_and_decode(const RegList& list, std::map<uint32_t, uint32_t>& regs, uint32_t* packets = nullptr) {
  std::vector<uint32_t> buffer(list.emit_words() + 16, 0);
  AmdCorePm4Writer w(ArrayView<uint32_t>(buffer.data(), buffer.size()), CpGeneration::kGfx12);
  list.emit(w);
  if (!w.ok() || w.written() != list.emit_words()) return false;
  return decode_registers(buffer, w.written(), regs, packets);
}

uint32_t at(const std::map<uint32_t, uint32_t>& regs, const gfx::GfxReg& r) {
  auto it = regs.find(r.offset);
  return it == regs.end() ? 0xDEADBEEFu : it->second;
}

void test_reglist() {
  drivertest::DmaArena arena;
  RegList list(arena);
  list.set(gfx::kCbColor0Base, 1);
  list.set(gfx::kCbColor0View, 2);
  list.set(gfx::kCbColor0View2, 3);       // consecutive context registers: one packet
  list.set(gfx::kGeMaxVtxIndx, 4);        // uconfig: a second packet
  list.set(gfx::kSpiShaderPgmRsrc3Ps, 5); // SH: a third
  CHECK(list.ok() && list.writes().size() == 5);
  CHECK(list.emit_words() == (3 + 2) + (1 + 2) + (1 + 2));
  std::map<uint32_t, uint32_t> regs;
  uint32_t packets = 0;
  CHECK(emit_and_decode(list, regs, &packets) && packets == 3);
  CHECK(at(regs, gfx::kCbColor0Base) == 1 && at(regs, gfx::kCbColor0View2) == 3 && at(regs, gfx::kGeMaxVtxIndx) == 4 &&
        at(regs, gfx::kSpiShaderPgmRsrc3Ps) == 5);
  CHECK(list.find(gfx::kCbColor0View).has_value() && *list.find(gfx::kCbColor0View) == 2);
  CHECK(!list.find(gfx::kDbZInfo).has_value());
  list.set(gfx::kCbColor0View, 9);
  CHECK(*list.find(gfx::kCbColor0View) == 9);   // the last write wins

  // A long run of consecutive registers is one packet.
  RegList longer(arena);
  std::vector<uint32_t> values(100);
  for (uint32_t i = 0; i < 100; ++i) values[i] = i;
  longer.set_run(gfx::GfxReg{0x28400, gfx::Space::kContext}, ArrayView<const uint32_t>(values.data(), values.size()));
  regs.clear();
  std::vector<uint32_t> buffer(200, 0);
  AmdCorePm4Writer w(ArrayView<uint32_t>(buffer.data(), buffer.size()), CpGeneration::kGfx12);
  longer.emit(w);
  CHECK(w.ok() && decode_registers(buffer, w.written(), regs, &packets) && packets == 1 && w.written() == 102);
  CHECK(regs[0x28400] == 0 && regs[0x28400 + 99 * 4] == 99);

  // A register beyond its space's range (an SH offset in the context space) and the configuration space are refused.
  RegList wrong(arena);
  wrong.set(gfx::GfxReg{0x0B000, gfx::Space::kContext}, 1);
  std::vector<uint32_t> wb(8, 0);
  AmdCorePm4Writer ww(ArrayView<uint32_t>(wb.data(), wb.size()), CpGeneration::kGfx12);
  wrong.emit(ww);
  CHECK(!ww.ok());
  RegList config(arena);
  config.set(gfx::GfxReg{0x08000, gfx::Space::kConfig}, 1);
  AmdCorePm4Writer wc(ArrayView<uint32_t>(wb.data(), wb.size()), CpGeneration::kGfx12);
  config.emit(wc);
  CHECK(!wc.ok());

  // No room: the writer fails.
  std::vector<uint32_t> small(4, 0);
  AmdCorePm4Writer tight(ArrayView<uint32_t>(small.data(), small.size()), CpGeneration::kGfx12);
  list.emit(tight);
  CHECK(!tight.ok());

  // An allocation failure marks the list failed, and emitting it refuses the writer.
  RegList failing(arena);
  arena.fail_after(0);
  failing.set(gfx::kCbColor0Base, 1);
  arena.clear_failures();
  CHECK(!failing.ok());
  failing.set(gfx::kCbColor0View, 1);   // stays failed
  CHECK(!failing.ok() && failing.writes().size() == 0);
  std::vector<uint32_t> buf(32, 0);
  AmdCorePm4Writer w2(ArrayView<uint32_t>(buf.data(), buf.size()), CpGeneration::kGfx12);
  failing.emit(w2);
  CHECK(!w2.ok());
  RegList appended(arena);
  appended.append(failing);
  CHECK(!appended.ok());
  failing.clear();
  CHECK(failing.ok());
}

void test_preamble() {
  drivertest::DmaArena arena;
  RegList list(arena);
  PreambleInputs in;
  in.shader_window = 0x0000'12AB'0000'0000ull;   // va32_hi = 0x12AB: MEM_BASE = 0x12
  in.border_color_address = 0x0000'0034'5678'9A00ull;
  in.rb_mask = 0xFF;
  in.cu_mask = 0x00FF;
  CHECK(preamble_registers(in, list));
  std::map<uint32_t, uint32_t> regs;
  CHECK(emit_and_decode(list, regs));
  CHECK(at(regs, gfx::kSpiShaderPgmRsrc3Ps) == 0x00FF);
  CHECK(at(regs, gfx::kSpiShaderReqCtrlPs) == (1u | (3u << 1)));
  CHECK(at(regs, gfx::kSpiShaderPgmHiEs) == 0x12 && at(regs, gfx::kSpiShaderPgmHiLs) == 0x12 && at(regs, gfx::kSpiShaderPgmHiPs) == 0x12);
  CHECK(at(regs, gfx::kSpiShaderPgmRsrc3Gs) == 0xFFFF00FDu);   // 0xFFFFFDFD with the CU bits masked by 0x00FF
  CHECK(at(regs, gfx::kSpiShaderPgmRsrc3Hs) == 0xFFFF00FFu);
  // Z and stencil read/write hints 4 (near non-temporal, far regular), occlusion write regular.
  CHECK(at(regs, gfx::kDbMemTemporal) == (4u | (4u << 3) | (4u << 6) | (4u << 9)));
  CHECK(at(regs, gfx::kTaBcBaseAddr) == 0x3456789Au && at(regs, gfx::kTaBcBaseAddrHi) == 0 && at(regs, gfx::kTaCsBcBaseAddr) == 0x3456789Au);
  CHECK(at(regs, gfx::kDbStencilOpval) == 0x0101);
  CHECK(at(regs, gfx::kScMemSpecRead) == (1u | (1u << 2) | (1u << 4)));
  CHECK(at(regs, gfx::kPaScScreenScissorBr) == 0xFFFFFFFFu && at(regs, gfx::kPaScGenericScissorBr) == 0xFFFFFFFFu);
  CHECK(at(regs, gfx::kCbRmiGl2CacheControl) == ((1u << 2) | (2u << 22)));   // stream write, no-allocate read
  CHECK(at(regs, gfx::kSpiBarycSsaaCntl) == 4 && at(regs, gfx::kSxPsDownconvertControl) == 0xFF);
  CHECK(at(regs, gfx::kPaSuSmallPrimFilterCntl) == (1u | (1u << 6)) && at(regs, gfx::kPaSuPrimFilterCntl) == 0);
  CHECK(at(regs, gfx::kPaStereoCntl) == 2 && at(regs, gfx::kVgtHosMaxTessLevel) == 0x42800000u && at(regs, gfx::kVgtHosMinTessLevel) == 0);
  CHECK(at(regs, gfx::kVgtTessDistribution) == (128u | (128u << 8) | (128u << 16) | (24u << 24) | (6u << 29)));
  CHECK(at(regs, gfx::kPaScBinnerOutputTimeoutCounter) == 0x800 && at(regs, gfx::kPaScBinnerCntl1) == (254u | (511u << 16)));
  CHECK(at(regs, gfx::kPaScBinnerCntl2) == (1u << 23) && at(regs, gfx::kPaScNggModeCntl) == 64 && at(regs, gfx::kPaScShaderControl) == 1);
  CHECK(at(regs, gfx::kCbMem0Info) == (4u | (4u << 3)) && regs[gfx::kCbMem0Info.offset + 28] == (4u | (4u << 3)));
  CHECK(at(regs, gfx::kGeMultiPrimIbResetEn) == 4 && at(regs, gfx::kGeMaxVtxIndx) == 0xFFFFFFFFu);
  CHECK(at(regs, gfx::kGeGsThrottle) == 0x7F9A80E1u);
  CHECK(at(regs, gfx::kSpiGrpLaunchGuaranteeEnable) == (1u | 4u | 8u | (2u << 5) | (2u << 8) | (1u << 11) | (1u << 15)));
  CHECK(at(regs, gfx::kSpiGrpLaunchGuaranteeCtrl) == (3u | (4u << 3) | (4u << 6) | (4u << 10) | (8u << 19)));
  CHECK(at(regs, gfx::kSpiShaderUserAccumPs0) == 0 && regs[gfx::kSpiShaderUserAccumLshs0.offset + 12] == 0);

  // Colour and depth kept in GL2: regular hints, LRU policies.
  RegList gl2(arena);
  in.color_in_gl2 = in.depth_in_gl2 = true;
  CHECK(preamble_registers(in, gl2));
  CHECK(*gl2.find(gfx::kCbRmiGl2CacheControl) == 0 && *gl2.find(gfx::kDbMemTemporal) == 0 && *gl2.find(gfx::kCbMem0Info) == 0);

  RegList bad(arena);
  in.border_color_address = 0x1080;   // not 256-byte aligned
  CHECK(!preamble_registers(in, bad));
  in.border_color_address = 0x1000;
  in.rb_mask = 0;
  CHECK(!preamble_registers(in, bad));
  in.rb_mask = 1;
  in.shader_window = 0x0001'0000'0000'0000ull;   // va32_hi >> 8 = 0x100: outside the 8-bit MEM_BASE
  CHECK(!preamble_registers(in, bad));

  // PIXEL_PIPE_STAT_CONTROL: event 56 index 1, counter 0 stride 2, mask bits 11 and up, the rest in the last dword.
  std::vector<uint32_t> buffer(8, 0);
  AmdCorePm4Writer w(ArrayView<uint32_t>(buffer.data(), buffer.size()), CpGeneration::kGfx12);
  const uint64_t mask = 0x0000'0003'FFE0'00FFull;   // 34 render backends: bits above 20 go to the last dword
  pixel_pipe_stat_control(w, mask);
  CHECK(w.ok() && w.written() == kPixelPipeStatWords);
  CHECK(buffer[0] == pm4::type3_header(0x46, 2) && buffer[1] == (56u | (1u << 8)));
  CHECK(buffer[2] == ((2u << 9) | 0x7F800u));   // the low 21 mask bits (0xFF) from bit 11
  CHECK(buffer[3] == 0x1FFFu);                     // mask >> 21
}

void test_rings() {
  CHECK(!geometry_ring_layout(0).has_value() && !geometry_ring_layout(9).has_value());
  const Optional<GeometryRingLayout> l = geometry_ring_layout(4);
  CHECK(l.has_value());
  CHECK(l->attribute_bytes == 4 * 1408 * 1024ull && l->attribute_per_se == 1408 * 1024ull);
  CHECK(l->position_offset == 0x580000 && l->position_bytes == 0x400000);   // 8192 * 32 * 16
  CHECK(l->primitive_offset == 0x980000 && l->primitive_bytes == 0x100000);  // 2046 * 32 * 16 rounded to 64 KiB
  CHECK(l->total_bytes == 0xA80000);
  const Optional<GeometryRingLayout> one = geometry_ring_layout(1);
  CHECK(one.has_value() && one->position_bytes == 0x40000 && one->primitive_bytes == 0x10000 && one->total_bytes == 0x160000 + 0x50000);

  drivertest::DmaArena arena;
  RegList list(arena);
  const uint64_t base = 0x0000'0012'0010'0000ull;
  CHECK(geometry_ring_registers(*l, base, list));
  std::map<uint32_t, uint32_t> regs;
  uint32_t packets = 0;
  CHECK(emit_and_decode(list, regs, &packets) && packets == 2);   // the two sequences of 11.2
  CHECK(at(regs, gfx::kSpiGsThrottleCntl1) == 0x12355123u && at(regs, gfx::kSpiGsThrottleCntl2) == 0x0001544Du);
  CHECK(at(regs, gfx::kSpiAttributeRingBase) == static_cast<uint32_t>(base >> 16));
  CHECK(at(regs, gfx::kSpiAttributeRingSize) == (21u | (1u << 17)));
  CHECK(at(regs, gfx::kGePosRingBase) == static_cast<uint32_t>((base + 0x580000) >> 16) && at(regs, gfx::kGePosRingSize) == 8192);
  CHECK(at(regs, gfx::kGePrimRingBase) == static_cast<uint32_t>((base + 0x980000) >> 16));
  CHECK(at(regs, gfx::kGePrimRingSize) == 0x0C6E07FEu);

  RegList bad(arena);
  CHECK(!geometry_ring_registers(*l, base + 0x1000, bad));                   // not 64 KiB aligned
  CHECK(!geometry_ring_registers(*l, 0x0000'0012'FFF0'0000ull, bad));        // crosses the 4 GiB window
  CHECK(!geometry_ring_registers(GeometryRingLayout{}, base, bad));          // empty layout
}

void test_targets() {
  drivertest::DmaArena arena;
  RegList list(arena);
  ColorTarget t;
  t.address = 0x0000'0123'4567'8900ull;
  t.width = 100;
  t.height = 50;
  t.pitch_texels = linear_pitch_texels(100);
  CHECK(t.pitch_texels == 128);
  t.format = ColorFormat::kB8G8R8A8Unorm;
  CHECK(color_target_registers(t, list));
  std::map<uint32_t, uint32_t> regs;
  CHECK(emit_and_decode(list, regs));
  CHECK(at(regs, gfx::kCbColor0Base) == 0x23456789u && at(regs, gfx::kCbColor0BaseExt) == 0x01);
  CHECK(at(regs, gfx::kCbColor0Attrib2) == (49u | (99u << 16)));
  CHECK(at(regs, gfx::kCbColor0Attrib3) == (1u << 24));
  CHECK(at(regs, gfx::kCbColor0FdccControl) == ((1u << 2) | (1u << 28)));
  CHECK(at(regs, gfx::kCbColor0Info) == (10u | (1u << 11) | (1u << 15) | (1u << 17)));   // 8_8_8_8, ALT swap, blend clamp, simple float
  CHECK(at(regs, gfx::kSpiShaderColFormat) == 4 && at(regs, gfx::kCbShaderMask) == 0xF);

  RegList rgba(arena);
  t.format = ColorFormat::kR8G8B8A8Unorm;
  CHECK(color_target_registers(t, rgba));
  CHECK(*rgba.find(gfx::kCbColor0Info) == (10u | (1u << 15) | (1u << 17)));   // standard swap

  RegList bad(arena);
  ColorTarget b = t;
  b.address += 0x80;
  CHECK(!color_target_registers(b, bad));
  b = t;
  b.pitch_texels = 256;   // a linear CB target cannot have another pitch than the derived one
  CHECK(!color_target_registers(b, bad));
  b = t;
  b.width = 0;
  CHECK(!color_target_registers(b, bad));
  b = t;
  b.width = 16385;
  b.pitch_texels = linear_pitch_texels(16385);
  CHECK(!color_target_registers(b, bad));

  RegList depth(arena);
  DepthTarget dt;
  dt.address = 0x0000'0001'0001'0000ull;
  dt.width = 300;
  dt.height = 200;
  CHECK(depth_surface_bytes(300, 200) == 3ull * 2 * 65536);
  CHECK(depth_target_registers(dt, depth));
  regs.clear();
  CHECK(emit_and_decode(depth, regs));
  CHECK(at(regs, gfx::kDbZInfo) == (3u | (3u << 4)) && at(regs, gfx::kDbStencilInfo) == ((3u << 4) | (1u << 29)));
  CHECK(at(regs, gfx::kDbDepthSizeXy) == (299u | (199u << 16)));
  CHECK(at(regs, gfx::kDbZReadBase) == 0x01000100u && at(regs, gfx::kDbZWriteBase) == 0x01000100u && at(regs, gfx::kDbZReadBaseHi) == 0);
  CHECK(at(regs, gfx::kDbRenderOverride) == (1u << 12) && at(regs, gfx::kPaScHizInfo) == 0);
  dt.address += 0x100;
  CHECK(!depth_target_registers(dt, bad));

  RegList none(arena);
  no_color_target(none);
  no_depth_target(none);
  CHECK(none.ok() && *none.find(gfx::kCbColor0Info) == 0 && *none.find(gfx::kDbZInfo) == 0 && *none.find(gfx::kCbTargetMask) == 0);
}

void test_viewport() {
  CHECK(*half_integer_bits(1) == 0x3F000000u);
  CHECK(*half_integer_bits(2) == 0x3F800000u);
  CHECK(*half_integer_bits(1920) == 0x44700000u);   // 960.0
  CHECK(*half_integer_bits(-3) == 0xBFC00000u);     // -1.5
  CHECK(*half_integer_bits(0) == 0);
  CHECK(*half_integer_bits((1 << 24) - 1) == 0x4AFFFFFFu);   // 8388607.5
  CHECK(!half_integer_bits(1 << 24).has_value() && !half_integer_bits(-(1 << 24)).has_value());

  drivertest::DmaArena arena;
  RegList list(arena);
  CHECK(viewport_registers(Rect{0, 0, 1920, 1080}, Rect{10, 20, 100, 200}, list));
  std::map<uint32_t, uint32_t> regs;
  CHECK(emit_and_decode(list, regs));
  CHECK(at(regs, gfx::kPaClVportXscale) == 0x44700000u && at(regs, gfx::kPaClVportXoffset) == 0x44700000u);
  CHECK(at(regs, gfx::kPaClVportYscale) == 0x44070000u && at(regs, gfx::kPaClVportYoffset) == 0x44070000u);   // 540.0
  CHECK(at(regs, gfx::kPaClVportZscale) == 0x3F800000u && at(regs, gfx::kPaClVportZoffset) == 0);
  CHECK(at(regs, gfx::kPaScVportZmax0) == 0x3F800000u && at(regs, gfx::kPaClGbHorzDiscAdj) == 0x3F800000u);
  CHECK(at(regs, gfx::kPaScVportScissor0Tl) == (10u | (20u << 16)) && at(regs, gfx::kPaScVportScissor0Br) == (110u | (220u << 16)));
  CHECK(at(regs, gfx::kPaClVteCntl) == (0x3Fu | (1u << 10)));
  // A viewport with an odd offset: x0 = -3, width 5 -> scale 2.5, offset -0.5.
  RegList odd(arena);
  CHECK(viewport_registers(Rect{-3, 0, 5, 2}, Rect{0, 0, 1, 1}, odd));
  CHECK(*odd.find(gfx::kPaClVportXscale) == 0x40200000u && *odd.find(gfx::kPaClVportXoffset) == 0xBF000000u);

  RegList bad(arena);
  CHECK(!viewport_registers(Rect{0, 0, 0, 10}, Rect{0, 0, 1, 1}, bad));
  CHECK(!viewport_registers(Rect{0, 0, 10, 10}, Rect{-1, 0, 1, 1}, bad));
  CHECK(!viewport_registers(Rect{0, 0, 10, 10}, Rect{16000, 0, 1000, 1}, bad));
  CHECK(!viewport_registers(Rect{-20000, 0, 10, 10}, Rect{0, 0, 1, 1}, bad));
}

void test_raster() {
  drivertest::DmaArena arena;
  RegList list(arena);
  RasterState s;
  s.cull = Cull::kBack;
  s.front_clockwise = true;
  s.depth_test = true;
  s.depth_write = true;
  s.depth_func = CompareFunc::kLess;
  s.alpha_blend = true;
  CHECK(raster_registers(s, list));
  CHECK(*list.find(gfx::kPaSuScModeCntl) == (2u | 4u));
  CHECK(*list.find(gfx::kDbDepthControl) == (2u | 4u | (1u << 4)));
  CHECK(*list.find(gfx::kCbBlend0Control) == (4u | (5u << 8) | (4u << 16) | (5u << 24) | (1u << 30) | (1u << 31)));
  CHECK(*list.find(gfx::kCbColorControl) == ((1u << 4) | (0xCCu << 16)) && *list.find(gfx::kCbTargetMask) == 0xF);
  RegList off(arena);
  s.depth_test = false;   // a depth write without the test is not done
  s.alpha_blend = false;
  s.color_write = false;
  CHECK(raster_registers(s, off));
  CHECK(*off.find(gfx::kDbDepthControl) == (1u << 4) && *off.find(gfx::kCbBlend0Control) == (1u << 31));
  CHECK(*off.find(gfx::kCbColorControl) == (0xCCu << 16) && *off.find(gfx::kCbTargetMask) == 0);
  RasterState badstate;
  badstate.cull = static_cast<Cull>(7);
  CHECK(!raster_registers(badstate, off));
}

void test_descriptors() {
  uint32_t out[8] = {};
  BufferDescriptor b;
  b.address = 0x0000'1234'5678'9ABCull;
  b.stride = 8;
  b.num_records = 300;
  b.format = BufferFormat::k32_32Float;
  b.components = 2;
  CHECK(buffer_descriptor(b, out));
  CHECK(out[0] == 0x56789ABCu && out[1] == (0x1234u | (8u << 16)) && out[2] == 300);
  CHECK(out[3] == (4u | (5u << 3) | (0u << 6) | (1u << 9) | (50u << 12) | (1u << 28)));
  b.stride = 0;
  CHECK(buffer_descriptor(b, out) && (out[3] >> 28) == 3);   // raw bounds without a stride
  b.stride = 16384;
  CHECK(!buffer_descriptor(b, out));
  b.stride = 4;
  b.components = 5;
  CHECK(!buffer_descriptor(b, out));
  b.components = 1;
  CHECK(!buffer_descriptor(b, ArrayView<uint32_t>(out, 3)));

  CHECK(attribute_ring_descriptor(0x0000'0012'0010'0000ull, 3, out));
  CHECK(out[0] == 0x00100000u && out[1] == (0x12u | (48u << 16) | (3u << 30)) && out[2] == 0xFFFFFFFFu);
  CHECK(out[3] == (4u | (5u << 3) | (6u << 6) | (7u << 9) | (63u << 12) | (2u << 21)));
  CHECK(attribute_ring_descriptor(0x10000, 0, out) && ((out[1] >> 16) & 0x3FFF) == 16);
  CHECK(!attribute_ring_descriptor(0x10100, 1, out) && !attribute_ring_descriptor(0x10000, 33, out));

  ImageDescriptor im;
  im.address = 0x0000'0123'4567'8900ull;
  im.width = 100;
  im.height = 50;
  im.pitch_texels = 128;
  im.format = ColorFormat::kB8G8R8A8Unorm;
  CHECK(image_descriptor(im, out));
  CHECK(out[0] == 0x23456789u);
  CHECK(out[1] == (0x01u | (42u << 17) | (3u << 30)));
  CHECK(out[2] == (24u | (49u << 14)));
  CHECK(out[3] == (6u | (5u << 3) | (4u << 6) | (7u << 9) | (9u << 28)));   // B and R swapped, 2D
  CHECK(out[4] == 127 && out[5] == (4u << 20) && out[6] == (1u << 15) && out[7] == 0);
  im.width = 16384;   // pitch - 1 above 14 bits: PITCH_MSB
  im.pitch_texels = 16416;
  CHECK(image_descriptor(im, out) && (out[4] & 0x3FFF) == ((16416u - 1) & 0x3FFF) && ((out[4] >> 14) & 3) == 1);
  im.pitch_texels = 100;
  CHECK(!image_descriptor(im, out));
  im.pitch_texels = 128;
  im.width = 100;
  im.address += 4;
  CHECK(!image_descriptor(im, out));
  im.address -= 4;
  CHECK(!image_descriptor(im, ArrayView<uint32_t>(out, 7)));

  CHECK(sampler_descriptor(SamplerDescriptor{true, true}, out));
  CHECK(out[0] == (2u | (2u << 3) | (2u << 6)) && out[1] == ((17u << 8) << 13) && out[2] == ((1u << 20) | (1u << 22)) && out[3] == 0);
  CHECK(sampler_descriptor(SamplerDescriptor{false, false}, out) && out[0] == 0 && out[2] == 0);
  CHECK(!sampler_descriptor(SamplerDescriptor{}, ArrayView<uint32_t>(out, 2)));
}

void test_packets() {
  std::vector<uint32_t> buffer(64, 0);
  AmdCorePm4Writer w(ArrayView<uint32_t>(buffer.data(), buffer.size()), CpGeneration::kGfx12);
  primitive_type(w, Topology::kTriangleList);
  num_instances(w, 1);
  draw_auto(w, 3);
  CHECK(w.ok() && w.written() == 8);
  CHECK(buffer[0] == pm4::type3_header(0x7A, 1) && buffer[1] == ((0x30908u / 4 - 0xC000) | (1u << 28)) && buffer[2] == 4);
  CHECK(buffer[3] == pm4::type3_header(0x2F, 0) && buffer[4] == 1);
  CHECK(buffer[5] == pm4::type3_header(0x2D, 1) && buffer[6] == 3 && buffer[7] == 2);
  CHECK(prim_type(Topology::kPointList) == 1 && prim_type(Topology::kLineList) == 2);

  const uint32_t start = w.written();
  draw_indexed(w, IndexType::k16, 0x0000'0001'0000'1000ull, 600, 6, 300);
  CHECK(w.ok() && w.written() - start == kDrawIndexedWords);
  const uint32_t* p = &buffer[start];
  CHECK(p[0] == pm4::type3_header(0x7A, 1) && p[1] == ((0x3090Cu / 4 - 0xC000) | (2u << 28)) && p[2] == 0);
  CHECK(p[3] == pm4::type3_header(0x26, 1) && p[4] == 0x1000 && p[5] == 1);
  CHECK(p[6] == pm4::type3_header(0x13, 0) && p[7] == 600);
  CHECK(p[8] == pm4::type3_header(0x27, 4) && p[9] == 594 && p[10] == 0x100C && p[11] == 1 && p[12] == 300 && p[13] == 0);
  const uint32_t second = w.written();
  draw_indexed(w, IndexType::k32, 0x2000, 10, 0, 10);
  CHECK(w.ok() && buffer[second + 2] == 1);

  event_write(w, 16, 4);
  CHECK(w.ok() && buffer[w.written() - 1] == (16u | (4u << 8)));

  AmdCorePm4Writer bad(ArrayView<uint32_t>(buffer.data(), buffer.size()), CpGeneration::kGfx12);
  draw_indexed(bad, IndexType::k16, 0x1001, 10, 0, 1);   // odd address
  CHECK(!bad.ok());
  AmdCorePm4Writer range(ArrayView<uint32_t>(buffer.data(), buffer.size()), CpGeneration::kGfx12);
  draw_indexed(range, IndexType::k16, 0x1000, 10, 4, 7);   // past the buffer
  CHECK(!range.ok());
  AmdCorePm4Writer ev(ArrayView<uint32_t>(buffer.data(), buffer.size()), CpGeneration::kGfx12);
  event_write(ev, 64, 0);
  CHECK(!ev.ok());
  AmdCorePm4Writer topo(ArrayView<uint32_t>(buffer.data(), buffer.size()), CpGeneration::kGfx12);
  primitive_type(topo, static_cast<Topology>(5));
  CHECK(!topo.ok());
  std::vector<uint32_t> tiny(2, 0);
  AmdCorePm4Writer full(ArrayView<uint32_t>(tiny.data(), tiny.size()), CpGeneration::kGfx12);
  draw_auto(full, 3);
  CHECK(!full.ok());
}

}  // namespace

int main() {
  test_reglist();
  test_preamble();
  test_rings();
  test_targets();
  test_viewport();
  test_raster();
  test_descriptors();
  test_packets();
  if (g_failed != 0) {
    printf("AmdNavi4xGdStateTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi4xGdStateTest: all passed\n");
  return 0;
}
