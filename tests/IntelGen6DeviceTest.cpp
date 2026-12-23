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

// Identification, tier limits and probe sizes of the Sandy Bridge unit (Gen6SandyBridge.md sections 1, 4, 7.1 and 18 item 1).
#include <stdio.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Device.hpp"

using namespace hardware::intel_gen6;
using hardware::intel_mem::MemStatus;
using hardware::intel_mem::Platform;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

void test_identify() {
  struct Want {
    uint16_t id;
    FormFactor form;
    Tier tier;
  };
  constexpr Want kWant[] = {
      {0x0102, FormFactor::Desktop, Tier::Gt1}, {0x010A, FormFactor::Server, Tier::Gt1}, {0x0112, FormFactor::Desktop, Tier::Gt2},
      {0x0122, FormFactor::Desktop, Tier::Gt2}, {0x0106, FormFactor::Mobile, Tier::Gt1}, {0x0116, FormFactor::Mobile, Tier::Gt2},
      {0x0126, FormFactor::Mobile, Tier::Gt2},
  };
  CHECK(kDeviceCount == 7);
  for (const Want& w : kWant) {
    const Optional<Identity> id = identify(0x8086, w.id, 0x03, 0x00, 9);
    CHECK(id.has_value());
    if (!id.has_value()) continue;
    CHECK(id.value().form == w.form && id.value().tier == w.tier && id.value().revision == 9);
    const auto dev = id.value().device();
    CHECK(dev.platform == Platform::SandyBridge && dev.graphics_version == 600);
    CHECK(dev.mobile == (w.form == FormFactor::Mobile));
    CHECK(identify(0x8086, w.id, 0x03, 0x80, 9).has_value());   // "other display controller" subclass
  }
  // Wrong vendor, class, subclass, or an ID one off.
  CHECK(!identify(0x1002, 0x0102, 0x03, 0x00, 9).has_value());
  CHECK(!identify(0x8086, 0x0102, 0x04, 0x00, 9).has_value());
  CHECK(!identify(0x8086, 0x0102, 0x03, 0x01, 9).has_value());
  CHECK(!identify(0x8086, 0x0103, 0x03, 0x00, 9).has_value());
  CHECK(!identify(0x8086, 0x0152, 0x03, 0x00, 9).has_value());   // Ivy Bridge
  // Every ID of the table, one bit flipped, is either another listed ID or nothing.
  for (const DeviceEntry& e : kDevices) {
    for (uint32_t bit = 0; bit < 16; ++bit) {
      const uint16_t flipped = static_cast<uint16_t>(e.device_id ^ (1u << bit));
      bool listed = false;
      for (const DeviceEntry& o : kDevices) listed |= o.device_id == flipped;
      CHECK(identify(0x8086, flipped, 0x03, 0x00, 9).has_value() == listed);
    }
  }
  CHECK(expected_location(0, 2, 0) && !expected_location(0, 2, 1) && !expected_location(1, 2, 0) && !expected_location(0, 1, 0));
}

