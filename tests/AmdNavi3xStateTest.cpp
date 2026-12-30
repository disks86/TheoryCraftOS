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

// Host test of Navi3x.md 11.4 to 11.7 and 16.3: image and buffer descriptors (values and refusals), the OOB rules, colour and depth
// target registers, the GDS switch, the attribute / tessellation / scratch rings, RELEASE_MEM / ACQUIRE_MEM / PWS packets, the
// occlusion set-up, the preambles, the register-run merging, and the export-conflict, DRAW_OPAQUE and PERFCOUNTER_STOP rules.
#include <stdio.h>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xGc.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xRenderRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xState.hpp"
#include "RegisterModel.hpp"

using namespace hardware::amd_navi3x;
using namespace hardware::amd_navi3x::state;
using hardware::amd_core::AmdCorePm4Writer;
using hardware::amd_core::CpGeneration;
using drivertest::RegisterModel;
namespace r = hardware::amd_navi3x::reg::render;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

const ChipInfo& navi31() { return chip_info(Chip::kNavi31); }
const ChipInfo& strix() { return chip_info(Chip::kStrixPoint); }
const ChipInfo& phoenix() { return chip_info(Chip::kPhoenix1); }

// The value written to (space, index) in a list, or 0xDEADBEEF.
uint32_t find(const RegList& list, RegisterSpace space, uint32_t index) {
  for (const RegWrite& w : list.writes()) {
    if (w.space == space && w.index == index) return w.value;
  }
  return 0xDEADBEEFu;
}
template <class R> uint32_t find(const RegList& list, uint32_t extra = 0) { return find(list, R::kSpace, R::kIndex + extra); }

void test_image_descriptor() {
  ImageView v;
  v.address = 0x012345678900ull;
  v.tile_swizzle = 5;
  v.format = 56;
  v.width = 1920;
  v.height = 1080;
  v.type = 9;
  v.mode = surface::SwizzleMode::k64KB_R_X;
  v.levels = 10;
  v.last_level = 9;
  v.dcc = true;
  v.meta_address = 0x012345670000ull;
  v.meta_alignment_log2 = 16;
  v.write_compress = true;
  auto d = image_descriptor(navi31(), v);
  CHECK(d.has_value());
  if (d) {
    const uint32_t* w = d.value().words;
    CHECK(w[0] == 0x2345678Du && w[1] == 0xC3890001u && w[2] == 0x010DC1DFu && w[3] == 0x91B90FACu);
    CHECK(w[4] == 0 && w[5] == 0x00400000u && w[6] == 0x053A8000u && w[7] == 0x01234567u);
  }
  // Refusals.
  ImageView bad = v;
  bad.address += 0x10;
  CHECK(!image_descriptor(navi31(), bad));
  bad = v;
  bad.width = 0;
  CHECK(!image_descriptor(navi31(), bad));
  bad = v;
  bad.dcc_settings.max_compressed = surface::DccBlock::k256B;   // not storable on GFX11
  CHECK(!image_descriptor(navi31(), bad) && image_descriptor(strix(), bad));
  bad = v;
  bad.custom_pitch = true;                                      // custom pitch needs LINEAR
  bad.pitch = 8448;
  CHECK(!image_descriptor(navi31(), bad));
  bad = v;
  bad.last_level = 10;
  CHECK(!image_descriptor(navi31(), bad));
  bad = v;
  bad.bc_swizzle = 6;
  CHECK(!image_descriptor(navi31(), bad));
  bad = v;
  bad.mode = static_cast<surface::SwizzleMode>(3);
  CHECK(!image_descriptor(navi31(), bad));

  // Custom pitch: DEPTH = (pitch - 1) & 0x1FFF, PITCH_MSB = (pitch - 1) >> 13; a pitch that is not a multiple of 256 bytes is refused.
  ImageView lin;
  lin.address = 0x100000;
  lin.mode = surface::SwizzleMode::kLinear;
  lin.custom_pitch = true;
  lin.pitch = 8448;
  lin.width = 8000;
  auto l = image_descriptor(navi31(), lin);
  CHECK(l.has_value() && (l.value().words[4] & 0x3FFF) == (0x0FF | 1u << 13));
  lin.pitch = 9000;
  CHECK(!image_descriptor(navi31(), lin));

  // MSAA: MAX_MIP and LAST_LEVEL carry log2(samples), BASE_LEVEL 0; TC-compatible HTILE sets ITERATE_256.
  ImageView aa;
  aa.address = 0x200000;
  aa.mode = surface::SwizzleMode::k64KB_Z_X;
  aa.samples_log2 = 2;
  aa.levels = 0;   // ignored for MSAA
  aa.tc_htile = true;
  aa.meta_address = 0x300000;
  aa.depth_view = true;
  aa.format = r::enums::Gfx11Format::kGfx11Format32Float;
  auto m = image_descriptor(navi31(), aa);
  CHECK(m.has_value());
  if (m) {
    CHECK(((m.value().words[1] >> 16) & 0xF) == 2 && ((m.value().words[3] >> 16) & 0xF) == 2 && ((m.value().words[3] >> 12) & 0xF) == 0);
    CHECK(((m.value().words[1] >> 20) & 0xFF) == r::enums::Gfx11Format::kGfx11Format32FloatClamp);
    CHECK((m.value().words[6] & (1u << 10)) != 0 && (m.value().words[6] & (1u << 21)) != 0 && m.value().words[7] == 0x30);
    CHECK((m.value().words[6] & (3u << 15)) == 0);   // no DCC block sizes with HTILE only
  }
  aa.meta_address = 0x300010;
  CHECK(!image_descriptor(navi31(), aa));

  // Minimum LOD in 4.8 fixed point: low 5 bits in word 5, the rest in word 6; clamped to 15.0.
  ImageView lod;
  lod.address = 0x1000;
  lod.min_lod = 0x123;
  auto ld = image_descriptor(navi31(), lod);
  CHECK(ld.has_value() && (ld.value().words[5] >> 27) == 3 && (ld.value().words[6] & 0x7F) == 9);
  lod.min_lod = 0xFFFF;
  ld = image_descriptor(navi31(), lod);
  CHECK(ld.has_value() && (ld.value().words[5] >> 27) == 0 && (ld.value().words[6] & 0x7F) == 0x78);
}

