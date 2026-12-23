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
// Display units, modes and limits (Svga.md 12.1) and the legacy display unit (12.2) against the device model: the made-up timings worked out by hand,
// every layout refusal, the mode list; the legacy mode set with each pitch path (register, FIFO, none as on QEMU), with and without topology (the
// bounding box, nothing written without an active display, the topology registers per unit), 8-bit emulation, the DEPTH and colour-mask checks,
// FB_OFFSET honoured, VRAM bounds, UPDATE clipped and sent, nothing sent with TRACES.
#include <stdint.h>
#include <stdio.h>
#include <string>
#include <utility>
#include <vector>
#include "FakeVmwSvgaRig.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaLegacyDisplay.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaModes.hpp"

using namespace hardware::vmw_svga;
using namespace vmwsvgatest;
using hardware::MonitorMode;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

using Writes = std::vector<std::pair<uint32_t, uint32_t>>;

Writes filtered(const Writes& all, size_t from, std::vector<uint32_t> keep) {
  Writes out;
  for (size_t i = from; i < all.size(); ++i)
    for (uint32_t k : keep)
      if (all[i].first == k) out.push_back(all[i]);
  return out;
}

VmwSvgaScreen at(int32_t x, int32_t y, uint32_t w, uint32_t h) {
  VmwSvgaScreen s;
  s.active = true;
  s.x = x;
  s.y = y;
  s.width = w;
  s.height = h;
  return s;
}

void test_timings() {
  // 1024 x 768: totals 1174 x 918, 1077732 pixels, / 100 = 10777, * 6 = 64662 kHz; 64662 * 10^6 / 1077732 = 59998 mHz.
  const VmwSvgaTiming t = made_up_timing(1024, 768);
  CHECK(t.hsync_start == 1074 && t.hsync_end == 1124 && t.htotal == 1174);
  CHECK(t.vsync_start == 818 && t.vsync_end == 868 && t.vtotal == 918);
  CHECK(t.clock_khz == 64662);
  CHECK(t.refresh_millihz == 59998);
  // 1920 x 1080: 2070 x 1230 = 2546100, / 100 = 25461, * 6 = 152766 kHz; * 10^6 / 2546100 = 60000 mHz.
  const VmwSvgaTiming f = made_up_timing(1920, 1080);
  CHECK(f.clock_khz == 152766 && f.refresh_millihz == 60000);
  CHECK(made_up_timing(0, 768).clock_khz == 0 && made_up_timing(1024, 0).refresh_millihz == 0);
  CHECK(made_up_timing(UINT32_MAX, 10).htotal == 0);
}

VmwSvgaDeviceInfo info_for(DisplayBackend backend) {
  VmwSvgaDeviceInfo i;
  i.backend = backend;
  i.vram_bytes = 16u << 20;
  i.max_primary_bytes = 16u << 20;
  i.max_width = 4096;
  i.max_height = 4096;
  i.screen_target_max_width = 2048;
  i.screen_target_max_height = 2048;
  return i;
}

