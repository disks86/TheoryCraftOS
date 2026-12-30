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

// Host test of the xe observation interface of the OA units (IntelXeHpgOaUapi.cpp, XeHPG.md 13.3 and 17.2, MemoryAndSubmission.UapiXe.md):
// the format values and which platform takes which, the registers a metric set may write on DG2 and Meteor Lake, UUIDs, the OA units of
// the query on DG2 and Meteor Lake, ADD_CONFIG / REMOVE_CONFIG with every refusal (privileges, unreadable memory at every place,
// extensions, empty lists, UUIDs, registers, duplicates) and id reuse, the STREAM_OPEN properties with every rule of the open and every
// refusal (each property's limits, the chain's length and links, queues, privileges, engines, formats, report counts, syncs, metric
// sets), the CONFIG properties of a running stream, and four threads adding and removing metric sets.
#include <stdio.h>
#include <string.h>
#include <map>
#include <set>
#include <thread>
#include <vector>
#define XEHPG_TEST_RIG
#include "DmaArena.hpp"
#include "FakeIntelXeHpgGt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgOaUapi.hpp"

using namespace hardware::intel_xehpg;
using hardware::intel_mem::IntelMemCaller;
using hardware::intel_mem::XeDeviceFacts;
using hardware::intel_mem::XeEngineClass;
using hardware::intel_mem::XeEngineFacts;
using hardware::intel_mem::XeGtFacts;
namespace err = hardware::intel_mem::err;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

constexpr int32_t kEaddrinuse = 98;
drivertest::FakeDriverTime g_time;

XeHpgIdentity dg2() {
  XeHpgIdentity id;
  if (identify(0x56A0, 8, nullptr, &id) != XeHpgStatus::Ok) printf("identify failed\n");
  return id;
}
XeHpgIdentity mtl(xehpgtest::FakeXeHpgBar0& bar0) {
  bar0.configure_mtl(70);
  XeHpgIdentity id;
  if (identify(0x7D55, 0, &bar0.regs, &id) != XeHpgStatus::Ok) printf("identify failed\n");
  return id;
}

// User memory: one region at kBase; everything else is unmapped. Thread-safe for reads after setup.
constexpr uint64_t kBase = 0x10000;
struct UserMemory final : hardware::intel_mem::IIntelMemUserMemory {
  std::vector<uint8_t> bytes = std::vector<uint8_t>(1 << 20);
  uint64_t cursor = 0;
  bool read(uint64_t address, ByteView out) override {
    if (address < kBase || address - kBase > bytes.size() || out.size() > bytes.size() - (address - kBase)) return false;
    memcpy(out.data(), bytes.data() + (address - kBase), out.size());
    return true;
  }
  bool write(uint64_t address, ConstByteView in) override {
    if (address < kBase || address - kBase > bytes.size() || in.size() > bytes.size() - (address - kBase)) return false;
    memcpy(bytes.data() + (address - kBase), in.data(), in.size());
    return true;
  }
  uint64_t put(const void* data, uint64_t size) {
    const uint64_t at = kBase + cursor;
    memcpy(bytes.data() + cursor, data, size);
    cursor += (size + 63) & ~63ull;
    return at;
  }
  // An extension chain of set-property links in the given order; returns the first link's address.
  struct Prop {
    uint32_t property;
    uint64_t value;
    uint32_t name = 0, pad = 0, ext_pad = 0;
  };
  uint64_t chain(const std::vector<Prop>& props) {
    std::vector<uint64_t> at(props.size());
    for (size_t i = 0; i < props.size(); ++i) at[i] = kBase + cursor + i * 64;
    for (size_t i = 0; i < props.size(); ++i) {
      hardware::intel_mem::uapi_xe::XeExtSetProperty p{};
      p.base.next_extension = i + 1 < props.size() ? at[i + 1] : 0;
      p.base.name = props[i].name;
      p.base.pad = props[i].ext_pad;
      p.property = props[i].property;
      p.pad = props[i].pad;
      p.value = props[i].value;
      memcpy(bytes.data() + (at[i] - kBase), &p, sizeof(p));
    }
    cursor += props.size() * 64;
    return props.empty() ? 0 : at[0];
  }
  uint64_t config(const char* uuid, const std::vector<uint32_t>& pairs, uint64_t extensions = 0, int64_t n_regs = -1, uint64_t regs = 1) {
    hardware::intel_mem::uapi_xe::XeOaConfig c{};
    c.extensions = extensions;
    memcpy(c.uuid, uuid, 36);
    c.n_regs = n_regs < 0 ? static_cast<uint32_t>(pairs.size() / 2) : static_cast<uint32_t>(n_regs);
    c.regs_ptr = regs == 1 ? (pairs.empty() ? 0 : put(pairs.data(), pairs.size() * 4)) : regs;
    return put(&c, sizeof(c));
  }
  uint64_t u64(uint64_t v) { return put(&v, 8); }
};

