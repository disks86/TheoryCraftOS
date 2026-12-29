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
// Screen objects (Svga.md 12.3) and screen targets (12.4) against the device model: the command encodings word by word; screens defined, redefined,
// deactivated and destroyed with the sync; the GMRFB formats and bounds; blits whose pixels arrive on the model's screen and come back by readback;
// BLIT_SURFACE_TO_SCREEN with clips; every refusal before anything is sent; screen targets over SCREENTARGET surfaces with the CPU upload path,
// blanking, the destroy order (target, sync, then surface), a command failing in the middle taken back, and memory running out.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <string>
#include <vector>
#include "FakeVmwSvgaRig.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaScreenObjects.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaScreenTargets.hpp"

using namespace hardware::vmw_svga;
using namespace vmwsvgatest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

std::vector<uint32_t> words_of(const VmwSvgaCommandWriter& w) {
  std::vector<uint32_t> out(w.size() / 4);
  memcpy(out.data(), w.written().data(), w.size());
  return out;
}

// Passes commands on to `inner` and fails the `fail_at`-th one (0 the next); -1 never.
struct FailingSink final : IVmwSvgaCommandSink {
  explicit FailingSink(IVmwSvgaCommandSink& s) : inner(s) {}
  bool submit_commands(ConstByteView commands) override {
    if (fail_at-- == 0) return false;
    return inner.submit_commands(commands);
  }
  IVmwSvgaCommandSink& inner;
  int fail_at = -1;
};

void test_encodings() {
  uint8_t buffer[2048];
  {
    VmwSvgaCommandWriter w(ByteView(buffer, sizeof(buffer)));
    ScreenObjectParams p;
    p.id = 3;
    p.x = -640;
    p.y = 10;
    p.width = 640;
    p.height = 480;
    p.backing_offset = 0x10000;
    p.backing_pitch = 2560;
    CHECK(write_define_screen(w, p, reg::kScreenHasRoot | reg::kScreenBlanking));
    const auto x = words_of(w);
    const std::vector<uint32_t> expected = {cmd::kDefineScreen, 44, 3, 0x11, 640, 480, uint32_t(-640), 10, reg::kGmrFramebuffer, 0x10000, 2560, 0};
    CHECK(x == expected);
    CHECK(check_stream(w.written(), true) == StreamError::None);
  }
  {
    VmwSvgaCommandWriter w(ByteView(buffer, sizeof(buffer)));
    CHECK(write_destroy_screen(w, 5));
    CHECK(write_define_gmrfb(w, 7, 0x2000, 4096, 32, 24));
    ScreenRect r{1, 2, 30, 40};
    CHECK(write_blit_gmrfb_to_screen(w, 100, 200, r, 2));
    CHECK(write_blit_screen_to_gmrfb(w, 5, 6, r, 1));
    const auto x = words_of(w);
    const std::vector<uint32_t> expected = {cmd::kDestroyScreen, 5,
                                            cmd::kDefineGmrfb, 7, 0x2000, 4096, 32 | 24 << 8,
                                            cmd::kBlitGmrfbToScreen, 100, 200, 1, 2, 30, 40, 2,
                                            cmd::kBlitScreenToGmrfb, 5, 6, 1, 2, 30, 40, 1};
    CHECK(x == expected);
    CHECK(check_stream(w.written(), true) == StreamError::None);
    CHECK(!write_define_gmrfb(w, 7, 0, 4096, 256, 24));
  }
  {
    VmwSvgaCommandWriter w(ByteView(buffer, sizeof(buffer)));
    ScreenRect clips[2] = {{0, 0, 10, 10}, {20, 20, 30, -1}};
    CHECK(write_blit_surface_to_screen(w, 9, ScreenRect{0, 0, 64, 64}, 1, ScreenRect{10, 10, 138, 138}, ArrayView<const ScreenRect>(clips, 2)));
    const auto x = words_of(w);
    CHECK(x.size() == 2 + 12 + 8 && x[0] == cmd::k3dBlitSurfaceToScreen && x[1] == 48 + 32);
    CHECK(x[2] == 9 && x[3] == 0 && x[4] == 0 && x[5] == 0 && x[8] == 64 && x[9] == 1 && x[10] == 10 && x[13] == 138);
    CHECK(x[14] == 0 && x[17] == 10 && x[18] == 20 && x[21] == uint32_t(-1));
    CHECK(check_stream(w.written(), true) == StreamError::None);
  }
  {
    VmwSvgaCommandWriter w(ByteView(buffer, sizeof(buffer)));
    CHECK(write_define_gb_screentarget(w, 0, 1024, 768, 0, 0, def::kStflagPrimary));
    CHECK(write_bind_gb_screentarget(w, 0, 17));
    CHECK(write_update_gb_screentarget(w, 0, 1, 2, 3, 4));
    CHECK(write_destroy_gb_screentarget(w, 0));
    const auto x = words_of(w);
    const std::vector<uint32_t> expected = {cmd::k3dDefineGbScreentarget, 28, 0, 1024, 768, 0, 0, 1, 0,
                                            cmd::k3dBindGbScreentarget, 16, 0, 17, 0, 0,
                                            cmd::k3dUpdateGbScreentarget, 20, 0, 1, 2, 3, 4,
                                            cmd::k3dDestroyGbScreentarget, 4, 0};
    CHECK(x == expected);
    CHECK(check_stream(w.written(), true) == StreamError::None);
  }
  // A writer too small writes nothing.
  uint8_t tiny[16];
  VmwSvgaCommandWriter w(ByteView(tiny, sizeof(tiny)));
  CHECK(!write_define_screen(w, ScreenObjectParams{}, 1) && w.size() == 0);
}

