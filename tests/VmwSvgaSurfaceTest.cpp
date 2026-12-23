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

// Surfaces (Svga.md 9.5, 11.1) against the device model: the guest-backed define variant and every refusal, the command encodings, a surface's life
// (define, backing MOB, bind, upload, readback, invalidate, unbind with and without its contents, rebind, destroy in the order that keeps the MOB alive
// while bound), image and box checks, failures at each step undone; host-backed surfaces (SURFACE_DEFINE / _V2 with its size list, cube maps,
// SURFACE_DMA both ways through a GMR, sub-boxes, flag checks, destroy); several threads at once.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <thread>
#include <vector>
#include "FakeVmwSvgaRig.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaGmr.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaSurfaces.hpp"

using namespace hardware::vmw_svga;
using namespace vmwsvgatest;
using hardware::driver::FenceStatus;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kArgb = 2;   // SVGA3D_A8R8G8B8

GbSurfaceParams params(uint32_t w, uint32_t h, uint32_t mips = 1, uint32_t array = 0, uint64_t flags = 0) {
  GbSurfaceParams p;
  p.desc.format = kArgb;
  p.desc.width = w;
  p.desc.height = h;
  p.desc.mip_levels = mips;
  p.desc.array_size = array;
  p.desc.flags = flags;
  return p;
}

void test_variant_choice() {
  GbSurfaceVariant v;
  CHECK(choose_gb_surface_variant(ShaderModel::None, params(4, 4), v) == SurfaceOpStatus::Ok && v == GbSurfaceVariant::V1);
  CHECK(choose_gb_surface_variant(ShaderModel::Sm50, params(4, 4), v) == SurfaceOpStatus::Ok && v == GbSurfaceVariant::V1);
  CHECK(choose_gb_surface_variant(ShaderModel::None, params(4, 4, 1, 1), v) == SurfaceOpStatus::Unsupported);
  CHECK(choose_gb_surface_variant(ShaderModel::Sm40, params(4, 4, 1, 1), v) == SurfaceOpStatus::Ok && v == GbSurfaceVariant::V2);
  CHECK(choose_gb_surface_variant(ShaderModel::Sm41, params(4, 4, 1, 1), v) == SurfaceOpStatus::Ok && v == GbSurfaceVariant::V3);
  CHECK(choose_gb_surface_variant(ShaderModel::Sm50, params(4, 4, 1, 1), v) == SurfaceOpStatus::Ok && v == GbSurfaceVariant::V4);
  // Array limits: 512, 2048 with SM 5.
  CHECK(choose_gb_surface_variant(ShaderModel::Sm41, params(4, 4, 1, 512), v) == SurfaceOpStatus::Ok);
  CHECK(choose_gb_surface_variant(ShaderModel::Sm41, params(4, 4, 1, 513), v) == SurfaceOpStatus::TooLarge);
  CHECK(choose_gb_surface_variant(ShaderModel::Sm50, params(4, 4, 1, 2048), v) == SurfaceOpStatus::Ok);
  CHECK(choose_gb_surface_variant(ShaderModel::Sm50, params(4, 4, 1, 2049), v) == SurfaceOpStatus::TooLarge);
  // SM 4.1 features: upper flags, multisampling, a pattern, a quality level.
  GbSurfaceParams ms = params(4, 4, 1, 1);
  ms.desc.multisample_count = 4;
  CHECK(choose_gb_surface_variant(ShaderModel::Sm40, ms, v) == SurfaceOpStatus::Unsupported);
  CHECK(choose_gb_surface_variant(ShaderModel::Sm41, ms, v) == SurfaceOpStatus::Ok && v == GbSurfaceVariant::V3);
  GbSurfaceParams upper = params(4, 4, 1, 1, def::kSurfaceBindUaview);
  CHECK(choose_gb_surface_variant(ShaderModel::Sm40, upper, v) == SurfaceOpStatus::Unsupported);
  GbSurfaceParams pattern = params(4, 4, 1, 1);
  pattern.multisample_pattern = def::kMsPatternStandard;
  CHECK(choose_gb_surface_variant(ShaderModel::Sm40, pattern, v) == SurfaceOpStatus::Unsupported);
  GbSurfaceParams quality = params(4, 4, 1, 1);
  quality.quality_level = 1;
  CHECK(choose_gb_surface_variant(ShaderModel::Sm40, quality, v) == SurfaceOpStatus::Unsupported);
  GbSurfaceParams stride = params(4, 4, 1, 1);
  stride.buffer_byte_stride = 16;
  CHECK(choose_gb_surface_variant(ShaderModel::Sm41, stride, v) == SurfaceOpStatus::Unsupported);
  CHECK(choose_gb_surface_variant(ShaderModel::Sm50, stride, v) == SurfaceOpStatus::Ok && v == GbSurfaceVariant::V4);
  // V3/V4 features with arraySize 0 are refused (V1 cannot carry them).
  GbSurfaceParams flat_ms = params(4, 4);
  flat_ms.desc.multisample_count = 4;
  CHECK(choose_gb_surface_variant(ShaderModel::Sm50, flat_ms, v) == SurfaceOpStatus::BadFlags);
  // Bits from 41 up; SCREENTARGET with a disallowed flag.
  CHECK(choose_gb_surface_variant(ShaderModel::Sm50, params(4, 4, 1, 1, uint64_t{1} << 41), v) == SurfaceOpStatus::BadFlags);
  CHECK(choose_gb_surface_variant(ShaderModel::Sm50, params(4, 4, 1, 0, def::kSurfaceScreentarget), v) == SurfaceOpStatus::Ok);
  CHECK(choose_gb_surface_variant(ShaderModel::Sm50, params(4, 4, 1, 0, def::kSurfaceScreentarget | def::kSurfaceCubemap), v) == SurfaceOpStatus::BadFlags);
  CHECK(choose_gb_surface_variant(ShaderModel::Sm50, params(4, 4, 1, 1, def::kSurfaceScreentarget | def::kSurfaceMultisample), v) ==
        SurfaceOpStatus::BadFlags);
}