void test_limits() {
  VmwSvgaDeviceInfo legacy = info_for(DisplayBackend::LegacyUnit);
  CHECK(display_unit_count(legacy) == 1);
  legacy.capabilities = reg::kCapMultimon;
  CHECK(display_unit_count(legacy) == 8);
  CHECK(display_unit_count(info_for(DisplayBackend::ScreenObjects)) == 8);
  CHECK(display_unit_count(info_for(DisplayBackend::ScreenTargets)) == 8);
  // Connected below NUM_DISPLAYS; unit 0 also when it reads 0.
  CHECK(unit_connected(0, 2) && unit_connected(1, 2) && !unit_connected(2, 2));
  CHECK(unit_connected(0, 0) && !unit_connected(1, 0));

  VmwSvgaDisplayLimits l = display_limits(info_for(DisplayBackend::ScreenObjects));
  CHECK(l.max_width == 4096 && l.units == 8 && l.bounding_box_limited);
  VmwSvgaDeviceInfo st = info_for(DisplayBackend::ScreenTargets);
  CHECK(display_limits(st).max_width == 2048 && display_limits(st).bounding_box_limited);
  st.capabilities = reg::kCapNoBbRestriction;
  CHECK(!display_limits(st).bounding_box_limited);
  VmwSvgaDeviceInfo no_primary = info_for(DisplayBackend::LegacyUnit);
  no_primary.max_primary_bytes = 0;
  CHECK(display_limits(no_primary).max_primary_bytes == 16u << 20);   // VRAM without MAX_PRIMARY_MEM

  VmwSvgaScreen s[8] = {};
  CHECK(check_layout(l, ArrayView<const VmwSvgaScreen>(s, 8)) == LayoutStatus::Empty);
  s[0] = at(0, 0, 1024, 768);
  CHECK(check_layout(l, ArrayView<const VmwSvgaScreen>(s, 8)) == LayoutStatus::Ok);
  s[0] = at(0, 0, 0, 768);
  CHECK(check_layout(l, ArrayView<const VmwSvgaScreen>(s, 8)) == LayoutStatus::BadSize);
  s[0] = at(0, 0, 4097, 768);
  CHECK(check_layout(l, ArrayView<const VmwSvgaScreen>(s, 8)) == LayoutStatus::BadSize);
  s[0] = at(-1, 0, 640, 480);
  CHECK(check_layout(l, ArrayView<const VmwSvgaScreen>(s, 8)) == LayoutStatus::BadPosition);
  s[0] = at(int32_t(reg::kScreenRootLimit) - 640, 0, 640, 480);
  CHECK(check_layout(l, ArrayView<const VmwSvgaScreen>(s, 8)) == LayoutStatus::OverBoundingBox);   // edge at the limit is allowed; the box is not
  s[0] = at(int32_t(reg::kScreenRootLimit) - 639, 0, 640, 480);
  CHECK(check_layout(l, ArrayView<const VmwSvgaScreen>(s, 8)) == LayoutStatus::BadPosition);
  // Total pixels: 16 MiB / 4 = 4194304; two 2048 x 1024 screens fill it exactly, a third pixel row does not.
  s[0] = at(0, 0, 2048, 1024);
  s[1] = at(0, 1024, 2048, 1024);
  CHECK(check_layout(l, ArrayView<const VmwSvgaScreen>(s, 8)) == LayoutStatus::Ok);
  s[1] = at(0, 1024, 2048, 1025);
  CHECK(check_layout(l, ArrayView<const VmwSvgaScreen>(s, 8)) == LayoutStatus::OverPrimaryMemory);
  // Bounding box: two small screens far apart.
  s[0] = at(0, 0, 640, 480);
  s[1] = at(3000, 3000, 640, 480);
  CHECK(check_layout(l, ArrayView<const VmwSvgaScreen>(s, 8)) == LayoutStatus::OverBoundingBox);
  uint32_t bw = 0, bh = 0;
  bounding_box(ArrayView<const VmwSvgaScreen>(s, 8), &bw, &bh);
  CHECK(bw == 3640 && bh == 3480);
  // Screen targets with NO_BB_RESTRICTION: the box is not limited (sizes within 2048).
  VmwSvgaDisplayLimits free_box = display_limits(st);
  CHECK(check_layout(free_box, ArrayView<const VmwSvgaScreen>(s, 8)) == LayoutStatus::Ok);
  // A unit the device does not have.
  VmwSvgaDisplayLimits one = display_limits(info_for(DisplayBackend::LegacyUnit));
  VmwSvgaScreen two[2] = {at(0, 0, 640, 480), at(640, 0, 640, 480)};
  CHECK(check_layout(one, ArrayView<const VmwSvgaScreen>(two, 2)) == LayoutStatus::TooManyScreens);
  CHECK(single_mode_fits(one, 1024, 768) && !single_mode_fits(one, 4097, 100));

  // Modes: the preferred size first, then the table within the limits, no duplicates, refresh from the timing.
  MonitorMode modes[kMaxListedModes];
  VmwSvgaDisplayLimits small = l;
  small.max_width = 1280;
  small.max_height = 1024;
  const uint32_t n = list_modes(small, 1280, 800, modes, kMaxListedModes);
  CHECK(n > 4 && modes[0].width == 1280 && modes[0].height == 800 && modes[0].preferred);
  CHECK(modes[0].refresh_millihz == made_up_timing(1280, 800).refresh_millihz);
  uint32_t seen_1280_800 = 0;
  for (uint32_t i = 0; i < n; ++i) {
    CHECK(modes[i].width <= 1280 && modes[i].height <= 1024);
    CHECK(i == 0 || !modes[i].preferred);
    seen_1280_800 += modes[i].width == 1280 && modes[i].height == 800;
  }
  CHECK(seen_1280_800 == 1);
  CHECK(list_modes(small, 1280, 800, modes, 2) == 2);
  CHECK(list_modes(small, 5000, 5000, modes, kMaxListedModes) == n && !modes[0].preferred);   // an unusable preferred size is left out
  CHECK(list_modes(small, 1280, 800, nullptr, 4) == 0);
}

