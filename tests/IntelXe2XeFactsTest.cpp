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
// The xe user-interface facts and configuration of Xe2Xe3.md 17 (IntelXe2XeFacts), read back through IntelMem's real DEVICE_QUERY:
// Lunar Lake, Battlemage (local memory, small BAR), Panther Lake (Xe3 L3 layout), Crescent Island (no render engine, MERT OA,
// multi-queue), the engines CCS mode hides, the queries left out without the observation ioctl, every refusal, and random fuses
// checked against invariants of the answer.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <random>
#include <vector>
#include "FakeIntelMemUser.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUapiXe.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2XeFacts.hpp"

using namespace hardware::intel_xe2;
namespace im = hardware::intel_mem;
namespace ux = hardware::intel_mem::uapi_xe;
namespace err = hardware::intel_mem::err;
using drivertest::FakeIntelMemUser;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kData = 0x10000;
constexpr uint64_t kSystem = 16ull << 30;

const Xe2PciId* first_id(Xe2Platform platform) {
  for (const Xe2PciId& row : pci_ids()) {
    if (row.platform == platform && row.subplatform == Xe2Subplatform::None) return &row;
  }
  return nullptr;
}

Xe2Identity make_identity(Xe2Platform platform, uint16_t graphics, uint16_t media) {
  Xe2Identity id;
  const Xe2PciId* pci = first_id(platform);
  id.platform = platform;
  id.device_id = pci ? pci->device : 0;
  id.pci_revision = 4;
  id.graphics = graphics_ip(graphics);
  id.graphics_step.revision = kStepB0;
  id.media = media_ip(media);
  id.media_step.revision = kStepA0 + 1;
  return id;
}

Xe2Clock clock_of(uint32_t hz) {
  Xe2Clock c;
  c.valid = true;
  c.crystal_hz = hz;
  c.reference_hz = hz;
  c.timestamp_base_ps = 52083;
  return c;
}

// A device with its two topologies, kept alive for the inputs that point at them.
struct Part {
  Xe2Identity id;
  Xe2Topology primary;
  Xe2Topology media;
  Xe2LocalMemory local;
  Xe2XeFactsInputs in;
  std::vector<uint8_t> hwconfig;

  Part(Xe2Platform platform, uint16_t graphics, uint16_t media_version, const Xe2Fuses& fuses, const Xe2Fuses& media_fuses,
       uint32_t ccs_shared = 1)
      : id(make_identity(platform, graphics, media_version)) {
    primary = compute_topology(Gt::Primary, graphics, media_version, fuses, true);
    media = compute_topology(Gt::Media, graphics, media_version, media_fuses, true);
    in.identity = id;
    in.primary.topology = &primary;
    in.primary.clock = clock_of(19200000);
    const CcsModeResult mode = compute_ccs_mode(primary.engines, ccs_shared);
    in.primary.exposed_compute = mode.ok ? mode.exposed : 0;
    in.media.topology = &media;
    in.media.clock = clock_of(38400000);
    in.system_memory_bytes = kSystem;
    in.guc_submission = true;
    in.guc_major = 1;
    in.guc_minor = 14;
    in.guc_patch = 3;
    hwconfig = {1, 0, 0, 0, 1, 0, 0, 0, 7, 0, 0, 0};
    in.hwconfig = ConstByteView(hwconfig.data(), hwconfig.size());
    in.observation = true;
    if (id.valid() && id.properties().discrete) {
      local.tile_size = 12ull << 30;
      local.usable_size = (12ull << 30) - (64ull << 20);
      local.cpu_visible_size = 256ull << 20;
      local.small_bar = true;
      in.local = &local;
    }
  }
};

Xe2Fuses lnl_fuses() {
  Xe2Fuses f;
  f.geometry_dss[0] = 0xFF;          // eight Xe-cores
  f.compute_dss[0] = 0xFF;
  f.eu_enable = 0xFF;
  f.mirror_fuse3 = (0x3u << 16) | (0xFu << 4);   // nodes 0 and 1, four banks each
  f.fuse4 = 0x1u << 16;              // ccs0
  return f;
}
Xe2Fuses media_fuses(uint32_t vdbox, uint32_t vebox) {
  Xe2Fuses f;
  f.vebox_vdbox = vdbox | (vebox << 16);
  return f;
}