std::vector<uint32_t> words_of(const VmwSvgaCommandWriter& w) {
  std::vector<uint32_t> out(w.size() / 4);
  memcpy(out.data(), w.written().data(), w.size());
  return out;
}

void test_encodings() {
  uint8_t buffer[256];
  GbSurfaceParams p = params(640, 480, 3, 6, def::kSurfaceCubemap | def::kSurfaceBindShaderResource);
  p.desc.flags |= def::kSurfaceBindUaview;
  p.desc.multisample_count = 2;
  p.multisample_pattern = 1;
  p.quality_level = 2;
  p.autogen_filter = 3;
  p.buffer_byte_stride = 16;
  {
    VmwSvgaCommandWriter w(ByteView(buffer, sizeof(buffer)));
    CHECK(write_define_gb_surface(w, GbSurfaceVariant::V4, 9, p));
    const auto x = words_of(w);
    CHECK(x.size() == 2 + 14 && x[0] == cmd::k3dDefineGbSurfaceV4 && x[1] == 56);
    CHECK(x[2] == 9 && x[3] == static_cast<uint32_t>(p.desc.flags) && x[4] == 2 && x[5] == kArgb && x[6] == 3 && x[7] == 2 && x[8] == 1 && x[9] == 2);
    CHECK(x[10] == 3 && x[11] == 640 && x[12] == 480 && x[13] == 1 && x[14] == 6 && x[15] == 16);
    CHECK(check_stream(w.written(), true) == StreamError::None);
  }
  {
    VmwSvgaCommandWriter w(ByteView(buffer, sizeof(buffer)));
    CHECK(write_define_gb_surface(w, GbSurfaceVariant::V3, 9, p));
    CHECK(words_of(w).size() == 2 + 13 && words_of(w)[0] == cmd::k3dDefineGbSurfaceV3 && words_of(w)[1] == 52);
  }
  {
    VmwSvgaCommandWriter w(ByteView(buffer, sizeof(buffer)));
    CHECK(!write_define_gb_surface(w, GbSurfaceVariant::V2, 9, p));   // (64-bit flags do not fit V2)
    GbSurfaceParams q = params(8, 4, 1, 3);
    CHECK(write_define_gb_surface(w, GbSurfaceVariant::V2, 1, q));
    const auto x = words_of(w);
    CHECK(x[0] == cmd::k3dDefineGbSurfaceV2 && x[1] == 44 && x[11] == 3 && x[12] == 0);
    CHECK(write_define_gb_surface(w, GbSurfaceVariant::V1, 2, params(8, 4)));
    CHECK(words_of(w)[13] == cmd::k3dDefineGbSurface && words_of(w)[14] == 36);
  }
  {
    VmwSvgaCommandWriter w(ByteView(buffer, sizeof(buffer)));
    SurfaceBox box{1, 2, 0, 3, 4, 1};
    CHECK(write_bind_gb_surface(w, 5, def::kInvalidId) && write_update_gb_image(w, 5, 1, 2, box) &&
          write_readback_gb_image_partial(w, 5, 1, 2, box, true) && write_gb_image_command(w, cmd::k3dInvalidateGbImage, 5, 0, 0));
    CHECK(!write_gb_surface_command(w, cmd::k3dBindGbSurface, 5) && !write_gb_image_command(w, cmd::k3dUpdateGbImage, 5, 0, 0));
    const auto x = words_of(w);
    CHECK(x[0] == cmd::k3dBindGbSurface && x[3] == def::kInvalidId);
    CHECK(x[4] == cmd::k3dUpdateGbImage && x[5] == 36 && x[8] == 2 && x[9] == 1 && x[13] == 4);
    CHECK(x[15] == cmd::k3dReadbackGbImagePartial && x[16] == 40 && x[26] == 1);
    CHECK(check_stream(w.written(), true) == StreamError::None);
  }
  {
    // Host-backed: a cube map of 2 mips has twelve sizes; _V2 with a sample count.
    VmwSvgaCommandWriter w(ByteView(buffer, sizeof(buffer)));
    HostSurfaceParams h;
    h.format = kArgb;
    h.flags = def::kSurfaceCubemap;
    h.width = h.height = 8;
    h.mip_levels = 4;
    CHECK(!write_define_host_surface(w, 1, h));   // (24 sizes do not fit 256 bytes: nothing written)
    CHECK(w.size() == 0);
  }
  std::vector<uint8_t> big(4096);
  {
    VmwSvgaCommandWriter w(ByteView(big.data(), big.size()));
    HostSurfaceParams h;
    h.format = kArgb;
    h.flags = def::kSurfaceCubemap;
    h.width = h.height = 8;
    h.mip_levels = 2;
    CHECK(write_define_host_surface(w, 1, h));
    auto x = words_of(w);
    CHECK(x[0] == cmd::k3dSurfaceDefine && x[1] == 36 + 12 * 12 && x[5] == 2 && x[10] == 2);
    CHECK(x[11] == 8 && x[14] == 4 && x[15] == 4 && x[16] == 1);
    h.multisample_count = 4;
    h.flags = 0;
    CHECK(write_define_host_surface(w, 2, h));
    x = words_of(w);
    const size_t at = 2 + 9 + 36;
    CHECK(x[at] == cmd::k3dSurfaceDefineV2 && x[at + 1] == 44 + 2 * 12 && x[at + 6] == 0 && x[at + 11] == 4);
    h.mip_levels = 0;
    CHECK(!write_define_host_surface(w, 3, h));
    DmaBox box;
    box.w = box.h = box.d = 1;
    CHECK(!write_surface_dma(w, GuestImage{}, 1, 0, 0, 3, ArrayView<const DmaBox>(&box, 1), kSurfaceDmaUnlimited, 0));   // transfer
    CHECK(!write_surface_dma(w, GuestImage{}, 1, 0, 0, def::kWriteHostVram, ArrayView<const DmaBox>(&box, 1), kSurfaceDmaUnlimited, 4));
    CHECK(!write_surface_dma(w, GuestImage{}, 1, 0, 0, def::kWriteHostVram, {}, kSurfaceDmaUnlimited, 0));
    CHECK(check_stream(w.written(), true) == StreamError::None);
  }
}

