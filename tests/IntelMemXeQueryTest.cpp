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

// The xe DEVICE_QUERY ioctl of the Intel memory-and-submission unit (MemoryAndSubmission.md 17.2, IoctlSemantics 2.3): every query
// with its two-call pattern and byte layout worked out by hand, every argument error, every EFAULT (and ENOSPC for memory regions),
// the engine-cycles read sequence against the GT register model (rollover, the three-pass limit, forcewake failure), bit flips of the
// argument, and threads querying at once.
#include <stdio.h>
#include <string.h>
#include <thread>
#include <vector>
#include "FakeIntelMemRig.hpp"
#include "FakeIntelMemUser.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemXeQuery.hpp"

using namespace hardware::intel_mem;
namespace u = hardware::intel_mem::uapi_xe;
using drivertest::FakeIntelMemUser;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

constexpr uint64_t kData = 0x20000;

class TestClock final : public IIntelMemXeClock {
 public:
  uint64_t clock_ns(int32_t id) override {
    last_id = id;
    ++cpu_reads;
    return 1000000u * (id + 1) + cpu_reads;
  }
  uint64_t local_ns() override { return local += 7; }
  int32_t last_id = -1;
  uint64_t cpu_reads = 0;
  uint64_t local = 0;
};

// A Lunar Lake: integrated, one main GT and one media GT, render, copy, compute on GT 0, two video decode and one enhance on GT 1.
XeDeviceFacts lunar_lake() {
  XeDeviceFacts f;
  f.device = make_device(Platform::LunarLake);
  f.pci_device_id = 0x64a0;
  f.pci_revision = 4;
  f.low_latency_hint = true;
  f.no_compression_hint = true;
  f.va_bits = 48;
  f.guc_submission = true;
  f.guc_branch = 0;
  f.guc_major = 1;
  f.guc_minor = 13;
  f.guc_patch = 4;
  f.pxp_status = 1;
  CHECK(f.add_engine({XeEngineClass::Render, 0, 0, 0, 0x2000}));
  CHECK(f.add_engine({XeEngineClass::Copy, 0, 0, 0, 0x22000}));
  CHECK(f.add_engine({XeEngineClass::Compute, 0, 0, 0, 0x1a000}));
  CHECK(f.add_engine({XeEngineClass::VideoDecode, 0, 1, 0, 0x1c0000}));
  CHECK(f.add_engine({XeEngineClass::VideoDecode, 1, 1, 1, 0x1c4000}));
  CHECK(f.add_engine({XeEngineClass::VideoEnhance, 0, 1, 0, 0x1c8000}));
  XeRegionFacts sys;
  sys.total_size = 16ull << 30;
  CHECK(f.add_region(sys));
  XeGtFacts main;
  main.type = u::kDrmXeQueryGtTypeMain;
  main.gt_id = 0;
  main.reference_clock = 19200000;
  main.ip_ver_major = 20;
  main.ip_ver_minor = 4;
  main.ip_ver_rev = 4;
  main.mask_count = 3;
  main.masks[0].type = u::kDrmXeTopoDssGeometry;
  main.masks[0].num_bytes = 4;
  main.masks[0].bytes[0] = 0xff;
  main.masks[1].type = u::kDrmXeTopoDssCompute;
  main.masks[1].num_bytes = 4;
  main.masks[1].bytes[0] = 0xff;
  main.masks[1].bytes[3] = 0x80;
  main.masks[2].type = u::kDrmXeTopoSimd16EuPerDss;
  main.masks[2].num_bytes = 2;
  main.masks[2].bytes[0] = 0xff;
  CHECK(f.add_gt(main));
  XeGtFacts media;
  media.type = u::kDrmXeQueryGtTypeMedia;
  media.gt_id = 1;
  media.reference_clock = 19200000;
  media.ip_ver_major = 20;
  CHECK(f.add_gt(media));
  return f;
}