// One xe query of `size` bytes (0: ask the size).
int32_t xe_query(const im::XeDeviceFacts& f, uint32_t id, uint32_t size, FakeIntelMemUser& user, uint32_t* size_out) {
  im::XeQueryRuntime rt;
  im::IntelMemCaller c;
  ux::XeDeviceQuery q{};
  q.query = id;
  q.size = size;
  q.data = kData;
  const int32_t r = im::xe_device_query(f, rt, c, &q, user);
  *size_out = q.size;
  return r;
}

// Asks the size, then reads the answer into `user` at kData. The size, or 0 on failure.
uint32_t xe_read(const im::XeDeviceFacts& f, uint32_t id, FakeIntelMemUser& user) {
  uint32_t size = 0;
  if (xe_query(f, id, 0, user, &size) != 0 || size == 0) return 0;
  user.map(kData, size);
  uint32_t again = 0;
  if (xe_query(f, id, size, user, &again) != 0) return 0;
  return size;
}

struct EngineRow {
  uint16_t cls, instance, gt;
};
std::vector<EngineRow> read_engines(const im::XeDeviceFacts& f, FakeIntelMemUser& user) {
  std::vector<EngineRow> rows;
  if (xe_read(f, ux::kDrmXeDeviceQueryEngines, user) == 0) return rows;
  const auto head = user.get<ux::XeQueryEngines>(kData);
  for (uint32_t i = 0; i < head.num_engines; ++i) {
    const auto e = user.get<ux::XeEngine>(kData + ux::kXeQueryEnginesEnginesOffset + i * sizeof(ux::XeEngine));
    rows.push_back({e.instance.engine_class, e.instance.engine_instance, e.instance.gt_id});
  }
  return rows;
}

uint64_t config_value(const im::XeDeviceFacts& f, uint32_t index, FakeIntelMemUser& user) {
  if (xe_read(f, ux::kDrmXeDeviceQueryConfig, user) == 0) return ~0ull;
  return user.get<uint64_t>(kData + ux::kXeQueryConfigInfoOffset + index * 8u);
}

struct Mask {
  uint16_t gt, type;
  std::vector<uint8_t> bytes;
};
std::vector<Mask> read_topology(const im::XeDeviceFacts& f, FakeIntelMemUser& user) {
  std::vector<Mask> masks;
  const uint32_t size = xe_read(f, ux::kDrmXeDeviceQueryGtTopology, user);
  for (uint32_t at = 0; at + sizeof(ux::XeQueryTopologyMask) <= size;) {
    const auto h = user.get<ux::XeQueryTopologyMask>(kData + at);
    Mask m{h.gt_id, h.type, std::vector<uint8_t>(h.num_bytes)};
    user.peek(kData + at + sizeof(h), m.bytes.data(), h.num_bytes);
    masks.push_back(m);
    at += sizeof(h) + h.num_bytes;
  }
  return masks;
}

const Mask* find_mask(const std::vector<Mask>& masks, uint16_t gt, uint16_t type) {
  for (const Mask& m : masks) {
    if (m.gt == gt && m.type == type) return &m;
  }
  return nullptr;
}

// --- Lunar Lake