struct SurfaceRig : CbRig {
  explicit SurfaceRig(const DeviceConfig& c = svga3_gb_config()) : CbRig(c), mobs(arena, cbs, fences), surfaces(arena, cbs, fences, mobs) {}
  ~SurfaceRig() {
    surfaces.forget_all();
    mobs.release_all();
  }
  bool up() {
    return bring_up() && mobs.start(info) == MobLifeStatus::Ok && mobs.setup_otables() == MobLifeStatus::Ok &&
           surfaces.start(info) == SurfaceOpStatus::Ok;
  }
  VmwSvgaMobs mobs;
  VmwSvgaGbSurfaces surfaces;
};

void fill(ByteView view, uint8_t seed) {
  for (uint64_t i = 0; i < view.size(); ++i) view[i] = static_cast<uint8_t>(seed + i * 7);
}
bool filled(ByteView view, uint8_t seed) {
  for (uint64_t i = 0; i < view.size(); ++i)
    if (view[i] != static_cast<uint8_t>(seed + i * 7)) return false;
  return true;
}
bool all(ByteView view, uint8_t value) {
  for (uint8_t b : view)
    if (b != value) return false;
  return true;
}

void test_gb_life() {
  SurfaceRig rig;
  CHECK(rig.up());
  VmwSvgaGbSurface* s = nullptr;
  CHECK(rig.surfaces.create(params(64, 32, 2), &s) == SurfaceOpStatus::Ok && s != nullptr);
  CHECK(s->variant == GbSurfaceVariant::V1 && s->backing_bytes == 64 * 32 * 4 + 32 * 16 * 4 && s->bound);
  CHECK(rig.device.gb_surfaces.count(s->sid) && rig.device.gb_surfaces[s->sid].mob == s->backing->id);
  CHECK(rig.device.gb_surfaces[s->sid].command == cmd::k3dDefineGbSurface && rig.device.gb_surfaces[s->sid].mips == 2);
  // Upload, clear, read back.
  fill(s->view(), 1);
  CHECK(rig.surfaces.upload(s) == SurfaceOpStatus::Ok);
  CHECK(rig.device.gb_surfaces[s->sid].host.size() >= s->backing_bytes);
  s->view().fill(0);
  CHECK(rig.surfaces.readback(s) == SurfaceOpStatus::Ok && filled(s->view(), 1));
  // One image.
  fill(s->view(), 2);
  CHECK(rig.surfaces.upload_image(s, 0, 1, SurfaceBox{0, 0, 0, 32, 16, 1}) == SurfaceOpStatus::Ok);
  s->view().fill(0);
  CHECK(rig.surfaces.readback_image(s, 0, 1) == SurfaceOpStatus::Ok && filled(s->view(), 2));
  s->view().fill(0);
  CHECK(rig.surfaces.readback_image_partial(s, 0, 0, SurfaceBox{1, 1, 0, 4, 4, 1}, false) == SurfaceOpStatus::Ok && filled(s->view(), 2));
  const auto partial = executed_with(rig.device, cmd::k3dReadbackGbImagePartial);
  CHECK(partial.size() == 1 && partial[0][5] == 1 && partial[0][8] == 4 && partial[0][11] == 0);
  // Boxes and images outside the surface.
  CHECK(rig.surfaces.upload_image(s, 0, 1, SurfaceBox{0, 0, 0, 33, 16, 1}) == SurfaceOpStatus::BadSize);
  CHECK(rig.surfaces.upload_image(s, 0, 2, SurfaceBox{0, 0, 0, 1, 1, 1}) == SurfaceOpStatus::BadSize);
  CHECK(rig.surfaces.upload_image(s, 1, 0, SurfaceBox{0, 0, 0, 1, 1, 1}) == SurfaceOpStatus::BadSize);
  CHECK(rig.surfaces.upload_image(s, 0, 0, SurfaceBox{60, 0, 0, 5, 1, 1}) == SurfaceOpStatus::BadSize);
  CHECK(rig.surfaces.upload_image(s, 0, 0, SurfaceBox{0, 0, 0, 0, 1, 1}) == SurfaceOpStatus::BadSize);
  CHECK(rig.surfaces.readback_image(s, 0, 5) == SurfaceOpStatus::BadSize);
  // Invalidate: the device's contents are gone.
  CHECK(rig.surfaces.invalidate(s) == SurfaceOpStatus::Ok && rig.surfaces.readback(s) == SurfaceOpStatus::Ok && all(s->view(), 0xDD));
  // Unbind keeping the contents: READBACK then BIND INVALID; the backing holds them.
  fill(s->view(), 3);
  CHECK(rig.surfaces.upload(s) == SurfaceOpStatus::Ok);
  s->view().fill(0);
  CHECK(rig.surfaces.unbind(s, true) == SurfaceOpStatus::Ok && !s->bound && filled(s->view(), 3));
  CHECK(rig.device.gb_surfaces[s->sid].mob == def::kInvalidId);
  CHECK(rig.surfaces.upload(s) == SurfaceOpStatus::NotBound && rig.surfaces.readback(s) == SurfaceOpStatus::NotBound);
  CHECK(rig.surfaces.unbind(s, true) == SurfaceOpStatus::NotBound);
  // Rebind with an update: the device takes the backing.
  CHECK(rig.surfaces.rebind(s, true) == SurfaceOpStatus::Ok && s->bound && rig.device.gb_surfaces[s->sid].mob == s->backing->id);
  s->view().fill(0);
  CHECK(rig.surfaces.readback(s) == SurfaceOpStatus::Ok && filled(s->view(), 3));
  // Unbind without the contents: INVALIDATE first.
  const size_t invalidates = executed_with(rig.device, cmd::k3dInvalidateGbSurface).size();
  CHECK(rig.surfaces.unbind(s, false) == SurfaceOpStatus::Ok && executed_with(rig.device, cmd::k3dInvalidateGbSurface).size() == invalidates + 1);
  CHECK(rig.surfaces.rebind(s, false) == SurfaceOpStatus::Ok);
  // Destroy: unbind, DESTROY_GB_SURFACE, then the MOB (the model reports a MOB destroyed under a bound surface).
  const uint32_t sid = s->sid, mob = s->backing->id;
  CHECK(rig.surfaces.destroy(s) == SurfaceOpStatus::Ok && rig.surfaces.live() == 0);
  CHECK(!rig.device.gb_surfaces.count(sid) && !rig.device.mobs.count(mob));
  CHECK(rig.surfaces.destroy(s) == SurfaceOpStatus::NotLive && rig.surfaces.upload(s) == SurfaceOpStatus::NotLive);
  // Arrays take V2 on SM 4.0, with a backing of every layer.
  VmwSvgaGbSurface* array = nullptr;
  CHECK(rig.surfaces.create(params(16, 16, 1, 4), &array) == SurfaceOpStatus::Ok && array->variant == GbSurfaceVariant::V2);
  CHECK(rig.device.gb_surfaces[array->sid].command == cmd::k3dDefineGbSurfaceV2 && rig.device.gb_surfaces[array->sid].array == 4);
  CHECK(array->backing_bytes == 4 * 16 * 16 * 4);
  CHECK(rig.surfaces.upload_image(array, 3, 0, SurfaceBox{0, 0, 0, 16, 16, 1}) == SurfaceOpStatus::Ok);
  CHECK(rig.surfaces.upload_image(array, 4, 0, SurfaceBox{0, 0, 0, 16, 16, 1}) == SurfaceOpStatus::BadSize);
  CHECK(rig.surfaces.destroy(array) == SurfaceOpStatus::Ok);
  // Refusals before anything is sent.
  VmwSvgaGbSurface* none = nullptr;
  GbSurfaceParams unknown = params(4, 4);
  unknown.desc.format = 0;
  CHECK(rig.surfaces.create(unknown, &none) == SurfaceOpStatus::BadSize);
  CHECK(rig.surfaces.create(params(0, 4), &none) == SurfaceOpStatus::BadSize);
  CHECK(rig.surfaces.create(params(4, 4, 1, 1, def::kSurfaceBindUaview), &none) == SurfaceOpStatus::Unsupported);
  CHECK(rig.surfaces.create(params(16384, 16384, 1, 512), &none) == SurfaceOpStatus::TooLarge);
  CHECK(none == nullptr && rig.device.gb_surfaces.empty());
  (void)rig.mobs.reclaim();
  CHECK(rig.device.object_errors.empty());
}