// A Battlemage: discrete with 12 GiB of VRAM (8 GiB visible), 64 KiB VRAM pages.
XeDeviceFacts battlemage() {
  XeDeviceFacts f;
  f.device = make_device(Platform::Battlemage);
  f.pci_device_id = 0xe20b;
  f.discrete = true;
  f.needs_64k_vram_pages = true;
  f.purging = true;
  f.disable_state_cache_fix = true;
  f.cpu_addr_mirror = true;
  f.va_bits = 48;
  CHECK(f.add_engine({XeEngineClass::Render, 0, 0, 0, 0x2000}));
  XeRegionFacts sys;
  sys.total_size = 32ull << 30;
  CHECK(f.add_region(sys));
  XeRegionFacts vram;
  vram.mem_class = u::kDrmXeMemRegionClassVram;
  vram.instance = 1;
  vram.min_page_size = 65536;
  vram.total_size = 12ull << 30;
  vram.cpu_visible_size = 8ull << 30;
  CHECK(f.add_region(vram));
  XeGtFacts main;
  main.gt_id = 0;
  main.reference_clock = 100000000;
  CHECK(f.add_gt(main));
  f.oa_unit_count = 1;
  f.oa_units[0].oa_unit_id = 0;
  f.oa_units[0].oa_unit_type = u::kDrmXeOaUnitTypeOag;
  f.oa_units[0].capabilities = u::kDrmXeOaCapsBase | u::kDrmXeOaCapsSyncs;
  f.oa_units[0].oa_timestamp_freq = 100000000;
  f.oa_units[0].engine_count = 2;
  f.oa_units[0].engines[0] = {0, 0, 0, 0};
  f.oa_units[0].engines[1] = {4, 0, 0, 0};
  f.eu_stall.supported = true;
  f.eu_stall.record_size = 64;
  f.eu_stall.per_xecore_buf_size = 512 * 1024;
  f.eu_stall.rate_count = 3;
  f.eu_stall.sampling_rates[0] = 251;
  f.eu_stall.sampling_rates[1] = 502;
  f.eu_stall.sampling_rates[2] = 753;
  return f;
}

int32_t query(const XeDeviceFacts& f, XeQueryRuntime& rt, const IntelMemCaller& c, uint32_t id, uint32_t size, IIntelMemUserMemory& user,
              uint32_t* size_out = nullptr) {
  u::XeDeviceQuery q{};
  q.query = id;
  q.size = size;
  q.data = kData;
  const int32_t r = xe_device_query(f, rt, c, &q, user);
  if (size_out) *size_out = q.size;
  return r;
}

void test_arguments() {
  const XeDeviceFacts f = lunar_lake();
  XeQueryRuntime rt;
  FakeIntelMemUser user;
  user.map(kData, 4096);
  IntelMemCaller c;
  u::XeDeviceQuery q{};
  q.query = u::kDrmXeDeviceQueryConfig;
  q.extensions = 1;
  CHECK(xe_device_query(f, rt, c, &q, user) == -err::kInval);
  q.extensions = 0;
  q.reserved[1] = 1;
  CHECK(xe_device_query(f, rt, c, &q, user) == -err::kInval);
  q.reserved[1] = 0;
  q.query = 11;
  CHECK(xe_device_query(f, rt, c, &q, user) == -err::kInval);
  q.query = 0xffffffffu;
  CHECK(xe_device_query(f, rt, c, &q, user) == -err::kInval);
  // Every query: size 0 returns the size, size - 1 and size + 1 are EINVAL, and nothing is written.
  for (uint32_t id = 0; id <= u::kDrmXeDeviceQueryEuStall; ++id) {
    uint32_t size = 0;
    const int32_t r = query(f, rt, c, id, 0, user, &size);
    if (id == u::kDrmXeDeviceQueryEuStall) {
      CHECK(r == -err::kNoDev);
      continue;
    }
    CHECK(r == 0 && size == xe_query_size(f, id));
    if (size == 0) continue;
    const uint64_t before = user.accesses();
    CHECK(query(f, rt, c, id, size - 1, user) == -err::kInval);
    CHECK(query(f, rt, c, id, size + 1, user) == -err::kInval);
    CHECK(user.accesses() == before);
  }
  CHECK(xe_query_size(f, 99) == 0);
}