void test_lunar_lake() {
  Part p(Xe2Platform::LunarLake, 2004, 2000, lnl_fuses(), media_fuses(0x3, 0x1));
  im::XeDeviceFacts f;
  CHECK(make_xe_facts(p.in, &f) == Xe2XeFactsStatus::Ok);
  FakeIntelMemUser user;

  // Engines: rcs0, bcs0, bcs8, ccs0 on GT 0; vcs0, vcs1, vecs0 on GT 1; no gsccs0.
  const std::vector<EngineRow> e = read_engines(f, user);
  CHECK(e.size() == 7);
  if (e.size() == 7) {
    CHECK(e[0].cls == 0 && e[0].instance == 0 && e[0].gt == 0);   // rcs0
    CHECK(e[1].cls == 1 && e[1].instance == 0 && e[1].gt == 0);   // bcs0
    CHECK(e[2].cls == 1 && e[2].instance == 1 && e[2].gt == 0);   // bcs8
    CHECK(e[3].cls == 4 && e[3].instance == 0 && e[3].gt == 0);   // ccs0
    CHECK(e[4].cls == 2 && e[4].instance == 0 && e[4].gt == 1);   // vcs0
    CHECK(e[5].cls == 2 && e[5].instance == 1 && e[5].gt == 1);   // vcs1
    CHECK(e[6].cls == 3 && e[6].instance == 0 && e[6].gt == 1);   // vecs0
  }
  const im::XeEngineFacts* vcs1 = f.find_engine(2, 1, 1);
  CHECK(vcs1 != nullptr && vcs1->mmio_base == engine(EngineId::Vcs1).base && vcs1->logical_instance == 1);
  const im::XeEngineFacts* bcs8 = f.find_engine(1, 1, 0);
  CHECK(bcs8 != nullptr && bcs8->mmio_base == engine(EngineId::Bcs8).base);

  // Regions: system memory only.
  CHECK(xe_read(f, ux::kDrmXeDeviceQueryMemRegions, user) != 0);
  const auto regions = user.get<ux::XeQueryMemRegions>(kData);
  CHECK(regions.num_mem_regions == 1);
  const auto sys = user.get<ux::XeMemRegion>(kData + ux::kXeQueryMemRegionsMemRegionsOffset);
  CHECK(sys.mem_class == 0 && sys.instance == 0 && sys.min_page_size == 4096 && sys.total_size == kSystem);

  // Config: device ID and revision, flags (low latency, no-compression, state cache, purgeable; no VRAM, no mirror), 4 KiB, 48 bits.
  const uint64_t id = config_value(f, 0, user);
  CHECK((id & 0xFFFF) == p.id.device_id && ((id >> 16) & 0xFF) == 4);
  CHECK(config_value(f, 1, user) == ((1u << 1) | (1u << 3) | (1u << 4) | (1u << 5)));
  CHECK(config_value(f, 2, user) == 4096);
  CHECK(config_value(f, 3, user) == 48);

  // GT list.
  CHECK(xe_read(f, ux::kDrmXeDeviceQueryGtList, user) != 0);
  CHECK(user.get<ux::XeQueryGtList>(kData).num_gt == 2);
  const auto g0 = user.get<ux::XeGt>(kData + ux::kXeQueryGtListGtListOffset);
  const auto g1 = user.get<ux::XeGt>(kData + ux::kXeQueryGtListGtListOffset + sizeof(ux::XeGt));
  CHECK(g0.type == ux::kDrmXeQueryGtTypeMain && g0.gt_id == 0 && g0.tile_id == 0 && g0.reference_clock == 19200000);
  CHECK(g0.ip_ver_major == 20 && g0.ip_ver_minor == 4 && g0.ip_ver_rev == kStepB0);
  CHECK(g0.near_mem_regions == 1 && g0.far_mem_regions == 0);
  CHECK(g1.type == ux::kDrmXeQueryGtTypeMedia && g1.gt_id == 1 && g1.reference_clock == 38400000);
  CHECK(g1.ip_ver_major == 20 && g1.ip_ver_minor == 0 && g1.ip_ver_rev == kStepA0 + 1);

  // Topology: GT 0 geometry/compute 12 bytes (three fuse words), L3 8 bytes (banks 0 to 7), SIMD16 EU 4 bytes; GT 1 empty masks.
  const std::vector<Mask> m = read_topology(f, user);
  CHECK(m.size() == 7);
  const Mask* geo = find_mask(m, 0, ux::kDrmXeTopoDssGeometry);
  CHECK(geo && geo->bytes.size() == 12 && geo->bytes[0] == 0xFF && geo->bytes[1] == 0);
  const Mask* l3 = find_mask(m, 0, ux::kDrmXeTopoL3Bank);
  CHECK(l3 && l3->bytes.size() == 8 && l3->bytes[0] == 0xFF && l3->bytes[1] == 0);
  const Mask* eu = find_mask(m, 0, ux::kDrmXeTopoSimd16EuPerDss);
  CHECK(eu && eu->bytes.size() == 4 && eu->bytes[0] == 0xFF && eu->bytes[1] == 0);
  CHECK(find_mask(m, 0, ux::kDrmXeTopoEuPerDss) == nullptr);
  CHECK(find_mask(m, 1, ux::kDrmXeTopoL3Bank) == nullptr);
  const Mask* mgeo = find_mask(m, 1, ux::kDrmXeTopoDssGeometry);
  CHECK(mgeo && mgeo->bytes.size() == 4 && mgeo->bytes[0] == 0);

  // hwconfig, uC versions, PXP.
  CHECK(xe_read(f, ux::kDrmXeDeviceQueryHwconfig, user) == p.hwconfig.size());
  CHECK(user.get<uint8_t>(kData + 8) == 7);
  user.map(kData, sizeof(ux::XeQueryUcFwVersion));
  ux::XeQueryUcFwVersion uc{};
  uc.uc_type = ux::kXeQueryUcTypeGucSubmission;
  user.put(kData, uc);
  uint32_t size = 0;
  CHECK(xe_query(f, ux::kDrmXeDeviceQueryUcFwVersion, sizeof(uc), user, &size) == 0);
  uc = user.get<ux::XeQueryUcFwVersion>(kData);
  CHECK(uc.major_ver == 1 && uc.minor_ver == 14 && uc.patch_ver == 3);
  uc = ux::XeQueryUcFwVersion{};
  uc.uc_type = ux::kXeQueryUcTypeHuc;
  user.put(kData, uc);
  CHECK(xe_query(f, ux::kDrmXeDeviceQueryUcFwVersion, sizeof(uc), user, &size) == -err::kNoDev);
  user.map(kData, sizeof(ux::XeQueryPxpStatus));
  CHECK(xe_query(f, ux::kDrmXeDeviceQueryPxpStatus, sizeof(ux::XeQueryPxpStatus), user, &size) == -err::kNoDev);

  // OA units: OAG (render and compute), OAM SAG (no engines), SCMI 0 (the video engines).
  CHECK(xe_read(f, ux::kDrmXeDeviceQueryOaUnits, user) != 0);
  CHECK(user.get<ux::XeQueryOaUnits>(kData).num_oa_units == 3);
  uint64_t at = kData + ux::kXeQueryOaUnitsOaUnitsOffset;
  const auto oag = user.get<ux::XeOaUnit>(at);
  CHECK(oag.oa_unit_id == 0 && oag.oa_unit_type == ux::kDrmXeOaUnitTypeOag && oag.gt_id == 0 && oag.num_engines == 2);
  CHECK(oag.oa_timestamp_freq == 19200000 && oag.capabilities == xe_oa_capabilities());
  CHECK((oag.capabilities & ux::kDrmXeOaCapsSyncs) == 0 && (oag.capabilities & ux::kDrmXeOaCapsOaBufferSize) != 0);
  const auto oag_e1 = user.get<ux::XeEngineClassInstance>(at + ux::kXeOaUnitEciOffset + 8);
  CHECK(oag_e1.engine_class == 4 && oag_e1.engine_instance == 0 && oag_e1.gt_id == 0);
  at += ux::kXeOaUnitEciOffset + 8 * oag.num_engines;
  const auto sag = user.get<ux::XeOaUnit>(at);
  CHECK(sag.oa_unit_id == 1 && sag.oa_unit_type == ux::kDrmXeOaUnitTypeOamSag && sag.gt_id == 1 && sag.num_engines == 0);
  CHECK(sag.oa_timestamp_freq == 38400000);
  at += ux::kXeOaUnitEciOffset;
  const auto scmi = user.get<ux::XeOaUnit>(at);
  CHECK(scmi.oa_unit_id == 2 && scmi.oa_unit_type == ux::kDrmXeOaUnitTypeOam && scmi.num_engines == 3);
  const auto scmi_e2 = user.get<ux::XeEngineClassInstance>(at + ux::kXeOaUnitEciOffset + 16);
  CHECK(scmi_e2.engine_class == 3 && scmi_e2.engine_instance == 0 && scmi_e2.gt_id == 1);

  // EU stall.
  CHECK(xe_read(f, ux::kDrmXeDeviceQueryEuStall, user) == sizeof(ux::XeQueryEuStall) + 7 * 8);
  const auto st = user.get<ux::XeQueryEuStall>(kData);
  CHECK(st.record_size == 64 && st.per_xecore_buf_size == 512 * 1024 && st.num_sampling_rates == 7);
  CHECK(user.get<uint64_t>(kData + ux::kXeQueryEuStallSamplingRatesOffset) == 251);
  CHECK(user.get<uint64_t>(kData + ux::kXeQueryEuStallSamplingRatesOffset + 48) == 1757);

  // Without the observation ioctl: no OA units, no EU stall.
  p.in.observation = false;
  CHECK(make_xe_facts(p.in, &f) == Xe2XeFactsStatus::Ok);
  CHECK(xe_read(f, ux::kDrmXeDeviceQueryOaUnits, user) == sizeof(ux::XeQueryOaUnits));
  CHECK(user.get<ux::XeQueryOaUnits>(kData).num_oa_units == 0);
  CHECK(xe_query(f, ux::kDrmXeDeviceQueryEuStall, 0, user, &size) == -err::kNoDev);

  // Without GuC submission: no low-latency flag, the GuC version query is ENODEV.
  p.in.guc_submission = false;
  CHECK(make_xe_facts(p.in, &f) == Xe2XeFactsStatus::Ok);
  CHECK((config_value(f, 1, user) & (1u << 1)) == 0);
  user.map(kData, sizeof(ux::XeQueryUcFwVersion));
  uc = ux::XeQueryUcFwVersion{};
  user.put(kData, uc);
  CHECK(xe_query(f, ux::kDrmXeDeviceQueryUcFwVersion, sizeof(uc), user, &size) == -err::kNoDev);
}