void test_buffers() {
  BufferView b;
  b.address = 0x123456789ABCull;
  b.stride = 16;
  b.swizzle_enable = 3;
  b.num_records = 100;
  b.format = 63;
  b.index_stride = 2;
  auto d = buffer_descriptor(b);
  CHECK(d.has_value() && d.value().words[0] == 0x56789ABCu && d.value().words[1] == 0xC0101234u && d.value().words[2] == 100 &&
        d.value().words[3] == 0x0043FFACu);
  BufferView bad = b;
  bad.stride = 1u << 14;
  CHECK(!buffer_descriptor(bad));
  bad = b;
  bad.address = 1ull << 48;
  CHECK(!buffer_descriptor(bad));
  bad = b;
  bad.oob_select = 4;
  CHECK(!buffer_descriptor(bad));

  // OOB_SELECT rules.
  BufferView o;
  o.num_records = 10;
  o.stride = 16;
  o.oob_select = 0;
  CHECK(!buffer_access_out_of_bounds(o, 9, 12, 4) && buffer_access_out_of_bounds(o, 10, 0, 4) && buffer_access_out_of_bounds(o, 0, 14, 4));
  o.oob_select = 1;
  CHECK(!buffer_access_out_of_bounds(o, 9, 14, 4) && buffer_access_out_of_bounds(o, 10, 0, 4));
  o.oob_select = 2;
  CHECK(!buffer_access_out_of_bounds(o, 1000, 1000, 4));
  o.num_records = 0;
  CHECK(buffer_access_out_of_bounds(o, 0, 0, 4));
  o.oob_select = 3;
  o.num_records = 64;
  o.swizzle_enable = 0;   // raw: offset + payload against NUM_RECORDS
  CHECK(!buffer_access_out_of_bounds(o, 100, 60, 4) && buffer_access_out_of_bounds(o, 0, 61, 4));
  o.swizzle_enable = 1;
  CHECK(buffer_access_out_of_bounds(o, 64, 0, 4) && !buffer_access_out_of_bounds(o, 63, 12, 4));

  // Attribute-ring descriptors.
  auto radv = attribute_ring_descriptor_radv(0x1200000000ull, 0x840000);
  CHECK(radv.has_value() && radv.value().words[2] == 0x840000 && ((radv.value().words[1] >> 16) & 0x3FFF) == 0 &&
        (radv.value().words[1] >> 30) == 3 && ((radv.value().words[3] >> 12) & 0x3F) == 63 && ((radv.value().words[3] >> 21) & 3) == 2 &&
        ((radv.value().words[3] >> 28) & 3) == 0);
  auto si = attribute_ring_descriptor_radeonsi(0x1200010000ull, 3, 1);
  CHECK(si.has_value() && si.value().words[2] == 0xFFFFFFFFu && ((si.value().words[1] >> 16) & 0x3FFF) == 64);
  auto si0 = attribute_ring_descriptor_radeonsi(0x1200010000ull, 0, 0);
  CHECK(si0.has_value() && ((si0.value().words[1] >> 16) & 0x3FFF) == 16);
  CHECK(!attribute_ring_descriptor_radeonsi(0x1200010000ull, 1024, 0));   // stride beyond 14 bits

  CHECK(sampler_word3_border(0xFFFFFFFFu, 0x123, 2).value_or(0) == ((0xFFFFFFFFu & ~0xFFFC0000u) | 0x123u << 18 | 2u << 30));
  CHECK(!sampler_word3_border(0, 0x1000, 0) && !sampler_word3_border(0, 0, 4));
}