const char* kUuid1 = "01234567-89ab-cdef-0123-456789ABCDEF";
const char* kUuid2 = "11111111-2222-3333-4444-555555555555";

XeEngineFacts engine(XeEngineClass c, uint16_t instance, uint16_t gt, uint16_t logical) {
  XeEngineFacts e;
  e.engine_class = c;
  e.instance = instance;
  e.gt_id = gt;
  e.logical_instance = logical;
  return e;
}

// DG2: RCS0, BCS0, VCS0, VCS1 (logical 0, 1), VECS0, CCS0 on GT 0. Meteor Lake: RCS0, BCS0, CCS0 on GT 0; VCS0, VCS2 and VECS0 on GT 1.
XeDeviceFacts facts(bool media) {
  XeDeviceFacts f;
  XeGtFacts g;
  g.gt_id = 0;
  (void)f.add_gt(g);
  (void)f.add_engine(engine(XeEngineClass::Render, 0, 0, 0));
  (void)f.add_engine(engine(XeEngineClass::Copy, 0, 0, 0));
  if (!media) {
    (void)f.add_engine(engine(XeEngineClass::VideoDecode, 0, 0, 0));
    (void)f.add_engine(engine(XeEngineClass::VideoDecode, 1, 0, 1));
    (void)f.add_engine(engine(XeEngineClass::VideoEnhance, 0, 0, 0));
  }
  (void)f.add_engine(engine(XeEngineClass::Compute, 0, 0, 0));
  if (media) {
    g.gt_id = 1;
    (void)f.add_gt(g);
    (void)f.add_engine(engine(XeEngineClass::VideoDecode, 0, 1, 0));
    (void)f.add_engine(engine(XeEngineClass::VideoDecode, 1, 1, 1));
    (void)f.add_engine(engine(XeEngineClass::VideoEnhance, 0, 1, 0));
  }
  return f;
}

struct Queues final : IXeHpgOaQueueLookup {
  std::map<uint64_t, XeHpgOaQueue> queues;
  bool find_queue(uint64_t id, XeHpgOaQueue* out) override {
    auto it = queues.find(id);
    if (it == queues.end()) return false;
    *out = it->second;
    return true;
  }
};

const IntelMemCaller kRoot{false, false, true, false};
const IntelMemCaller kUser{};

void test_formats_and_registers() {
  const XeHpgIdentity d = dg2();
  xehpgtest::FakeXeHpgBar0 bar0(g_time);
  const XeHpgIdentity m = mtl(bar0);
  // Values: type | counter select << 8.
  CHECK(xe_oa_format_value(OaFormat::A24u40_A14u32_B8_C8) == 0x500);
  CHECK(xe_oa_format_value(OaFormat::A32u40_A4u32_B8_C8) == 0x501);
  CHECK(xe_oa_format_value(OaFormat::A24u64_B8_C8) == 0x103);
  CHECK(xe_oa_format_value(OaFormat::A22u32_R2u32_B8_C8) == 0x203);
  CHECK(xe_oa_format_value(OaFormat::Mpec8u64_B8_C8) == 0x104);
  CHECK(xe_oa_format_value(OaFormat::Mpec8u32_B8_C8) == 0x204);
  CHECK(xe_oa_format_value(static_cast<OaFormat>(9)) == ~0ull);
  OaFormat f{};
  for (uint32_t i = 0; i < kOaFormatCount; ++i) {
    const OaFormat want = static_cast<OaFormat>(i);
    const bool mpec = want == OaFormat::Mpec8u64_B8_C8 || want == OaFormat::Mpec8u32_B8_C8;
    CHECK(decode_xe_oa_format(m, xe_oa_format_value(want), &f) && f == want);
    CHECK(decode_xe_oa_format(d, xe_oa_format_value(want), &f) == !mpec);
    CHECK(xe_oa_unit_takes_format(xe_oa::kUnitTypeOag, want) == !mpec);
    CHECK(xe_oa_unit_takes_format(xe_oa::kUnitTypeOam, want) == mpec);
    CHECK(!xe_oa_unit_takes_format(7, want));
  }
  CHECK(!decode_xe_oa_format(d, 0x500 | 1u << 16, &f));   // a counter size
  CHECK(!decode_xe_oa_format(d, 0x500 | 1u << 24, &f));   // a B/C report
  CHECK(!decode_xe_oa_format(d, 0x700, &f));              // the Gen12 C4_B8 is not this family's
  CHECK(!decode_xe_oa_format(d, 0x502, &f));              // PEC: Xe2
  CHECK(!decode_xe_oa_format(XeHpgIdentity(), 0x500, &f));

  // Registers: the flexible EU counters, the B counters (OAG and OAM), the multiplexer per platform.
  for (uint32_t r : {0xe458u, 0xe558u, 0xe658u, 0xe758u, 0xe45cu, 0xe55cu, 0xe65cu}) CHECK(oa_config_register_valid(d, r, 0) && oa_config_register_valid(m, r, 0));
  for (uint32_t r : {0xdc48u, 0xdd00u, 0xdd48u, 0x2b2cu, 0xd900u, 0xd97cu, 0xdc00u, 0xdc40u, 0xdc44u, 0x393000u, 0x39307cu, 0x393200u, 0x39323cu})
    CHECK(oa_config_register_valid(d, r, 0) && oa_config_register_valid(m, r, 0));
  for (uint32_t r : {0xdd4cu, 0xdcfcu, 0x2b28u, 0x393080u, 0x393240u, 0xe459u, 0x0u, 0xdaf4u, 0x9880u, 0x988cu})
    CHECK(!oa_config_register_valid(d, r, 0) && !oa_config_register_valid(m, r, 0));
  for (uint32_t r : {0x0d00u, 0x0d04u, 0x0d0cu, 0x0d2cu, 0x9840u, 0x9884u, 0x9888u}) CHECK(oa_config_register_valid(d, r, 0) && oa_config_register_valid(m, r, 0));
  CHECK(oa_config_register_valid(d, 0x20cc, 1) && !oa_config_register_valid(m, 0x20cc, 1));      // WAIT_FOR_RC6_EXIT: below 12.70
  CHECK(!oa_config_register_valid(d, 0x38d100, 1) && oa_config_register_valid(m, 0x38d100, 1));  // VISACTL: 12.70 and later
  CHECK(oa_config_register_valid(m, 0x38d114, 1) && !oa_config_register_valid(m, 0x38d118, 1));
  CHECK(!oa_config_register_valid(d, 0x0d08, 0));

  // UUIDs.
  CHECK(oa_uuid_valid(ConstByteView(reinterpret_cast<const uint8_t*>(kUuid1), 36)));
  const char* bad[] = {"01234567-89ab-cdef-0123-456789abcdeg", "0123456789ab-cdef-0123-456789abcdef0", "01234567-89ab-cdef-0123_456789abcdef",
                       "-1234567-89ab-cdef-0123-456789abcdef"};
  for (const char* b : bad) CHECK(!oa_uuid_valid(ConstByteView(reinterpret_cast<const uint8_t*>(b), 36)));
  CHECK(!oa_uuid_valid(ConstByteView(reinterpret_cast<const uint8_t*>(kUuid1), 35)));
}