void test_engines_regions_config() {
  const XeDeviceFacts f = lunar_lake();
  XeQueryRuntime rt;
  rt.region_used[0] = 123456;
  FakeIntelMemUser user;
  user.map(kData, 4096);
  IntelMemCaller c;
  uint32_t size = 0;
  CHECK(query(f, rt, c, u::kDrmXeDeviceQueryEngines, 0, user, &size) == 0 && size == 8 + 6 * 32);
  CHECK(query(f, rt, c, u::kDrmXeDeviceQueryEngines, size, user) == 0);
  CHECK(user.get<uint32_t>(kData) == 6);
  // The fifth engine: video decode 1 on GT 1.
  CHECK(user.get<uint16_t>(kData + 8 + 4 * 32) == 2 && user.get<uint16_t>(kData + 8 + 4 * 32 + 2) == 1 &&
        user.get<uint16_t>(kData + 8 + 4 * 32 + 4) == 1);
  // Memory regions: system memory, used hidden from callers without perfmon.
  CHECK(query(f, rt, c, u::kDrmXeDeviceQueryMemRegions, 0, user, &size) == 0 && size == 8 + 88);
  CHECK(query(f, rt, c, u::kDrmXeDeviceQueryMemRegions, size, user) == 0);
  CHECK(user.get<uint32_t>(kData) == 1 && user.get<uint16_t>(kData + 8) == 0 && user.get<uint32_t>(kData + 12) == 4096 &&
        user.get<uint64_t>(kData + 16) == (16ull << 30) && user.get<uint64_t>(kData + 24) == 0);
  IntelMemCaller perf;
  perf.perfmon = true;
  CHECK(query(f, rt, perf, u::kDrmXeDeviceQueryMemRegions, size, user) == 0 && user.get<uint64_t>(kData + 24) == 123456);
  // Config: five values.
  CHECK(query(f, rt, c, u::kDrmXeDeviceQueryConfig, 0, user, &size) == 0 && size == 8 + 5 * 8);
  CHECK(query(f, rt, c, u::kDrmXeDeviceQueryConfig, size, user) == 0);
  CHECK(user.get<uint32_t>(kData) == 5);
  CHECK(user.get<uint64_t>(kData + 8) == (0x64a0u | (4u << 16)));
  CHECK(user.get<uint64_t>(kData + 16) == (u::kDrmXeQueryConfigFlagHasLowLatency | u::kDrmXeQueryConfigFlagHasNoCompressionHint));
  CHECK(user.get<uint64_t>(kData + 24) == 4096 && user.get<uint64_t>(kData + 32) == 48 && user.get<uint64_t>(kData + 40) == 1);
  IntelMemCaller nice;
  nice.sys_nice = true;
  CHECK(query(f, rt, nice, u::kDrmXeDeviceQueryConfig, size, user) == 0 && user.get<uint64_t>(kData + 40) == 2);

  const XeDeviceFacts b = battlemage();
  rt.region_used[1] = 1 << 20;
  rt.region_cpu_visible_used[1] = 1 << 19;
  CHECK(query(b, rt, perf, u::kDrmXeDeviceQueryMemRegions, 8 + 2 * 88, user) == 0);
  const uint64_t v = kData + 8 + 88;
  CHECK(user.get<uint16_t>(v) == 1 && user.get<uint16_t>(v + 2) == 1 && user.get<uint32_t>(v + 4) == 65536 &&
        user.get<uint64_t>(v + 8) == (12ull << 30) && user.get<uint64_t>(v + 16) == (1u << 20) &&
        user.get<uint64_t>(v + 24) == (8ull << 30) && user.get<uint64_t>(v + 32) == (1u << 19));
  CHECK(query(b, rt, c, u::kDrmXeDeviceQueryConfig, 48, user) == 0);
  CHECK(user.get<uint64_t>(kData + 16) == (u::kDrmXeQueryConfigFlagHasVram | u::kDrmXeQueryConfigFlagHasCpuAddrMirror |
                                           u::kDrmXeQueryConfigFlagHasDisableStateCachePerfFix | u::kDrmXeQueryConfigFlagHasPurgingSupport));
  CHECK(user.get<uint64_t>(kData + 24) == 65536);
  // A failed copy of the regions is ENOSPC; of the config EFAULT.
  user.set_writable(kData, false);
  CHECK(query(b, rt, c, u::kDrmXeDeviceQueryMemRegions, 8 + 2 * 88, user) == -err::kNoSpc);
  CHECK(query(b, rt, c, u::kDrmXeDeviceQueryConfig, 48, user) == -err::kFault);
}