// --- CCS mode: with four compute engines shared by two, users see ccs0 and ccs1 only (7.6).

void test_ccs_mode() {
  Xe2Fuses fuses = lnl_fuses();
  fuses.fuse4 = 0xFu << 16;
  Part p(Xe2Platform::LunarLake, 2004, 2000, fuses, media_fuses(0x1, 0x1), 2);
  im::XeDeviceFacts f;
  CHECK(make_xe_facts(p.in, &f) == Xe2XeFactsStatus::Ok);
  CHECK(f.class_instances(4, 0) == 2);
  CHECK(f.find_engine(4, 1, 0) != nullptr && f.find_engine(4, 2, 0) == nullptr);
  uint16_t instance = 0;
  CHECK(xe_engine_instance(p.in, EngineId::Ccs1, &instance) && instance == 1);
  CHECK(!xe_engine_instance(p.in, EngineId::Ccs2, &instance));
  CHECK(!xe_engine_instance(p.in, EngineId::Gsccs0, &instance));
  CHECK((xe_user_engines(p.in) & engine_bit(EngineId::Ccs3)) == 0);
  // The OAG unit lists only the exposed compute engines.
  CHECK(f.oa_units[0].engine_count == 3);
  im::XeEngineClass c;
  CHECK(!xe_engine_class(EngineId::Gsccs0, &c));
  CHECK(xe_engine_class(EngineId::Vecs2, &c) && c == im::XeEngineClass::VideoEnhance);
}