void test_units() {
  const XeHpgIdentity d = dg2();
  XeHpgOaUnits u;
  CHECK(xe_oa_units(d, facts(false), 100'000'000, 0, &u) == XeHpgStatus::Ok);
  CHECK(u.count == 1 && u.find(0) == &u.units[0] && u.find(1) == nullptr);
  const hardware::intel_mem::XeOaUnitFacts& oag = u.units[0].facts;
  CHECK(oag.oa_unit_id == 0 && oag.oa_unit_type == xe_oa::kUnitTypeOag && oag.gt_id == 0 && oag.oa_timestamp_freq == 100'000'000);
  CHECK(oag.capabilities == 0x3F && u.units[0].unit == OaUnit::Oag && u.units[0].gt == GtKind::Primary);
  // Render and compute only; DG2's video engines sit on GT 0 but have no OA unit on this family.
  CHECK(oag.engine_count == 2 && oag.engines[0].engine_class == 0 && oag.engines[1].engine_class == 4 && oag.engines[1].gt_id == 0);

  xehpgtest::FakeXeHpgBar0 bar0(g_time);
  const XeHpgIdentity m = mtl(bar0);
  CHECK(xe_oa_units(m, facts(true), 19'200'000, 38'400'000, &u) == XeHpgStatus::Ok);
  CHECK(u.count == 2);
  const hardware::intel_mem::XeOaUnitFacts& oam = u.units[1].facts;
  CHECK(oam.oa_unit_id == 1 && oam.oa_unit_type == xe_oa::kUnitTypeOam && oam.gt_id == 1 && oam.oa_timestamp_freq == 38'400'000);
  CHECK(u.units[1].unit == OaUnit::OamSag && u.units[1].gt == GtKind::Media && oam.capabilities == 0x3F);
  CHECK(oam.engine_count == 3 && oam.engines[0].engine_class == 2 && oam.engines[1].engine_instance == 1 && oam.engines[2].engine_class == 3 &&
        oam.engines[2].gt_id == 1);
  CHECK(u.units[0].facts.engine_count == 2 && u.units[0].facts.oa_timestamp_freq == 19'200'000);

  // Refusals.
  CHECK(xe_oa_units(XeHpgIdentity(), facts(false), 1, 1, &u) == XeHpgStatus::BadArgument && u.count == 0);
  CHECK(xe_oa_units(m, facts(false), 1, 1, &u) == XeHpgStatus::BadArgument);   // no GT 1
  CHECK(xe_oa_units(d, XeDeviceFacts(), 1, 1, &u) == XeHpgStatus::BadArgument);
  XeDeviceFacts many = facts(false);
  for (uint16_t i = 0; i < 16; ++i) (void)many.add_engine(engine(XeEngineClass::Compute, i + 1, 0, i + 1));
  CHECK(xe_oa_units(d, many, 1, 1, &u) == XeHpgStatus::NoSpace);
}

