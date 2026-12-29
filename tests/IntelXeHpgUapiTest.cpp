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

// Host test of docs/Hardware/Intel/XeHPG.md 17.1 (IntelXeHpgUapi.cpp, IntelXeHpgDevice::uapi_inputs): a DG2-G10 and a Meteor Lake
// device brought up on the board model, their facts built, and the memory-and-submission unit's xe DEVICE_QUERY and i915 GETPARAM /
// QUERY answering from them as user space reads them (engines with classes, instances and capabilities, memory regions with the
// CPU-visible part, config, the GT list with GMD_ID versions and the reference clock, topology masks, the timestamp clocks); then
// every refused input.
#include <stdio.h>
#include <string.h>
#include <memory>
#include "FakeIntelMemUser.hpp"
#include "FakeIntelXeHpgBoard.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUapiI915.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUapiXe.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgUapi.hpp"

using namespace hardware::intel_xehpg;
using hardware::intel_mem::EngineClass;
using hardware::intel_mem::I915DeviceFacts;
using hardware::intel_mem::IntelMemCaller;
using hardware::intel_mem::XeDeviceFacts;
using hardware::intel_mem::XeQueryRuntime;
namespace ux = hardware::intel_mem::uapi_xe;
namespace ui = hardware::intel_mem::uapi_i915;
namespace err = hardware::intel_mem::err;
using drivertest::FakeIntelMemUser;
using xehpgtest::FakeXeHpgBoard;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint16_t kDg2 = 0x56A0, kMtl = 0x7D55;
constexpr uint64_t kSmallBar = 256ull << 20;
constexpr uint64_t kSystem = 8ull << 30, kSystemFree = 6ull << 30;
constexpr uint64_t kData = 0x10000, kItems = 0x20000;

XeHpgDeviceOptions test_options() {
  XeHpgDeviceOptions o;
  o.msi_destination = 0;
  return o;
}

// One xe query of `size` bytes (0: ask the size).
int32_t xe_query(const XeDeviceFacts& f, uint32_t id, uint32_t size, FakeIntelMemUser& user, uint32_t* size_out) {
  XeQueryRuntime rt;
  IntelMemCaller c;
  ux::XeDeviceQuery q{};
  q.query = id;
  q.size = size;
  q.data = kData;
  const int32_t r = hardware::intel_mem::xe_device_query(f, rt, c, &q, user);
  *size_out = q.size;
  return r;
}

// Asks the size, then reads the answer into `user` at kData. The size, or 0 on failure.
uint32_t xe_read(const XeDeviceFacts& f, uint32_t id, FakeIntelMemUser& user) {
  uint32_t size = 0;
  if (xe_query(f, id, 0, user, &size) != 0 || size == 0) return 0;
  user.map(kData, size);
  uint32_t again = 0;
  if (xe_query(f, id, size, user, &again) != 0) return 0;
  return size;
}

// One i915 query item read into kData (length asked first). The length, or the negated errno of the item.
int32_t i915_read(const I915DeviceFacts& f, uint64_t id, FakeIntelMemUser& user, bool perfmon = false) {
  IntelMemCaller c;
  c.perfmon = perfmon;
  user.map(kItems, sizeof(ui::I915QueryItem));
  ui::I915QueryItem item{};
  item.query_id = id;
  user.put(kItems, item);
  ui::I915Query q{};
  q.num_items = 1;
  q.items_ptr = kItems;
  if (hardware::intel_mem::i915_query(f, c, q, user) != 0) return -1000;
  item = user.get<ui::I915QueryItem>(kItems);
  if (item.length <= 0) return item.length;
  user.map(kData, static_cast<uint64_t>(item.length));
  item.data_ptr = kData;
  user.put(kItems, item);
  if (hardware::intel_mem::i915_query(f, c, q, user) != 0) return -1000;
  return user.get<ui::I915QueryItem>(kItems).length;
}

int32_t getparam(const I915DeviceFacts& f, uint32_t param) {
  IntelMemCaller c;
  int32_t v = 0;
  const int32_t r = hardware::intel_mem::i915_getparam_value(f, c, static_cast<int32_t>(param), &v);
  return r == 0 ? v : r;
}