// --- Battlemage: local memory, small BAR, near and far regions, the discrete OAM split.

void test_battlemage() {
  Xe2Fuses fuses = lnl_fuses();
  fuses.geometry_dss[0] = 0xFFFFFFFF;
  fuses.geometry_dss[1] = 0x3;
  fuses.compute_dss[0] = 0xFFFFFFFF;
  fuses.compute_dss[1] = 0x3;
  fuses.mirror_fuse3 = (0xFFFFu << 16) | (0xFu << 4);   // 16 nodes: 64 banks
  Part p(Xe2Platform::Battlemage, 2001, 1301, fuses, media_fuses(0x3, 0x3));
  im::XeDeviceFacts f;
  CHECK(make_xe_facts(p.in, &f) == Xe2XeFactsStatus::Ok);
  FakeIntelMemUser user;
  CHECK(xe_read(f, ux::kDrmXeDeviceQueryMemRegions, user) != 0);
  CHECK(user.get<ux::XeQueryMemRegions>(kData).num_mem_regions == 2);
  const auto vram = user.get<ux::XeMemRegion>(kData + ux::kXeQueryMemRegionsMemRegionsOffset + sizeof(ux::XeMemRegion));
  CHECK(vram.mem_class == 1 && vram.instance == 1 && vram.min_page_size == 4096);
  CHECK(vram.total_size == p.local.usable_size && vram.cpu_visible_size == (256ull << 20));
  CHECK((config_value(f, 1, user) & 1u) == 1u);
  CHECK(xe_read(f, ux::kDrmXeDeviceQueryGtList, user) != 0);
  const auto g0 = user.get<ux::XeGt>(kData + ux::kXeQueryGtListGtListOffset);
  CHECK(g0.near_mem_regions == 2 && g0.far_mem_regions == 1);
  const std::vector<Mask> m = read_topology(f, user);
  const Mask* l3 = find_mask(m, 0, ux::kDrmXeTopoL3Bank);
  CHECK(l3 && l3->bytes.size() == 8 && l3->bytes[0] == 0xFF && l3->bytes[7] == 0xFF);
  const Mask* geo = find_mask(m, 0, ux::kDrmXeTopoDssGeometry);
  CHECK(geo && geo->bytes[3] == 0xFF && geo->bytes[4] == 0x3);
  // SAG, SCMI 0 and SCMI 1 on the media GT; the video engines split between the two SCMI units (13.2.1).
  CHECK(f.oa_unit_count == 4);
  CHECK(f.oa_units[2].engine_count + f.oa_units[3].engine_count == 4);
  // A visible part larger than the usable memory is cut to it.
  p.local.cpu_visible_size = p.local.usable_size * 2;
  CHECK(make_xe_facts(p.in, &f) == Xe2XeFactsStatus::Ok);
  CHECK(f.regions[1].cpu_visible_size == p.local.usable_size);
  // The configuration: bind-time decompression needs flat CCS left on by the firmware.
  CHECK(make_xe_config(p.id, true, true).has_flat_ccs);
  CHECK(!make_xe_config(p.id, false, true).has_flat_ccs);
}

