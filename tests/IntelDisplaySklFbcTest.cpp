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

// Frame buffer compression (document 12.16.3): every condition, the CFB layout computed by hand (stride minimum with
// Wa_16011863758, size, limits, override), the stolen-memory search (2x, then halving up to 4:1, the 256 MiB and 8 MiB limits), the
// enable order per version with the workarounds, clock gating, fences, dirty rectangles and the version 35 system cache shared by
// two instances, flips that keep FBC on, deactivation, FIFO underruns and a dead device.
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklFbc.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklRegisters.hpp"
#include "RegisterModel.hpp"

using namespace hardware::intel_display_skl;
using drivertest::RegisterModel;

static int g_failed = 0;
#define CHECK(...)                                                        \
  do {                                                                    \
    if (!(__VA_ARGS__)) {                                                 \
      printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__);             \
      __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED);                 \
    }                                                                     \
  } while (0)

namespace {

using F = IntelDisplaySklFbc;
constexpr uint64_t kMiB = 1024u * 1024u;

DisplayInfo info_of(Platform platform, uint8_t version, uint8_t release = 0) {
  DisplayInfo info;
  info.platform = platform;
  info.version = version;
  info.release = release;
  info.pipe_mask = 0xF;
  info.transcoder_mask = 0x0F;
  info.fbc_mask = version >= 14 ? 0x3 : 0x1;
  info.stepping.letter = 'C';
  return info;
}

FbcPlane plane_1080p() {
  FbcPlane p;
  p.width = 1920, p.height = 1080;
  p.stride_bytes = 7680;
  p.modifier = Modifier::XTiled;
  p.max_plane_width = 5120;
  return p;
}

// Stolen memory: a first-fit bump allocator with a scripted list of sizes it refuses.
struct FakeStolen final : IFbcStolenMemory {
  uint64_t size = 64 * kMiB;
  uint64_t next = 1 * kMiB;
  uint64_t largest = ~uint64_t{0};   // requests above this fail
  struct Request {
    uint64_t bytes, alignment, end;
  };
  std::vector<Request> requests;
  std::vector<uint64_t> released;
  uint32_t live = 0;
  uint64_t stolen_size() const override { return size; }
  bool allocate(uint64_t bytes, uint64_t alignment, uint64_t end, uint64_t* offset) override {
    requests.push_back({bytes, alignment, end});
    if (bytes > largest || next + bytes > end) return false;
    *offset = next;
    next += (bytes + alignment - 1) & ~(alignment - 1);
    ++live;
    return true;
  }
  void release(uint64_t offset) override {
    released.push_back(offset);
    --live;
  }
};

void test_conditions() {
  const DisplayInfo skl = info_of(Platform::Skylake, 9), icl = info_of(Platform::IceLake, 11), tgl = info_of(Platform::TigerLake, 12);
  const DisplayInfo lnl = info_of(Platform::LunarLake, 20), nvl = info_of(Platform::NovaLake, 35);
  FbcConditions c;
  FbcPlane p = plane_1080p();
  CHECK(fbc_check(skl, p, c) == FbcRefusal::None);
  FbcPlane q = p;
  q.pipe = 1;
  CHECK(fbc_check(skl, q, c) == FbcRefusal::NoInstance);
  q = p, q.plane = 1;
  CHECK(fbc_check(skl, q, c) == FbcRefusal::Plane && fbc_check(lnl, q, c) == FbcRefusal::None);
  q.plane = 4;
  CHECK(fbc_check(lnl, q, c) == FbcRefusal::Plane);
  q = p, q.visible = false;
  CHECK(fbc_check(skl, q, c) == FbcRefusal::NotVisible);
  q = p, q.interlaced = true;
  CHECK(fbc_check(skl, q, c) == FbcRefusal::Interlaced);
  q = p, q.double_wide = true;
  CHECK(fbc_check(skl, q, c) == FbcRefusal::DoubleWide);
  // Formats.
  q = p, q.format = PixelFormat::Rgb565, q.stride_bytes = 3840;
  CHECK(fbc_check(skl, q, c) == FbcRefusal::None);
  q.rotation = Rotation::R90;
  CHECK(fbc_check(skl, q, c) == FbcRefusal::Rotation);
  q = p, q.format = PixelFormat::Argb8888;
  CHECK(fbc_check(tgl, q, c) == FbcRefusal::Format && fbc_check(lnl, q, c) == FbcRefusal::None);
  q.blend = BlendMode::Premultiplied;
  CHECK(fbc_check(lnl, q, c) == FbcRefusal::None);   // 20+ allow per-pixel alpha
  q = p, q.format = PixelFormat::Abgr16161616F, q.stride_bytes = 15360;
  CHECK(fbc_check(lnl, q, c) == FbcRefusal::Format && fbc_check(nvl, q, c) == FbcRefusal::Format);
  q.fp16_normalizer = true;
  CHECK(fbc_check(nvl, q, c) == FbcRefusal::None);
  q = p, q.format = PixelFormat::Xrgb2101010;
  CHECK(fbc_check(nvl, q, c) == FbcRefusal::Format);
  // Stride: version 9 linear needs 512-byte multiples; 11+ any.
  q = p, q.modifier = Modifier::Linear, q.stride_bytes = 7688;
  CHECK(fbc_check(skl, q, c) == FbcRefusal::Stride && fbc_check(icl, q, c) == FbcRefusal::None);
  q.stride_bytes = 7682;   // not a whole number of pixels
  CHECK(fbc_check(icl, q, c) == FbcRefusal::Stride);
  // Sizes.
  q = p, q.width = 4097, q.stride_bytes = 4097 * 4;
  CHECK(fbc_check(skl, q, c) == FbcRefusal::PlaneSize && fbc_check(icl, q, c) == FbcRefusal::None);
  q.width = 5121, q.stride_bytes = 5121 * 4;
  CHECK(fbc_check(icl, q, c) == FbcRefusal::PlaneSize);
  q.max_plane_width = 6144;
  CHECK(fbc_check(lnl, q, c) == FbcRefusal::None);
  q = p, q.height = 4100;
  CHECK(fbc_check(icl, q, c) == FbcRefusal::PlaneSize);
  q = p, q.src_x = 4096 - 1920 + 1;
  CHECK(fbc_check(skl, q, c) == FbcRefusal::SurfaceSize && fbc_check(icl, q, c) == FbcRefusal::None);
  q.src_x = 8192 - 1920 + 1;
  CHECK(fbc_check(icl, q, c) == FbcRefusal::SurfaceSize && fbc_check(lnl, q, c) == FbcRefusal::None);
  q = p, q.src_y = 0xFFFFFFF0u;   // no wrap in y + height
  CHECK(fbc_check(icl, q, c) == FbcRefusal::SurfaceSize);
  // Alignment on 9-12.
  q = p, q.src_y = 2;
  CHECK(fbc_check(tgl, q, c) == FbcRefusal::Alignment && fbc_check(info_of(Platform::AlderLakeP, 13), q, c) == FbcRefusal::None);
  q = p, q.height = 1078;
  CHECK(fbc_check(skl, q, c) == FbcRefusal::Alignment);
  // Platform conditions.
  FbcConditions d;
  d.vtd_active = true;
  CHECK(fbc_check(skl, p, d) == FbcRefusal::VtD && fbc_check(info_of(Platform::KabyLake, 9), p, d) == FbcRefusal::None);
  d = {}, d.psr2_selective_update = true;
  CHECK(fbc_check(tgl, p, d) == FbcRefusal::Psr2 && fbc_check(icl, p, d) == FbcRefusal::None);
  d = {}, d.psr1 = true;
  CHECK(fbc_check(tgl, p, d) == FbcRefusal::Psr1 && fbc_check(lnl, p, d) == FbcRefusal::None);
  DisplayInfo mtl_a = info_of(Platform::MeteorLake, 14);
  mtl_a.stepping.letter = 'B';
  CHECK(fbc_check(mtl_a, p, d) == FbcRefusal::Psr1 && fbc_check(info_of(Platform::MeteorLake, 14), p, d) == FbcRefusal::None);
  CHECK(fbc_check(info_of(Platform::Battlemage, 14, 1), p, c) == FbcRefusal::Battlemage);
  d = {}, d.gt_wa_16023588340 = true;
  CHECK(fbc_check(lnl, p, d) == FbcRefusal::GtWorkaround);
  d = {}, d.pm_disable_fuse = true;
  CHECK(fbc_check(tgl, p, d) == FbcRefusal::Fused && fbc_check(info_of(Platform::Dg2, 13), p, d) == FbcRefusal::Fused);
  CHECK(fbc_check(info_of(Platform::AlderLakeP, 13), p, d) == FbcRefusal::None);
  for (uint8_t r = 0; r <= uint8_t(FbcRefusal::Plane); ++r) CHECK(fbc_refusal_name(FbcRefusal(r))[0] != '?');
  for (uint8_t s = 0; s <= uint8_t(FbcStatus::DeviceNotAnswering); ++s) CHECK(fbc_status_name(FbcStatus(s))[0] != '?');
}

void test_layout() {
  const DisplayInfo skl = info_of(Platform::Skylake, 9), icl = info_of(Platform::IceLake, 11);
  FbcPlane p = plane_1080p();
  // 1920 x 4 = 7680; minimum align(7680 + 0, 512) = 7680 on 9; aligned 7680: no override (X-tiled).
  FbcLayout l = fbc_layout(skl, p);
  CHECK(l.plane_cfb_stride == 7680 && l.cfb_stride == 7680 && l.cfb_size == 1080ull * 7680 && l.min_limit == 1 && !l.override_stride);
  // 11+: + 64 bytes -> align(7744, 512) = 8192: override, value 8192 x 4 / 64 / limit.
  l = fbc_layout(icl, p);
  CHECK(l.cfb_stride == 8192 && l.override_stride && fbc_override_value(l, 1) == 512 && fbc_override_value(l, 4) == 128);
  // Version 9 linear always overrides.
  FbcPlane q = p;
  q.modifier = Modifier::Linear;
  CHECK(fbc_layout(skl, q).override_stride);
  // RGB565: cpp counted as 4, limit 2 at least; a wider stride than the plane: 4096 pixels x 4.
  q = p, q.format = PixelFormat::Rgb565, q.stride_bytes = 8192;
  l = fbc_layout(skl, q);
  CHECK(l.plane_cfb_stride == 16384 && l.cfb_stride == 16384 && l.min_limit == 2 && !l.override_stride);
  // Height capped at 2560 lines; FP16 cpp 8.
  q = p, q.height = 4000, q.format = PixelFormat::Argb16161616F, q.stride_bytes = 1920 * 8;
  l = fbc_layout(info_of(Platform::NovaLake, 35), q);
  CHECK(l.plane_cfb_stride == 15360 && l.cfb_stride == 15872 && l.cfb_size == 2560ull * 15872);
  // Stolen end: 256 MiB; version 9 except Broxton also not the last 8 MiB.
  CHECK(fbc_stolen_end(skl, 64 * kMiB) == 56 * kMiB && fbc_stolen_end(skl, 512 * kMiB) == 256 * kMiB);
  CHECK(fbc_stolen_end(info_of(Platform::Broxton, 9), 64 * kMiB) == 256 * kMiB && fbc_stolen_end(icl, 4 * kMiB) == 256 * kMiB);
  CHECK(fbc_stolen_end(skl, 4 * kMiB) == 0);
}

void test_enable_skylake() {
  const DisplayInfo skl = info_of(Platform::Skylake, 9);
  RegisterModel r("mmio", 0x200000);
  FakeStolen stolen;
  FbcConditions c;
  c.ggtt_fences = true;
  FbcPlane p = plane_1080p();
  p.fence_id = 3, p.fence_y_offset = 16;
  {
    F fbc(r, skl, stolen, 0, nullptr);
    CHECK(fbc.enable(p, c) == FbcStatus::Ok && fbc.allocated() && fbc.limit() == 1);
    // Twice the size first, below stolen - 8 MiB.
    CHECK(stolen.requests.size() == 1 && stolen.requests[0].bytes == 2ull * 1080 * 7680 && stolen.requests[0].alignment == 4096 &&
          stolen.requests[0].end == 56 * kMiB);
    CHECK(r.wrote_exactly({{0x43200, uint32_t(1 * kMiB)},
                           {0x43224, reg::kDpfcDisableDummy0.mask() | reg::kDpfcNukeOnAnyModification.mask()},
                           {0x4208C, 0},                               // no override
                           {0x100100, (1u << 29) | 3u}, {0x100104, 16},
                           {0x43208, F::kCtlEnable | F::kCtlFenceEnable | reg::kDpfcCtlLimit1x},
                           {0x50380, 1u << 2}}));
    CHECK(fbc.active());
    // A flip with the same layout: nuke only.
    r.clear_log();
    FbcPlane same = p;
    same.src_x = 8;
    CHECK(fbc.flip(same) && r.wrote_exactly({{0x50380, 1u << 2}}));
    FbcPlane taller = p;
    taller.height = 2400;
    CHECK(!fbc.flip(taller));
    // Version 9 deactivate needs no vblank wait.
    CHECK(!fbc.deactivate() && !fbc.active());
    // Underrun: off and blocked until cleared.
    CHECK(fbc.enable(p, c) == FbcStatus::Ok && stolen.requests.size() == 1);   // the CFB is reused
    fbc.underrun();
    CHECK(!fbc.active() && fbc.blocked_by_underrun() && fbc.enable(p, c) == FbcStatus::UnderrunBlocked);
    fbc.clear_underrun();
    CHECK(fbc.enable(p, c) == FbcStatus::Ok);
    // A taller plane needs a larger CFB: released and allocated again.
    CHECK(fbc.enable(taller, c) == FbcStatus::Ok && stolen.released.size() == 1 && stolen.live == 1);
    // A refused plane changes nothing.
    r.clear_log();
    FbcPlane bad = p;
    bad.interlaced = true;
    CHECK(fbc.enable(bad, c) == FbcStatus::Refused && fbc.refusal() == FbcRefusal::Interlaced && r.writes().empty());
    // Linear: the version 9 override in CHICKEN_MISC_4.
    FbcPlane linear = p;
    linear.modifier = Modifier::Linear;
    CHECK(fbc.enable(linear, c) == FbcStatus::Ok);
    CHECK(r.peek(0x4208C) == (reg::kChickenFbcStrideOverride.mask() | (7680u * 4 / 64)));
  }
  CHECK(stolen.live == 0);   // the destructor frees the CFB
}

void test_stolen_search() {
  const DisplayInfo icl = info_of(Platform::IceLake, 11);
  RegisterModel r("mmio", 0x200000);
  FakeStolen stolen;
  FbcConditions c;
  FbcPlane p = plane_1080p();
  const uint64_t size = 1080ull * 8192;
  // Only a quarter fits: 2x, 1x, 1/2 refused, then 4:1.
  stolen.largest = size / 4;
  F fbc(r, icl, stolen, 0, nullptr);
  CHECK(fbc.enable(p, c) == FbcStatus::Ok && fbc.limit() == 4);
  CHECK(stolen.requests.size() == 4 && stolen.requests[0].bytes == 2 * size && stolen.requests[1].bytes == size &&
        stolen.requests[2].bytes == size / 2 && stolen.requests[3].bytes == size / 4);
  CHECK((r.peek(0x43208) & reg::kDpfcCtlLimitMask.mask()) == reg::kDpfcCtlLimit4x);
  CHECK(r.peek(0x43228) == (reg::kFbcStrideOverride.mask() | (8192u * 4 / 64 / 4)));
  // Chicken on 11: dummy pixel and SLB invalidation; no fences written without GGTT fences.
  CHECK(r.peek(0x43224) == (reg::kDpfcChickenCompDummyPixel.mask() | reg::kDpfcChickenForceSlbInvalidation.mask()));
  CHECK(r.writes_to(0x100100).empty());
  // RGB565: the minimum limit is 2, so the first try is (size / 2) x 2.
  FakeStolen s2;
  F fbc2(r, icl, s2, 0, nullptr);
  FbcPlane q = p;
  q.format = PixelFormat::Rgb565, q.stride_bytes = 3840;
  const FbcLayout l = fbc_layout(icl, q);
  CHECK(fbc2.enable(q, c) == FbcStatus::Ok && fbc2.limit() == 2 && s2.requests[0].bytes == l.cfb_size);
  // Nothing fits.
  FakeStolen s3;
  s3.largest = 0;
  F fbc3(r, icl, s3, 0, nullptr);
  CHECK(fbc3.enable(p, c) == FbcStatus::NoStolenMemory && !fbc3.allocated() && s3.requests.size() == 4);
  // Version 10+: deactivating an active FBC asks for a vblank wait.
  CHECK(fbc.deactivate());
  CHECK(!fbc.deactivate());
}

void test_enable_new() {
  // Version 30 (Panther Lake), instance B on pipe B, plane 2: control first without enable, dirty rectangles, clock gating.
  const DisplayInfo ptl = info_of(Platform::PantherLake, 30);
  RegisterModel r("mmio", 0x200000);
  FakeStolen stolen;
  FbcConditions c;
  FbcPlane p = plane_1080p();
  p.pipe = 1, p.plane = 1;
  F fbc(r, ptl, stolen, 1, nullptr);
  CHECK(fbc.enable(p, c) == FbcStatus::Ok);
  const uint32_t ctl = reg::DpfcCtlPlaneBinding(1) | reg::kDpfcCtlLimit1x;
  CHECK(r.wrote_exactly({{0x43240, uint32_t(1 * kMiB)},
                         {0x61114, reg::kMtlDpfcGatingDis.mask()},
                         {0x43268, reg::kFbcStrideOverride.mask() | (8192u * 4 / 64)},
                         {0x43248, ctl},
                         {0x43270, (1079u << 16)}, {0x43274, reg::kFbcDirtyRectEn.mask()},
                         {0x43248, F::kCtlEnable | ctl},
                         {0x50384, 1u << 2}}));
  r.clear_log();
  fbc.set_dirty_rect(100, 200);
  fbc.set_dirty_rect(5, 5);   // empty: nothing
  CHECK(r.wrote_exactly({{0x43270, (199u << 16) | 100u}}));
  r.clear_log();
  CHECK(fbc.deactivate() && r.wrote_exactly({{0x43248, ctl}, {0x43274, 0}}));
  fbc.set_dirty_rect(0, 10);   // not active: nothing
  CHECK(r.write_count() == 2);
  // The wrong instance for the pipe.
  FbcPlane other = p;
  other.pipe = 0;
  CHECK(fbc.enable(other, c) == FbcStatus::Refused && fbc.refusal() == FbcRefusal::NoInstance);
  // DG2: clock gating in GEN9_CLKGATE_DIS_4.
  RegisterModel d("mmio", 0x200000);
  FakeStolen s2;
  F dg2(d, info_of(Platform::Dg2, 13), s2, 0, nullptr);
  CHECK(dg2.enable(plane_1080p(), c) == FbcStatus::Ok && d.peek(0x4653C) == reg::kDg2DpfcGatingDis.mask());
  // A dead device.
  d.set_dead(true);
  CHECK(dg2.enable(plane_1080p(), c) == FbcStatus::DeviceNotAnswering && !dg2.active() && !dg2.compressing());
}

void test_sys_cache() {
  // Version 35 integrated: the first instance takes the system cache; the second does not; disabling the owner frees it.
  const DisplayInfo nvl = info_of(Platform::NovaLake, 35);
  RegisterModel r("mmio", 0x200000);
  FakeStolen stolen;
  FbcSysCache cache;
  FbcConditions c;
  F a(r, nvl, stolen, 0, &cache), b(r, nvl, stolen, 1, &cache);
  CHECK(a.enable(plane_1080p(), c) == FbcStatus::Ok);
  const uint32_t cfg = reg::kFbcSysCacheTagUseResSpace | reg::FbcSysCacheableRange(32) | reg::FbcSysCacheStartBase(uint32_t(a.cfb_offset() / 4096));
  CHECK(r.peek(0x1344E0) == cfg && cache.owner == 0 && (cfg & 1u) == 0);
  FbcPlane pb = plane_1080p();
  pb.pipe = 1;
  r.clear_log();
  CHECK(b.enable(pb, c) == FbcStatus::Ok && r.writes_to(0x1344E0).empty() && cache.owner == 0);
  b.disable();
  CHECK(r.writes_to(0x1344E0).empty() && !b.allocated());
  a.disable();
  CHECK(r.peek(0x1344E0) == 0 && cache.owner == FbcSysCache::kNone && stolen.live == 0);
  // STATUS2 reports compression.
  CHECK(a.enable(plane_1080p(), c) == FbcStatus::Ok);
  r.poke(0x43214, 0x10);
  CHECK(a.compressing());
  // Discrete parts have no system cache.
  DisplayInfo dgfx = nvl;
  dgfx.discrete = true;
  RegisterModel d("mmio", 0x200000);
  FbcSysCache cache2;
  F x(d, dgfx, stolen, 0, &cache2);
  CHECK(x.enable(plane_1080p(), c) == FbcStatus::Ok && d.writes_to(0x1344E0).empty());
}

}  // namespace

int main() {
  test_conditions();
  test_layout();
  test_enable_skylake();
  test_stolen_search();
  test_enable_new();
  test_sys_cache();
  if (g_failed) {
    printf("IntelDisplaySklFbcTest: %d failures\n", g_failed);
    return 1;
  }
  printf("IntelDisplaySklFbcTest: all passed\n");
  return 0;
}