void test_configs() {
  drivertest::DmaArena arena;
  const XeHpgIdentity d = dg2();
  XeHpgOaConfigs configs(arena, d);
  UserMemory user;
  const std::vector<uint32_t> regs = {0xe458, 1, 0xdc48, 2, 0x9888, 3, 0x20cc, 4};
  const uint64_t good = user.config(kUuid1, regs);
  // Privileges: perfmon while the paranoid setting is on.
  CHECK(configs.paranoid());
  CHECK(configs.add(user, kUser, good) == -err::kAccess && configs.count() == 0);
  CHECK(configs.add(user, kRoot, good) == 1);
  configs.set_paranoid(false);
  CHECK(configs.add(user, kUser, user.config(kUuid2, regs)) == 2);
  configs.set_paranoid(true);
  // The set holds the pairs in order.
  SharedPointer<XeHpgOaMetricSet> one = configs.find(1);
  CHECK(one && one->id == 1 && one->registers.count() == 4 && one->registers[3].offset == 0x20cc && one->registers[3].value == 4);
  CHECK(memcmp(one->uuid, kUuid1, 36) == 0 && one->uuid[36] == 0);
  CHECK(!configs.find(0) && !configs.find(3) && !configs.find(1ull << 32 | 1));
  // Duplicate UUID.
  CHECK(configs.add(user, kRoot, user.config(kUuid1, regs)) == -kEaddrinuse);
  // Refusals.
  CHECK(configs.add(user, kRoot, 0x1000) == -err::kFault);
  CHECK(configs.add(user, kRoot, kBase + (1 << 20) - 8) == -err::kFault);
  CHECK(configs.add(user, kRoot, user.config("21111111-2222-3333-4444-555555555555", regs, 0x2000)) == -err::kInval);   // extensions
  CHECK(configs.add(user, kRoot, user.config("31111111-2222-3333-4444-555555555555", {}, 0, 0, 0)) == -err::kInval);   // no registers
  CHECK(configs.add(user, kRoot, user.config("41111111-2222-3333-4444-555555555555", regs, 0, 0)) == -err::kInval);    // n_regs 0
  CHECK(configs.add(user, kRoot, user.config("5111111-12222-3333-4444-555555555555", regs)) == -err::kInval);          // UUID
  CHECK(configs.add(user, kRoot, user.config("61111111-2222-3333-4444-555555555555", {0xe458, 1, 0xdaf4, 0})) == -err::kInval);
  CHECK(configs.add(user, kRoot, user.config("71111111-2222-3333-4444-555555555555", regs, 0, -1, 0x1000)) == -err::kFault);   // pairs unmapped
  // Pairs that run off the mapped memory part-way (past the first 64-pair chunk): the first 100 are valid.
  for (uint32_t i = 0; i < 100; ++i) {
    const uint32_t pair[2] = {0xe458, i};
    memcpy(user.bytes.data() + (1 << 20) - 100 * 8 + i * 8, pair, 8);
  }
  CHECK(configs.add(user, kRoot, user.config("81111111-2222-3333-4444-555555555555", {}, 0, 200, kBase + (1 << 20) - 100 * 8)) == -err::kFault);
  CHECK(configs.add(user, kRoot, user.config("91111111-2222-3333-4444-555555555555", {}, 0, 3, ~0ull - 7)) == -err::kFault);   // wraps
  CHECK(configs.count() == 2);
  // A long list in several chunks.
  std::vector<uint32_t> longlist;
  for (uint32_t i = 0; i < 300; ++i) longlist.insert(longlist.end(), {0xd900 + 4 * (i % 8), i});
  CHECK(configs.add(user, kRoot, user.config("a1111111-2222-3333-4444-555555555555", longlist)) == 3);
  CHECK(configs.find(3)->registers.count() == 300 && configs.find(3)->registers[299].value == 299);
  // Remove: privileges, unreadable id, unknown id, then the lowest free id is reused; a holder keeps its set.
  CHECK(configs.remove(user, kUser, user.u64(1)) == -err::kAccess);
  CHECK(configs.remove(user, kRoot, 0x1000) == -err::kFault);
  CHECK(configs.remove(user, kRoot, user.u64(9)) == -err::kNoEnt);
  CHECK(configs.remove(user, kRoot, user.u64(1ull << 32 | 1)) == -err::kNoEnt);
  CHECK(configs.remove(user, kRoot, user.u64(1)) == 0 && configs.count() == 2 && !configs.find(1));
  CHECK(one->registers.count() == 4);   // still usable by whoever held it
  CHECK(configs.remove(user, kRoot, user.u64(1)) == -err::kNoEnt);
  CHECK(configs.add(user, kRoot, user.config(kUuid1, regs)) == 1);   // the UUID is free again, the id too
  CHECK(configs.add(user, kRoot, user.config("b1111111-2222-3333-4444-555555555555", regs)) == 4);

  // Meteor Lake takes VISACTL and refuses WAIT_FOR_RC6_EXIT.
  xehpgtest::FakeXeHpgBar0 bar0(g_time);
  XeHpgOaConfigs mconfigs(arena, mtl(bar0));
  CHECK(mconfigs.add(user, kRoot, user.config(kUuid1, regs)) == -err::kInval);
  CHECK(mconfigs.add(user, kRoot, user.config(kUuid1, {0x38d100, 1, 0x393200, 2})) == 1);
}

