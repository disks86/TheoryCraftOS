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
// Host test of IntelXe2Scanout (docs/Hardware/Intel/Xe2Xe3.md 12 and 12.1): modifiers per part, the compressed format list, the
// framebuffer rules with every refusal, Battlemage's 64 KiB placement, the PAT indices, the plane state handed to the
// DisplaySkylakeAndLater unit (checked with that unit's own check_plane and plane_regs: PLANE_CTL Tile4 and render decompression),
// the TD flush before a flip against the register model, and the console framebuffer placement. Expected values come from the
// document's tables.
#include <stdio.h>
#include <thread>
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeIntelXe2Device.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPlane.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPlatform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Scanout.hpp"

using namespace hardware::intel_xe2;
namespace disp = hardware::intel_display_skl;
using drivertest::FakeDriverTime;
using drivertest::FakeIntelXe2Device;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

Xe2Identity identity_of(uint16_t device, uint32_t graphics, uint32_t media) {
  Xe2PciId pci{};
  (void)match_pci(kIntelVendor, device, 3, 0, true, &pci);
  Xe2Identity id;
  CHECK(identify(pci, 0, FakeIntelXe2Device::gmd(graphics / 100, graphics % 100, 0), FakeIntelXe2Device::gmd(media / 100, media % 100, 0),
                 &id) == IdentifyStatus::Ok);
  id.display_version = id.properties().has_display ? expected_display_version(id.platform) : 0;   // what IntelXe2Device records
  return id;
}

Xe2PatTable table_of(const Xe2Identity& id) {
  Xe2PatTable t;
  CHECK(pat_table(id.graphics_version(), &t));
  return t;
}

disp::DisplayInfo display_of(uint16_t device, uint8_t version, uint8_t release) {
  disp::DisplayInfo info;
  CHECK(disp::base_capabilities(disp::identify_pci(device), version, release, disp::step('A', 0), &info));
  return info;
}

const Xe2Identity& lnl() { static const Xe2Identity id = identity_of(0x64A0, 2004, 2000); return id; }
const Xe2Identity& bmg() { static const Xe2Identity id = identity_of(0xE20B, 2001, 1301); return id; }
const Xe2Identity& ptl() { static const Xe2Identity id = identity_of(0xB080, 3000, 3000); return id; }
const Xe2Identity& cri() { static const Xe2Identity id = identity_of(0x674C, 3511, 3503); return id; }

Xe2ScanoutFb good_fb(uint64_t modifier) {
  Xe2ScanoutFb fb;
  fb.format = disp::PixelFormat::Xrgb8888;
  fb.modifier = modifier;
  fb.width = 1920;
  fb.height = 1080;
  fb.pitch = 7680;                        // 1920 x 4 = 60 Tile4 tiles = 15 groups of four
  fb.buffer_bytes = 7680ull * 1088;       // 1080 rows rounded up to whole Tile4 rows (34 x 32)
  fb.ggtt_address = 0x0100'0000;
  return fb;
}

// --- modifiers, formats, tiling, PAT indices