ScreenObjectParams screen(uint32_t id, int32_t x, int32_t y, uint32_t w, uint32_t h, uint32_t offset) {
  ScreenObjectParams p;
  p.id = id;
  p.x = x;
  p.y = y;
  p.width = w;
  p.height = h;
  p.backing_offset = offset;
  p.backing_pitch = w * 4;
  return p;
}

void test_screen_objects() {
  FifoRig rig{DeviceConfig{}};
  CHECK(rig.bring_up());
  CHECK(rig.info.backend == DisplayBackend::ScreenObjects);
  VmwSvgaScreenObjects so(rig.sink, rig.fences);
  CHECK(so.define(screen(0, 0, 0, 64, 32, 0)) == ScreenStatus::NotStarted);
  CHECK(so.start(rig.info) == ScreenStatus::Ok);

  // Two screens; their backing stores after a 1 MiB picture.
  CHECK(so.define(screen(0, 0, 0, 64, 32, 1u << 20)) == ScreenStatus::Ok);
  CHECK(so.define(screen(1, 64, 0, 32, 32, (1u << 20) + 4096 * 4)) == ScreenStatus::Ok);
  CHECK(rig.device.screens.size() == 2 && rig.device.screens[0].flags == (reg::kScreenHasRoot | reg::kScreenIsPrimary));
  CHECK(rig.device.screens[1].flags == reg::kScreenHasRoot && rig.device.screens[1].x == 64);
  CHECK(so.defined(1) && so.defined_count() == 2);

  // The GMRFB is the picture at VRAM 0; pixels written there and blitted show on the screens.
  const uint32_t pitch = 96 * 4;
  CHECK(so.blit_to_screen(0, 0, 0, ScreenRect{0, 0, 8, 8}) == ScreenStatus::NoGmrfb);
  CHECK(so.define_gmrfb(reg::kGmrFramebuffer, 0, uint64_t{pitch} * 32, pitch, 32, 24) == ScreenStatus::Ok);
  for (uint32_t y = 0; y < 32; ++y)
    for (uint32_t x = 0; x < 96; ++x) {
      const uint32_t v = 0xFF000000u | y << 8 | x;
      memcpy(rig.device.vram.data() + y * pitch + x * 4, &v, 4);
    }
  CHECK(so.blit_to_screen(0, 0, 0, ScreenRect{0, 0, 64, 32}) == ScreenStatus::Ok);
  CHECK(so.blit_to_screen(1, 64, 0, ScreenRect{0, 0, 32, 32}) == ScreenStatus::Ok);
  CHECK(rig.device.screens[0].image[5 * 64 + 7] == (0xFF000000u | 5 << 8 | 7));
  CHECK(rig.device.screens[1].image[3 * 32 + 2] == (0xFF000000u | 3 << 8 | 66));
  CHECK(rig.device.blits == 2);

  // Refused before anything is sent: a rectangle outside the screen or the GMRFB, an undefined screen.
  const size_t sent = rig.device.executed.size();
  CHECK(so.blit_to_screen(1, 64, 0, ScreenRect{0, 0, 33, 32}) == ScreenStatus::BadGeometry);
  CHECK(so.blit_to_screen(0, 40, 0, ScreenRect{0, 0, 64, 32}) == ScreenStatus::BadGeometry);   // 40 + 64 > 96 pixels per row
  CHECK(so.blit_to_screen(0, 0, 1, ScreenRect{0, 0, 64, 32}) == ScreenStatus::BadGeometry);    // one row past the GMRFB
  CHECK(so.blit_to_screen(0, 0, 0, ScreenRect{4, 4, 4, 8}) == ScreenStatus::BadGeometry);      // empty
  CHECK(so.blit_to_screen(0, 0, 0, ScreenRect{-1, 0, 4, 8}) == ScreenStatus::BadGeometry);
  CHECK(so.blit_to_screen(2, 0, 0, ScreenRect{0, 0, 4, 4}) == ScreenStatus::BadScreen);
  CHECK(so.blit_to_screen(8, 0, 0, ScreenRect{0, 0, 4, 4}) == ScreenStatus::BadScreen);
  CHECK(so.define_gmrfb(reg::kGmrFramebuffer, 0, 64, 64, 32, 16) == ScreenStatus::BadFormat);
  CHECK(so.define_gmrfb(reg::kGmrFramebuffer, (16u << 20) - 64, 128, 64, 32, 24) == ScreenStatus::BadBacking);
  CHECK(so.define_gmrfb(reg::kGmrNull, 0, 64, 64, 32, 24) == ScreenStatus::BadBacking);
  CHECK(so.define_gmrfb(reg::kGmrFramebuffer, 0, 64, 0, 32, 24) == ScreenStatus::BadBacking);
  CHECK(so.define(screen(8, 0, 0, 64, 32, 0)) == ScreenStatus::BadScreen);
  CHECK(so.define(screen(2, 0, 0, 0, 32, 0)) == ScreenStatus::BadGeometry);
  CHECK(so.define(screen(2, int32_t(reg::kScreenRootLimit) - 10, 0, 64, 32, 0)) == ScreenStatus::BadGeometry);
  CHECK(so.define(screen(2, 0, 0, 64, 32, 100)) == ScreenStatus::BadBacking);                  // not page-aligned
  ScreenObjectParams narrow = screen(2, 0, 0, 64, 32, 1u << 21);
  narrow.backing_pitch = 252;
  CHECK(so.define(narrow) == ScreenStatus::BadBacking);
  CHECK(so.define(screen(2, 0, 0, 64, 32, (16u << 20) - 4096)) == ScreenStatus::BadBacking);   // past VRAM
  ScreenObjectParams odd = screen(2, 0, 0, 64, 32, 1u << 21);
  odd.extra_flags = 0x20;
  CHECK(so.define(odd) == ScreenStatus::BadGeometry);
  CHECK(rig.device.executed.size() == sent);

  // Readback: the screen's image into the GMRFB, waited for.
  rig.device.screens[1].image[0] = 0x12345678;
  CHECK(so.read_screen(1, ScreenRect{0, 0, 2, 2}, 90, 30) == ScreenStatus::Ok);
  uint32_t back = 0;
  memcpy(&back, rig.device.vram.data() + 30 * pitch + 90 * 4, 4);
  CHECK(back == 0x12345678);
  CHECK(so.read_screen(1, ScreenRect{0, 0, 2, 3}, 90, 30) == ScreenStatus::BadGeometry);

  // Redefined (resized: the contents survive), deactivated (no backing), blanked.
  CHECK(so.define(screen(1, 64, 0, 48, 32, (1u << 20) + 4096 * 4)) == ScreenStatus::Ok);
  CHECK(rig.device.screens[1].width == 48 && rig.device.screens[1].image[0] == 0x12345678);
  ScreenObjectParams off = screen(1, 64, 0, 48, 32, 12345);
  off.extra_flags = reg::kScreenDeactivate;
  CHECK(so.define(off) == ScreenStatus::Ok);
  CHECK(rig.device.screens[1].flags == (reg::kScreenHasRoot | reg::kScreenDeactivate) && rig.device.screens[1].backing_offset == 0);
  ScreenObjectParams blank = screen(1, 64, 0, 48, 32, (1u << 20) + 4096 * 4);
  blank.extra_flags = reg::kScreenBlanking;
  CHECK(so.define(blank) == ScreenStatus::Ok);

  // BLIT_SURFACE_TO_SCREEN: the rectangles checked, the command as encoded.
  ScreenRect clip{0, 0, 16, 16};
  CHECK(so.blit_surface(4, 64, 64, ScreenRect{0, 0, 64, 64}, 0, ScreenRect{0, 0, 64, 32}, ArrayView<const ScreenRect>(&clip, 1)) == ScreenStatus::Ok);
  CHECK(executed_with(rig.device, cmd::k3dBlitSurfaceToScreen).size() == 1);
  // The model also executes the blit; sid 4 names no surface here (only the encoding is under test), so it reports exactly that.
  CHECK(rig.device.object_errors.size() == 1 && rig.device.object_errors[0] == "BLIT_SURFACE_TO_SCREEN: no 32-bit surface");
  rig.device.object_errors.clear();
  CHECK(so.blit_surface(4, 64, 64, ScreenRect{0, 0, 65, 64}, 0, ScreenRect{0, 0, 64, 32}, {}) == ScreenStatus::BadGeometry);
  ScreenRect bad_clip{5, 5, 5, 6};
  CHECK(so.blit_surface(4, 64, 64, ScreenRect{0, 0, 64, 64}, 0, ScreenRect{0, 0, 64, 32}, ArrayView<const ScreenRect>(&bad_clip, 1)) ==
        ScreenStatus::BadGeometry);

  // Destroy with the sync: the fence behind it has passed when destroy() returns.
  const uint64_t fences_before = rig.fences.last_sequence();
  CHECK(so.destroy(1) == ScreenStatus::Ok);
  CHECK(rig.device.screens.count(1) == 0 && rig.fences.last_sequence() == fences_before + 1 && rig.fences.outstanding() == 0);
  CHECK(so.destroy(1) == ScreenStatus::BadScreen);
  CHECK(so.destroy(0) == ScreenStatus::Ok && rig.device.screens.empty() && so.defined_count() == 0);
  CHECK(rig.device.object_errors.empty());

  // A device that stops: the destroy is sent, the sync times out.
  CHECK(so.define(screen(0, 0, 0, 64, 32, 1u << 20)) == ScreenStatus::Ok);
  rig.device.stalled = true;
  CHECK(so.destroy(0) != ScreenStatus::Ok);
  rig.device.stalled = false;
  CHECK(!so.defined(0));
  so.forget_all();
  CHECK(so.defined_count() == 0);
  CHECK(std::string(screen_status_name(ScreenStatus::SyncFailed)) != "?");

  // Not started without SVGA_CAP_SCREEN_OBJECT_2.
  DeviceConfig plain;
  plain.capabilities &= ~reg::kCapScreenObject2;
  FifoRig rig2(plain);
  CHECK(rig2.bring_up());
  VmwSvgaScreenObjects so2(rig2.sink, rig2.fences);
  CHECK(so2.start(rig2.info) == ScreenStatus::NotStarted);
}