void test_gt_topology_hwconfig() {
  XeDeviceFacts f = lunar_lake();
  XeQueryRuntime rt;
  FakeIntelMemUser user;
  user.map(kData, 4096);
  IntelMemCaller c;
  uint32_t size = 0;
  CHECK(query(f, rt, c, u::kDrmXeDeviceQueryGtList, 0, user, &size) == 0 && size == 8 + 2 * 96);
  CHECK(query(f, rt, c, u::kDrmXeDeviceQueryGtList, size, user) == 0);
  CHECK(user.get<uint32_t>(kData) == 2);
  CHECK(user.get<uint16_t>(kData + 8) == 0 && user.get<uint32_t>(kData + 8 + 12) == 19200000 && user.get<uint64_t>(kData + 8 + 16) == 1 &&
        user.get<uint64_t>(kData + 8 + 24) == 0 && user.get<uint16_t>(kData + 8 + 32) == 20 && user.get<uint16_t>(kData + 8 + 34) == 4 &&
        user.get<uint16_t>(kData + 8 + 36) == 4);
  CHECK(user.get<uint16_t>(kData + 104) == 1 && user.get<uint16_t>(kData + 104 + 4) == 1);
  const XeDeviceFacts b = battlemage();
  CHECK(query(b, rt, c, u::kDrmXeDeviceQueryGtList, 8 + 96, user) == 0);
  CHECK(user.get<uint64_t>(kData + 8 + 16) == 2 && user.get<uint64_t>(kData + 8 + 24) == 1);
  // Topology: three masks of GT 0 (4, 4 and 2 bytes); the media GT reports none.
  CHECK(query(f, rt, c, u::kDrmXeDeviceQueryGtTopology, 0, user, &size) == 0 && size == (8 + 4) + (8 + 4) + (8 + 2));
  CHECK(query(f, rt, c, u::kDrmXeDeviceQueryGtTopology, size, user) == 0);
  CHECK(user.get<uint16_t>(kData) == 0 && user.get<uint16_t>(kData + 2) == u::kDrmXeTopoDssGeometry && user.get<uint32_t>(kData + 4) == 4 &&
        user.get<uint8_t>(kData + 8) == 0xff);
  CHECK(user.get<uint16_t>(kData + 14) == u::kDrmXeTopoDssCompute && user.get<uint8_t>(kData + 12 + 8 + 3) == 0x80);
  CHECK(user.get<uint16_t>(kData + 26) == u::kDrmXeTopoSimd16EuPerDss && user.get<uint32_t>(kData + 28) == 2);
  // Hardware config: the blob as it is; none is size 0.
  CHECK(query(f, rt, c, u::kDrmXeDeviceQueryHwconfig, 0, user, &size) == 0 && size == 0);
  static const uint8_t blob[12] = {1, 0, 0, 0, 1, 0, 0, 0, 0x2a, 0, 0, 0};
  f.hwconfig = ConstByteView(blob, sizeof(blob));
  CHECK(query(f, rt, c, u::kDrmXeDeviceQueryHwconfig, 0, user, &size) == 0 && size == 12);
  CHECK(query(f, rt, c, u::kDrmXeDeviceQueryHwconfig, 12, user) == 0 && user.get<uint32_t>(kData + 8) == 0x2a);
}