void test_targets() {
  RegWrite storage[64];
  RegList list(ArrayView<RegWrite>(storage, 64));
  ColorTarget t;
  t.slot = 2;
  t.address = 0x012345678900ull;
  t.tile_swizzle = 3;
  t.format = 10;
  t.number_type = 0;
  t.width = 1920;
  t.height = 1080;
  t.mode = surface::SwizzleMode::k64KB_R_X;
  t.dcc = true;
  t.dcc_address = 0x012345670000ull;
  t.dcc_alignment_log2 = 16;
  CHECK(color_target_registers(navi31(), t, list) && list.count() == 10);
  const uint32_t step = 0x3C / 4 * 2;
  CHECK(find<r::CbColor0Base>(list, step) == (0x23456789u | 3));
  CHECK(find<r::CbColor0BaseExt>(list, 2) == 0x01);
  CHECK(find<r::CbColor0Info>(list, step) == 0x0002800Au);
  CHECK(find<r::CbColor0Attrib2>(list, 2) == 0x01DFC437u);
  CHECK(find<r::CbColor0Attrib3>(list, 2) == 0x4106C000u);
  CHECK(find<r::CbColor0DccBase>(list, step) == 0x23456703u && find<r::CbColor0DccBaseExt>(list, 2) == 0x01);
  CHECK(find<r::CbColor0FdccControl>(list, step) == surface::cb_fdcc_control(navi31(), t.dcc_settings, true, 0));
  // Integer formats bypass blending and round; 8_24 bypasses without rounding.
  RegList l2(ArrayView<RegWrite>(storage, 64));
  t.dcc = false;
  t.number_type = r::enums::SurfaceNumber::kNumberUint;
  CHECK(color_target_registers(navi31(), t, l2) && find<r::CbColor0Info>(l2, step) == 0x0007040Au);
  CHECK(find<r::CbColor0DccBase>(l2, step) == 0 && find<r::CbColor0Attrib3>(l2, 2) == 0x0106C000u);
  RegList l3(ArrayView<RegWrite>(storage, 64));
  t.number_type = 0;
  t.format = r::enums::ColorFormat::kColor824;
  CHECK(color_target_registers(navi31(), t, l3) && find<r::CbColor0Info>(l3, step) == (20u | 1u << 16 | 1u << 17));
  // Refusals: slot 8, DCC in a D_X mode, a list with no room.
  RegList l4(ArrayView<RegWrite>(storage, 64));
  ColorTarget bad = t;
  bad.slot = 8;
  CHECK(!color_target_registers(navi31(), bad, l4));
  bad = t;
  bad.dcc = true;
  bad.mode = surface::SwizzleMode::k64KB_D_X;
  CHECK(!color_target_registers(navi31(), bad, l4));
  RegList tiny(ArrayView<RegWrite>(storage, 3));
  CHECK(!color_target_registers(navi31(), t, tiny) && !tiny.ok());

  // Depth with TC-compatible HTILE.
  RegList dl(ArrayView<RegWrite>(storage, 64));
  DepthTarget z;
  z.z_address = 0x10000000;
  z.stencil_address = 0x10100000;
  z.has_stencil = true;
  z.z_format = 3;
  z.width = 3840;
  z.height = 2160;
  z.last_layer = 2052;
  z.htile = true;
  z.htile_address = 0x10200000;
  z.allow_expclear = true;
  z.tc_compatible = true;
  z.decompress_on_n_zplanes = 4;
  CHECK(depth_target_registers(z, dl) && dl.count() == 15);
  CHECK(find<r::DbZInfo>(dl) == 0x2A100983u);
  CHECK(find<r::DbStencilInfo>(dl) == (1u | 24u << 4 | 1u << 20 | 1u << 27 | 1u << 11));
  CHECK(find<r::DbDepthView>(dl) == 0x40008000u);
  CHECK(find<r::DbDepthSizeXy>(dl) == (3839u | 2159u << 16));
  CHECK(find<r::DbHtileSurface>(dl) == 0x00040002u && find<r::DbHtileDataBase>(dl) == 0x102000);
  CHECK(find<r::DbStencilReadBase>(dl) == 0x101000 && find<r::DbZWriteBase>(dl) == 0x100000);
  RegList dl2(ArrayView<RegWrite>(storage, 64));
  z.htile_stencil_disabled = true;
  CHECK(depth_target_registers(z, dl2) && (find<r::DbStencilInfo>(dl2) & (1u << 29 | 1u << 27 | 1u << 11)) == 1u << 29);
  RegList dl3(ArrayView<RegWrite>(storage, 64));
  DepthTarget zb = z;
  zb.mode = surface::SwizzleMode::k64KB_R_X;   // depth needs Z_X
  CHECK(!depth_target_registers(zb, dl3));
  zb = z;
  zb.htile_address = 0x10200004;
  CHECK(!depth_target_registers(zb, dl3));
  zb = z;
  zb.htile = false;
  RegList dl4(ArrayView<RegWrite>(storage, 64));
  CHECK(depth_target_registers(zb, dl4) && dl4.count() == 12 && (find<r::DbZInfo>(dl4) & (1u << 29)) == 0);
}