void test_screen_objects_through_gmr() {
  // A GMRFB in a GMR (guest memory): the device reads the pixels from the GMR's pages.
  FifoRig rig{DeviceConfig{}};
  CHECK(rig.bring_up());
  rig.device.arena = &rig.arena;
  VmwSvgaScreenObjects so(rig.sink, rig.fences);
  CHECK(so.start(rig.info) == ScreenStatus::Ok);
  void* page = rig.arena.allocate_device(4096, 4096);
  CHECK(page != nullptr);
  const uint64_t ppn = reinterpret_cast<uint64_t>(page) >> 12;
  rig.device.gmrs[3] = {ppn};
  const uint32_t pixel = 0xFFABCDEF;
  memcpy(static_cast<uint8_t*>(page) + 16 * 64 + 8, &pixel, 4);   // (2, 16) at pitch 64
  CHECK(so.define(screen(0, 0, 0, 16, 16, 0)) == ScreenStatus::Ok);
  CHECK(so.define_gmrfb(3, 0, 4096, 64, 32, 24) == ScreenStatus::Ok);
  CHECK(so.blit_to_screen(0, 2, 16, ScreenRect{0, 0, 1, 1}) == ScreenStatus::Ok);
  CHECK(rig.device.screens[0].image[0] == pixel);
  CHECK(rig.device.object_errors.empty());
  rig.device.gmrs.clear();
  rig.arena.deallocate(page);
}