void test_gb_failures() {
  SurfaceRig rig;
  CHECK(rig.up());
  const uint64_t before = rig.arena.live_device_allocations();
  // The backing cannot be had: the define is taken back.
  rig.arena.fail_after(0, true);
  VmwSvgaGbSurface* s = nullptr;
  CHECK(rig.surfaces.create(params(64, 64), &s) == SurfaceOpStatus::NoMemory && s == nullptr);
  rig.arena.clear_failures();
  CHECK(rig.device.gb_surfaces.empty() && rig.surfaces.live() == 0 && rig.arena.live_device_allocations() == before);
  CHECK(executed_with(rig.device, cmd::k3dDestroyGbSurface).size() == 1);
  // The record (heap).
  rig.arena.fail_after(0, false);
  CHECK(rig.surfaces.create(params(64, 64), &s) == SurfaceOpStatus::NoMemory);
  rig.arena.clear_failures();
  // The ids came back: the next surface takes id 0.
  CHECK(rig.surfaces.create(params(64, 64), &s) == SurfaceOpStatus::Ok && s->sid == 0);
  CHECK(rig.device.object_errors.empty());
  // Not started: no surface table yet, or not guest-backed.
  SurfaceRig cold;
  CHECK(cold.bring_up() && cold.mobs.start(cold.info) == MobLifeStatus::Ok);
  CHECK(cold.surfaces.start(cold.info) == SurfaceOpStatus::NotStarted);
  CHECK(cold.surfaces.create(params(4, 4), &s) == SurfaceOpStatus::NotStarted);
}