void test_gds() {
  RegisterModel mmio("gc", 0x100000);
  AmdNavi3xGc gc(mmio, reg::GcHeader::Gc1100);
  std::vector<uint32_t> buf(64, 0);
  AmdCorePm4Writer w(ArrayView<uint32_t>(buf.data(), buf.size()), CpGeneration::kGfx11);
  GdsAllocation g{0x100, 0x200, 4, 8, 2, 3};
  CHECK(emit_gds_switch(gc, w, 3, g) && w.written() == 20);
  CHECK(buf[2] == 0x1260 + 0x20A0 + 6 && buf[4] == 0x100);
  CHECK(buf[7] == 0x1260 + 0x20A1 + 6 && buf[9] == 0x200);
  CHECK(buf[12] == 0x1260 + 0x20C0 + 3 && buf[14] == (8u << 16 | 4));
  CHECK(buf[17] == 0x1260 + 0x20D0 + 3 && buf[19] == 28);
  AmdCorePm4Writer w2(ArrayView<uint32_t>(buf.data(), buf.size()), CpGeneration::kGfx11);
  CHECK(!emit_gds_switch(gc, w2, 16, g) && !w2.ok());
  AmdCorePm4Writer w3(ArrayView<uint32_t>(buf.data(), buf.size()), CpGeneration::kGfx11);
  GdsAllocation big{0, 0, 64, 0, 0, 0};
  CHECK(!emit_gds_switch(gc, w3, 1, big));
  AmdCorePm4Writer w4(ArrayView<uint32_t>(buf.data(), 10), CpGeneration::kGfx11);
  CHECK(!emit_gds_switch(gc, w4, 1, g));   // no room
  CHECK(gds_compute_max_wave_id(96) == 3071 && gds_compute_max_wave_id(0) == 0);
}