void test_limits() {
  const TierLimits& gt1 = tier_limits(Tier::Gt1);
  const TierLimits& gt2 = tier_limits(Tier::Gt2);
  CHECK(gt1.execution_units == 6 && gt1.hardware_threads() == 24 && gt1.max_wm_threads == 40 && gt1.urb_bytes == 32 * 1024);
  CHECK(gt2.execution_units == 12 && gt2.hardware_threads() == 60 && gt2.max_wm_threads == 80 && gt2.urb_bytes == 64 * 1024);
  CHECK(gt1.max_vs_threads == 24 && gt2.max_vs_threads == 60 && gt1.max_gs_threads == 21 && gt2.max_gs_threads == 60);
  CHECK(gt1.urb_vs_entries_min == 24 && gt1.urb_vs_entries_max == 256 && gt2.urb_gs_entries_max == 256);
  CHECK(PipelineLimits::sample_count_supported(1) && PipelineLimits::sample_count_supported(4));
  CHECK(!PipelineLimits::sample_count_supported(2) && !PipelineLimits::sample_count_supported(8) && !PipelineLimits::sample_count_supported(0));
  CHECK(kTimestampHz * kTimestampNs == 1'000'000'000ull);
  const Optional<Identity> id = identify(0x8086, 0x0116, 0x03, 0x00, 9);
  CHECK(id.has_value() && id.value().limits().execution_units == 12);
  // Section 16: revisions below 8 do not use the blitter.
  CHECK(!identify(0x8086, 0x0116, 0x03, 0x00, 7).value().blitter_usable());
  CHECK(identify(0x8086, 0x0116, 0x03, 0x00, 8).value().blitter_usable());
}

void test_probe_sizes() {
  const Identity id = identify(0x8086, 0x0126, 0x03, 0x00, 9).value();
  constexpr uint64_t kMiB = 1ull << 20;
  // GGMS 2 (2 MiB of entries), GMS 2 (64 MiB), BSM 0xCB800000 | lock, aperture 256 MiB.
  const uint16_t gmch = (2u << 8) | (2u << 3);
  ProbeSizes s;
  CHECK(decode_probe_sizes(id, gmch, 0xCB800001u, 256 * kMiB, &s) == MemStatus::Ok);
  CHECK(s.gtt_bytes == 2 * kMiB && s.ggtt_entries == 512 * 1024 && s.address_space == 2048 * kMiB);
  CHECK(s.stolen_bytes == 64 * kMiB && s.stolen_base == 0xCB800000u && s.aperture_bytes == 256 * kMiB);
  // GGMS 1: 1 GiB of address space.
  CHECK(decode_probe_sizes(id, (1u << 8), 0, 256 * kMiB, &s) == MemStatus::Ok);
  CHECK(s.address_space == 1024 * kMiB && s.stolen_bytes == 0);
  // Failure paths: *out stays as it was.
  ProbeSizes keep;
  keep.gtt_bytes = 77;
  CHECK(decode_probe_sizes(id, 0, 0, 256 * kMiB, &keep) == MemStatus::Invalid && keep.gtt_bytes == 77);             // no GTT
  CHECK(decode_probe_sizes(id, (3u << 8), 0, 256 * kMiB, &keep) == MemStatus::Invalid && keep.gtt_bytes == 77);     // GGMS 3
  CHECK(decode_probe_sizes(id, gmch, 0xCB800000u, 255 * kMiB, &keep) == MemStatus::Invalid && keep.gtt_bytes == 77);   // not 2^n
  CHECK(decode_probe_sizes(id, gmch, 0xCB800000u, 0, &keep) == MemStatus::Invalid);
  CHECK(decode_probe_sizes(id, gmch, 0xCB800000u, 2048, &keep) == MemStatus::Invalid);                           // below a page
  CHECK(decode_probe_sizes(id, (1u << 8), 0, 2048 * kMiB, &keep) == MemStatus::Invalid);                          // above the space
  CHECK(decode_probe_sizes(id, gmch, 0, 256 * kMiB, &keep) == MemStatus::Invalid);                                // stolen with no base
  CHECK(decode_probe_sizes(id, (2u << 8) | (31u << 3), 0xFFF00000u, 256 * kMiB, &keep) == MemStatus::Invalid);  // past 4 GiB
  CHECK(keep.gtt_bytes == 77);
  CHECK(decode_probe_sizes(id, gmch, 0xCB800000u, 256 * kMiB, nullptr) == MemStatus::BadArgument);
  // Every GMCH word: the result is either Ok with sizes the formulas give, or Invalid; never a crash.
  for (uint32_t w = 0; w < 0x400; ++w) {
    ProbeSizes p;
    const MemStatus st = decode_probe_sizes(id, static_cast<uint16_t>(w), 0x80000000u, 256 * kMiB, &p);
    const uint32_t ggms = (w >> 8) & 3u, gms = (w >> 3) & 0x1Fu;
    if (st == MemStatus::Ok) CHECK(p.gtt_bytes == ggms * kMiB && p.stolen_bytes == gms * 32 * kMiB);
    else CHECK(st == MemStatus::Invalid && (ggms == 0 || ggms == 3 || gms * 32 * kMiB > 0x80000000ull));
  }
}

}  // namespace

int main() {
  test_identify();
  test_limits();
  test_probe_sizes();
  if (g_failed) {
    printf("IntelGen6DeviceTest: %d FAILED\n", g_failed);
    return 1;
  }
  printf("IntelGen6DeviceTest: all passed\n");
  return 0;
}