DeviceConfig legacy_config() {
  DeviceConfig c;
  c.capabilities = reg::kCapExtendedFifo | reg::kCapIrqmask | reg::kCapTraces | reg::kCapPitchlock;   // no screen objects, no GMRs
  return c;
}

void test_legacy_mode_set() {
  FifoRig rig(legacy_config());
  CHECK(rig.bring_up());
  CHECK(rig.info.backend == DisplayBackend::LegacyUnit);
  VmwSvgaLegacyDisplay legacy(rig.registers, &rig.fifo, &rig.sink, rig.info, 0);
  VmwSvgaScreen one[1] = {at(0, 0, 800, 600)};
  LegacyFramebuffer fb;
  size_t from = rig.device.register_writes.size();
  CHECK(legacy.set_mode(800, 600, 3328, ArrayView<const VmwSvgaScreen>(one, 1), &fb) == LegacyStatus::Ok);
  const Writes expected = {{reg::kRegPitchlock, 3328}, {reg::kRegWidth, 800}, {reg::kRegHeight, 600}};
  CHECK(filtered(rig.device.register_writes, from, {reg::kRegPitchlock, reg::kRegWidth, reg::kRegHeight, reg::kRegBitsPerPixel,
                                                    reg::kRegNumGuestDisplays, reg::kRegDisplayId}) == expected);
  CHECK(legacy.pitch_lock_used() == 1 && fb.written && fb.pitch == 3328 && fb.width == 800 && fb.height == 600 && fb.offset == 0 && fb.bgr);
  CHECK(rig.device.object_errors.empty());

  // No topology: the bounding box of the active displays is the mode, with the framebuffer's pitch.
  VmwSvgaScreen small[1] = {at(0, 0, 640, 480)};
  CHECK(legacy.set_mode(800, 600, 3328, ArrayView<const VmwSvgaScreen>(small, 1), &fb) == LegacyStatus::Ok);
  CHECK(fb.width == 640 && fb.height == 480 && rig.device.reg_value(reg::kRegWidth) == 640);
  // No active display: nothing written, the previous framebuffer reported.
  VmwSvgaScreen none[1] = {};
  from = rig.device.register_writes.size();
  CHECK(legacy.set_mode(800, 600, 3328, ArrayView<const VmwSvgaScreen>(none, 1), &fb) == LegacyStatus::Ok);
  CHECK(!fb.written && fb.width == 640 && rig.device.register_writes.size() == from);

  // Refusals before anything is written.
  from = rig.device.register_writes.size();
  CHECK(legacy.set_mode(800, 600, 3196, ArrayView<const VmwSvgaScreen>(one, 1), &fb) == LegacyStatus::BadLayout);   // pitch < width * 4
  VmwSvgaScreen outside[1] = {at(100, 0, 800, 600)};
  CHECK(legacy.set_mode(800, 600, 3200, ArrayView<const VmwSvgaScreen>(outside, 1), &fb) == LegacyStatus::BadLayout);
  VmwSvgaScreen negative[1] = {at(-1, 0, 100, 100)};
  CHECK(legacy.set_mode(800, 600, 3200, ArrayView<const VmwSvgaScreen>(negative, 1), &fb) == LegacyStatus::BadLayout);
  VmwSvgaScreen two[2] = {at(0, 0, 400, 600), at(400, 0, 400, 600)};
  CHECK(legacy.set_mode(800, 600, 3200, ArrayView<const VmwSvgaScreen>(two, 2), &fb) == LegacyStatus::BadLayout);   // one unit without MULTIMON
  CHECK(legacy.set_mode(4096, 1024, 16384, ArrayView<const VmwSvgaScreen>(one, 1), &fb) == LegacyStatus::OutsideVram);   // pitch * height = VRAM
  CHECK(legacy.set_mode(800, 600, 3200, ArrayView<const VmwSvgaScreen>(one, 1), nullptr) == LegacyStatus::BadLayout);
  CHECK(rig.device.register_writes.size() == from);

  // FB_OFFSET is where the device shows the framebuffer: honoured, and checked against VRAM.
  rig.device.reg_ref(reg::kRegFbOffset) = 1u << 20;
  CHECK(legacy.set_mode(800, 600, 3200, ArrayView<const VmwSvgaScreen>(one, 1), &fb) == LegacyStatus::Ok && fb.offset == 1u << 20);
  rig.device.reg_ref(reg::kRegFbOffset) = (16u << 20) - 4096;
  CHECK(legacy.set_mode(800, 600, 3200, ArrayView<const VmwSvgaScreen>(one, 1), &fb) == LegacyStatus::OutsideVram);
  rig.device.reg_ref(reg::kRegFbOffset) = 0;

  // DEPTH and BITS_PER_PIXEL must say 32 bpp; the masks x8r8g8b8 or x8b8g8r8.
  rig.device.reg_ref(reg::kRegDepth) = 16;
  CHECK(legacy.set_mode(800, 600, 3200, ArrayView<const VmwSvgaScreen>(one, 1), &fb) == LegacyStatus::DepthRefused);
  rig.device.reg_ref(reg::kRegDepth) = 24;
  rig.device.reg_ref(reg::kRegRedMask) = 0xFF;
  rig.device.reg_ref(reg::kRegBlueMask) = 0xFF0000;
  CHECK(legacy.set_mode(800, 600, 3200, ArrayView<const VmwSvgaScreen>(one, 1), &fb) == LegacyStatus::Ok && !fb.bgr);
  rig.device.reg_ref(reg::kRegRedMask) = 0x7C00;
  CHECK(legacy.set_mode(800, 600, 3200, ArrayView<const VmwSvgaScreen>(one, 1), &fb) == LegacyStatus::BadFormat);
  rig.device.reg_ref(reg::kRegRedMask) = 0xFF0000;
  rig.device.reg_ref(reg::kRegBlueMask) = 0xFF;
  CHECK(rig.device.object_errors.empty());
}