void test_classes() {
  hardware::intel_mem::XeEngineClass xc;
  hardware::intel_mem::I915EngineClass ic;
  CHECK(xe_engine_class(EngineClass::Render, &xc) && static_cast<uint16_t>(xc) == 0);
  CHECK(xe_engine_class(EngineClass::Copy, &xc) && static_cast<uint16_t>(xc) == 1);
  CHECK(xe_engine_class(EngineClass::Video, &xc) && static_cast<uint16_t>(xc) == 2);
  CHECK(xe_engine_class(EngineClass::VideoEnhance, &xc) && static_cast<uint16_t>(xc) == 3);
  CHECK(xe_engine_class(EngineClass::Compute, &xc) && static_cast<uint16_t>(xc) == 4);
  CHECK(!xe_engine_class(EngineClass::Other, &xc));
  CHECK(i915_engine_class(EngineClass::Render, &ic) && static_cast<uint16_t>(ic) == 0);
  CHECK(i915_engine_class(EngineClass::Copy, &ic) && static_cast<uint16_t>(ic) == 1);
  CHECK(i915_engine_class(EngineClass::Video, &ic) && static_cast<uint16_t>(ic) == 2);
  CHECK(i915_engine_class(EngineClass::VideoEnhance, &ic) && static_cast<uint16_t>(ic) == 3);
  CHECK(i915_engine_class(EngineClass::Compute, &ic) && static_cast<uint16_t>(ic) == 4);
  CHECK(!i915_engine_class(EngineClass::Other, &ic));

  XeHpgEngine e;
  e.engine_class = EngineClass::Video;
  e.instance = 0;
  CHECK(i915_engine_capabilities(e) == (ui::kI915VideoClassCapabilityHevc | ui::kI915VideoAndEnhanceClassCapabilitySfc));
  e.instance = 1;
  CHECK(i915_engine_capabilities(e) == ui::kI915VideoClassCapabilityHevc);
  e.instance = 2;
  CHECK(i915_engine_capabilities(e) == (ui::kI915VideoClassCapabilityHevc | ui::kI915VideoAndEnhanceClassCapabilitySfc));
  e.engine_class = EngineClass::VideoEnhance;
  e.instance = 3;
  CHECK(i915_engine_capabilities(e) == ui::kI915VideoAndEnhanceClassCapabilitySfc);
  e.engine_class = EngineClass::Render;
  CHECK(i915_engine_capabilities(e) == 0);
}

void test_clocks() {
  XeHpgIdentity id;
  CHECK(identify(kDg2, 8, nullptr, &id) == XeHpgStatus::Ok);
  // 13: the OA clock is the crystal (timestamp << (3 - shift)), and the memory-and-submission unit's rule agrees.
  for (uint32_t code = 0; code < 4; ++code) {
    for (uint32_t shift = 0; shift < 4; ++shift) {
      const uint32_t rpm = (code << 3) | (shift << 1);
      ReferenceClock clock;
      CHECK(decode_reference_clock(rpm, &clock) == XeHpgStatus::Ok);
      CHECK(oa_timestamp_hz(id, clock) == clock.crystal_hz);
      CHECK(oa_timestamp_hz(id, clock) == hardware::intel_mem::oa_timestamp_frequency(id.mem(), clock.timestamp_hz, rpm));
    }
  }
  ReferenceClock bad;
  bad.timestamp_hz = 1000;
  bad.shift = 4;
  CHECK(oa_timestamp_hz(id, bad) == 0);
}