void test_uc_pxp_oa_eustall() {
  XeDeviceFacts f = lunar_lake();
  XeQueryRuntime rt;
  FakeIntelMemUser user;
  user.map(kData, 4096);
  IntelMemCaller c;
  u::XeQueryUcFwVersion uc{};
  uc.uc_type = u::kXeQueryUcTypeGucSubmission;
  CHECK(user.put(kData, uc));
  CHECK(query(f, rt, c, u::kDrmXeDeviceQueryUcFwVersion, 32, user) == 0);
  CHECK(user.get<uint32_t>(kData + 8) == 1 && user.get<uint32_t>(kData + 12) == 13 && user.get<uint32_t>(kData + 16) == 4);
  uc.uc_type = u::kXeQueryUcTypeHuc;
  CHECK(user.put(kData, uc));
  CHECK(query(f, rt, c, u::kDrmXeDeviceQueryUcFwVersion, 32, user) == -err::kNoDev);
  f.huc_running = true;
  f.huc_major = 8;
  CHECK(query(f, rt, c, u::kDrmXeDeviceQueryUcFwVersion, 32, user) == 0 && user.get<uint32_t>(kData + 8) == 8);
  uc.uc_type = 2;
  CHECK(user.put(kData, uc));
  CHECK(query(f, rt, c, u::kDrmXeDeviceQueryUcFwVersion, 32, user) == -err::kInval);
  for (uint32_t field : {2u, 20u, 24u}) {
    u::XeQueryUcFwVersion bad{};
    bad.uc_type = u::kXeQueryUcTypeHuc;
    CHECK(user.put(kData, bad));
    CHECK(user.put<uint8_t>(kData + field, 1));
    CHECK(query(f, rt, c, u::kDrmXeDeviceQueryUcFwVersion, 32, user) == -err::kInval);
  }
  f.guc_submission = false;
  uc.uc_type = u::kXeQueryUcTypeGucSubmission;
  CHECK(user.put(kData, uc));
  CHECK(query(f, rt, c, u::kDrmXeDeviceQueryUcFwVersion, 32, user) == -err::kNoDev);
  user.unmap(kData);
  CHECK(query(f, rt, c, u::kDrmXeDeviceQueryUcFwVersion, 32, user) == -err::kFault);
  user.map(kData, 4096);
  // PXP.
  CHECK(query(f, rt, c, u::kDrmXeDeviceQueryPxpStatus, 8, user) == 0 && user.get<uint32_t>(kData) == 1 && user.get<uint32_t>(kData + 4) == 2);
  f.pxp_status = -err::kNoDev;
  CHECK(query(f, rt, c, u::kDrmXeDeviceQueryPxpStatus, 8, user) == -err::kNoDev);
  f.pxp_status = -err::kBusy;
  CHECK(query(f, rt, c, u::kDrmXeDeviceQueryPxpStatus, 8, user) == -err::kBusy);
  // OA units: one unit with two engines; Lunar Lake as described has none.
  uint32_t size = 0;
  CHECK(query(f, rt, c, u::kDrmXeDeviceQueryOaUnits, 0, user, &size) == 0 && size == 16);
  const XeDeviceFacts b = battlemage();
  CHECK(query(b, rt, c, u::kDrmXeDeviceQueryOaUnits, 0, user, &size) == 0 && size == 16 + 72 + 16);
  CHECK(query(b, rt, c, u::kDrmXeDeviceQueryOaUnits, size, user) == 0);
  CHECK(user.get<uint32_t>(kData + 8) == 1 && user.get<uint64_t>(kData + 16 + 16) == 3 && user.get<uint64_t>(kData + 16 + 24) == 100000000 &&
        user.get<uint64_t>(kData + 16 + 64) == 2 && user.get<uint16_t>(kData + 16 + 72 + 8) == 4);
  // EU stall.
  CHECK(query(b, rt, c, u::kDrmXeDeviceQueryEuStall, 0, user, &size) == 0 && size == 80 + 24);
  CHECK(query(b, rt, c, u::kDrmXeDeviceQueryEuStall, size, user) == 0);
  CHECK(user.get<uint64_t>(kData + 8) == 1 && user.get<uint64_t>(kData + 16) == 64 && user.get<uint64_t>(kData + 24) == 512 * 1024 &&
        user.get<uint64_t>(kData + 72) == 3 && user.get<uint64_t>(kData + 80 + 16) == 753);
}