void test_legacy_pitch_paths_and_topology() {
  // FIFO pitch lock (no SVGA_CAP_PITCHLOCK, SVGA_FIFO_CAP_PITCHLOCK).
  {
    DeviceConfig c = legacy_config();
    c.capabilities &= ~reg::kCapPitchlock;
    FifoRig rig(c);
    CHECK(rig.bring_up());
    VmwSvgaLegacyDisplay legacy(rig.registers, &rig.fifo, &rig.sink, rig.info, 0);
    VmwSvgaScreen one[1] = {at(0, 0, 640, 480)};
    LegacyFramebuffer fb;
    const size_t from = rig.device.register_writes.size();
    CHECK(legacy.set_mode(640, 480, 4096, ArrayView<const VmwSvgaScreen>(one, 1), &fb) == LegacyStatus::Ok);
    CHECK(legacy.pitch_lock_used() == 2 && rig.device.fifo_word(reg::kFifoPitchlock) == 4096 && fb.pitch == 4096);
    CHECK(filtered(rig.device.register_writes, from, {reg::kRegPitchlock}).empty());
  }
  // No pitch lock at all (QEMU): the pitch is the device's BYTES_PER_LINE.
  {
    DeviceConfig c = legacy_config();
    c.capabilities &= ~reg::kCapPitchlock;
    c.fifo_capabilities &= ~reg::kFifoCapPitchlock;
    FifoRig rig(c);
    CHECK(rig.bring_up());
    VmwSvgaLegacyDisplay legacy(rig.registers, &rig.fifo, &rig.sink, rig.info, 0);
    VmwSvgaScreen one[1] = {at(0, 0, 640, 480)};
    LegacyFramebuffer fb;
    CHECK(legacy.set_mode(640, 480, 4096, ArrayView<const VmwSvgaScreen>(one, 1), &fb) == LegacyStatus::Ok);
    CHECK(legacy.pitch_lock_used() == 0 && fb.pitch == 2560);
  }
  // 8-bit emulation: BITS_PER_PIXEL = 32 is written.
  {
    DeviceConfig c = legacy_config();
    c.capabilities |= reg::kCap8bitEmulation;
    FifoRig rig(c);
    CHECK(rig.bring_up());
    VmwSvgaLegacyDisplay legacy(rig.registers, &rig.fifo, &rig.sink, rig.info, 0);
    VmwSvgaScreen one[1] = {at(0, 0, 640, 480)};
    LegacyFramebuffer fb;
    const size_t from = rig.device.register_writes.size();
    CHECK(legacy.set_mode(640, 480, 2560, ArrayView<const VmwSvgaScreen>(one, 1), &fb) == LegacyStatus::Ok);
    const Writes expected = {{reg::kRegWidth, 640}, {reg::kRegHeight, 480}, {reg::kRegBitsPerPixel, 32}};
    CHECK(filtered(rig.device.register_writes, from, {reg::kRegWidth, reg::kRegHeight, reg::kRegBitsPerPixel}) == expected);
    CHECK(rig.device.object_errors.empty());
  }
  // Topology with MULTIMON: the framebuffer size, then NUM_GUEST_DISPLAYS and each active unit's registers.
  {
    DeviceConfig c = legacy_config();
    c.capabilities |= reg::kCapDisplayTopology | reg::kCapMultimon;
    c.num_displays = 3;
    FifoRig rig(c);
    CHECK(rig.bring_up());
    VmwSvgaLegacyDisplay legacy(rig.registers, &rig.fifo, &rig.sink, rig.info, 0);
    VmwSvgaScreen three[3] = {at(0, 0, 800, 600), VmwSvgaScreen{}, at(800, 0, 640, 480)};
    LegacyFramebuffer fb;
    const size_t from = rig.device.register_writes.size();
    CHECK(legacy.set_mode(1440, 600, 5760, ArrayView<const VmwSvgaScreen>(three, 3), &fb) == LegacyStatus::Ok);
    const Writes expected = {{reg::kRegPitchlock, 5760},      {reg::kRegWidth, 1440},          {reg::kRegHeight, 600},
                             {reg::kRegNumGuestDisplays, 2}, {reg::kRegDisplayId, 0},         {reg::kRegDisplayIsPrimary, 1},
                             {reg::kRegDisplayPositionX, 0}, {reg::kRegDisplayPositionY, 0},  {reg::kRegDisplayWidth, 800},
                             {reg::kRegDisplayHeight, 600},  {reg::kRegDisplayId, 2},         {reg::kRegDisplayIsPrimary, 0},
                             {reg::kRegDisplayPositionX, 800}, {reg::kRegDisplayPositionY, 0}, {reg::kRegDisplayWidth, 640},
                             {reg::kRegDisplayHeight, 480}};
    CHECK(filtered(rig.device.register_writes, from,
                   {reg::kRegPitchlock, reg::kRegWidth, reg::kRegHeight, reg::kRegNumGuestDisplays, reg::kRegDisplayId, reg::kRegDisplayIsPrimary,
                    reg::kRegDisplayPositionX, reg::kRegDisplayPositionY, reg::kRegDisplayWidth, reg::kRegDisplayHeight}) == expected);
    CHECK(fb.width == 1440 && fb.height == 600);
    CHECK(rig.device.topology.size() == 2 && rig.device.topology[2].x == 800 && rig.device.topology[2].width == 640);
    // No active display with topology: the framebuffer and NUM_GUEST_DISPLAYS = 1 (something is shown).
    VmwSvgaScreen none[3] = {};
    const size_t from2 = rig.device.register_writes.size();
    CHECK(legacy.set_mode(1440, 600, 5760, ArrayView<const VmwSvgaScreen>(none, 3), &fb) == LegacyStatus::Ok && fb.written);
    const Writes count = filtered(rig.device.register_writes, from2, {reg::kRegNumGuestDisplays, reg::kRegDisplayId});
    CHECK(count == Writes({{reg::kRegNumGuestDisplays, 1}}));
    CHECK(rig.device.object_errors.empty());
  }
}