void test_rings() {
  CHECK(attribute_ring_bytes_per_se(navi31(), 0) == 1408u * 1024);
  CHECK(attribute_ring_bytes_per_se(phoenix(), 2u << 20) == 768u * 1024);
  CHECK(attribute_ring_bytes_per_se(phoenix(), 1000u * 1024) == 512u * 1024);
  RegWrite storage[16];
  RegList list(ArrayView<RegWrite>(storage, 16));
  AttributeRing ring{0x1200000000ull, 1408u * 1024, 6, 0x12};
  CHECK(attribute_ring_registers(navi31(), ring, list) && list.count() == 4);
  CHECK(find<r::SpiGsThrottleCntl1>(list) == 0x12355123u && find<r::SpiGsThrottleCntl2>(list) == 0x0001544Du);
  CHECK(find<r::SpiAttributeRingBase>(list) == 0x120000 && find<r::SpiAttributeRingSize>(list) == 0x30015u);
  CHECK(list.writes()[0].index + 3 == list.writes()[3].index);   // one SET_UCONFIG_REG run of 4
  RegList apu(ArrayView<RegWrite>(storage, 16));
  AttributeRing small{0x1200000000ull, 768u * 1024, 1, 0x12};
  CHECK(attribute_ring_registers(phoenix(), small, apu) && find<r::SpiAttributeRingSize>(apu) == (11u | 1u << 17));
  RegList bad(ArrayView<RegWrite>(storage, 16));
  AttributeRing over = ring;
  over.shader_engines = 12;   // 16.5 MiB
  CHECK(!attribute_ring_registers(navi31(), over, bad));
  over = ring;
  over.descriptor_high = 0x13;
  CHECK(!attribute_ring_registers(navi31(), over, bad));
  over = ring;
  over.address += 0x8000;
  CHECK(!attribute_ring_registers(navi31(), over, bad));

  const TessRingSizes s = tess_ring_sizes(8, 2, 6);
  CHECK(s.workgroups_per_se == 64 && s.offchip_bytes == 2u << 20 && s.tess_factor_bytes == 294912);
  CHECK(tess_ring_sizes(40, 2, 1).workgroups_per_se == 256);
  RegList tess(ArrayView<RegWrite>(storage, 16));
  CHECK(tess_ring_registers(0x100000000ull, s, 6, tess) && tess.count() == 4);
  CHECK(find<r::VgtTfRingSize>(tess) == 0x3000 && find<r::VgtHsOffchipParam>(tess) == 63 && find<r::VgtTfMemoryBase>(tess) == 0x1002000 &&
        find<r::VgtTfMemoryBaseHi>(tess) == 0);
  RegList tb(ArrayView<RegWrite>(storage, 16));
  CHECK(!tess_ring_registers(0x100000010ull, s, 6, tb) && !tess_ring_registers(0x100000000ull, s, 0, tb));

  RegList sc(ArrayView<RegWrite>(storage, 16));
  CHECK(scratch_registers(Scratch{32, 1024, 0x0123456700ull}, false, sc) && sc.count() == 3);
  CHECK(find<r::SpiTmpringSize>(sc) == 0x4020 && find<r::SpiGfxScratchBaseLo>(sc) == 0x01234567 && find<r::SpiGfxScratchBaseHi>(sc) == 0);
  std::vector<uint32_t> buf(32, 0);
  AmdCorePm4Writer w(ArrayView<uint32_t>(buf.data(), buf.size()), CpGeneration::kGfx11);
  CHECK(emit_register_writes(w, sc.writes()) && w.written() == 5);   // one SET_CONTEXT_REG of 3
  CHECK(buf[0] == hardware::amd_core::pm4::type3_header(0x69, 3) && buf[1] == 0x1BA && buf[2] == 0x4020);
  {
    // User-config registers past 0x31000 (the attribute ring's SPI_GS_THROTTLE_CNTL1 at 0x31110): one SET_UCONFIG_REG with offset
    // 0x444; an offset past the space (0x3FFFF) is refused.
    RegList hi(ArrayView<RegWrite>(storage, 16));
    hi.add(hardware::amd_core::pm4::RegisterSpace::kUconfig, 0x444, 0x12355123u);
    hi.add(hardware::amd_core::pm4::RegisterSpace::kUconfig, 0x445, 0x0001544Du);
    std::vector<uint32_t> hb(8, 0);
    AmdCorePm4Writer hw(ArrayView<uint32_t>(hb.data(), hb.size()), CpGeneration::kGfx11);
    CHECK(emit_register_writes(hw, hi.writes()) && hw.written() == 4);
    CHECK(hb[0] == hardware::amd_core::pm4::type3_header(0x79, 2) && hb[1] == 0x444 && hb[2] == 0x12355123u && hb[3] == 0x0001544Du);
    RegList past(ArrayView<RegWrite>(storage, 16));
    past.add(hardware::amd_core::pm4::RegisterSpace::kUconfig, 0x4000, 1);
    AmdCorePm4Writer pw(ArrayView<uint32_t>(hb.data(), hb.size()), CpGeneration::kGfx11);
    CHECK(!emit_register_writes(pw, past.writes()) && !pw.ok());
    std::vector<uint32_t> tiny(2, 0);
    AmdCorePm4Writer tw(ArrayView<uint32_t>(tiny.data(), tiny.size()), CpGeneration::kGfx11);
    CHECK(!emit_register_writes(tw, hi.writes()));   // no room
  }
  RegList cs(ArrayView<RegWrite>(storage, 16));
  CHECK(scratch_registers(Scratch{32, 1024, 0x0123456700ull}, true, cs) && find<r::ComputeTmpringSize>(cs) == 0x4020 &&
        find<r::ComputeDispatchScratchBaseLo>(cs) == 0x01234567);
  RegList sb(ArrayView<RegWrite>(storage, 16));
  CHECK(!scratch_registers(Scratch{32, 1000, 0}, false, sb) && !scratch_registers(Scratch{4096, 256, 0}, false, sb));
}