// --- Panther Lake: 32 banks per node (7.4).

void test_panther_lake() {
  Xe2Fuses fuses = lnl_fuses();
  fuses.mirror_fuse3 = (0x5u << 16);   // nodes 0 and 2
  fuses.l3bank_enable = 0x0000F00F;
  Part p(Xe2Platform::PantherLake, 3000, 3000, fuses, media_fuses(0x1, 0x1));
  im::XeDeviceFacts f;
  CHECK(make_xe_facts(p.in, &f) == Xe2XeFactsStatus::Ok);
  FakeIntelMemUser user;
  const std::vector<Mask> m = read_topology(f, user);
  const Mask* l3 = find_mask(m, 0, ux::kDrmXeTopoL3Bank);
  CHECK(l3 && l3->bytes.size() == 12);
  if (l3 && l3->bytes.size() == 12) {
    CHECK(l3->bytes[0] == 0x0F && l3->bytes[1] == 0xF0 && l3->bytes[4] == 0 && l3->bytes[8] == 0x0F && l3->bytes[9] == 0xF0);
  }
  // A node beyond what XeTopologyMask holds (32 bytes = 8 nodes) is refused, not cut.
  Part far(Xe2Platform::PantherLake, 3000, 3000, [] {
    Xe2Fuses x = lnl_fuses();
    x.mirror_fuse3 = 0x8001u << 16;
    x.l3bank_enable = 1;
    return x;
  }(), media_fuses(0x1, 0x1));
  im::XeDeviceFacts g;
  CHECK(make_xe_facts(far.in, &g) == Xe2XeFactsStatus::NoSpace);
  CHECK(!make_xe_config(p.id, true, true).multi_queue);
}