void test_host_surfaces() {
  FifoRig rig(DeviceConfig{});
  rig.device.arena = &rig.arena;
  CHECK(rig.bring_up());
  VmwSvgaGmrs gmrs(rig.registers, rig.arena, &rig.sink, &rig.fences);
  VmwSvgaHostSurfaces surfaces(rig.sink, rig.fences);
  CHECK(gmrs.start(rig.info) == GmrStatus::Ok && surfaces.start(rig.info) == SurfaceOpStatus::Ok);
  HostSurfaceParams p;
  p.format = kArgb;
  p.width = 16;
  p.height = 8;
  uint32_t sid = 99;
  CHECK(surfaces.define(p, &sid) == SurfaceOpStatus::Ok && sid == 0 && surfaces.live() == 1);
  // A guest image of 2 pages in a GMR, pitch 128 (wider than the surface's 64-byte rows).
  hardware::driver::DmaBuffer guest_memory;
  CHECK(guest_memory.allocate(rig.arena, 2 * 4096, 4096));
  const uint64_t ppns[2] = {guest_memory.bus() / 4096, guest_memory.bus() / 4096 + 1};
  uint32_t gmr = 0;
  CHECK(gmrs.define(ArrayView<const uint64_t>(ppns, 2), &gmr) == GmrStatus::Ok);
  fill(guest_memory.view(), 5);
  const GuestImage guest{gmr, 0, 128};
  DmaBox whole;
  whole.w = 16;
  whole.h = 8;
  whole.d = 1;
  uint64_t fence = 0;
  CHECK(surfaces.upload(sid, 0, 0, guest, ArrayView<const DmaBox>(&whole, 1), 8 * 128, kSurfaceDmaDiscard, &fence) == SurfaceOpStatus::Ok);
  CHECK(rig.fences.wait(fence) == FenceStatus::Done);
  const std::vector<uint8_t> copy(guest_memory.view().data(), guest_memory.view().data() + 8192);
  guest_memory.view().fill(0);
  CHECK(surfaces.download(sid, 0, 0, guest, ArrayView<const DmaBox>(&whole, 1), 8 * 128, nullptr) == SurfaceOpStatus::Ok);
  for (uint32_t row = 0; row < 8; ++row) CHECK(memcmp(guest_memory.view().data() + row * 128, copy.data() + row * 128, 64) == 0);
  CHECK(guest_memory.view()[64] == 0);   // (the rest of each guest row untouched)
  // A sub-box from another place of the guest image: host (2, 3) 4x2 from guest (5, 1).
  DmaBox part;
  part.x = 2, part.y = 3, part.w = 4, part.h = 2, part.d = 1, part.src_x = 5, part.src_y = 1;
  fill(guest_memory.view(), 9);
  CHECK(surfaces.upload(sid, 0, 0, guest, ArrayView<const DmaBox>(&part, 1), kSurfaceDmaUnlimited, 0, nullptr) == SurfaceOpStatus::Ok);
  const std::vector<uint8_t>& image = rig.device.host_surfaces[sid].images[0];
  CHECK(memcmp(&image[(3 * 16 + 2) * 4], guest_memory.view().data() + 1 * 128 + 5 * 4, 16) == 0);
  CHECK(memcmp(&image[(4 * 16 + 2) * 4], guest_memory.view().data() + 2 * 128 + 5 * 4, 16) == 0);
  const auto dmas = executed_with(rig.device, cmd::k3dSurfaceDma);
  CHECK(dmas.size() == 3 && dmas[0].back() == kSurfaceDmaDiscard && dmas[0][dmas[0].size() - 3] == 12 && dmas[2][dmas[2].size() - 2] == 0xFFFFFFFFu);
  CHECK(dmas[1][8] == def::kReadHostVram && dmas[0][8] == def::kWriteHostVram);
  // Refusals.
  CHECK(surfaces.upload(sid, 1, 0, guest, ArrayView<const DmaBox>(&whole, 1), kSurfaceDmaUnlimited, 0, nullptr) == SurfaceOpStatus::BadSize);
  CHECK(surfaces.upload(sid, 0, 1, guest, ArrayView<const DmaBox>(&whole, 1), kSurfaceDmaUnlimited, 0, nullptr) == SurfaceOpStatus::BadSize);
  CHECK(surfaces.upload(sid, 0, 0, guest, {}, kSurfaceDmaUnlimited, 0, nullptr) == SurfaceOpStatus::BadSize);
  CHECK(surfaces.upload(sid, 0, 0, guest, ArrayView<const DmaBox>(&whole, 1), kSurfaceDmaUnlimited, 4, nullptr) == SurfaceOpStatus::BadFlags);
  DmaBox empty;
  CHECK(surfaces.upload(sid, 0, 0, guest, ArrayView<const DmaBox>(&empty, 1), kSurfaceDmaUnlimited, 0, nullptr) == SurfaceOpStatus::BadSize);
  CHECK(surfaces.upload(7, 0, 0, guest, ArrayView<const DmaBox>(&whole, 1), kSurfaceDmaUnlimited, 0, nullptr) == SurfaceOpStatus::NotLive);
  CHECK(surfaces.upload(sid, 0, 0, GuestImage{reg::kGmrNull, 0, 0}, ArrayView<const DmaBox>(&whole, 1), kSurfaceDmaUnlimited, 0, nullptr) ==
        SurfaceOpStatus::BadSize);
  // A cube map: six faces in the model; _V2 with a multisample count.
  HostSurfaceParams cube = p;
  cube.flags = def::kSurfaceCubemap;
  cube.width = cube.height = 8;
  cube.mip_levels = 3;
  uint32_t cube_sid = 0;
  CHECK(surfaces.define(cube, &cube_sid) == SurfaceOpStatus::Ok && cube_sid == 1);
  HostSurfaceParams ms = p;
  ms.multisample_count = 4;
  uint32_t ms_sid = 0;
  CHECK(surfaces.define(ms, &ms_sid) == SurfaceOpStatus::Ok);
  CHECK(rig.fences.emit(&fence) == FenceEmitStatus::Ok && rig.fences.wait(fence) == FenceStatus::Done);
  CHECK(rig.device.host_surfaces[cube_sid].faces == 6 && rig.device.host_surfaces[cube_sid].sizes.size() == 18);
  CHECK(rig.device.host_surfaces[cube_sid].sizes[2][0] == 2 && rig.device.host_surfaces[ms_sid].command == cmd::k3dSurfaceDefineV2);
  // Boxes inside the mip image only: face 5 mip 2 is 2x2.
  CHECK(surfaces.upload(cube_sid, 5, 2, guest, ArrayView<const DmaBox>(&part, 1), kSurfaceDmaUnlimited, 0, nullptr) == SurfaceOpStatus::BadSize);
  DmaBox corner;
  corner.x = 1, corner.y = 1, corner.w = 1, corner.h = 1, corner.d = 1;
  CHECK(surfaces.upload(cube_sid, 5, 2, guest, ArrayView<const DmaBox>(&corner, 1), kSurfaceDmaUnlimited, 0, nullptr) == SurfaceOpStatus::Ok);
  corner.w = 2;
  CHECK(surfaces.upload(cube_sid, 5, 2, guest, ArrayView<const DmaBox>(&corner, 1), kSurfaceDmaUnlimited, 0, nullptr) == SurfaceOpStatus::BadSize);
  HostSurfaceParams bad = p;
  bad.format = 0;
  CHECK(surfaces.define(bad, &sid) == SurfaceOpStatus::BadSize);
  bad = p;
  bad.mip_levels = 6;   // 16x8 has 5 levels
  CHECK(surfaces.define(bad, &sid) == SurfaceOpStatus::BadSize);
  // Destroy.
  CHECK(surfaces.destroy(0) == SurfaceOpStatus::Ok && surfaces.destroy(0) == SurfaceOpStatus::NotLive);
  CHECK(surfaces.destroy(cube_sid) == SurfaceOpStatus::Ok && surfaces.destroy(ms_sid) == SurfaceOpStatus::Ok);
  CHECK(gmrs.destroy(gmr, &fence) == GmrStatus::Ok && rig.fences.wait(fence) == FenceStatus::Done);
  CHECK(rig.device.host_surfaces.empty() && surfaces.live() == 0 && rig.device.object_errors.empty());
  // Without 3D: not started.
  VmwSvgaHostSurfaces none(rig.sink, rig.fences);
  VmwSvgaDeviceInfo no3d = rig.info;
  no3d.capabilities &= ~reg::kCap3d;
  CHECK(none.start(no3d) == SurfaceOpStatus::NotStarted && none.define(p, &sid) == SurfaceOpStatus::NotStarted);
}