void test_sync() {
  std::vector<uint32_t> buf(64, 0);
  AmdCorePm4Writer w(ArrayView<uint32_t>(buf.data(), buf.size()), CpGeneration::kGfx11);
  ReleaseMem fence;
  fence.gcr = release_gcr::kGlmWb | release_gcr::kGlmInv | release_gcr::kGl2Wb | release_gcr::seq(1);
  fence.data = ReleaseData::kData64;
  fence.interrupt = ReleaseInterrupt::kAfterWriteConfirm;
  fence.address = 0x123456780ull;
  fence.value = 0x1122334455667788ull;
  CHECK(emit_release_mem(w, fence) && w.written() == 8);
  CHECK(buf[0] == hardware::amd_core::pm4::type3_header(0x49, 6) && buf[1] == 0x06603514u && buf[2] == 0x42000000u);
  CHECK(buf[3] == 0x23456780u && buf[4] == 1 && buf[5] == 0x55667788u && buf[6] == 0x11223344u && buf[7] == 0);
  ReleaseMem bad = fence;
  bad.address = 0x123456784ull;   // 64-bit data needs 8-byte alignment
  AmdCorePm4Writer wb(ArrayView<uint32_t>(buf.data(), buf.size()), CpGeneration::kGfx11);
  CHECK(!emit_release_mem(wb, bad) && !wb.ok() && wb.written() == 0);
  bad = fence;
  bad.gcr = 1;   // outside bits 24:12
  AmdCorePm4Writer wb2(ArrayView<uint32_t>(buf.data(), buf.size()), CpGeneration::kGfx11);
  CHECK(!emit_release_mem(wb2, bad));
  bad = fence;
  bad.int_ctxid = 0x10000000;   // 28 bits on PFP / ME; fine on the MEC
  AmdCorePm4Writer wb3(ArrayView<uint32_t>(buf.data(), buf.size()), CpGeneration::kGfx11);
  CHECK(!emit_release_mem(wb3, bad));
  bad.compute = true;
  AmdCorePm4Writer wb4(ArrayView<uint32_t>(buf.data(), buf.size()), CpGeneration::kGfx11);
  CHECK(emit_release_mem(wb4, bad) && buf[7] == 0x10000000);
  // A user-queue fence: mes action and the doorbell offset in dword 1.
  ReleaseMem user = fence;
  user.mes_action = 1;
  user.add_doorbell_offset = true;
  AmdCorePm4Writer wu(ArrayView<uint32_t>(buf.data(), buf.size()), CpGeneration::kGfx11);
  CHECK(emit_release_mem(wu, user) && buf[2] == (0x42000000u | 1u << 22 | 1u << 28));

  // PWS pair.
  AmdCorePm4Writer wp(ArrayView<uint32_t>(buf.data(), buf.size()), CpGeneration::kGfx11);
  CHECK(emit_pws_signal(wp, ReleaseEvent::kPsDone, release_gcr::kGlmWb) && wp.written() == 8);
  CHECK(buf[1] == (0x80000630u | release_gcr::kGlmWb) && buf[2] == 0 && buf[7] == 0);
  CHECK(emit_pws_wait(wp, PwsStage::kPrePixelShader, PwsCounter::kPsDone, 2, acquire_gcr::kGlvInv) && wp.written() == 16);
  CHECK(buf[8] == hardware::amd_core::pm4::type3_header(0x58, 6) && buf[9] == 0x000A5800u && buf[10] == 0xFFFFFFFFu && buf[11] == 0x01FFFFFFu &&
        buf[14] == 0x80000000u && buf[15] == acquire_gcr::kGlvInv);
  AmdCorePm4Writer wpb(ArrayView<uint32_t>(buf.data(), buf.size()), CpGeneration::kGfx11);
  CHECK(!emit_pws_signal(wpb, ReleaseEvent::kCacheFlushAndInvTs, 0));
  AmdCorePm4Writer wpb2(ArrayView<uint32_t>(buf.data(), buf.size()), CpGeneration::kGfx11);
  CHECK(!emit_pws_wait(wpb2, PwsStage::kCpMe, PwsCounter::kTimestamp, 64, 0));
  CHECK(pws_counter_of(ReleaseEvent::kBottomOfPipeTs).value_or(PwsCounter::kCsDone) == PwsCounter::kTimestamp);
  CHECK(!pws_counter_of(ReleaseEvent::kCacheFlushAndInvTs));

  // ACQUIRE_MEM on ME and on the MEC.
  AmdCorePm4Writer wa(ArrayView<uint32_t>(buf.data(), buf.size()), CpGeneration::kGfx11);
  CHECK(emit_acquire_mem(wa, AcquireEngine::kMe, acquire_gcr::kAll) && wa.written() == 8);
  CHECK(buf[1] == 0x80000000u && buf[2] == 0xFFFFFFFFu && buf[3] == 0x00FFFFFFu && buf[6] == 0xA && buf[7] == 0xC3B1u);
  CHECK(emit_acquire_mem(wa, AcquireEngine::kMec, acquire_gcr::kGl2Inv));
  CHECK(buf[8] == hardware::amd_core::pm4::type3_header(0x58, 6, true) && buf[9] == 0 && buf[11] == 0xFFu && buf[15] == acquire_gcr::kGl2Inv);
  CHECK(acquire_gcr::kAll == (acquire_gcr::gli_inv(1) | acquire_gcr::kGlmWb | acquire_gcr::kGlmInv | acquire_gcr::kGlkInv | acquire_gcr::kGlvInv |
                              acquire_gcr::kGl1Inv | acquire_gcr::kGl2Inv | acquire_gcr::kGl2Wb));
  AmdCorePm4Writer wab(ArrayView<uint32_t>(buf.data(), buf.size()), CpGeneration::kGfx11);
  CHECK(!emit_acquire_mem(wab, AcquireEngine::kPfp, 1u << 19));

  // Occlusion counters.
  AmdCorePm4Writer wo(ArrayView<uint32_t>(buf.data(), buf.size()), CpGeneration::kGfx11);
  CHECK(emit_occlusion_counter_setup(wo, 16) && wo.written() == 4);
  CHECK(buf[0] == hardware::amd_core::pm4::type3_header(0x46, 2) && buf[1] == (56u | 1u << 8) && buf[2] == 0x07FFFC00u && buf[3] == 0);
  CHECK(emit_occlusion_counter_setup(wo, 24) && buf[6] == 0xFFFFFC00u && buf[7] == 7);
  CHECK(!emit_occlusion_counter_setup(wo, 0));

  // Events: PERFCOUNTER_STOP never on GFX11; three SQ_NON_EVENTs after DRAW_OPAQUE on GFX11.5.
  AmdCorePm4Writer we(ArrayView<uint32_t>(buf.data(), buf.size()), CpGeneration::kGfx11);
  CHECK(!emit_event(navi31(), we, r::enums::VgtEventType::kPerfcounterStop));
  AmdCorePm4Writer we2(ArrayView<uint32_t>(buf.data(), buf.size()), CpGeneration::kGfx11);
  CHECK(emit_event(strix(), we2, r::enums::VgtEventType::kPerfcounterStop) && we2.written() == 2);
  AmdCorePm4Writer wd(ArrayView<uint32_t>(buf.data(), buf.size()), CpGeneration::kGfx11);
  CHECK(emit_draw_opaque_workaround(strix(), wd) && wd.written() == 6 && buf[1] == 38 && buf[3] == 38 && buf[5] == 38);
  AmdCorePm4Writer wd2(ArrayView<uint32_t>(buf.data(), buf.size()), CpGeneration::kGfx11);
  CHECK(emit_draw_opaque_workaround(navi31(), wd2) && wd2.written() == 0);
}