// --- Crescent Island: no render engine, eight copy engines from the service fuse, MERT OA, multi-queue.

void test_crescent_island() {
  Xe2Fuses fuses = lnl_fuses();
  fuses.geometry_dss[3] = 0x1;
  fuses.service_copy_enable = 0xFF;
  fuses.fuse4 = 0x3u << 16;
  fuses.l3bank_enable = 0xFFFF;
  Part p(Xe2Platform::CrescentIsland, 3511, 3503, fuses, media_fuses(0x1, 0x1));
  im::XeDeviceFacts f;
  CHECK(make_xe_facts(p.in, &f) == Xe2XeFactsStatus::Ok);
  CHECK(f.class_instances(0, 0) == 0 && f.class_instances(1, 0) == 8 && f.class_instances(4, 0) == 1);
  CHECK(!f.disable_state_cache_fix && f.va_bits == p.id.properties().va_bits);
  FakeIntelMemUser user;
  const std::vector<Mask> m = read_topology(f, user);
  const Mask* geo = find_mask(m, 0, ux::kDrmXeTopoDssGeometry);
  CHECK(geo && geo->bytes.size() == 16 && geo->bytes[12] == 1);
  const Mask* l3 = find_mask(m, 0, ux::kDrmXeTopoL3Bank);
  CHECK(l3 && l3->bytes.size() == 4 && l3->bytes[1] == 0xFF);
  bool mert = false;
  for (uint32_t i = 0; i < f.oa_unit_count; ++i) mert |= f.oa_units[i].oa_unit_type == ux::kDrmXeOaUnitTypeMert;
  CHECK(mert);
  const im::XeDeviceConfig c = make_xe_config(p.id, true, true);
  CHECK(c.multi_queue && c.has_uc && !c.page_faults && c.timeslice_default_us == 1000);
  CHECK(c.parallel_class_mask == ((1u << 2) | (1u << 3)));
  CHECK(!make_xe_config(p.id, true, false).has_uc);
}

// --- Refusals.

void test_refusals() {
  Part p(Xe2Platform::LunarLake, 2004, 2000, lnl_fuses(), media_fuses(0x1, 0x1));
  im::XeDeviceFacts f;
  f.pci_device_id = 0x1234;
  CHECK(make_xe_facts(p.in, nullptr) == Xe2XeFactsStatus::BadArgument);
  Xe2XeFactsInputs bad = p.in;
  bad.identity = Xe2Identity{};
  CHECK(make_xe_facts(bad, &f) == Xe2XeFactsStatus::BadArgument);
  bad = p.in;
  bad.primary.topology = nullptr;
  CHECK(make_xe_facts(bad, &f) == Xe2XeFactsStatus::BadArgument);
  bad = p.in;
  bad.primary.clock.valid = false;
  CHECK(make_xe_facts(bad, &f) == Xe2XeFactsStatus::BadArgument);
  bad = p.in;
  bad.media.clock.reference_hz = 0;
  CHECK(make_xe_facts(bad, &f) == Xe2XeFactsStatus::BadArgument);
  bad = p.in;
  bad.media.topology = &p.primary;   // the primary GT's topology given as the media GT's
  CHECK(make_xe_facts(bad, &f) == Xe2XeFactsStatus::BadArgument);
  bad = p.in;
  bad.local = &p.local;              // local memory on an integrated part
  CHECK(make_xe_facts(bad, &f) == Xe2XeFactsStatus::BadArgument);
  CHECK(f.pci_device_id == 0x1234);  // untouched by every refusal
  Part bmg(Xe2Platform::Battlemage, 2001, 1301, lnl_fuses(), media_fuses(0x1, 0x1));
  bmg.in.local = nullptr;            // a discrete part without its local memory
  CHECK(make_xe_facts(bmg.in, &f) == Xe2XeFactsStatus::BadArgument);
  // A media GT that did not come up is left out.
  bad = p.in;
  bad.media.topology = nullptr;
  CHECK(make_xe_facts(bad, &f) == Xe2XeFactsStatus::Ok);
  CHECK(f.gt_count == 1 && f.class_instances(2, 1) == 0 && f.oa_unit_count == 1);
  Xe2Topology empty = p.primary;
  empty.dss_words = 0;
  im::XeGtFacts gt;
  CHECK(xe_topology_masks(empty, 2004, &gt) == Xe2XeFactsStatus::BadArgument);
  CHECK(strcmp(xe_facts_status_name(Xe2XeFactsStatus::NoSpace), "no space") == 0);
}