void test_threads() {
  SurfaceRig rig;
  CHECK(rig.up());
  std::atomic<int> failures{0};
  std::vector<std::thread> threads;
  for (int t = 0; t < 4; ++t)
    threads.emplace_back([&, t] {
      for (int i = 0; i < 25; ++i) {
        VmwSvgaGbSurface* s = nullptr;
        if (rig.surfaces.create(params(8 + t, 8 + i), &s) != SurfaceOpStatus::Ok) {
          ++failures;
          continue;
        }
        fill(s->view(), static_cast<uint8_t>(t));
        if (rig.surfaces.upload(s) != SurfaceOpStatus::Ok || rig.surfaces.destroy(s) != SurfaceOpStatus::Ok) ++failures;
        (void)rig.mobs.reclaim();
      }
    });
  for (auto& t : threads) t.join();
  CHECK(failures == 0 && rig.surfaces.live() == 0 && rig.device.gb_surfaces.empty() && rig.device.object_errors.empty());
}

}  // namespace

int main() {
  test_variant_choice();
  test_encodings();
  test_gb_life();
  test_gb_failures();
  test_host_surfaces();
  test_threads();
  if (g_failed) {
    printf("VmwSvgaSurfaceTest: %d failed\n", g_failed);
    return 1;
  }
  printf("VmwSvgaSurfaceTest: all passed\n");
  return 0;
}