void test_legacy_update() {
  FifoRig rig(legacy_config());
  CHECK(rig.bring_up());
  VmwSvgaLegacyDisplay legacy(rig.registers, &rig.fifo, &rig.sink, rig.info, 0);
  VmwSvgaScreen one[1] = {at(0, 0, 800, 600)};
  LegacyFramebuffer fb;
  CHECK(legacy.set_mode(800, 600, 3200, ArrayView<const VmwSvgaScreen>(one, 1), &fb) == LegacyStatus::Ok);
  CHECK(legacy.update(10, 20, 30, 40) == LegacyStatus::Ok);
  CHECK(legacy.update(790, 590, 100, 100) == LegacyStatus::Ok);   // clipped
  CHECK(legacy.update(800, 0, 10, 10) == LegacyStatus::Ok);       // outside: nothing
  CHECK(legacy.update(0, 0, 0, 10) == LegacyStatus::Ok);
  const auto updates = executed_with(rig.device, cmd::kUpdate);
  CHECK(updates.size() == 2);
  CHECK(updates.size() == 2 && updates[0] == std::vector<uint32_t>({cmd::kUpdate, 10, 20, 30, 40}));
  CHECK(updates.size() == 2 && updates[1] == std::vector<uint32_t>({cmd::kUpdate, 790, 590, 10, 10}));
  // With TRACES nothing is sent; without a sink and without traces an update cannot be reported.
  VmwSvgaLegacyDisplay traced(rig.registers, &rig.fifo, nullptr, rig.info, 1);
  CHECK(traced.traces() && traced.update(0, 0, 10, 10) == LegacyStatus::Ok);
  VmwSvgaLegacyDisplay mute(rig.registers, &rig.fifo, nullptr, rig.info, 0);
  CHECK(mute.update(0, 0, 10, 10) == LegacyStatus::NoCommandPath);
  CHECK(executed_with(rig.device, cmd::kUpdate).size() == 2);
  // A locked-up FIFO: the update fails.
  rig.device.stalled = true;
  bool failed = false;
  for (int i = 0; i < 20000 && !failed; ++i) failed = legacy.update(0, 0, 8, 8) == LegacyStatus::SinkFailed;
  CHECK(failed);
  CHECK(std::string(legacy_status_name(LegacyStatus::SinkFailed)) != "?");
}

}  // namespace

int main() {
  test_timings();
  test_limits();
  test_legacy_mode_set();
  test_legacy_pitch_paths_and_topology();
  test_legacy_update();
  if (g_failed) {
    printf("VmwSvgaLegacyDisplayTest: %d failed\n", g_failed);
    return 1;
  }
  printf("VmwSvgaLegacyDisplayTest: all passed\n");
  return 0;
}