// --- Random fuses: whatever the fuses, the answer is consistent with them.

void test_random_fuses() {
  std::mt19937 rng(20261230);
  struct Ver {
    Xe2Platform p;
    uint16_t g, m;
  };
  const Ver vers[] = {{Xe2Platform::LunarLake, 2004, 2000}, {Xe2Platform::Battlemage, 2001, 1301},
                      {Xe2Platform::PantherLake, 3000, 3000}, {Xe2Platform::NovaLakeP, 3510, 3500},
                      {Xe2Platform::CrescentIsland, 3511, 3503}};
  for (int iter = 0; iter < 400; ++iter) {
    const Ver& v = vers[iter % 5];
    Xe2Fuses fuses;
    for (uint32_t w = 0; w < kMaxDssWords; ++w) {
      fuses.geometry_dss[w] = rng();
      fuses.compute_dss[w] = rng();
    }
    fuses.eu_enable = rng();
    fuses.mirror_fuse3 = rng() & ~(0xFF00u << 16);   // nodes 0 to 7, which fit any layout
    fuses.l3bank_enable = rng();
    fuses.fuse4 = rng();
    fuses.service_copy_enable = rng();
    Part p(v.p, v.g, v.m, fuses, media_fuses(rng() & 0xFF, rng() & 0xF), 1);
    im::XeDeviceFacts f;
    if (make_xe_facts(p.in, &f) != Xe2XeFactsStatus::Ok) {
      printf("refused %u: %s\n", v.g, xe_facts_status_name(make_xe_facts(p.in, &f)));
      CHECK(!"random fuses refused");
      continue;
    }
    CHECK(f.engine_count == static_cast<uint32_t>(__builtin_popcount(xe_user_engines(p.in))));
    // Every engine's instance is unique within its class and GT, and they count up from 0.
    for (uint32_t i = 0; i < f.engine_count; ++i) {
      const im::XeEngineFacts& e = f.engines[i];
      CHECK(e.instance < f.class_instances(static_cast<uint16_t>(e.engine_class), e.gt_id));
      CHECK(f.find_engine(static_cast<uint16_t>(e.engine_class), e.instance, e.gt_id) == &e);
    }
    // Every OA engine is a reported engine.
    for (uint32_t u = 0; u < f.oa_unit_count; ++u) {
      for (uint32_t k = 0; k < f.oa_units[u].engine_count; ++k) {
        const ux::XeEngineClassInstance& eci = f.oa_units[u].engines[k];
        CHECK(f.find_engine(eci.engine_class, eci.engine_instance, eci.gt_id) != nullptr);
      }
    }
    // The topology masks read back the fuse words.
    FakeIntelMemUser user;
    const std::vector<Mask> m = read_topology(f, user);
    const Mask* geo = find_mask(m, 0, ux::kDrmXeTopoDssGeometry);
    CHECK(geo && geo->bytes.size() == 4u * p.primary.dss_words);
    if (geo && geo->bytes.size() >= 4) {
      uint32_t w0 = 0;
      memcpy(&w0, geo->bytes.data(), 4);
      CHECK(w0 == p.primary.geometry_dss[0]);
    }
    const Mask* eu = find_mask(m, 0, ux::kDrmXeTopoSimd16EuPerDss);
    CHECK(eu && eu->bytes[0] == p.primary.eu_mask);
    CHECK(f.eu_stall.supported == (p.primary.dss_count() != 0));
  }
}

}  // namespace

int main() {
  test_lunar_lake();
  test_ccs_mode();
  test_battlemage();
  test_panther_lake();
  test_crescent_island();
  test_refusals();
  test_random_fuses();
  if (g_failed) {
    printf("IntelXe2XeFactsTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelXe2XeFactsTest: all passed\n");
  return 0;
}