void test_preamble() {
  RegWrite storage[64];
  PreambleConfig c;
  c.shader_engines = 6;
  c.address32_high = 0xFFFF8000u;
  c.border_color_address = 0x0123456700ull;
  c.dispatch_interleave = 256;
  c.tile_steering_override = 0x00121001;
  c.render_backends = 24;
  RegList cl(ArrayView<RegWrite>(storage, 64));
  CHECK(compute_preamble(c, cl) && cl.count() == kComputePreambleWrites);
  CHECK(find<r::ComputePgmHi>(cl) == 0x80 && find<r::ComputeDestinationEnSe0>(cl) == 0xFFFFFFFFu &&
        find<r::ComputeStaticThreadMgmtSe5>(cl) == 0xFFFFFFFFu && find<r::ComputeStaticThreadMgmtSe6>(cl) == 0 &&
        find<r::ComputeStaticThreadMgmtSe7>(cl) == 0 && find<r::ComputeDispatchInterleave>(cl) == 256 &&
        find<r::TaCsBcBaseAddr>(cl) == 0x01234567 && find<r::ComputeDispatchTunnel>(cl) == 0);
  RegList cb(ArrayView<RegWrite>(storage, 64));
  PreambleConfig bad = c;
  bad.dispatch_interleave = 100;
  CHECK(!compute_preamble(bad, cb));
  bad = c;
  bad.shader_engines = 9;
  CHECK(!compute_preamble(bad, cb));

  RegList gl(ArrayView<RegWrite>(storage, 64));
  CHECK(graphics_preamble(navi31(), c, gl) && gl.count() == kGraphicsPreambleWrites);
  CHECK(find<r::SpiShaderPgmRsrc3Ps>(gl) == (0xFFFFu | 0x3Fu << 16 | 1u << 22) && find<r::SpiShaderReqCtrlPs>(gl) == 7);
  CHECK(find<r::PaScGenericScissorTl>(gl) == 0x80000000u && find<r::PaScGenericScissorBr>(gl) == (16384u | 16384u << 16));
  CHECK(find<r::PaScTileSteeringOverride>(gl) == 0x00121001u && find<r::SxPsDownconvertControl>(gl) == 0xFF);
  CHECK(find<r::VgtHosMaxTessLevel>(gl) == 0x42800000u && find<r::VgtTessDistribution>(gl) == (128u | 128u << 8 | 128u << 16 | 24u << 24 | 6u << 29));
  CHECK(find<r::PaScBinnerCntl1>(gl) == (16u | 1023u << 16) && find<r::PaScNggModeCntl>(gl) == 16 && find<r::PaScBinnerCntl2>(gl) == 0);
  CHECK(find<r::GeMaxVtxIndx>(gl) == 0xFFFFFFFFu && find<r::GeMultiPrimIbResetEn>(gl) == 4);
  CHECK(find<r::DbRmiL2CacheControl>(gl) == 0x40 && find<r::CbRmiGl2CacheControl>(gl) == 0x00A00005u);
  CHECK(find<r::SpiShaderPgmHiEs>(gl) == 0x80 && find<r::TaBcBaseAddrHi>(gl) == 0x00);
  CHECK(db_rmi_l2_cache_control(false) == 0x002A0055u && cb_rmi_gl2_cache_control(false, 4) == 0x00800004u &&
        cb_rmi_gl2_cache_control(true, 16) == 0);
  // The whole preamble goes out as SET_*_REG packets.
  std::vector<uint32_t> buf(256, 0);
  AmdCorePm4Writer w(ArrayView<uint32_t>(buf.data(), buf.size()), CpGeneration::kGfx11);
  CHECK(emit_register_writes(w, gl.writes()) && emit_register_writes(w, cl.writes()));
  CHECK(w.written() > kGraphicsPreambleWrites + kComputePreambleWrites);
  AmdCorePm4Writer small(ArrayView<uint32_t>(buf.data(), 20), CpGeneration::kGfx11);
  CHECK(!emit_register_writes(small, gl.writes()));
  RegList gb(ArrayView<RegWrite>(storage, 64));
  bad = c;
  bad.render_backends = 0;
  CHECK(!graphics_preamble(navi31(), bad, gb));
  RegList full(ArrayView<RegWrite>(storage, 10));
  CHECK(!graphics_preamble(navi31(), c, full));
}

void test_export_conflict() {
  constexpr uint32_t kSet = 1u << 25 | 2u << 26;
  CHECK(apply_export_conflict_rule(navi31(), 0x10, 1, true, false) == (0x10 | kSet));
  CHECK(apply_export_conflict_rule(navi31(), 0x10 | kSet, 4, true, false) == 0x10);
  CHECK(apply_export_conflict_rule(navi31(), 0x10 | kSet, 1, false, false) == 0x10);
  CHECK(apply_export_conflict_rule(navi31(), 0x10, 1, true, true) == 0x10);
  CHECK(apply_export_conflict_rule(strix(), 0x10, 1, true, false) == 0x10);
  CHECK(apply_export_conflict_rule(phoenix(), 0, 1, true, false) == kSet);
}

}  // namespace

int main() {
  test_image_descriptor();
  test_buffers();
  test_targets();
  test_gds();
  test_rings();
  test_sync();
  test_preamble();
  test_export_conflict();
  if (g_failed) {
    printf("AmdNavi3xStateTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi3xStateTest: all passed\n");
  return 0;
}