void test_modifiers() {
  disp::Modifier m = disp::Modifier::Count;
  CHECK(scanout_display_present(lnl()) && scanout_display_present(bmg()) && scanout_display_present(ptl()));
  CHECK(!scanout_display_present(cri()) && !scanout_display_present(Xe2Identity{}));
  CHECK(scanout_modifier(lnl(), kModLinear, &m) == Xe2ScanoutStatus::Ok && m == disp::Modifier::Linear);
  CHECK(scanout_modifier(lnl(), kModTile4, &m) == Xe2ScanoutStatus::Ok && m == disp::Modifier::Tile4);
  CHECK(scanout_modifier(lnl(), kModXTiled, &m) == Xe2ScanoutStatus::Ok && m == disp::Modifier::XTiled);   // display 20
  CHECK(scanout_modifier(lnl(), kModTile4LnlCcs, &m) == Xe2ScanoutStatus::Ok && m == disp::Modifier::Tile4LnlCcs);
  CHECK(scanout_modifier(lnl(), kModTile4BmgCcs, &m) == Xe2ScanoutStatus::BadModifier);   // discrete only
  CHECK(scanout_modifier(bmg(), kModTile4BmgCcs, &m) == Xe2ScanoutStatus::Ok && m == disp::Modifier::Tile4BmgCcs);
  CHECK(scanout_modifier(bmg(), kModTile4LnlCcs, &m) == Xe2ScanoutStatus::BadModifier);   // integrated only
  CHECK(scanout_modifier(bmg(), kModXTiled, &m) == Xe2ScanoutStatus::Ok);                 // display 14
  CHECK(scanout_modifier(ptl(), kModXTiled, &m) == Xe2ScanoutStatus::BadModifier);        // none from display 30
  CHECK(scanout_modifier(ptl(), kModTile4LnlCcs, &m) == Xe2ScanoutStatus::Ok);
  CHECK(scanout_modifier(cri(), kModLinear, &m) == Xe2ScanoutStatus::NoDisplay);
  // Every other Intel modifier (Y, Yf, the Gen12, DG2 and MTL CCS forms) is not one of this family.
  for (uint32_t n = 2; n <= 15; ++n) {
    if (n == 9) continue;
    CHECK(scanout_modifier(lnl(), intel_modifier(n), &m) == Xe2ScanoutStatus::BadModifier);
    CHECK(scanout_modifier(bmg(), intel_modifier(n), &m) == Xe2ScanoutStatus::BadModifier);
  }
  CHECK(scanout_modifier(lnl(), intel_modifier(18), &m) == Xe2ScanoutStatus::BadModifier);
  CHECK(scanout_modifier(lnl(), 16, &m) == Xe2ScanoutStatus::BadModifier);   // vendor field missing
  CHECK(scanout_modifier_compressed(kModTile4LnlCcs) && scanout_modifier_compressed(kModTile4BmgCcs) &&
        !scanout_modifier_compressed(kModTile4));

  // 12.1 format list: the twelve RGB formats, nothing else.
  uint32_t accepted = 0;
  for (uint32_t f = 0; f < uint32_t(disp::PixelFormat::Count); ++f) accepted += scanout_compressed_format(disp::PixelFormat(f));
  CHECK(accepted == 12);
  CHECK(scanout_compressed_format(disp::PixelFormat::Abgr2101010) && scanout_compressed_format(disp::PixelFormat::Xbgr16161616F));
  CHECK(!scanout_compressed_format(disp::PixelFormat::Nv12) && !scanout_compressed_format(disp::PixelFormat::Rgb565) &&
        !scanout_compressed_format(disp::PixelFormat::C8) && !scanout_compressed_format(disp::PixelFormat::Xyuv8888) &&
        !scanout_compressed_format(disp::PixelFormat::P010) && !scanout_compressed_format(disp::PixelFormat::Yuyv));

  CHECK(!scanout_tiling_allowed(lnl(), Tiling::Tile64) && !scanout_tiling_allowed(bmg(), Tiling::HiZ));
  CHECK(scanout_tiling_allowed(lnl(), Tiling::X) && !scanout_tiling_allowed(ptl(), Tiling::X));
  CHECK(scanout_tiling_allowed(ptl(), Tiling::Tile4) && scanout_tiling_allowed(ptl(), Tiling::Linear));
  CHECK(scanout_modifier_tiling(kModTile4BmgCcs) == Tiling::Tile4 && scanout_modifier_tiling(kModXTiled) == Tiling::X &&
        scanout_modifier_tiling(kModLinear) == Tiling::Linear);

  CHECK(scanout_pat_index(lnl(), false) == 6 && scanout_pat_index(lnl(), true) == 11);
  CHECK(scanout_pat_index(bmg(), false) == 6 && scanout_pat_index(bmg(), true) == 11);
  CHECK(scanout_pat_index(ptl(), true) == 11);
  CHECK(scanout_pat_index(cri(), false) == kNoPatIndex && scanout_pat_index(Xe2Identity{}, true) == kNoPatIndex);
  CHECK(scanout_status_name(Xe2ScanoutStatus::BadPlacement) != nullptr);
}

// --- the framebuffer rules