void test_dg2() {
  FakeXeHpgBoard b(kDg2, kSmallBar);
  IntelXeHpgDevice device(b.services(), b.info(), test_options());
  XeHpgUapiInputs in;
  CHECK(device.uapi_inputs(kSystem, kSystemFree, &in) == XeHpgStatus::NotReady && in.primary.topology == nullptr);
  CHECK(device.start() == XeHpgStatus::Ok);
  CHECK(device.uapi_inputs(kSystem, kSystemFree, &in) == XeHpgStatus::Ok);
  CHECK(in.pci_device_id == kDg2 && in.primary.topology && in.primary.engines && !in.media.topology && in.local);
  CHECK(in.local_free_bytes == device.local_allocator()->free_bytes() && in.default_context_recorded);
  const XeHpgGtState* gt = device.gt(GtKind::Primary);
  if (!gt || !in.local) return;

  auto xp = std::make_unique<XeDeviceFacts>();   // a few KiB: not on the stack
  XeDeviceFacts& x = *xp;
  CHECK(make_xe_facts(device.identity(), in, &x) == XeHpgStatus::Ok);
  FakeIntelMemUser user;

  // Engines: RCS0, BCS0, VCS0, VCS2 (instances 0 and 1), VECS0, VECS1, CCS0, all on GT 0.
  uint32_t size = xe_read(x, ux::kDrmXeDeviceQueryEngines, user);
  CHECK(size == sizeof(ux::XeQueryEngines) + 7 * sizeof(ux::XeEngine));
  if (size) {
    CHECK(user.get<ux::XeQueryEngines>(kData).num_engines == 7);
    const uint16_t want[7][2] = {{0, 0}, {1, 0}, {2, 0}, {2, 1}, {3, 0}, {3, 1}, {4, 0}};
    for (uint32_t i = 0; i < 7; ++i) {
      const ux::XeEngine e = user.get<ux::XeEngine>(kData + ux::kXeQueryEnginesEnginesOffset + i * sizeof(ux::XeEngine));
      CHECK(e.instance.engine_class == want[i][0] && e.instance.engine_instance == want[i][1] && e.instance.gt_id == 0);
    }
  }
  CHECK(x.engines[3].mmio_base == 0x1d0000);   // VCS2's register base for the engine-cycles query

  // Regions: system memory (instance 0, 4 KiB pages), local memory (instance 1, 64 KiB pages, usable size, the BAR visible).
  size = xe_read(x, ux::kDrmXeDeviceQueryMemRegions, user);
  CHECK(size == sizeof(ux::XeQueryMemRegions) + 2 * sizeof(ux::XeMemRegion));
  if (size) {
    const ux::XeMemRegion s = user.get<ux::XeMemRegion>(kData + ux::kXeQueryMemRegionsMemRegionsOffset);
    const ux::XeMemRegion v = user.get<ux::XeMemRegion>(kData + ux::kXeQueryMemRegionsMemRegionsOffset + sizeof(ux::XeMemRegion));
    CHECK(s.mem_class == 0 && s.instance == 0 && s.min_page_size == 4096 && s.total_size == kSystem);
    CHECK(v.mem_class == 1 && v.instance == 1 && v.min_page_size == 65536 && v.total_size == ((15ull * 1024 + 512) << 20));
    CHECK(v.cpu_visible_size == kSmallBar);
  }

  // Config: device ID and revision, VRAM flag, 64 KiB alignment, 48 VA bits.
  size = xe_read(x, ux::kDrmXeDeviceQueryConfig, user);
  CHECK(size >= sizeof(ux::XeQueryConfig) + 4 * 8);
  if (size) {
    uint64_t info[4] = {};
    user.peek(kData + ux::kXeQueryConfigInfoOffset, info, sizeof(info));
    CHECK((info[ux::kDrmXeQueryConfigRevAndDeviceId] & 0xFFFF) == kDg2);
    CHECK(((info[ux::kDrmXeQueryConfigRevAndDeviceId] >> 16) & 0xFF) == device.identity().revision);
    CHECK((info[ux::kDrmXeQueryConfigFlags] & ux::kDrmXeQueryConfigFlagHasVram) != 0);
    CHECK(info[ux::kDrmXeQueryConfigMinAlignment] == 65536);
    CHECK(info[ux::kDrmXeQueryConfigVaBits] == 48);
  }

  // GT list: one main GT, the timestamp clock, no GMD_ID on DG2, local memory near.
  size = xe_read(x, ux::kDrmXeDeviceQueryGtList, user);
  CHECK(size == sizeof(ux::XeQueryGtList) + sizeof(ux::XeGt));
  if (size) {
    const ux::XeGt g = user.get<ux::XeGt>(kData + ux::kXeQueryGtListGtListOffset);
    CHECK(g.type == ux::kDrmXeQueryGtTypeMain && g.gt_id == 0 && g.tile_id == 0);
    CHECK(g.reference_clock == gt->clock.timestamp_hz && g.reference_clock != 0);
    CHECK(g.ip_ver_major == 0 && g.ip_ver_minor == 0 && g.ip_ver_rev == 0);
    CHECK(g.near_mem_regions == 0x2 && g.far_mem_regions == 0x1);
  }

  // Topology: geometry DSS, compute DSS, L3 banks, EUs per DSS, as the fuses gave them.
  size = xe_read(x, ux::kDrmXeDeviceQueryGtTopology, user);
  CHECK(size == 4 * sizeof(ux::XeQueryTopologyMask) + 4 + 4 + 8 + 4);
  if (size) {
    uint64_t at = kData;
    const uint16_t types[4] = {ux::kDrmXeTopoDssGeometry, ux::kDrmXeTopoDssCompute, ux::kDrmXeTopoL3Bank, ux::kDrmXeTopoEuPerDss};
    const uint64_t values[4] = {gt->topology.geometry_dss, gt->topology.compute_dss, gt->topology.l3_bank_mask, gt->topology.eu_mask};
    for (uint32_t i = 0; i < 4; ++i) {
      const ux::XeQueryTopologyMask m = user.get<ux::XeQueryTopologyMask>(at);
      CHECK(m.gt_id == 0 && m.type == types[i]);
      uint64_t got = 0;
      CHECK(m.num_bytes <= 8);
      if (m.num_bytes <= 8) user.peek(at + 8, &got, m.num_bytes);
      CHECK(got == values[i]);
      at += 8 + m.num_bytes;
    }
  }
  // Nothing reported that this unit does not run: no hwconfig, no GuC / HuC version, no PXP, no OA units, no EU stall.
  CHECK(x.hwconfig.size() == 0 && !x.guc_submission && !x.huc_running && x.oa_unit_count == 0 && !x.eu_stall.supported);
  CHECK(x.pxp_status == -err::kNoDev);
  CHECK(xe_query(x, ux::kDrmXeDeviceQueryUcFwVersion, 0, user, &size) == 0);

  // i915.
  auto ip = std::make_unique<I915DeviceFacts>();
  I915DeviceFacts& f = *ip;
  CHECK(make_i915_facts(device.identity(), in, &f) == XeHpgStatus::Ok);
  CHECK(getparam(f, ui::kI915ParamChipsetId) == kDg2 && getparam(f, ui::kI915ParamRevision) == device.identity().revision);
  CHECK(getparam(f, ui::kI915ParamCsTimestampFrequency) == static_cast<int32_t>(gt->clock.timestamp_hz));
  CHECK(getparam(f, ui::kI915ParamOaTimestampFrequency) == static_cast<int32_t>(gt->clock.crystal_hz));
  // 7.1 step 18 recorded every class: context isolation on render, copy, video, video enhancement and compute (one bit per uabi class).
  CHECK(getparam(f, ui::kI915ParamHasContextIsolation) == 0x1F);
  CHECK(getparam(f, ui::kI915ParamSubsliceTotal) == static_cast<int32_t>(gt->topology.dss_count));
  CHECK(getparam(f, ui::kI915ParamEuTotal) == static_cast<int32_t>(gt->topology.dss_count * gt->topology.eus_per_dss));
  CHECK(f.huc_status == -err::kNoDev && f.pxp_status == -err::kNoDev && !f.guc_submission);

  int32_t length = i915_read(f, ui::kDrmI915QueryEngineInfo, user);
  CHECK(length == static_cast<int32_t>(sizeof(ui::I915QueryEngineInfo) + 7 * sizeof(ui::I915EngineInfo)));
  if (length > 0) {
    CHECK(user.get<ui::I915QueryEngineInfo>(kData).num_engines == 7);
    const uint16_t want[7][2] = {{0, 0}, {1, 0}, {2, 0}, {2, 1}, {3, 0}, {3, 1}, {4, 0}};
    const uint64_t sfc = ui::kI915VideoAndEnhanceClassCapabilitySfc, hevc = ui::kI915VideoClassCapabilityHevc;
    const uint64_t caps[7] = {0, 0, hevc | sfc, hevc | sfc, sfc, sfc, 0};   // VCS2 is even: it has an SFC
    for (uint32_t i = 0; i < 7; ++i) {
      const ui::I915EngineInfo e =
          user.get<ui::I915EngineInfo>(kData + ui::kI915QueryEngineInfoEnginesOffset + i * sizeof(ui::I915EngineInfo));
      CHECK(e.engine.engine_class == want[i][0] && e.engine.engine_instance == want[i][1]);
      CHECK(e.capabilities == caps[i] && e.logical_instance == want[i][1]);
    }
  }
  // Unallocated sizes are shown to perfmon-capable callers only (the others see the probed sizes).
  length = i915_read(f, ui::kDrmI915QueryMemoryRegions, user, true);
  CHECK(length == static_cast<int32_t>(sizeof(ui::I915QueryMemoryRegions) + 2 * sizeof(ui::I915MemoryRegionInfo)));
  if (length > 0) {
    const ui::I915MemoryRegionInfo s = user.get<ui::I915MemoryRegionInfo>(kData + ui::kI915QueryMemoryRegionsRegionsOffset);
    const ui::I915MemoryRegionInfo l =
        user.get<ui::I915MemoryRegionInfo>(kData + ui::kI915QueryMemoryRegionsRegionsOffset + sizeof(ui::I915MemoryRegionInfo));
    CHECK(s.region.memory_class == 0 && s.probed_size == kSystem);
    CHECK(l.region.memory_class == 1 && l.region.memory_instance == 0 && l.probed_size == ((15ull * 1024 + 512) << 20));
    CHECK(l.probed_cpu_visible_size == kSmallBar && l.unallocated_size == in.local_free_bytes);
    CHECK(l.unallocated_cpu_visible_size == in.local_free_visible_bytes);
    CHECK(s.unallocated_size == kSystemFree);
  }
  CHECK(i915_read(f, ui::kDrmI915QueryMemoryRegions, user) > 0);
  {
    const ui::I915MemoryRegionInfo l =
        user.get<ui::I915MemoryRegionInfo>(kData + ui::kI915QueryMemoryRegionsRegionsOffset + sizeof(ui::I915MemoryRegionInfo));
    CHECK(l.unallocated_size == l.probed_size && l.unallocated_cpu_visible_size == kSmallBar);
  }
  // Topology: one slice, the DSS as subslices with their EUs, the geometry subslices.
  length = i915_read(f, ui::kDrmI915QueryTopologyInfo, user);
  CHECK(length > static_cast<int32_t>(sizeof(ui::I915QueryTopologyInfo)));
  if (length > 0) {
    const ui::I915QueryTopologyInfo t = user.get<ui::I915QueryTopologyInfo>(kData);
    CHECK(t.max_slices == 1 && t.max_subslices == 32 && t.max_eus_per_subslice == 16);
    // The slice mask byte (data[0]), then the subslice mask of slice 0 at subslice_offset (4 bytes for 32 subslices).
    CHECK(user.get<uint8_t>(kData + sizeof(ui::I915QueryTopologyInfo)) == 1);
    uint32_t ss = 0;
    user.peek(kData + sizeof(ui::I915QueryTopologyInfo) + t.subslice_offset, &ss, 4);
    CHECK(ss == gt->topology.dss_mask());
  }
  CHECK(f.topology.subslice_total() == gt->topology.dss_count);
  CHECK(f.topology.geometry_subslice_mask[0] == gt->topology.geometry_dss);
  device.stop();
  CHECK(device.uapi_inputs(kSystem, kSystemFree, &in) == XeHpgStatus::NotReady);
}