struct OpenRig {
  drivertest::DmaArena arena;
  xehpgtest::FakeXeHpgBar0 bar0{g_time};
  XeHpgIdentity id;
  XeDeviceFacts f;
  XeHpgOaUnits units;
  XeHpgOaConfigs configs;
  UserMemory user;
  Queues queues;
  explicit OpenRig(bool media) : id(media ? mtl(bar0) : dg2()), f(facts(media)), configs(arena, id) {
    if (xe_oa_units(id, f, 1, 1, &units) != XeHpgStatus::Ok) printf("units failed\n");
    const std::vector<uint32_t> regs = {0xe458, 1};
    if (configs.add(user, kRoot, user.config(kUuid1, regs)) != 1) printf("config failed\n");
    XeHpgOaQueue render;
    render.xe_class = 0;
    render.context = 77;
    queues.queues[5] = render;
    XeHpgOaQueue copy;
    copy.xe_class = 1;
    queues.queues[6] = copy;
    XeHpgOaQueue wide;
    wide.xe_class = 4;
    wide.width = 2;
    queues.queues[7] = wide;
    XeHpgOaQueue video;
    video.xe_class = 2;
    video.gt = GtKind::Media;
    queues.queues[8] = video;
  }
  int32_t open(const std::vector<UserMemory::Prop>& props, XeHpgOaOpenRequest* r, const IntelMemCaller& caller = kRoot) {
    return parse_xe_oa_open(user, caller, user.chain(props), units, f, configs, &queues, r);
  }
};

using P = UserMemory::Prop;