void test_engine_cycles() {
  using drivertest::IntelMemRig;
  const XeDeviceFacts f = lunar_lake();
  IntelMemRig rig(Platform::LunarLake);
  TestClock clock;
  XeQueryRuntime rt;
  rt.uncore[0] = &rig.uncore;
  rt.clock = &clock;
  FakeIntelMemUser user;
  user.map(kData, 4096);
  IntelMemCaller c;
  auto ask = [&](uint16_t cls, uint16_t inst, uint16_t gt, int32_t clockid) {
    u::XeQueryEngineCycles q{};
    q.eci.engine_class = cls;
    q.eci.engine_instance = inst;
    q.eci.gt_id = gt;
    q.clockid = clockid;
    CHECK(user.put(kData, q));
    return query(f, rt, c, u::kDrmXeDeviceQueryEngineCycles, 40, user);
  };
  rig.gt.regs.poke(0x2358, 0x89abcdef);
  rig.gt.regs.poke(0x235c, 0x12);
  CHECK(ask(0, 0, 0, xe_clock::kMonotonicRaw) == 0);
  CHECK(user.get<uint64_t>(kData + 16) == 0x12'89abcdefull && user.get<uint32_t>(kData + 12) == 64 && clock.last_id == 4 &&
        user.get<uint64_t>(kData + 24) == 5000001 && user.get<uint64_t>(kData + 32) == 7);
  std::vector<uint64_t> reads;
  for (const auto& a : rig.gt.regs.accesses())
    if (!a.write && (a.offset == 0x2358 || a.offset == 0x235c)) reads.push_back(a.offset);
  CHECK((reads == std::vector<uint64_t>{0x235c, 0x2358, 0x235c}));
  // The high half moves on every read: three passes, then the last values.
  uint32_t high = 0;
  rig.gt.regs.define(0x235c).on_read([&high](uint64_t) -> uint64_t { return ++high; });
  clock.cpu_reads = 0;
  CHECK(ask(0, 0, 0, xe_clock::kRealtime) == 0);
  CHECK(clock.cpu_reads == 3 && high == 4 && user.get<uint64_t>(kData + 16) >> 32 == 4);
  // Moving once: two passes.
  high = 0;
  rig.gt.regs.define(0x235c).on_read([&high](uint64_t) -> uint64_t { high += high < 2; return high; });
  clock.cpu_reads = 0;
  CHECK(ask(0, 0, 0, xe_clock::kTai) == 0 && clock.cpu_reads == 2);
  CHECK(ask(4, 0, 0, xe_clock::kTai) == 0);
  // Clocks, engines and GTs.
  for (int32_t id : {2, 3, 5, 6, 8, 9, 10, 12, -1}) CHECK(ask(0, 0, 0, id) == -err::kInval);
  for (int32_t id : {0, 1, 4, 7, 11}) CHECK(ask(0, 0, 0, id) == 0);
  CHECK(ask(0, 1, 0, 1) == -err::kInval);
  CHECK(ask(5, 0, 0, 1) == -err::kInval);
  CHECK(ask(2, 0, 0, 1) == -err::kInval);
  CHECK(ask(0, 0, 7, 1) == -err::kInval);
  // GT 1 exists but has no uncore given: EIO.
  CHECK(ask(2, 0, 1, 1) == -err::kIo);
  // Before graphics 20: 36 bits.
  {
    XeDeviceFacts m = f;
    m.device = make_device(Platform::MeteorLake);
    u::XeQueryEngineCycles q{};
    q.clockid = 1;
    CHECK(user.put(kData, q));
    CHECK(query(m, rt, c, u::kDrmXeDeviceQueryEngineCycles, 40, user) == 0 && user.get<uint32_t>(kData + 12) == 36);
    m.sriov_vf = true;
    CHECK(query(m, rt, c, u::kDrmXeDeviceQueryEngineCycles, 40, user) == -err::kOpNotSupp);
  }
  // A well that never wakes (on a GT whose wells are all down): EIO, nothing read.
  {
    IntelMemRig cold(Platform::LunarLake);
    for (uint32_t i = 0; i < kDomainCount; ++i) {
      ForcewakeRegisters r;
      if (cold.fw.registers_of(static_cast<Domain>(i), &r)) cold.gt.well(r.request).mode = drivertest::FakeIntelMemGt::Mode::Never;
    }
    rt.uncore[0] = &cold.uncore;
    CHECK(ask(0, 0, 0, 1) == -err::kIo && cold.gt.regs.read_count(0x2358) == 0 && cold.gt.regs.read_count(0x235c) == 0);
    rt.uncore[0] = &rig.uncore;
  }
  // Unreadable or unwritable result.
  user.unmap(kData);
  CHECK(query(f, rt, c, u::kDrmXeDeviceQueryEngineCycles, 40, user) == -err::kFault);
}