void test_mtl() {
  FakeXeHpgBoard b(kMtl, 256ull << 20);
  IntelXeHpgDevice device(b.services(), b.info(), test_options());
  CHECK(device.start() == XeHpgStatus::Ok);
  XeHpgUapiInputs in;
  CHECK(device.uapi_inputs(kSystem, kSystemFree, &in) == XeHpgStatus::Ok);
  CHECK(in.media.topology && in.media.engines && !in.local);
  const XeHpgGtState* primary = device.gt(GtKind::Primary);
  const XeHpgGtState* media = device.gt(GtKind::Media);
  if (!primary || !media) return;

  auto xp = std::make_unique<XeDeviceFacts>();   // a few KiB: not on the stack
  XeDeviceFacts& x = *xp;
  CHECK(make_xe_facts(device.identity(), in, &x) == XeHpgStatus::Ok);
  CHECK(!x.discrete && !x.needs_64k_vram_pages && x.region_count == 1 && x.gt_count == 2);
  FakeIntelMemUser user;

  // GT list: GT 0 main with GMD_ID 12.70, GT 1 media with 13.00, both near system memory.
  uint32_t size = xe_read(x, ux::kDrmXeDeviceQueryGtList, user);
  CHECK(size == sizeof(ux::XeQueryGtList) + 2 * sizeof(ux::XeGt));
  if (size) {
    const ux::XeGt g0 = user.get<ux::XeGt>(kData + ux::kXeQueryGtListGtListOffset);
    const ux::XeGt g1 = user.get<ux::XeGt>(kData + ux::kXeQueryGtListGtListOffset + sizeof(ux::XeGt));
    CHECK(g0.type == ux::kDrmXeQueryGtTypeMain && g0.gt_id == 0 && g0.ip_ver_major == 12 && g0.ip_ver_minor == 70);
    CHECK(g0.ip_ver_rev == device.identity().graphics_stepping.code);
    CHECK(g1.type == ux::kDrmXeQueryGtTypeMedia && g1.gt_id == 1 && g1.ip_ver_major == 13 && g1.ip_ver_minor == 0);
    CHECK(g1.ip_ver_rev == device.identity().media_stepping.code);
    CHECK(g0.reference_clock == primary->clock.timestamp_hz && g1.reference_clock == media->clock.timestamp_hz);
    CHECK(g0.near_mem_regions == 0x1 && g1.near_mem_regions == 0x1 && g0.far_mem_regions == 0);
  }
  // Engines: the primary GT's render / copy / compute on GT 0, the media GT's video engines on GT 1 numbered from 0, no GSC engine.
  uint32_t media_engines = 0;
  for (uint32_t i = 0; i < media->engines.count; ++i) media_engines += media->engines.engines[i].engine_class != EngineClass::Other;
  CHECK(x.engine_count == primary->engines.count + media_engines);
  for (uint32_t i = 0; i < x.engine_count; ++i) {
    const auto& e = x.engines[i];
    const bool on_media = e.engine_class == hardware::intel_mem::XeEngineClass::VideoDecode ||
                          e.engine_class == hardware::intel_mem::XeEngineClass::VideoEnhance;
    CHECK(e.gt_id == (on_media ? 1 : 0));
  }
  const auto* vcs1 = x.find_engine(2, 1, 1);   // VCS2 of the media GT is the second video decode engine
  CHECK(vcs1 && vcs1->mmio_base == 0x1d0000);
  CHECK(x.find_engine(2, 0, 0) == nullptr);
  // Topology masks only for the GT that has DSS.
  CHECK(x.gts[0].mask_count == 4 && x.gts[1].mask_count == 0);
  CHECK(x.min_alignment() == 4096);

  auto ip = std::make_unique<I915DeviceFacts>();
  I915DeviceFacts& f = *ip;
  CHECK(make_i915_facts(device.identity(), in, &f) == XeHpgStatus::Ok);
  CHECK(f.engine_count == primary->engines.count + media_engines && f.region_count == 1);
  // The media GT's VCS0 is the i915 video engine 0 (the uabi numbering spans both GTs).
  const auto* v0 = f.find_engine(2, 0);
  CHECK(v0 && (v0->capabilities & ui::kI915VideoClassCapabilityHevc) != 0);
  CHECK(getparam(f, ui::kI915ParamCsTimestampFrequency) == static_cast<int32_t>(primary->clock.timestamp_hz));
  CHECK(getparam(f, ui::kI915ParamOaTimestampFrequency) == static_cast<int32_t>(primary->clock.crystal_hz));
  CHECK(getparam(f, ui::kI915ParamHasContextIsolation) == 0x1F);
  device.stop();
}