void test_open() {
  OpenRig rig(false);
  XeHpgOaOpenRequest r;
  const uint64_t oag = xe_oa_format_value(OaFormat::A24u40_A14u32_B8_C8);
  // A periodic OAG stream with every property it may carry.
  CHECK(rig.open({{xe_oa::kPropUnitId, 0}, {xe_oa::kPropSampleOa, 1}, {xe_oa::kPropMetricSet, 1}, {xe_oa::kPropFormat, oag},
                  {xe_oa::kPropPeriodExponent, 31}, {xe_oa::kPropDisabled, 1}, {xe_oa::kPropBufferSize, 128 << 10},
                  {xe_oa::kPropWaitNumReports, 512}, {xe_oa::kPropNumSyncs, 2}, {xe_oa::kPropSyncs, 0x5000}},
                 &r) == 0);
  CHECK(r.unit == &rig.units.units[0] && r.sample && r.periodic && r.period_exponent == 31 && r.disabled && !r.no_preempt);
  CHECK(r.format == OaFormat::A24u40_A14u32_B8_C8 && r.buffer_bytes == (128 << 10) && r.wait_num_reports == 512 && r.num_syncs == 2 &&
        r.syncs == 0x5000 && r.exec_queue_id == 0 && r.metric_set && r.metric_set->id == 1);
  CHECK(r.engine.engine_class == XeEngineClass::Render && r.engine.gt_id == 0);   // the unit's first engine
  // Defaults: unit 0, 16 MiB, one report, not periodic. The metric set id counts its low 32 bits.
  CHECK(rig.open({{xe_oa::kPropSampleOa, 1}, {xe_oa::kPropFormat, oag}, {xe_oa::kPropMetricSet, 1ull << 32 | 1}}, &r) == 0);
  CHECK(r.unit->facts.oa_unit_id == 0 && r.buffer_bytes == (16u << 20) && r.wait_num_reports == 1 && !r.periodic && !r.disabled);
  // Per-context counters of a render queue by query: no sampling, no privileges needed; the engine is the queue's.
  const uint64_t oar = xe_oa_format_value(OaFormat::A32u40_A4u32_B8_C8);
  CHECK(rig.open({{xe_oa::kPropExecQueueId, 5}, {xe_oa::kPropFormat, oar}, {xe_oa::kPropMetricSet, 1}}, &r, kUser) == 0);
  CHECK(r.exec_queue_id == 5 && r.queue.context == 77 && r.engine.engine_class == XeEngineClass::Render && !r.sample);
  // ... but with no-preempt, or sampling, they are.
  CHECK(rig.open({{xe_oa::kPropExecQueueId, 5}, {xe_oa::kPropFormat, oar}, {xe_oa::kPropMetricSet, 1}, {xe_oa::kPropNoPreempt, 1}}, &r, kUser) ==
        -err::kAccess);
  CHECK(rig.open({{xe_oa::kPropExecQueueId, 5}, {xe_oa::kPropFormat, oar}, {xe_oa::kPropMetricSet, 1}, {xe_oa::kPropNoPreempt, 1}}, &r) == 0 &&
        r.no_preempt);
  CHECK(rig.open({{xe_oa::kPropSampleOa, 1}, {xe_oa::kPropFormat, oag}, {xe_oa::kPropMetricSet, 1}}, &r, kUser) == -err::kAccess);
  rig.configs.set_paranoid(false);
  CHECK(rig.open({{xe_oa::kPropSampleOa, 1}, {xe_oa::kPropFormat, oag}, {xe_oa::kPropMetricSet, 1}}, &r, kUser) == 0);
  rig.configs.set_paranoid(true);
  // A negative queue id (as an int) is no queue.
  CHECK(rig.open({{xe_oa::kPropExecQueueId, 0xFFFFFFFF}, {xe_oa::kPropSampleOa, 1}, {xe_oa::kPropFormat, oag}, {xe_oa::kPropMetricSet, 1}}, &r) == 0 &&
        r.exec_queue_id == 0);

  // The chain: 16 links at most, readable, name 0, pads 0, properties 1 to 13.
  std::vector<P> sixteen(16, P{xe_oa::kPropSampleOa, 1});
  sixteen[1] = P{xe_oa::kPropFormat, oag};
  sixteen[2] = P{xe_oa::kPropMetricSet, 1};
  CHECK(rig.open(sixteen, &r) == 0);
  sixteen.push_back(P{xe_oa::kPropSampleOa, 1});
  CHECK(rig.open(sixteen, &r) == -err::kTooBig);
  CHECK(parse_xe_oa_open(rig.user, kRoot, 0x1000, rig.units, rig.f, rig.configs, &rig.queues, &r) == -err::kFault);
  CHECK(parse_xe_oa_open(rig.user, kRoot, kBase + (1 << 20) - 20, rig.units, rig.f, rig.configs, &rig.queues, &r) == -err::kFault);
  CHECK(parse_xe_oa_open(rig.user, kRoot, ~0ull - 20, rig.units, rig.f, rig.configs, &rig.queues, &r) == -err::kFault);
  P named{xe_oa::kPropSampleOa, 1};
  named.name = 1;
  CHECK(rig.open({named}, &r) == -err::kInval);
  P ext_pad{xe_oa::kPropSampleOa, 1};
  ext_pad.ext_pad = 1;
  CHECK(rig.open({ext_pad}, &r) == -err::kInval);
  P pad{xe_oa::kPropSampleOa, 1};
  pad.pad = 1;
  CHECK(rig.open({pad}, &r) == -err::kInval);
  CHECK(rig.open({{0, 1}}, &r) == -err::kInval);
  CHECK(rig.open({{14, 1}}, &r) == -err::kInval);
  // Each property's limits.
  CHECK(rig.open({{xe_oa::kPropUnitId, 1}}, &r) == -err::kInval);   // DG2 has unit 0 only
  CHECK(rig.open({{xe_oa::kPropUnitId, 1ull << 32}}, &r) == -err::kInval);
  CHECK(rig.open({{xe_oa::kPropFormat, 0x704}}, &r) == -err::kInval);
  CHECK(rig.open({{xe_oa::kPropFormat, xe_oa_format_value(OaFormat::Mpec8u64_B8_C8)}}, &r) == -err::kInval);   // not on DG2
  CHECK(rig.open({{xe_oa::kPropPeriodExponent, 32}}, &r) == -err::kInval);
  CHECK(rig.open({{xe_oa::kPropNumSyncs, 1025}}, &r) == -err::kInval);
  for (uint64_t size : {0ull, 64ull << 10, (128ull << 10) + 4096, 256ull << 20}) CHECK(rig.open({{xe_oa::kPropBufferSize, size}}, &r) == -err::kInval);
  CHECK(rig.open({{xe_oa::kPropWaitNumReports, 0}}, &r) == -err::kInval);
  // The rules of the open.
  CHECK(rig.open({{xe_oa::kPropExecQueueId, 9}, {xe_oa::kPropFormat, oar}, {xe_oa::kPropMetricSet, 1}}, &r) == -err::kNoEnt);
  CHECK(parse_xe_oa_open(rig.user, kRoot, rig.user.chain({{xe_oa::kPropExecQueueId, 5}}), rig.units, rig.f, rig.configs, nullptr, &r) == -err::kNoEnt);
  CHECK(rig.open({{xe_oa::kPropExecQueueId, 7}, {xe_oa::kPropFormat, oar}, {xe_oa::kPropMetricSet, 1}}, &r) == -err::kOpNotSupp);
  CHECK(rig.open({{xe_oa::kPropSampleOa, 1}, {xe_oa::kPropNoPreempt, 1}, {xe_oa::kPropFormat, oag}, {xe_oa::kPropMetricSet, 1}}, &r) == -err::kInval);
  CHECK(rig.open({{xe_oa::kPropFormat, oag}, {xe_oa::kPropMetricSet, 1}}, &r) == -err::kInval);   // neither queue nor sampling
  CHECK(rig.open({{xe_oa::kPropExecQueueId, 6}, {xe_oa::kPropFormat, oar}, {xe_oa::kPropMetricSet, 1}}, &r) == -err::kInval);   // copy: no unit
  CHECK(rig.open({{xe_oa::kPropExecQueueId, 5}, {xe_oa::kPropEngineInstance, 1}, {xe_oa::kPropFormat, oar}, {xe_oa::kPropMetricSet, 1}}, &r) ==
        -err::kInval);   // no RCS1
  CHECK(rig.open({{xe_oa::kPropSampleOa, 1}, {xe_oa::kPropMetricSet, 1}}, &r) == -err::kInval);   // no format
  CHECK(rig.open({{xe_oa::kPropExecQueueId, 5}, {xe_oa::kPropFormat, oar}, {xe_oa::kPropPeriodExponent, 3}, {xe_oa::kPropMetricSet, 1}}, &r) ==
        -err::kInval);   // a period without sampling
  CHECK(rig.open({{xe_oa::kPropSampleOa, 1}, {xe_oa::kPropFormat, oag}, {xe_oa::kPropBufferSize, 128 << 10}, {xe_oa::kPropWaitNumReports, 513},
                  {xe_oa::kPropMetricSet, 1}},
                 &r) == -err::kInval);   // 512 reports of 256 bytes fit
  CHECK(rig.open({{xe_oa::kPropSampleOa, 1}, {xe_oa::kPropFormat, oag}, {xe_oa::kPropWaitNumReports, 0x80000000}, {xe_oa::kPropMetricSet, 1}}, &r) ==
        -err::kInval);
  CHECK(rig.open({{xe_oa::kPropSampleOa, 1}, {xe_oa::kPropFormat, oag}, {xe_oa::kPropNumSyncs, 1}, {xe_oa::kPropMetricSet, 1}}, &r) == -err::kInval);
  CHECK(rig.open({{xe_oa::kPropSampleOa, 1}, {xe_oa::kPropFormat, oag}}, &r) == -err::kInval);   // metric set 0
  CHECK(rig.open({{xe_oa::kPropSampleOa, 1}, {xe_oa::kPropFormat, oag}, {xe_oa::kPropMetricSet, 2}}, &r) == -err::kInval);
  CHECK(!r.metric_set);
  // No units at all: the interface is not there.
  XeHpgOaUnits none;
  CHECK(parse_xe_oa_open(rig.user, kRoot, rig.user.chain({{xe_oa::kPropSampleOa, 1}}), none, rig.f, rig.configs, &rig.queues, &r) == -err::kNoDev);

  // Meteor Lake: the OAM unit with an MPEC format and the media GT's first video engine; no queue on OAM; no OAG format on OAM.
  OpenRig m(true);
  const uint64_t mpec = xe_oa_format_value(OaFormat::Mpec8u32_B8_C8);
  CHECK(m.open({{xe_oa::kPropUnitId, 1}, {xe_oa::kPropSampleOa, 1}, {xe_oa::kPropFormat, mpec}, {xe_oa::kPropMetricSet, 1}}, &r) == 0);
  CHECK(r.unit->unit == OaUnit::OamSag && r.engine.engine_class == XeEngineClass::VideoDecode && r.engine.gt_id == 1 && r.format == OaFormat::Mpec8u32_B8_C8);
  CHECK(m.open({{xe_oa::kPropUnitId, 1}, {xe_oa::kPropExecQueueId, 8}, {xe_oa::kPropFormat, mpec}, {xe_oa::kPropMetricSet, 1}}, &r) == -err::kInval);
  CHECK(m.open({{xe_oa::kPropUnitId, 1}, {xe_oa::kPropSampleOa, 1}, {xe_oa::kPropFormat, oag}, {xe_oa::kPropMetricSet, 1}}, &r) == -err::kInval);
  CHECK(m.open({{xe_oa::kPropSampleOa, 1}, {xe_oa::kPropFormat, mpec}, {xe_oa::kPropMetricSet, 1}}, &r) == -err::kInval);   // MPEC on OAG
  // A render queue on OAG, wait reports at the 192-byte format's limit in a 128 KiB buffer.
  const uint64_t oac = xe_oa_format_value(OaFormat::A22u32_R2u32_B8_C8);
  CHECK(m.open({{xe_oa::kPropExecQueueId, 5}, {xe_oa::kPropSampleOa, 1}, {xe_oa::kPropFormat, oac}, {xe_oa::kPropBufferSize, 128 << 10},
                {xe_oa::kPropWaitNumReports, (128 << 10) / 192}, {xe_oa::kPropMetricSet, 1}},
               &r) == 0);
  // A video queue on GT 1 named with the OAG unit: its engine is not on the unit.
  CHECK(m.open({{xe_oa::kPropExecQueueId, 8}, {xe_oa::kPropFormat, oac}, {xe_oa::kPropMetricSet, 1}}, &r) == -err::kInval);
}