// A fault at every user access of every query that writes: EFAULT (ENOSPC for regions), never a crash, never success.
void test_faults() {
  XeDeviceFacts f = battlemage();
  static const uint8_t blob[16] = {};
  f.hwconfig = ConstByteView(blob, sizeof(blob));
  XeDeviceFacts l = lunar_lake();
  XeQueryRuntime rt;
  IntelMemCaller c;
  for (const XeDeviceFacts* facts : {&f, &l}) {
    for (uint32_t id : {0u, 1u, 2u, 3u, 4u, 5u, 8u, 10u}) {
      if (id == 10 && !facts->eu_stall.supported) continue;
      const uint32_t size = xe_query_size(*facts, id);
      if (size == 0) continue;
      for (int64_t n = 0;; ++n) {
        FakeIntelMemUser user;
        user.map(kData, 4096);
        user.fail_after(n);
        const int32_t r = query(*facts, rt, c, id, size, user);
        if (r == 0) {
          CHECK(n > 0);
          break;
        }
        CHECK(r == (id == 1 ? -err::kNoSpc : -err::kFault));
        if (n > 64) {
          CHECK(false);
          break;
        }
      }
    }
  }
}

// Random bit flips of the argument: an error or a well-formed answer, never a write outside the buffer it names.
void test_bit_flips() {
  const XeDeviceFacts f = battlemage();
  XeQueryRuntime rt;
  IntelMemCaller c;
  uint32_t seed = 12345;
  for (int i = 0; i < 4000; ++i) {
    FakeIntelMemUser user;
    user.map(kData, 4096);
    u::XeDeviceQuery q{};
    q.query = static_cast<uint32_t>(i % 11);
    q.size = xe_query_size(f, q.query);
    q.data = kData;
    seed = seed * 1103515245u + 12345u;
    const uint32_t bit = (seed >> 8) % (sizeof(q) * 8);
    reinterpret_cast<uint8_t*>(&q)[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    const int32_t r = xe_device_query(f, rt, c, &q, user);
    CHECK(r <= 0);
  }
}

void test_threads() {
  const XeDeviceFacts f = battlemage();
  std::vector<std::thread> threads;
  for (int t = 0; t < 8; ++t) {
    threads.emplace_back([&f] {
      XeQueryRuntime rt;
      IntelMemCaller c;
      FakeIntelMemUser user;
      user.map(kData, 4096);
      for (int i = 0; i < 2000; ++i) {
        const uint32_t id = static_cast<uint32_t>(i % 4);
        uint32_t size = 0;
        CHECK(query(f, rt, c, id, 0, user, &size) == 0);
        CHECK(query(f, rt, c, id, size, user) == 0);
      }
    });
  }
  for (auto& t : threads) t.join();
}

}  // namespace

int main() {
  test_arguments();
  test_engines_regions_config();
  test_gt_topology_hwconfig();
  test_uc_pxp_oa_eustall();
  test_engine_cycles();
  test_faults();
  test_bit_flips();
  test_threads();
  if (g_failed) {
    printf("IntelMemXeQueryTest: %d failures\n", g_failed);
    return 1;
  }
  printf("IntelMemXeQueryTest: all passed\n");
  return 0;
}