// Inputs that do not describe this family's device.
void test_refused() {
  XeHpgIdentity dg2, mtl, none;
  CHECK(identify(kDg2, 8, nullptr, &dg2) == XeHpgStatus::Ok);
  drivertest::FakeDriverTime time;
  xehpgtest::FakeXeHpgBar0 bar0(time);
  bar0.configure_mtl(70, 4);
  CHECK(identify(kMtl, 0, &bar0.regs, &mtl) == XeHpgStatus::Ok);

  XeHpgTopology primary, media_topology;
  media_topology.gt = GtKind::Media;
  primary.geometry_dss = 0xF;
  XeHpgEngineList engines, media_engines;
  LocalMemoryLayout local;
  local.usable_bytes = 1ull << 30;
  XeHpgUapiInputs good;
  good.primary.topology = &primary;
  good.primary.engines = &engines;
  good.primary.clock.timestamp_hz = 19'200'000;
  good.local = &local;

  auto xs = std::make_unique<XeDeviceFacts>();
  auto fs = std::make_unique<I915DeviceFacts>();
  XeDeviceFacts* x = xs.get();
  I915DeviceFacts* f = fs.get();
  CHECK(make_xe_facts(dg2, good, x) == XeHpgStatus::Ok && x->gt_count == 1 && x->region_count == 2);
  CHECK(make_i915_facts(dg2, good, f) == XeHpgStatus::Ok && f->region_count == 2);

  auto refused = [&](const XeHpgIdentity& id, const XeHpgUapiInputs& in) {
    const bool a = make_xe_facts(id, in, x) == XeHpgStatus::BadArgument && x->gt_count == 0 && x->engine_count == 0;
    const bool b = make_i915_facts(id, in, f) == XeHpgStatus::BadArgument && f->engine_count == 0 && f->region_count == 0;
    return a && b;
  };
  CHECK(refused(none, good));                       // no identity
  XeHpgUapiInputs in = good;
  in.primary.topology = nullptr;
  CHECK(refused(dg2, in));                          // no primary GT
  in = good;
  in.primary.engines = nullptr;
  CHECK(refused(dg2, in));
  in = good;
  in.local = nullptr;
  CHECK(refused(dg2, in));                          // DG2 without local memory
  in = good;
  in.primary.clock.timestamp_hz = 0;
  CHECK(refused(dg2, in));                          // a clock not read
  in = good;
  in.media.topology = &media_topology;
  in.media.engines = &media_engines;
  in.media.clock.timestamp_hz = 19'200'000;
  CHECK(refused(dg2, in));                          // DG2 has no media GT
  CHECK(refused(mtl, in));                          // Meteor Lake has no local memory
  in.local = nullptr;
  CHECK(make_xe_facts(mtl, in, x) == XeHpgStatus::Ok && x->gt_count == 2);
  in.media.engines = nullptr;
  CHECK(refused(mtl, in));                          // half a media GT
  in.media.engines = &media_engines;
  in.media.clock.timestamp_hz = 0;
  CHECK(refused(mtl, in));
  in.media.clock.timestamp_hz = 19'200'000;
  in.media.topology = &primary;                     // the primary GT's topology passed as the media GT's
  CHECK(refused(mtl, in));
  in = good;
  in.local = nullptr;
  CHECK(refused(mtl, in));                          // Meteor Lake without its media GT
}

}  // namespace

int main() {
  test_classes();
  test_clocks();
  test_dg2();
  test_mtl();
  test_refused();
  if (g_failed) {
    printf("IntelXeHpgUapiTest: %d check(s) FAILED\n", g_failed);
    return 1;
  }
  printf("IntelXeHpgUapiTest: all passed\n");
  return 0;
}