void test_config_change() {
  OpenRig rig(false);
  XeHpgOaConfigChange c;
  CHECK(parse_xe_oa_config_change(rig.user, rig.user.chain({{xe_oa::kPropMetricSet, 1}, {xe_oa::kPropNumSyncs, 1}, {xe_oa::kPropSyncs, 0x7000}}),
                                  rig.configs, &c) == 0);
  CHECK(c.set && c.set->id == 1 && c.num_syncs == 1 && c.syncs == 0x7000);
  for (uint32_t p : {xe_oa::kPropUnitId, xe_oa::kPropSampleOa, xe_oa::kPropFormat, xe_oa::kPropPeriodExponent, xe_oa::kPropDisabled,
                     xe_oa::kPropExecQueueId, xe_oa::kPropEngineInstance, xe_oa::kPropNoPreempt, xe_oa::kPropBufferSize, xe_oa::kPropWaitNumReports})
    CHECK(parse_xe_oa_config_change(rig.user, rig.user.chain({{xe_oa::kPropMetricSet, 1}, {p, 0}}), rig.configs, &c) == -err::kInval);
  CHECK(parse_xe_oa_config_change(rig.user, rig.user.chain({{xe_oa::kPropMetricSet, 2}}), rig.configs, &c) == -err::kNoDev);
  CHECK(parse_xe_oa_config_change(rig.user, rig.user.chain({{xe_oa::kPropSyncs, 0x7000}}), rig.configs, &c) == -err::kNoDev);   // no set named
  CHECK(parse_xe_oa_config_change(rig.user, rig.user.chain({{xe_oa::kPropMetricSet, 1}, {xe_oa::kPropNumSyncs, 1}}), rig.configs, &c) == -err::kInval);
  CHECK(parse_xe_oa_config_change(rig.user, rig.user.chain({{xe_oa::kPropNumSyncs, 1025}}), rig.configs, &c) == -err::kInval);
  CHECK(parse_xe_oa_config_change(rig.user, 0x1000, rig.configs, &c) == -err::kFault);
}