struct TargetRig : CbRig {
  explicit TargetRig(const DeviceConfig& c = svga3_gb_config()) : CbRig(c), mobs(arena, cbs, fences), surfaces(arena, cbs, fences, mobs),
                                                                    failing(cbs), targets(failing, fences, surfaces) {}
  ~TargetRig() {
    surfaces.forget_all();
    mobs.release_all();
  }
  bool up() {
    return bring_up() && mobs.start(info) == MobLifeStatus::Ok && mobs.setup_otables() == MobLifeStatus::Ok &&
           surfaces.start(info) == SurfaceOpStatus::Ok && targets.start(info) == TargetStatus::Ok;
  }
  VmwSvgaMobs mobs;
  VmwSvgaGbSurfaces surfaces;
  FailingSink failing;
  VmwSvgaScreenTargets targets;
};

void test_screen_targets() {
  TargetRig rig;
  CHECK(rig.up());
  CHECK(rig.info.backend == DisplayBackend::ScreenTargets);
  CHECK(rig.targets.format() == def::kB8g8r8x8Unorm);   // an SM 4 device

  CHECK(rig.targets.create(0, 0, 0, 64, 48) == TargetStatus::Ok);
  CHECK(rig.targets.create(1, 64, 0, 32, 48) == TargetStatus::Ok);
  CHECK(rig.device.targets.size() == 2 && rig.device.targets[0].flags == def::kStflagPrimary && rig.device.targets[1].flags == 0);
  CHECK(rig.device.targets[1].x == 64 && rig.device.targets[1].sid == rig.targets.surface_id(1));
  const uint32_t sid0 = rig.targets.surface_id(0);
  CHECK(rig.device.gb_surfaces.count(sid0) && (rig.device.gb_surfaces[sid0].flags & def::kSurfaceScreentarget) &&
        rig.device.gb_surfaces[sid0].format == def::kB8g8r8x8Unorm);
  CHECK(rig.targets.pitch(0) == 256 && rig.targets.pixels(0).size() == 256u * 48);

  // The CPU draws into the surface; present() uploads and updates the rectangle.
  ByteView px = rig.targets.pixels(0);
  for (uint32_t y = 0; y < 48; ++y)
    for (uint32_t x = 0; x < 64; ++x) {
      const uint32_t v = y << 16 | x;
      memcpy(px.data() + y * 256 + x * 4, &v, 4);
    }
  CHECK(rig.targets.present(0, 8, 4, 16, 8) == TargetStatus::Ok);
  const auto& image = rig.device.targets[0].image;
  CHECK(image[4 * 64 + 8] == (4u << 16 | 8) && image[11 * 64 + 23] == (11u << 16 | 23));
  CHECK(image[3 * 64 + 8] == 0 && image[4 * 64 + 24] == 0);   // outside the rectangle: not updated
  CHECK(executed_with(rig.device, cmd::k3dUpdateGbImage).size() == 1);
  CHECK(rig.targets.present(0, 60, 0, 5, 1) == TargetStatus::BadGeometry);
  CHECK(rig.targets.present(0, 0, 0, 0, 1) == TargetStatus::BadGeometry);
  CHECK(rig.targets.present(5, 0, 0, 1, 1) == TargetStatus::BadTarget);

  // Blank and unblank.
  CHECK(rig.targets.blank(0) == TargetStatus::Ok && rig.device.targets[0].sid == def::kInvalidId && rig.device.targets[0].image[4 * 64 + 8] == 0);
  CHECK(rig.targets.unblank(0) == TargetStatus::Ok && rig.device.targets[0].sid == sid0);

  // Refusals.
  CHECK(rig.targets.create(0, 0, 0, 64, 48) == TargetStatus::BadTarget);
  CHECK(rig.targets.create(8, 0, 0, 64, 48) == TargetStatus::BadTarget);
  CHECK(rig.targets.create(2, 0, 0, 8193, 48) == TargetStatus::BadGeometry);
  CHECK(rig.targets.create(2, -1, 0, 64, 48) == TargetStatus::BadGeometry);
  CHECK(rig.targets.create(2, int32_t(reg::kScreenRootLimit), 0, 64, 48) == TargetStatus::BadGeometry);
  CHECK(rig.targets.create(2, 0, 0, 0, 48) == TargetStatus::BadGeometry);

  // Destroy: the target, the sync, then the surface (the model reports a surface destroyed under a bound target).
  CHECK(rig.targets.destroy(1) == TargetStatus::Ok);
  CHECK(rig.device.targets.count(1) == 0 && rig.surfaces.live() == 1);
  CHECK(rig.targets.destroy(1) == TargetStatus::BadTarget);
  CHECK(rig.targets.destroy(0) == TargetStatus::Ok && rig.device.targets.empty() && rig.surfaces.live() == 0);
  CHECK(rig.targets.defined_count() == 0 && rig.targets.pixels(0).empty() && rig.targets.pitch(0) == 0);
  (void)rig.mobs.reclaim();
  CHECK(rig.device.object_errors.empty());

  // A command failing in the middle of create(): the bind fails, the target is destroyed and the surface goes.
  rig.failing.fail_at = 1;
  CHECK(rig.targets.create(2, 0, 0, 32, 32) == TargetStatus::SinkFailed);
  CHECK(rig.device.targets.empty() && rig.surfaces.live() == 0 && rig.targets.defined_count() == 0);
  rig.failing.fail_at = 0;
  CHECK(rig.targets.create(2, 0, 0, 32, 32) == TargetStatus::SinkFailed);   // the define itself
  CHECK(rig.device.targets.empty() && rig.surfaces.live() == 0);
  // The surface's backing cannot be had.
  rig.arena.fail_after(0, true);
  CHECK(rig.targets.create(2, 0, 0, 32, 32) == TargetStatus::SurfaceFailed && rig.targets.surface_status() == SurfaceOpStatus::NoMemory);
  rig.arena.clear_failures();
  CHECK(rig.device.targets.empty() && rig.surfaces.live() == 0);
  // The destroy command cannot be sent: the target stays (and can be destroyed later).
  CHECK(rig.targets.create(2, 0, 0, 32, 32) == TargetStatus::Ok);
  rig.failing.fail_at = 0;
  CHECK(rig.targets.destroy(2) == TargetStatus::SinkFailed && rig.targets.defined(2));
  CHECK(rig.targets.destroy(2) == TargetStatus::Ok);
  (void)rig.mobs.reclaim();
  CHECK(rig.device.object_errors.empty());
  CHECK(std::string(target_status_name(TargetStatus::SurfaceFailed)) != "?");

  // Without guest-backed objects: not started. A device without a shader model takes X8R8G8B8.
  TargetRig cold;
  CHECK(cold.bring_up() && cold.mobs.start(cold.info) == MobLifeStatus::Ok);
  VmwSvgaDeviceInfo no_mobs = cold.info;
  no_mobs.mobs_usable = false;
  CHECK(cold.targets.start(no_mobs) == TargetStatus::NotStarted);
  VmwSvgaDeviceInfo sm0 = cold.info;
  sm0.shader_model = ShaderModel::None;
  CHECK(cold.targets.start(sm0) == TargetStatus::Ok && cold.targets.format() == def::kX8r8g8b8);
}

}  // namespace

int main() {
  test_encodings();
  test_screen_objects();
  test_screen_objects_through_gmr();
  test_screen_targets();
  if (g_failed) {
    printf("VmwSvgaScreensTest: %d failed\n", g_failed);
    return 1;
  }
  printf("VmwSvgaScreensTest: all passed\n");
  return 0;
}