void test_rules() {
  const Xe2PatTable lt = table_of(lnl()), bt = table_of(bmg());
  // The base cases pass.
  CHECK(check_scanout(lnl(), lt, good_fb(kModTile4LnlCcs)) == Xe2ScanoutStatus::Ok);
  CHECK(check_scanout(lnl(), lt, good_fb(kModTile4)) == Xe2ScanoutStatus::Ok);
  Xe2ScanoutFb fb = good_fb(kModLinear);
  fb.buffer_bytes = 7680ull * 1080;   // linear: no tile rows
  CHECK(check_scanout(lnl(), lt, fb) == Xe2ScanoutStatus::Ok);
  fb.buffer_bytes -= 1;
  CHECK(check_scanout(lnl(), lt, fb) == Xe2ScanoutStatus::BadSize);
  fb = good_fb(kModTile4);
  fb.buffer_bytes = 7680ull * 1080;   // Tile4 needs the 1088 rows
  CHECK(check_scanout(lnl(), lt, fb) == Xe2ScanoutStatus::BadSize);

  // Formats with compression.
  fb = good_fb(kModTile4LnlCcs);
  fb.format = disp::PixelFormat::Argb2101010;
  CHECK(check_scanout(lnl(), lt, fb) == Xe2ScanoutStatus::Ok);
  fb.format = disp::PixelFormat::Xbgr16161616F;
  fb.pitch = 15360;
  fb.buffer_bytes = 15360ull * 1088;
  CHECK(check_scanout(lnl(), lt, fb) == Xe2ScanoutStatus::Ok);
  fb.format = disp::PixelFormat::Rgb565;
  CHECK(check_scanout(lnl(), lt, fb) == Xe2ScanoutStatus::BadFormat);
  fb.format = disp::PixelFormat::Xyuv8888;
  CHECK(check_scanout(lnl(), lt, fb) == Xe2ScanoutStatus::BadFormat);
  fb.format = disp::PixelFormat::Nv12;
  CHECK(check_scanout(lnl(), lt, fb) == Xe2ScanoutStatus::BadFormat);
  fb.format = disp::PixelFormat::Count;
  CHECK(check_scanout(lnl(), lt, fb) == Xe2ScanoutStatus::BadFormat);
  fb = good_fb(kModTile4);
  fb.format = disp::PixelFormat::Xyuv8888;   // uncompressed YUV is the display unit's to judge
  CHECK(check_scanout(lnl(), lt, fb) == Xe2ScanoutStatus::Ok);
  fb.format = disp::PixelFormat::Nv12;       // semi-planar layouts are not checked here
  CHECK(check_scanout(lnl(), lt, fb) == Xe2ScanoutStatus::BadFormat);

  // Sizes and pitch.
  fb = good_fb(kModTile4LnlCcs);
  fb.width = 0;
  CHECK(check_scanout(lnl(), lt, fb) == Xe2ScanoutStatus::BadSize);
  fb = good_fb(kModTile4LnlCcs);
  fb.pitch = 0;
  CHECK(check_scanout(lnl(), lt, fb) == Xe2ScanoutStatus::BadSize);
  fb = good_fb(kModTile4LnlCcs);
  fb.pitch = 7676;                                  // below the row
  CHECK(check_scanout(lnl(), lt, fb) == Xe2ScanoutStatus::BadStride);
  fb.pitch = 7680 + 128;                            // whole Tile4 tiles, but 61: not four of them
  fb.buffer_bytes = uint64_t(fb.pitch) * 1088;
  CHECK(check_scanout(lnl(), lt, fb) == Xe2ScanoutStatus::BadStride);
  fb.modifier = kModTile4;                          // fine uncompressed
  CHECK(check_scanout(lnl(), lt, fb) == Xe2ScanoutStatus::Ok);
  fb.pitch = 7680 + 64;                             // not a whole tile
  CHECK(check_scanout(lnl(), lt, fb) == Xe2ScanoutStatus::BadStride);
  fb.modifier = kModLinear;                         // linear: 64-byte units
  CHECK(check_scanout(lnl(), lt, fb) == Xe2ScanoutStatus::Ok);
  fb.pitch = 7680 + 32;
  CHECK(check_scanout(lnl(), lt, fb) == Xe2ScanoutStatus::BadStride);
  fb = good_fb(kModXTiled);
  fb.pitch = 7680;                                  // 15 X tiles
  CHECK(check_scanout(lnl(), lt, fb) == Xe2ScanoutStatus::Ok);
  fb.pitch = 7680 + 128;
  fb.buffer_bytes = uint64_t(fb.pitch) * 1088;
  CHECK(check_scanout(lnl(), lt, fb) == Xe2ScanoutStatus::BadStride);
  CHECK(check_scanout(ptl(), table_of(ptl()), good_fb(kModXTiled)) == Xe2ScanoutStatus::BadModifier);
  fb = good_fb(kModLinear);
  fb.format = disp::PixelFormat::Yuyv;              // 4:2:2: four bytes per pixel pair
  fb.pitch = 3840;
  CHECK(check_scanout(lnl(), lt, fb) == Xe2ScanoutStatus::Ok);
  fb.pitch = 3776;
  CHECK(check_scanout(lnl(), lt, fb) == Xe2ScanoutStatus::BadStride);
  fb = good_fb(kModLinear);
  fb.width = fb.height = 0xFFFFFFFFu;               // huge sizes: no wrap
  fb.pitch = 0xFFFFFFC0u;
  CHECK(check_scanout(lnl(), lt, fb) == Xe2ScanoutStatus::BadStride);
  fb.width = 0x3FFFFFF0u;
  CHECK(check_scanout(lnl(), lt, fb) == Xe2ScanoutStatus::BadSize);

  // Alignment and the 4 GiB limit.
  fb = good_fb(kModTile4LnlCcs);
  fb.ggtt_address = 0x0100'1000;                    // page aligned, not 16 KiB
  CHECK(check_scanout(lnl(), lt, fb) == Xe2ScanoutStatus::BadAlignment);
  fb.modifier = kModTile4;
  CHECK(check_scanout(lnl(), lt, fb) == Xe2ScanoutStatus::Ok);
  fb.ggtt_address = 0x0100'1800;
  CHECK(check_scanout(lnl(), lt, fb) == Xe2ScanoutStatus::BadAlignment);
  fb.ggtt_address = 0x1'0000'0000ull;
  CHECK(check_scanout(lnl(), lt, fb) == Xe2ScanoutStatus::NotMappable);
  fb.ggtt_address = 0xFFFF'0000ull;                 // starts below, ends above
  CHECK(check_scanout(lnl(), lt, fb) == Xe2ScanoutStatus::NotMappable);
  fb.ggtt_address = (0x1'0000'0000ull - 7680ull * 1088) & ~0x3FFFull;   // ends just below 4 GiB
  CHECK(check_scanout(lnl(), lt, fb) == Xe2ScanoutStatus::Ok);

  // Battlemage: local memory in 64 KiB units.
  const uint64_t size = 7680ull * 1088;              // 8355840 = 127.5 x 64 KiB: not a multiple
  const uint64_t rounded = (size + kBmgCcsUnit - 1) / kBmgCcsUnit * kBmgCcsUnit;
  const Xe2PhysExtent one[] = {{0x2000'0000, rounded}};
  const Xe2PhysExtent split[] = {{0x2000'0000, 64 * 1024 * 64}, {0x4000'0000, rounded - 64 * 1024 * 64}};
  const Xe2PhysExtent odd[] = {{0x2000'1000, rounded}};
  const Xe2PhysExtent short_[] = {{0x2000'0000, rounded - kBmgCcsUnit}};
  const Xe2PhysExtent long_[] = {{0x2000'0000, rounded}, {0x3000'0000, kBmgCcsUnit}};
  const Xe2PhysExtent empty_extent[] = {{0x2000'0000, 0}, {0x3000'0000, rounded}};
  const Xe2PhysExtent small_unit[] = {{0x2000'0000, rounded - 0x1000}, {0x3000'0000, 0x1000}};
  fb = good_fb(kModTile4BmgCcs);
  fb.memory = Xe2ScanoutMemory::Local;
  fb.buffer_bytes = rounded;
  fb.extents = ArrayView<const Xe2PhysExtent>(one);
  CHECK(check_scanout(bmg(), bt, fb) == Xe2ScanoutStatus::Ok);
  fb.extents = ArrayView<const Xe2PhysExtent>(split);
  CHECK(check_scanout(bmg(), bt, fb) == Xe2ScanoutStatus::Ok);
  fb.extents = ArrayView<const Xe2PhysExtent>(odd);
  CHECK(check_scanout(bmg(), bt, fb) == Xe2ScanoutStatus::BadPlacement);
  fb.extents = ArrayView<const Xe2PhysExtent>(short_);
  CHECK(check_scanout(bmg(), bt, fb) == Xe2ScanoutStatus::BadPlacement);
  fb.extents = ArrayView<const Xe2PhysExtent>(long_);
  CHECK(check_scanout(bmg(), bt, fb) == Xe2ScanoutStatus::BadPlacement);
  fb.extents = ArrayView<const Xe2PhysExtent>(empty_extent);
  CHECK(check_scanout(bmg(), bt, fb) == Xe2ScanoutStatus::BadPlacement);
  fb.extents = ArrayView<const Xe2PhysExtent>(small_unit);
  CHECK(check_scanout(bmg(), bt, fb) == Xe2ScanoutStatus::BadPlacement);
  fb.extents = {};
  CHECK(check_scanout(bmg(), bt, fb) == Xe2ScanoutStatus::BadPlacement);
  fb.extents = ArrayView<const Xe2PhysExtent>(one);
  fb.memory = Xe2ScanoutMemory::System;
  CHECK(check_scanout(bmg(), bt, fb) == Xe2ScanoutStatus::BadPlacement);
  fb.memory = Xe2ScanoutMemory::Stolen;
  CHECK(check_scanout(bmg(), bt, fb) == Xe2ScanoutStatus::BadPlacement);
  fb.memory = Xe2ScanoutMemory::Local;
  fb.buffer_bytes = size;                            // not a multiple of 64 KiB
  CHECK(check_scanout(bmg(), bt, fb) == Xe2ScanoutStatus::BadPlacement);
  // Uncompressed Battlemage framebuffers have no placement rule; integrated compressed ones take any memory.
  fb = good_fb(kModTile4);
  fb.memory = Xe2ScanoutMemory::System;
  CHECK(check_scanout(bmg(), bt, fb) == Xe2ScanoutStatus::Ok);
  fb = good_fb(kModTile4LnlCcs);
  fb.memory = Xe2ScanoutMemory::Stolen;
  CHECK(check_scanout(lnl(), lt, fb) == Xe2ScanoutStatus::Ok);

  // The render PAT index.
  fb = good_fb(kModTile4LnlCcs);
  fb.render_pat_index = 11;
  CHECK(check_scanout(lnl(), lt, fb) == Xe2ScanoutStatus::Ok);
  fb.render_pat_index = 9;
  CHECK(check_scanout(lnl(), lt, fb) == Xe2ScanoutStatus::Ok);
  fb.render_pat_index = 6;                          // uncompressed data under a compressed modifier
  CHECK(check_scanout(lnl(), lt, fb) == Xe2ScanoutStatus::BadPatIndex);
  fb.render_pat_index = 17;                         // reserved on 20.04
  CHECK(check_scanout(lnl(), lt, fb) == Xe2ScanoutStatus::BadPatIndex);
  fb.render_pat_index = 40;
  CHECK(check_scanout(lnl(), lt, fb) == Xe2ScanoutStatus::BadPatIndex);
  fb.modifier = kModTile4;
  fb.render_pat_index = 11;                         // compressed data under an uncompressed modifier
  CHECK(check_scanout(lnl(), lt, fb) == Xe2ScanoutStatus::BadPatIndex);
  fb.render_pat_index = 6;
  CHECK(check_scanout(lnl(), lt, fb) == Xe2ScanoutStatus::Ok);
  Xe2PatTable bmg_2001 = bt;                       // 20.01 has 28 entries
  CHECK(bmg_2001.count == 28);
  fb = good_fb(kModTile4);
  fb.render_pat_index = 28;
  CHECK(check_scanout(bmg(), bmg_2001, fb) == Xe2ScanoutStatus::BadPatIndex);
  CHECK(check_scanout(cri(), table_of(cri()), good_fb(kModLinear)) == Xe2ScanoutStatus::NoDisplay);

  // Every single-bit flip of the good Battlemage description is either accepted or refused with a status (never a crash).
  fb = good_fb(kModTile4BmgCcs);
  fb.memory = Xe2ScanoutMemory::Local;
  fb.buffer_bytes = rounded;
  fb.extents = ArrayView<const Xe2PhysExtent>(one);
  for (uint32_t bit = 0; bit < 64; ++bit) {
    Xe2ScanoutFb flipped = fb;
    flipped.ggtt_address ^= uint64_t(1) << bit;
    (void)check_scanout(bmg(), bt, flipped);
    flipped = fb;
    flipped.buffer_bytes ^= uint64_t(1) << bit;
    const Xe2ScanoutStatus s = check_scanout(bmg(), bt, flipped);
    CHECK(s != Xe2ScanoutStatus::Ok || flipped.buffer_bytes == fb.buffer_bytes);
    if (bit < 32) {
      flipped = fb;
      flipped.pitch ^= 1u << bit;
      (void)check_scanout(bmg(), bt, flipped);
      flipped = fb;
      flipped.height ^= 1u << bit;
      (void)check_scanout(bmg(), bt, flipped);
    }
  }
}

// --- the hand-over to the display unit

void test_plane_state() {
  const Xe2PatTable lt = table_of(lnl()), bt = table_of(bmg());
  const disp::DisplayInfo lnl_display = display_of(0x64A0, 20, 0);
  const disp::DisplayInfo bmg_display = display_of(0xE20B, 14, 1);
  CHECK(!lnl_display.discrete && bmg_display.discrete);

  disp::PlaneState state;
  state.aux_distance = 0x1234;   // stale values are cleared
  state.clear_color = 99;
  CHECK(scanout_plane_state(lnl(), lt, good_fb(kModTile4LnlCcs), &state) == Xe2ScanoutStatus::Ok);
  CHECK(state.modifier == disp::Modifier::Tile4LnlCcs && state.format == disp::PixelFormat::Xrgb8888);
  CHECK(state.fb_width == 1920 && state.fb_height == 1080 && state.pitch == 7680 && state.surface == 0x0100'0000);
  CHECK(state.src_x == 0 && state.src_y == 0 && state.src_w == 1920 && state.src_h == 1080);
  CHECK(state.aux_distance == 0 && state.clear_color == 0);
  // The display unit accepts it on plane 1 of pipe A and programs Tile4 with render decompression (PLANE_CTL bits 14:12 = 5 for
  // Tile4, bit 15 render decompression), with no aux distance.
  CHECK(disp::check_plane(lnl_display, disp::PchType::Lnl, 0, 0, state) == disp::PlaneStatus::Ok);
  disp::PlaneRegisters regs;
  CHECK(disp::plane_regs(lnl_display, disp::PchType::Lnl, 0, 0, state, 0xFF, false, &regs) == disp::PlaneStatus::Ok);
  CHECK((regs.ctl & (1u << 15)) != 0 && (regs.ctl & (7u << 10)) == (5u << 10) && !regs.write_cc);
  CHECK(regs.surf == 0x0100'0000u && regs.stride == 7680u / 128u);

  // A source rectangle set by the caller is kept.
  disp::PlaneState cropped;
  cropped.src_x = 16;
  cropped.src_y = 8;
  cropped.src_w = 640;
  cropped.src_h = 480;
  CHECK(scanout_plane_state(lnl(), lt, good_fb(kModTile4), &cropped) == Xe2ScanoutStatus::Ok);
  CHECK(cropped.src_x == 16 && cropped.src_w == 640 && cropped.modifier == disp::Modifier::Tile4);
  CHECK(disp::check_plane(lnl_display, disp::PchType::Lnl, 0, 0, cropped) == disp::PlaneStatus::Ok);

  // Battlemage.
  const uint64_t rounded = (7680ull * 1088 + kBmgCcsUnit - 1) / kBmgCcsUnit * kBmgCcsUnit;
  const Xe2PhysExtent one[] = {{0x2000'0000, rounded}};
  Xe2ScanoutFb fb = good_fb(kModTile4BmgCcs);
  fb.memory = Xe2ScanoutMemory::Local;
  fb.buffer_bytes = rounded;
  fb.extents = ArrayView<const Xe2PhysExtent>(one);
  disp::PlaneState bstate;
  CHECK(scanout_plane_state(bmg(), bt, fb, &bstate) == Xe2ScanoutStatus::Ok && bstate.modifier == disp::Modifier::Tile4BmgCcs);
  CHECK(disp::check_plane(bmg_display, disp::PchType::None, 0, 0, bstate) == disp::PlaneStatus::Ok);
  CHECK(disp::plane_regs(bmg_display, disp::PchType::None, 0, 0, bstate, 0xFF, false, &regs) == disp::PlaneStatus::Ok);
  CHECK((regs.ctl & (1u << 15)) != 0);

  // A refused framebuffer leaves the state alone.
  disp::PlaneState untouched;
  untouched.pitch = 77;
  fb.memory = Xe2ScanoutMemory::System;
  CHECK(scanout_plane_state(bmg(), bt, fb, &untouched) == Xe2ScanoutStatus::BadPlacement && untouched.pitch == 77);
  CHECK(scanout_plane_state(cri(), bt, good_fb(kModLinear), &untouched) == Xe2ScanoutStatus::NoDisplay && untouched.pitch == 77);

  // Where 12.1 and the display unit disagree (status file, request R12): the display unit refuses the 2:10:10:10 and FP16 formats
  // with modifiers 16 and 17, which 12.1 accepts, and does not allow asynchronous flips with them.
  Xe2ScanoutFb wide = good_fb(kModTile4LnlCcs);
  wide.format = disp::PixelFormat::Xrgb2101010;
  disp::PlaneState wstate;
  CHECK(scanout_plane_state(lnl(), lt, wide, &wstate) == Xe2ScanoutStatus::Ok);
  const disp::PlaneStatus display_view = disp::check_plane(lnl_display, disp::PchType::Lnl, 0, 0, wstate);
  CHECK(display_view == disp::PlaneStatus::Ok || display_view == disp::PlaneStatus::BadModifier);
  if (display_view != disp::PlaneStatus::Ok) printf("note: the display unit refuses XRGB2101010 with modifier 16 (request R12)\n");
  if (!disp::async_flip_allowed(lnl_display, disp::Modifier::Tile4LnlCcs))
    printf("note: the display unit allows no asynchronous flip with modifier 16 (request R12)\n");
  if (disp::surface_alignment(lnl_display, disp::Modifier::Tile4LnlCcs, false, false, false) < kCompressedSurfaceAlignment)
    printf("note: the display unit asks less than 16 KiB alignment for modifier 16 (request R12); check_scanout asks 16 KiB\n");
}

// --- 9.7 before a flip

struct NoCap final : IXe2FrequencyCap {
  bool cap_max(uint32_t) override { return true; }
  void restore_max() override {}
};

void test_flip_flush() {
  const Xe2PatTable bt = table_of(bmg());
  CHECK(scanout_needs_display_flush(bt, 6) && scanout_needs_display_flush(bt, 11) && scanout_needs_display_flush(bt, 15));
  CHECK(!scanout_needs_display_flush(bt, 2) && !scanout_needs_display_flush(bt, 9) && !scanout_needs_display_flush(bt, 3));
  CHECK(scanout_needs_display_flush(bt, kNoPatIndex) && scanout_needs_display_flush(bt, 28) && scanout_needs_display_flush(bt, 17));
  {
    // Battlemage 20.01: the L2 flush of 16023588340 stands in for the TD flush.
    FakeIntelXe2Device dev;
    FakeDriverTime time;
    IntelXe2Mmio mmio(dev.regs, false);
    dev.add_xe2_wells();
    dev.regs.define(0xB404).self_clearing(1u, 2);
    IntelXe2Forcewake fw(mmio, time, bmg(), media_ip_engines(1301));
    NoCap cap;
    IntelXe2Flush flush(mmio, fw, time, bmg(), &cap, 2850);
    CHECK(flush_before_flip(flush, bt, 2) == FlushStatus::Ok && dev.regs.writes_to(0xB404).empty());   // write-back: nothing
    CHECK(flush_before_flip(flush, bt, 11) == FlushStatus::Ok && dev.regs.writes_to(0xB404).size() == 1);
    CHECK(flush_before_flip(flush, bt, kNoPatIndex) == FlushStatus::Ok && dev.regs.writes_to(0xB404).size() == 2);
    dev.regs.define(0xB404).self_clearing(0);
    dev.regs.poke(0xB404, 1);
    CHECK(flush_before_flip(flush, bt, 6) == FlushStatus::Timeout);
  }
  {
    // A Battlemage with graphics 20.02: the TD flush itself (XE2_TDF_CTRL bit 0).
    const Xe2Identity bmg2 = identity_of(0xE20B, 2002, 1301);
    const Xe2PatTable t2 = table_of(bmg2);
    FakeIntelXe2Device dev;
    FakeDriverTime time;
    IntelXe2Mmio mmio(dev.regs, false);
    dev.add_xe2_wells();
    dev.regs.define(0xB418).self_clearing(1u, 2);
    IntelXe2Forcewake fw(mmio, time, bmg2, media_ip_engines(1301));
    IntelXe2Flush flush(mmio, fw, time, bmg2, nullptr, 2850);
    CHECK(flush.kind() == FlushKind::TransientDisplay);
    CHECK(flush_before_flip(flush, t2, 6) == FlushStatus::Ok);
    CHECK(dev.regs.writes_to(0xB418).size() == 1 && dev.regs.writes_to(0xB418).back() == 1u);
    CHECK(flush_before_flip(flush, t2, 1) == FlushStatus::Ok && dev.regs.writes_to(0xB418).size() == 1);
  }
  {
    // Lunar Lake: nothing to flush (9.7), whatever the index.
    FakeIntelXe2Device dev;
    FakeDriverTime time;
    IntelXe2Mmio mmio(dev.regs, false);
    dev.add_xe2_wells();
    IntelXe2Forcewake fw(mmio, time, lnl(), media_ip_engines(2000));
    IntelXe2Flush flush(mmio, fw, time, lnl());
    const uint64_t before = dev.regs.writes().size();
    CHECK(flush_before_flip(flush, table_of(lnl()), 6) == FlushStatus::Ok && dev.regs.writes().size() == before);
  }
}

// --- the console framebuffer

void test_console() {
  const uint64_t fb = 8u << 20;
  CHECK(console_framebuffer_placement(lnl(), fb, 64u << 20) == Xe2ConsolePlacement::SystemWriteCombined);   // 22019338487
  CHECK(console_framebuffer_placement(lnl(), fb, 0) == Xe2ConsolePlacement::SystemWriteCombined);
  CHECK(console_framebuffer_placement(ptl(), fb, 64u << 20) == Xe2ConsolePlacement::Stolen);
  CHECK(console_framebuffer_placement(ptl(), fb, fb) == Xe2ConsolePlacement::Stolen);
  CHECK(console_framebuffer_placement(ptl(), fb, fb - 1) == Xe2ConsolePlacement::SystemWriteCombined);
  CHECK(console_framebuffer_placement(bmg(), fb, 64u << 20) == Xe2ConsolePlacement::Stolen);
  CHECK(console_framebuffer_placement(bmg(), fb, 0) == Xe2ConsolePlacement::Local);
  CHECK(console_framebuffer_placement(ptl(), 0, 64u << 20) == Xe2ConsolePlacement::SystemWriteCombined);
  CHECK(console_framebuffer_placement(cri(), fb, 64u << 20) == Xe2ConsolePlacement::None);
  CHECK(console_framebuffer_placement(Xe2Identity{}, fb, 64u << 20) == Xe2ConsolePlacement::None);
}

// --- threads: the decision functions are pure; four threads at once agree with one.

void test_threads() {
  const Xe2PatTable lt = table_of(lnl());
  std::vector<std::thread> threads;
  for (int t = 0; t < 4; ++t) {
    threads.emplace_back([&lt, t] {
      for (int i = 0; i < 2000; ++i) {
        Xe2ScanoutFb fb = good_fb((i + t) % 2 ? kModTile4LnlCcs : kModTile4);
        fb.ggtt_address += uint64_t(i % 3) * 0x1000;
        const Xe2ScanoutStatus s = check_scanout(lnl(), lt, fb);
        const bool aligned = (fb.ggtt_address & ((fb.modifier == kModTile4LnlCcs ? kCompressedSurfaceAlignment : 4096u) - 1u)) == 0;
        CHECK((s == Xe2ScanoutStatus::Ok) == aligned);
      }
    });
  }
  for (std::thread& t : threads) t.join();
}

}  // namespace

int main() {
  test_modifiers();
  test_rules();
  test_plane_state();
  test_flip_flush();
  test_console();
  test_threads();
  if (g_failed) {
    printf("IntelXe2ScanoutTest: %d checks failed\n", g_failed);
    return 1;
  }
  printf("IntelXe2ScanoutTest: all checks passed\n");
  return 0;
}