void test_threads() {
  drivertest::DmaArena arena;
  XeHpgOaConfigs configs(arena, dg2());
  UserMemory user;
  constexpr int kThreads = 4, kRounds = 50;
  std::vector<std::vector<uint64_t>> params(kThreads), ids_at(kThreads);
  for (int t = 0; t < kThreads; ++t) {
    for (int i = 0; i < kRounds; ++i) {
      char uuid[37];
      snprintf(uuid, sizeof(uuid), "%08x-0000-0000-0000-%012x", t, i);
      params[t].push_back(user.config(uuid, {0xe458, static_cast<uint32_t>(i)}));
    }
    for (int i = 0; i < kRounds; ++i) ids_at[t].push_back(user.u64(0));
  }
  std::atomic<int> failures{0};
  std::vector<std::thread> threads;
  for (int t = 0; t < kThreads; ++t) {
    threads.emplace_back([&, t] {
      for (int i = 0; i < kRounds; ++i) {
        const int32_t id = configs.add(user, kRoot, params[t][i]);
        if (id <= 0) ++failures;
        SharedPointer<XeHpgOaMetricSet> set = configs.find(static_cast<uint64_t>(id));
        if (!set || set->registers[0].value != static_cast<uint32_t>(i)) ++failures;
        uint64_t value = static_cast<uint64_t>(id);
        memcpy(user.bytes.data() + (ids_at[t][i] - kBase), &value, 8);   // (each thread writes its own slots)
        if (i % 2 == 0 && configs.remove(user, kRoot, ids_at[t][i]) != 0) ++failures;
      }
    });
  }
  for (std::thread& t : threads) t.join();
  CHECK(failures == 0 && configs.count() == kThreads * kRounds / 2);
  std::set<uint32_t> ids;
  for (uint64_t id = 1; id <= kThreads * kRounds; ++id)
    if (SharedPointer<XeHpgOaMetricSet> s = configs.find(id)) ids.insert(s->id);
  CHECK(ids.size() == kThreads * kRounds / 2);
}

}  // namespace

int main() {
  test_formats_and_registers();
  test_units();
  test_configs();
  test_open();
  test_config_change();
  test_threads();
  if (g_failed == 0) printf("IntelXeHpgOaUapiTest: all passed\n");
  return g_failed == 0 ? 0 : 1;
}
