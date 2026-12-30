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

// The OA units of Xe2Xe3.md 13.2 against the register model of tests/FakeIntelXe2Device.hpp and a batch runner that carries out the
// MI_LOAD_REGISTER_IMM batches on that model: formats and their user-interface values, the units and engines of each part, the
// configuration whitelist (with every generated metric set of the OaConfigs and OaIgt companions), the batches, report decoding with
// truncation and bit flips, and streams (open, enable, read with partial, unlanded and wrapping reports, status, disable, close) on the
// OAG, OAM and MERT units, with the per-context counters and every failure path; then streams on two units from several threads.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <atomic>
#include <mutex>
#include <thread>
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeIntelXe2Device.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Oa.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2OaConfigTables.hpp"

using namespace hardware::intel_xe2;
using drivertest::FakeDriverTime;
using drivertest::FakeIntelXe2Device;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

constexpr uint32_t kMedia = 0x380000;
// 13.2.1, as printed.
constexpr uint32_t kOagControl = 0xDAF4, kOagDebug = 0xDAF8, kOagStatus = 0xDAFC, kOagHead = 0xDB00, kOagTail = 0xDB04,
                   kOagBuffer = 0xDB08, kOagCtx = 0x2B28, kOagTrigger = 0xDB1C;
constexpr uint32_t kSag = 0x393000, kScmi0 = 0x394000, kScmi1 = 0x394800;
constexpr uint32_t kMertControl = 0x1453A0;
constexpr uint32_t kSqcnt1 = 0x8718, kRpmConfig1 = 0xD04, kLatency = 0x1C2E00;
constexpr uint32_t kGgtt = 0x00400000;

struct HeapAllocator final : allocators::IAllocator {
  std::atomic<int64_t> live{0};
  std::atomic<int64_t> fail_after{-1};
  void* allocate(uint64_t size) override { return allocate_aligned(size, 16); }
  void* allocate_aligned(uint64_t size, uint64_t alignment) override {
    int64_t left = fail_after.load();
    while (left > 0 && !fail_after.compare_exchange_weak(left, left - 1)) {}
    if (left == 0) return nullptr;
    void* p = aligned_alloc(alignment, (size + alignment - 1) / alignment * alignment);
    if (p) ++live;
    return p;
  }
  void deallocate(void* p) override {
    if (p) --live;
    free(p);
  }
};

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
  id.pci_revision = 3;
  id.graphics = graphics_ip(graphics);
  id.media = media_ip(media);
  return id;
}

EngineMask all_engines(const Xe2Identity& id) {
  return graphics_ip_engines(id.graphics_version()) | media_ip_engines(id.media_version());
}

// Carries out MI_LOAD_REGISTER_IMM batches on the register model, as the command streamer would, and records every batch.
struct Runner final : IXe2OaBatchRunner {
  FakeIntelXe2Device& dev;
  std::mutex mutex;
  struct Run {
    EngineId engine;
    uint64_t queue;
    std::vector<uint32_t> dwords;
  };
  std::vector<Run> runs;
  std::atomic<int> fail_at{-1};   // the run that fails (counted from 0), -1 none
  std::atomic<int> count{0};
  bool malformed = false;
  explicit Runner(FakeIntelXe2Device& d) : dev(d) {}
  bool run_batch(EngineId engine, uint64_t queue, ArrayView<const uint32_t> batch) override {
    const int n = count.fetch_add(1);
    std::lock_guard<std::mutex> guard(mutex);
    runs.push_back({engine, queue, std::vector<uint32_t>(batch.begin(), batch.end())});
    if (n == fail_at.load()) return false;
    uint64_t i = 0;
    while (i < batch.size()) {
      const uint32_t dw = batch[i];
      if (dw == 0x05000000u) return i + 1 == batch.size() || (malformed = true, false);
      if ((dw & 0xFF000000u) != 0x11000000u) {
        malformed = true;
        return false;
      }
      const uint64_t words = (dw & 0xFFu) + 1;
      if (i + 1 + words > batch.size() || (words & 1u) != 0) {
        malformed = true;
        return false;
      }
      for (uint64_t k = 0; k < words; k += 2) dev.regs.write(batch[i + 1 + k], 4, batch[i + 2 + k]);
      i += 1 + words;
    }
    malformed = true;   // no MI_BATCH_BUFFER_END
    return false;
  }
  std::vector<Run> taken() {
    std::lock_guard<std::mutex> guard(mutex);
    return runs;
  }
};

// The (offset, value) pairs of a batch's LRIs, in order.
std::vector<std::pair<uint32_t, uint32_t>> lri_pairs(const std::vector<uint32_t>& b) {
  std::vector<std::pair<uint32_t, uint32_t>> out;
  uint64_t i = 0;
  while (i < b.size() && (b[i] & 0xFF000000u) == 0x11000000u) {
    const uint64_t words = (b[i] & 0xFFu) + 1;
    for (uint64_t k = 0; k + 1 < words && i + 2 + k < b.size(); k += 2) out.push_back({b[i + 1 + k], b[i + 2 + k]});
    i += 1 + words;
  }
  return out;
}

struct Rig {
  FakeIntelXe2Device dev;
  FakeDriverTime time;
  IntelXe2Mmio mmio{dev.regs, false};
  Xe2Identity id;
  IntelXe2Forcewake forcewake;
  HeapAllocator heap;
  Runner runner{dev};
  IntelXe2Oa oa;
  std::vector<uint8_t> buffer;

  Rig(Xe2Platform platform, uint16_t graphics, uint16_t media, FakeIntelXe2Device::Mode wells = FakeIntelXe2Device::Mode::Follow,
      EngineMask engines = 0)
      : id(make_identity(platform, graphics, media)),
        forcewake(mmio, time, id, media_ip_engines(media)),
        oa(mmio, forcewake, time, heap, runner, id, engines ? engines : all_engines(id), 19200000) {
    dev.add_xe2_wells(wells);
    buffer.assign(1u << 20, 0);
  }
  Xe2OaStreamParams params(uint32_t unit, OaFormat format, ArrayView<const uint32_t> config, uint64_t bytes = 128 * 1024) {
    Xe2OaStreamParams p;
    p.unit = unit;
    p.format = format;
    p.ggtt_address = kGgtt;
    p.buffer = ByteView(buffer.data(), buffer.size());
    p.buffer_bytes = bytes;
    p.config = config;
    return p;
  }
  // The hardware writes a report at a ring offset (wrapping at `ring`), with an id and timestamp that are never 0.
  void put_report(uint32_t offset, uint32_t size, uint32_t ring, uint32_t tag) {
    for (uint32_t i = 0; i < size; ++i) buffer[(offset + i) % ring] = static_cast<uint8_t>(tag + i);
    buffer[offset % ring] = static_cast<uint8_t>(tag | 1);
  }
  void set_tail(uint32_t unit_tail, uint32_t offset) { dev.regs.poke(unit_tail, kGgtt + offset); }
  // A reference on the GT's wells (a released well stays awake for its hold time, so the request register says less).
  bool wells_held(Gt gt) { return forcewake.gt(gt).users(Domain::Gt) != 0; }
};

const uint32_t kSmallConfig[] = {0x13000, 0x1801, 0x13004, 0, 0xE458, 0x60000};
const uint32_t kMediaConfig[] = {0x393200, 0x11, 0x393204, 0};
const uint32_t kMertConfig[] = {0x145340, 0x6400, 0x145344, 0};

// --- formats

void test_formats() {
  struct Doc {
    OaFormat f;
    uint8_t select;
    uint16_t bytes;
    OaFormatType type;
    uint8_t size, bc;
  };
  const Doc doc[] = {
      {OaFormat::Mpec8u64B8C8, 1, 192, OaFormatType::OamMpec, 0, 0}, {OaFormat::Mpec8u32B8C8, 2, 128, OaFormatType::OamMpec, 0, 0},
      {OaFormat::Pec64u64, 1, 576, OaFormatType::Pec, 1, 0},          {OaFormat::Pec64u64B8C8, 1, 640, OaFormatType::Pec, 1, 1},
      {OaFormat::Pec64u32, 1, 320, OaFormatType::Pec, 0, 0},          {OaFormat::Pec32u64G1, 5, 320, OaFormatType::Pec, 1, 0},
      {OaFormat::Pec32u32G1, 5, 192, OaFormatType::Pec, 0, 0},        {OaFormat::Pec32u64G2, 6, 320, OaFormatType::Pec, 1, 0},
      {OaFormat::Pec32u32G2, 6, 192, OaFormatType::Pec, 0, 0},        {OaFormat::Pec36u64G1_32G2_4, 3, 320, OaFormatType::Pec, 1, 0},
      {OaFormat::Pec36u64G1_4G2_32, 4, 320, OaFormatType::Pec, 1, 0},
  };
  CHECK(sizeof(doc) / sizeof(doc[0]) == kOaFormatCount);
  for (const Doc& d : doc) {
    const Xe2OaFormatInfo& f = oa_format_info(d.f);
    CHECK(f.counter_select == d.select && f.bytes == d.bytes && f.type == d.type && f.counter_size == d.size && f.bc_report == d.bc);
    CHECK(f.bytes % 64 == 0);
    const uint64_t uapi = oa_format_to_uapi(d.f);
    CHECK(uapi == (uint64_t{static_cast<uint8_t>(d.type)} | uint64_t{d.select} << 8 | uint64_t{d.size} << 16 | uint64_t{d.bc} << 24));
    OaFormat back = OaFormat::Count;
    CHECK(oa_format_from_uapi(uapi, &back) && back == d.f);
    // Every bit flip names another format of the table or none.
    for (uint32_t bit = 0; bit < 64; ++bit) {
      OaFormat other = OaFormat::Count;
      const uint64_t flipped = uapi ^ (uint64_t{1} << bit);
      if (oa_format_from_uapi(flipped, &other)) {
        CHECK(bit < 32 && other != d.f && oa_format_to_uapi(other) == flipped);
      }
    }
    // The control value (13.2.2): OAG's select in 4:2, the others in 3:1; bit 9 B/C, bit 8 size.
    CHECK(oa_format_control(d.f, true) == (uint32_t{d.select} << 2 | uint32_t{d.bc} << 9 | uint32_t{d.size} << 8));
    CHECK(oa_format_control(d.f, false) == (uint32_t{d.select} << 1 | uint32_t{d.bc} << 9 | uint32_t{d.size} << 8));
  }
  OaFormat out = OaFormat::Pec64u64;
  CHECK(!oa_format_from_uapi(0, &out) && out == OaFormat::Pec64u64);                  // OAG type 0, select 0: not registered on Xe2
  CHECK(!oa_format_from_uapi(uint64_t{2} | 1u << 8, &out));                           // an OAM (not MPEC) type
  CHECK(!oa_format_from_uapi(oa_format_to_uapi(OaFormat::Pec64u64) | (uint64_t{1} << 40), &out));
  CHECK(oa_status_to_uapi(0x47) == 0xF && oa_status_to_uapi(0x40) == 0x8 && oa_status_to_uapi(0x38) == 0 &&
        oa_status_to_uapi(0x5) == 0x5);
}

// --- units

void test_units() {
  // Lunar Lake: integrated, no MERT: OAG, SAG, SCMI 0 with every video engine.
  const Xe2Identity lnl = make_identity(Xe2Platform::LunarLake, 2004, 2000);
  const EngineMask lnl_engines = all_engines(lnl);
  const Xe2OaUnits u = oa_units(lnl, lnl_engines);
  CHECK(u.count == 3);
  CHECK(u.units[0].type == OaUnitType::Oag && u.units[0].gt == Gt::Primary && u.units[0].gt_index == 0 && u.units[0].id == 0);
  CHECK(u.units[0].regs.control == kOagControl && u.units[0].regs.debug == kOagDebug && u.units[0].regs.status == kOagStatus &&
        u.units[0].regs.head == kOagHead && u.units[0].regs.tail == kOagTail && u.units[0].regs.buffer == kOagBuffer &&
        u.units[0].regs.context_control == kOagCtx && u.units[0].regs.mmio_trigger == kOagTrigger);
  CHECK(u.units[0].engines == (lnl_engines & (engine_bit(EngineId::Rcs0) | engine_bit(EngineId::Ccs0) | engine_bit(EngineId::Ccs1) |
                                              engine_bit(EngineId::Ccs2) | engine_bit(EngineId::Ccs3))));
  CHECK((u.units[0].engines & engine_bit(EngineId::Rcs0)) != 0);
  CHECK(u.units[1].type == OaUnitType::OamSag && u.units[1].gt == Gt::Media && u.units[1].gt_index == 0 && u.units[1].engines == 0);
  CHECK(u.units[1].regs.control == kSag + 0x194 && u.units[1].regs.debug == kSag + 0x198 && u.units[1].regs.status == kSag + 0x19C &&
        u.units[1].regs.head == kSag + 0x1A0 && u.units[1].regs.tail == kSag + 0x1A4 && u.units[1].regs.buffer == kSag + 0x1A8 &&
        u.units[1].regs.context_control == kSag + 0x1BC && u.units[1].regs.mmio_trigger == kSag + 0x1D0);
  CHECK(u.units[2].type == OaUnitType::Oam && u.units[2].gt_index == 1 && u.units[2].regs.control == kScmi0 + 0x194);
  EngineMask video = 0;
  for (uint32_t n = 0; n < 8; ++n) video |= engine_bit(static_cast<EngineId>(static_cast<uint32_t>(EngineId::Vcs0) + n));
  for (uint32_t n = 0; n < 4; ++n) video |= engine_bit(static_cast<EngineId>(static_cast<uint32_t>(EngineId::Vecs0) + n));
  CHECK(u.units[2].engines == (lnl_engines & video));
  for (const Xe2OaUnit& x : u.view()) {
    CHECK((x.engines & engine_bit(EngineId::Gsccs0)) == 0 && (x.engines & engine_bit(EngineId::Bcs0)) == 0);
  }
  uint8_t index = 9;
  CHECK(!oa_engine_unit(lnl, EngineId::Bcs8, &index) && !oa_engine_unit(lnl, EngineId::Gsccs0, &index) && index == 9);
  CHECK(!oa_engine_unit(lnl, EngineId::Count, &index));
  EngineId e = EngineId::Count;
  CHECK(oa_batch_engine(u, u.units[1], &e) && e == EngineId::Vcs0);   // SAG has no engines: the first of its GT with a unit
  CHECK(oa_batch_engine(u, u.units[0], &e) && e == EngineId::Rcs0);
  CHECK(u.find(3) == nullptr && u.find(2) == &u.units[2]);

  // Fused engines: only vcs2 and vecs1 left; SCMI 0 gets them, SAG uses vcs2.
  const Xe2OaUnits f = oa_units(lnl, engine_bit(EngineId::Rcs0) | engine_bit(EngineId::Vcs2) | engine_bit(EngineId::Vecs1));
  CHECK(f.units[2].engines == (engine_bit(EngineId::Vcs2) | engine_bit(EngineId::Vecs1)));
  CHECK(oa_batch_engine(f, f.units[1], &e) && e == EngineId::Vcs2);
  const Xe2OaUnits none = oa_units(lnl, engine_bit(EngineId::Rcs0));
  CHECK(!oa_batch_engine(none, none.units[1], &e) && !oa_batch_engine(none, none.units[2], &e));

  // Battlemage: discrete, media 13.01: SCMI 1 exists; vecs n goes to (n & 1) + 1, vcs n to ((n / 2) & 1) + 1.
  const Xe2Identity bmg = make_identity(Xe2Platform::Battlemage, 2001, 1301);
  const Xe2OaUnits b = oa_units(bmg, all_engines(bmg));
  CHECK(b.count == 4 && b.units[3].type == OaUnitType::Oam && b.units[3].gt_index == 2 && b.units[3].regs.control == kScmi1 + 0x194 &&
        b.units[3].regs.context_control == kScmi1 + 0x1BC);
  for (uint32_t n = 0; n < 8; ++n) {
    const EngineId v = static_cast<EngineId>(static_cast<uint32_t>(EngineId::Vcs0) + n);
    CHECK(oa_engine_unit(bmg, v, &index) && index == ((n / 2) & 1) + 1);
    CHECK((b.units[index + 1].engines & engine_bit(v)) != 0);
  }
  for (uint32_t n = 0; n < 4; ++n) {
    const EngineId v = static_cast<EngineId>(static_cast<uint32_t>(EngineId::Vecs0) + n);
    CHECK(oa_engine_unit(bmg, v, &index) && index == (n & 1) + 1);
  }
  // Crescent Island: MERT on the primary GT (unit 1, no engines), media 35.03 puts video enhancement by (n / 2) & 1 too.
  const Xe2Identity cri = make_identity(Xe2Platform::CrescentIsland, 3511, 3503);
  const Xe2OaUnits c = oa_units(cri, all_engines(cri));
  CHECK(c.count == 5 && c.units[1].type == OaUnitType::Mert && c.units[1].gt == Gt::Primary && c.units[1].gt_index == 1 &&
        c.units[1].engines == 0);
  CHECK(c.units[1].regs.control == 0x1453A0 && c.units[1].regs.debug == 0x1453A4 && c.units[1].regs.status == 0x1453A8 &&
        c.units[1].regs.head == 0x1453AC && c.units[1].regs.tail == 0x1453B0 && c.units[1].regs.buffer == 0x1453B4 &&
        c.units[1].regs.context_control == 0x1453C8 && c.units[1].regs.mmio_trigger == 0x1453CC);
  CHECK(c.units[2].type == OaUnitType::OamSag && c.units[2].id == 2 && c.units[4].id == 4);
  for (uint32_t n = 0; n < 4; ++n) {
    CHECK(oa_engine_unit(cri, static_cast<EngineId>(static_cast<uint32_t>(EngineId::Vecs0) + n), &index) && index == ((n / 2) & 1) + 1);
  }
  CHECK((c.units[0].engines & engine_bit(EngineId::Rcs0)) == 0 && (c.units[0].engines & engine_bit(EngineId::Ccs0)) != 0);
  CHECK(oa_batch_engine(c, c.units[1], &e) && e == EngineId::Ccs0);   // no render engine on 35.11

  // Formats per unit, and the MERT workarounds.
  const Xe2DeviceWorkarounds wa_lnl = device_workarounds(lnl), wa_cri = device_workarounds(cri);
  CHECK(wa_cri.mert_mpec8_only_14026746987 && wa_cri.mert_buffer_in_lmem_14026633728 && wa_cri.refuse_latency_measure_14026779378);
  CHECK(!wa_lnl.mert_mpec8_only_14026746987 && !wa_lnl.refuse_latency_measure_14026779378);
  for (uint32_t i = 0; i < kOaFormatCount; ++i) {
    const OaFormat fmt = static_cast<OaFormat>(i);
    const bool pec = oa_format_info(fmt).type == OaFormatType::Pec;
    CHECK(oa_unit_accepts(u.units[0], fmt, wa_lnl) == pec);
    CHECK(oa_unit_accepts(u.units[1], fmt, wa_lnl) == !pec && oa_unit_accepts(u.units[2], fmt, wa_lnl) == !pec);
    CHECK(oa_unit_accepts(c.units[1], fmt, wa_cri) == (fmt == OaFormat::Mpec8u32B8C8));
    Xe2DeviceWorkarounds no_wa = wa_cri;
    no_wa.mert_mpec8_only_14026746987 = false;
    CHECK(oa_unit_accepts(c.units[1], fmt, no_wa) == !pec);
  }
  CHECK(!oa_unit_accepts(u.units[0], OaFormat::Count, wa_lnl));
  CHECK(oa_buffer_in_local_memory(c.units[1], wa_cri) && !oa_buffer_in_local_memory(c.units[0], wa_cri) &&
        !oa_buffer_in_local_memory(c.units[2], wa_cri));
}

void test_sizes() {
  uint32_t field = 99;
  bool large = true;
  CHECK(oa_buffer_size_field(128 * 1024, &field, &large) && field == 0 && !large);
  CHECK(oa_buffer_size_field(16u << 20, &field, &large) && field == 7 && !large);
  CHECK(oa_buffer_size_field(32u << 20, &field, &large) && field == 5 && large);
  CHECK(oa_buffer_size_field(128u << 20, &field, &large) && field == 7 && large);
  for (uint64_t log2 = 17; log2 <= 27; ++log2) {
    CHECK(oa_buffer_size_field(uint64_t{1} << log2, &field, &large) &&
          (uint64_t{1} << (field + (large ? 20 : 17))) == (uint64_t{1} << log2) && large == (log2 > 24));
  }
  field = 99;
  CHECK(!oa_buffer_size_field(64 * 1024, &field, &large) && !oa_buffer_size_field(256u << 20, &field, &large) &&
        !oa_buffer_size_field(3u << 17, &field, &large) && !oa_buffer_size_field(0, &field, &large) && field == 99);
  CHECK(oa_ring_bytes(16u << 20, 576, true) == (16u << 20) - (16u << 20) % 576);
  CHECK(oa_ring_bytes(16u << 20, 576, false) == (16u << 20) && oa_ring_bytes(1u << 17, 128, true) == (1u << 17));
  CHECK(oa_period_ns(0, 19200000) == 2000000000ull / 19200000 && oa_period_ns(31, 19200000) == (uint64_t{1} << 32) * 1000000000ull / 19200000);
  CHECK(oa_period_ns(32, 19200000) == 0 && oa_period_ns(3, 0) == 0);
}

// --- 13.2.5

void test_whitelist() {
  const uint32_t ranges[][2] = {
      {0xE458, 0xE458},     {0xE558, 0xE558},     {0xE658, 0xE658},     {0xE758, 0xE758},     {0xE45C, 0xE45C},
      {0xE55C, 0xE55C},     {0xE65C, 0xE65C},     {0x5194, 0x5194},     {0x8704, 0x8704},     {0xB01C, 0xB01C},
      {0xB1BC, 0xB1BC},     {0xD0E0, 0xD0F4},     {0xE18C, 0xE18C},     {0xE590, 0xE590},     {0x13000, 0x137FC},
      {0x145194, 0x145194}, {0x145340, 0x14537C}, {0x393200, 0x39323C}, {0x394200, 0x39423C}, {0x394A00, 0x394A3C},
      {0x2B2C, 0x2B2C},     {0xD900, 0xD97C},     {0xDC00, 0xDC48},     {0xDD00, 0xDD48},     {0x393000, 0x39307C},
  };
  for (const auto& r : ranges) {
    for (uint32_t o = r[0]; o <= r[1]; o += 4) CHECK(oa_register_allowed(o));
    // Just outside, unless the neighbour is itself in a range.
    auto inside = [&](uint32_t o) {
      for (const auto& q : ranges) {
        if (o >= q[0] && o <= q[1]) return true;
      }
      return false;
    };
    CHECK(oa_register_allowed(r[0] - 4) == inside(r[0] - 4));
    CHECK(oa_register_allowed(r[1] + 4) == inside(r[1] + 4));
  }
  CHECK(!oa_register_allowed(kOagControl) && !oa_register_allowed(0x2960) && !oa_register_allowed(0x137FC + 4) &&
        !oa_register_allowed(0x2244) && !oa_register_allowed(kSqcnt1));

  const Xe2DeviceWorkarounds lnl = device_workarounds(make_identity(Xe2Platform::LunarLake, 2004, 2000));
  const Xe2DeviceWorkarounds cri = device_workarounds(make_identity(Xe2Platform::CrescentIsland, 3511, 3503));
  uint32_t bad = 99;
  CHECK(check_oa_config(ArrayView<const uint32_t>(), lnl, &bad) == OaConfigCheck::Empty && bad == 99);
  const uint32_t odd[] = {0x13000, 1, 0x13004};
  CHECK(check_oa_config(ArrayView<const uint32_t>(odd), lnl, &bad) == OaConfigCheck::OddLength);
  const uint32_t unaligned[] = {0x13000, 1, 0x13006, 2};
  CHECK(check_oa_config(ArrayView<const uint32_t>(unaligned), lnl, &bad) == OaConfigCheck::Unaligned && bad == 1);
  const uint32_t outside[] = {0x13000, 1, 0xE458, 2, kOagControl, 1};
  CHECK(check_oa_config(ArrayView<const uint32_t>(outside), lnl, &bad) == OaConfigCheck::NotAllowed && bad == 2);
  const uint32_t latency[] = {0x145194, 0x80000001};
  CHECK(check_oa_config(ArrayView<const uint32_t>(latency), lnl, &bad) == OaConfigCheck::Ok);
  CHECK(check_oa_config(ArrayView<const uint32_t>(latency), cri, &bad) == OaConfigCheck::LatencyBit && bad == 0);
  const uint32_t latency_low[] = {0x145194, 0x7FFFFFFF};
  CHECK(check_oa_config(ArrayView<const uint32_t>(latency_low), cri, &bad) == OaConfigCheck::Ok);
  CHECK(check_oa_config(ArrayView<const uint32_t>(kSmallConfig), lnl) == OaConfigCheck::Ok);
  for (uint32_t c = 0; c <= static_cast<uint32_t>(OaConfigCheck::LatencyBit); ++c) {
    CHECK(oa_config_check_name(static_cast<OaConfigCheck>(c))[0] != '?');
  }

  // Every metric set of the companions passes on its own platform (13.2.5 is the list those sets were written against).
  uint32_t sets = 0, pairs = 0;
  for (const oa_tables::OaMetricSetRow& row : oa_tables::kOaMetricSets) {
    const ArrayView<const uint32_t> writes =
        ArrayView<const uint32_t>(oa_tables::kOaMetricWrites).subview(2 * uint64_t{row.first}, 2 * uint64_t{row.pairs});
    const uint16_t g = row.platform == Xe2Platform::LunarLake ? 2004 : row.platform == Xe2Platform::Battlemage ? 2001
                       : row.platform == Xe2Platform::PantherLake ? 3000 : 3511;
    const uint16_t m = row.platform == Xe2Platform::LunarLake ? 2000 : row.platform == Xe2Platform::Battlemage ? 1301
                       : row.platform == Xe2Platform::PantherLake ? 3000 : 3503;
    const Xe2DeviceWorkarounds wa = device_workarounds(make_identity(row.platform, g, m));
    uint32_t at = 0;
    const OaConfigCheck verdict = check_oa_config(writes, wa, &at);
    if (verdict != OaConfigCheck::Ok) printf("  set %s: pair %u (0x%X) %s\n", row.symbol, at, writes[2 * at], oa_config_check_name(verdict));
    CHECK(verdict == OaConfigCheck::Ok);
    // The media sets go to OAM units, the MERT set to MERT OA, the rest to OAG: each format is one its unit type takes.
    const bool media_format = oa_format_info(row.format).type == OaFormatType::OamMpec;
    CHECK(media_format == (strncmp(row.symbol, "Media", 5) == 0 || strcmp(row.symbol, "MertExtSet") == 0));
    ++sets;
    pairs += row.pairs;
  }
  CHECK(sets == oa_tables::kOaMetricSetCount && sets == 50 && pairs == oa_tables::kOaMetricPairCount);
}

void test_batches() {
  CHECK(oa_config_batch_dwords(1) == 4 && oa_config_batch_dwords(126) == 254 && oa_config_batch_dwords(127) == 257);
  for (uint32_t n : {1u, 2u, 125u, 126u, 127u, 252u, 253u, 600u}) {
    std::vector<uint32_t> pairs;
    for (uint32_t i = 0; i < n; ++i) {
      pairs.push_back(0x13000 + 4 * (i % 512));
      pairs.push_back(0xA000 + i);
    }
    std::vector<uint32_t> out(oa_config_batch_dwords(n), 0xDEADBEEF);
    uint32_t used = 0;
    CHECK(build_oa_config_batch(ArrayView<const uint32_t>(pairs.data(), pairs.size()), ArrayView<uint32_t>(out.data(), out.size()), &used));
    CHECK(used == out.size() && out.back() == 0x05000000u);
    // Headers: 126 registers per command, the last one the remainder.
    uint64_t i = 0, seen = 0;
    while (i + 1 < out.size()) {
      const uint32_t left = n - static_cast<uint32_t>(seen);
      const uint32_t here = left < 126 ? left : 126;
      CHECK(out[i] == (0x11000000u | (2 * here - 1)));
      for (uint32_t k = 0; k < here; ++k) {
        CHECK(out[i + 1 + 2 * k] == pairs[2 * (seen + k)] && out[i + 2 + 2 * k] == pairs[2 * (seen + k) + 1]);
      }
      i += 1 + 2 * here;
      seen += here;
    }
    CHECK(seen == n);
    // One dword short: refused.
    CHECK(!build_oa_config_batch(ArrayView<const uint32_t>(pairs.data(), pairs.size()),
                                 ArrayView<uint32_t>(out.data(), out.size() - 1), &used));
  }
  uint32_t used = 0;
  std::vector<uint32_t> out(8);
  CHECK(!build_oa_config_batch(ArrayView<const uint32_t>(), ArrayView<uint32_t>(out.data(), out.size()), &used));
}

// --- 13.2.2 report layout

void put(std::vector<uint8_t>& r, uint32_t at, uint64_t v, uint32_t width) {
  for (uint32_t i = 0; i < width; ++i) r[at + i] = static_cast<uint8_t>(v >> (8 * i));
}

void test_reports() {
  std::vector<uint8_t> r(576, 0);
  const uint32_t id = (0x45u << 19) | 0x1234;
  put(r, 0, id, 4);
  put(r, 8, 0x1122334455667788ull, 8);
  put(r, 16, 0xFFFFFFFFu, 4);
  put(r, 24, 0x0102030405060708ull, 8);
  for (uint32_t n = 0; n < 64; ++n) put(r, 32 + 8 * n, 0xC000000000000000ull + n, 8);
  Xe2OaReportHeader h;
  CHECK(decode_oa_report_header(ConstByteView(r.data(), r.size()), OaFormat::Pec64u64, &h));
  CHECK(h.report_id == id && h.reason == 0x45 && h.mmio_trigger() && h.timestamp == 0x1122334455667788ull &&
        h.context_id == 0xFFFFFFFFu && h.gpu_clock == 0x0102030405060708ull);
  uint64_t v = 0;
  for (uint32_t n = 0; n < 64; ++n) {
    CHECK(oa_report_counter(ConstByteView(r.data(), r.size()), OaFormat::Pec64u64, OaCounterBank::Pec, n, &v) &&
          v == 0xC000000000000000ull + n);
  }
  CHECK(!oa_report_counter(ConstByteView(r.data(), r.size()), OaFormat::Pec64u64, OaCounterBank::Pec, 64, &v));
  CHECK(!oa_report_counter(ConstByteView(r.data(), r.size()), OaFormat::Pec64u64, OaCounterBank::A, 0, &v));
  // Truncation and excess: only a whole report is decoded.
  Xe2OaReportHeader untouched;
  untouched.report_id = 7;
  CHECK(!decode_oa_report_header(ConstByteView(r.data(), 575), OaFormat::Pec64u64, &untouched) && untouched.report_id == 7);
  r.push_back(0);
  CHECK(!decode_oa_report_header(ConstByteView(r.data(), r.size()), OaFormat::Pec64u64, &untouched) && untouched.report_id == 7);
  CHECK(!oa_report_counter(ConstByteView(r.data(), r.size()), OaFormat::Pec64u64, OaCounterBank::Pec, 0, &v));
  r.pop_back();
  CHECK(!decode_oa_report_header(ConstByteView(r.data(), r.size()), OaFormat::Count, &untouched));
  // Bit flips in the header change exactly the field the layout puts them in.
  for (uint32_t bit = 0; bit < 32 * 8; ++bit) {
    std::vector<uint8_t> f = r;
    f[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    Xe2OaReportHeader g;
    CHECK(decode_oa_report_header(ConstByteView(f.data(), f.size()), OaFormat::Pec64u64, &g));
    Xe2OaReportHeader want = h;
    if (bit < 32) {
      want.report_id ^= 1u << bit;
      want.reason = static_cast<uint8_t>((want.report_id >> 19) & 0x7F);
    } else if (bit >= 64 && bit < 128) {
      want.timestamp ^= uint64_t{1} << (bit - 64);
    } else if (bit >= 128 && bit < 160) {
      want.context_id ^= 1u << (bit - 128);
    } else if (bit >= 192) {
      want.gpu_clock ^= uint64_t{1} << (bit - 192);
    }
    CHECK(g.report_id == want.report_id && g.reason == want.reason && g.timestamp == want.timestamp &&
          g.context_id == want.context_id && g.gpu_clock == want.gpu_clock);
  }
  // The media layouts: 128 bytes (A, B, C of 32 bits at 32, 64, 96) and 192 bytes (A of 64 bits at 32, B and C of 32 bits at 96, 128).
  std::vector<uint8_t> m(128, 0);
  for (uint32_t n = 0; n < 8; ++n) put(m, 32 + 4 * n, 0xA0 + n, 4), put(m, 64 + 4 * n, 0xB0 + n, 4), put(m, 96 + 4 * n, 0xC0 + n, 4);
  for (uint32_t n = 0; n < 8; ++n) {
    CHECK(oa_report_counter(ConstByteView(m.data(), 128), OaFormat::Mpec8u32B8C8, OaCounterBank::A, n, &v) && v == 0xA0 + n);
    CHECK(oa_report_counter(ConstByteView(m.data(), 128), OaFormat::Mpec8u32B8C8, OaCounterBank::B, n, &v) && v == 0xB0 + n);
    CHECK(oa_report_counter(ConstByteView(m.data(), 128), OaFormat::Mpec8u32B8C8, OaCounterBank::C, n, &v) && v == 0xC0 + n);
  }
  CHECK(!oa_report_counter(ConstByteView(m.data(), 128), OaFormat::Mpec8u32B8C8, OaCounterBank::A, 8, &v));
  CHECK(!oa_report_counter(ConstByteView(m.data(), 128), OaFormat::Mpec8u32B8C8, OaCounterBank::Pec, 0, &v));
  std::vector<uint8_t> w(192, 0);
  for (uint32_t n = 0; n < 8; ++n) {
    put(w, 32 + 8 * n, 0xA00000000ull + n, 8), put(w, 96 + 4 * n, 0xB0 + n, 4), put(w, 128 + 4 * n, 0xC0 + n, 4);
  }
  for (uint32_t n = 0; n < 8; ++n) {
    CHECK(oa_report_counter(ConstByteView(w.data(), 192), OaFormat::Mpec8u64B8C8, OaCounterBank::A, n, &v) && v == 0xA00000000ull + n);
    CHECK(oa_report_counter(ConstByteView(w.data(), 192), OaFormat::Mpec8u64B8C8, OaCounterBank::B, n, &v) && v == 0xB0 + n);
    CHECK(oa_report_counter(ConstByteView(w.data(), 192), OaFormat::Mpec8u64B8C8, OaCounterBank::C, n, &v) && v == 0xC0 + n);
  }
  std::vector<uint8_t> p(320, 0);
  CHECK(!oa_report_counter(ConstByteView(p.data(), 320), OaFormat::Pec64u32, OaCounterBank::Pec, 0, &v));   // no layout given
  CHECK(decode_oa_report_header(ConstByteView(p.data(), 320), OaFormat::Pec64u32, &h) && h.report_id == 0);
}

// --- streams

void test_oag_stream() {
  Rig rig(Xe2Platform::LunarLake, 2004, 2000);
  rig.dev.regs.poke(kRpmConfig1, 0x201);
  rig.dev.regs.poke(kSqcnt1, 0x5);
  rig.oa.reset_units();
  CHECK(rig.dev.regs.peek(kOagControl) == 0 && rig.dev.regs.peek(kOagDebug) == 0x40004000u &&
        rig.dev.regs.peek(kSag + 0x198) == 0x40004000u && rig.dev.regs.peek(kScmi0 + 0x194) == 0);
  rig.dev.regs.clear_log();

  Xe2OaStreamParams p = rig.params(0, OaFormat::Pec64u64, ArrayView<const uint32_t>(kSmallConfig));
  p.periodic = true;
  p.period_exponent = 5;
  CHECK(rig.oa.open(p) == OaStatus::Ok && rig.oa.is_open(0) && rig.oa.is_enabled(0));
  CHECK(rig.wells_held(Gt::Primary) && rig.forcewake.gt(Gt::Primary).users(Domain::Render) == 1 && !rig.wells_held(Gt::Media));
  // Step 3: OA_DEBUG masked: bits 5, 6, 13, 8, 7 set, 1, 12, 14 clear.
  CHECK(rig.dev.regs.writes_to(kOagDebug).size() == 1 && rig.dev.regs.peek(kOagDebug) == 0x71E221E0u);
  // Step 4: counter resume, timer, exponent 5.
  CHECK(rig.dev.regs.peek(kOagCtx) == (1u | 2u | (5u << 2)));
  // Step 5.
  CHECK(rig.dev.regs.peek(kSqcnt1) == (0x5u | (1u << 30) | (1u << 29)));
  CHECK(rig.dev.regs.writes_to(kLatency).empty());   // graphics 20: no latency bit
  // Step 7: the configuration ran on rcs0's kernel context and reached the registers.
  std::vector<Runner::Run> runs = rig.runner.taken();
  CHECK(runs.size() == 1 && runs[0].engine == EngineId::Rcs0 && runs[0].queue == 0 && !rig.runner.malformed);
  CHECK(rig.dev.regs.peek(0x13000) == 0x1801 && rig.dev.regs.peek(0xE458) == 0x60000);
  CHECK(lri_pairs(runs[0].dwords).size() == 3);
  // Steps 8 and 9: status 0, head, buffer, tail in that order; the control register.
  CHECK(rig.dev.regs.wrote_in_order({{kOagStatus, 0}, {kOagHead, kGgtt}, {kOagBuffer, kGgtt | 0 | 1}, {kOagTail, kGgtt}}));
  CHECK(rig.dev.regs.peek(kOagControl) == (0x104u | 1u | (0x3Fu << 22)));
  const uint32_t ring = static_cast<uint32_t>(rig.oa.ring_bytes(0));
  CHECK(ring == 131072 - 131072 % 576);

  // Two reports landed; the tail is 64 bytes into a third.
  rig.put_report(0, 576, ring, 0x10);
  rig.put_report(576, 576, ring, 0x20);
  rig.set_tail(kOagTail, 2 * 576 + 64);
  CHECK(rig.oa.available(0) == 2 * 576);
  std::vector<uint8_t> out(4 * 576, 0);
  Xe2OaRead r = rig.oa.read(0, ByteView(out.data(), out.size()));
  CHECK(r.status == OaStatus::Ok && r.bytes == 2 * 576 && r.oa_status == 0);
  CHECK(out[0] == (0x10 | 1) && out[1] == 0x11 && out[575] == static_cast<uint8_t>(0x10 + 575) && out[576] == (0x20 | 1));
  // Read reports have id and timestamp cleared (the ring is a multiple of the report size), the rest kept.
  CHECK(rig.buffer[0] == 0 && rig.buffer[3] == 0 && rig.buffer[8] == 0 && rig.buffer[15] == 0 && rig.buffer[4] == 0x14 &&
        rig.buffer[16] == 0x20 && rig.buffer[576] == 0 && rig.buffer[576 + 4] == 0x24);
  CHECK(rig.dev.regs.peek(kOagHead) == kGgtt + 2 * 576 - (2 * 576) % 64);   // 31:6 of the new head

  // A report the tail has passed but whose id and timestamp are still 0 has not landed: it waits.
  rig.set_tail(kOagTail, 3 * 576);
  r = rig.oa.read(0, ByteView(out.data(), out.size()));
  CHECK(r.status == OaStatus::Ok && r.bytes == 0);
  rig.put_report(2 * 576, 576, ring, 0x30);
  CHECK(rig.oa.available(0) == 576);
  // Too small an output: nothing copied.
  r = rig.oa.read(0, ByteView(out.data(), 575));
  CHECK(r.status == OaStatus::NoSpace && r.bytes == 0);
  r = rig.oa.read(0, ByteView(out.data(), out.size()));
  CHECK(r.bytes == 576 && out[0] == (0x30 | 1));

  // Wrapping: fill to the end of the ring (227 reports) and two past it.
  const uint32_t reports = ring / 576;
  for (uint32_t k = 3; k < reports; ++k) rig.put_report(k * 576, 576, ring, static_cast<uint8_t>(k));
  rig.put_report(0, 576, ring, 0x40);
  rig.put_report(576, 576, ring, 0x50);
  rig.set_tail(kOagTail, 2 * 576);
  CHECK(rig.oa.available(0) == (reports - 3 + 2) * 576);
  std::vector<uint8_t> big(ring, 0);
  r = rig.oa.read(0, ByteView(big.data(), big.size()));
  CHECK(r.bytes == (reports - 1) * 576 && big[(reports - 4) * 576] == (static_cast<uint8_t>(reports - 1) | 1) &&
        big[(reports - 3) * 576] == (0x40 | 1) && big[(reports - 2) * 576] == (0x50 | 1));

  // Status: the four bits are reported and cleared; other bits stay.
  rig.dev.regs.poke(kOagStatus, 0x47u | 0x100u);
  r = rig.oa.read(0, ByteView(out.data(), out.size()));
  CHECK(r.status == OaStatus::Ok && r.bytes == 0 && r.oa_status == 0xF && rig.dev.regs.peek(kOagStatus) == 0x100u);
  rig.dev.regs.poke(kOagStatus, 0x2);
  r = rig.oa.read(0, ByteView(out.data(), out.size()));
  CHECK(r.oa_status == 0x2 && rig.oa.take_status(0) == 0xF && rig.oa.take_status(0) == 0);

  // A tail outside the ring: the unit stopped.
  rig.set_tail(kOagTail, ring);
  r = rig.oa.read(0, ByteView(out.data(), out.size()));
  CHECK(r.status == OaStatus::Stopped && r.bytes == 0 && rig.oa.available(0) == 0);
  rig.dev.regs.poke(kOagTail, kGgtt - 64);
  CHECK(rig.oa.read(0, ByteView(out.data(), out.size())).status == OaStatus::Stopped);

  // Disable, enable again (the buffer starts over), reconfigure.
  CHECK(rig.oa.disable(0) == OaStatus::Ok && !rig.oa.is_enabled(0) && rig.dev.regs.peek(kOagControl) == 0);
  CHECK(rig.oa.read(0, ByteView(out.data(), out.size())).status == OaStatus::Disabled && rig.oa.available(0) == 0);
  CHECK(rig.oa.disable(0) == OaStatus::Ok);
  rig.buffer[100] = 0x77;
  CHECK(rig.oa.enable(0) == OaStatus::Ok && rig.oa.enable(0) == OaStatus::Ok && rig.buffer[100] == 0);
  rig.set_tail(kOagTail, 0);
  CHECK(rig.oa.available(0) == 0);
  const uint32_t second[] = {0x13000, 0x2222};
  CHECK(rig.oa.set_config(0, ArrayView<const uint32_t>(second)) == OaStatus::Ok && rig.dev.regs.peek(0x13000) == 0x2222);
  const uint32_t refused[] = {kOagControl, 0};
  CHECK(rig.oa.set_config(0, ArrayView<const uint32_t>(refused)) == OaStatus::BadConfig);
  // A second stream on the unit.
  CHECK(rig.oa.open(p) == OaStatus::Busy);

  // Close: control cleared, OA_DEBUG bit 14, RPM_CONFIG1 bit 9 (graphics 20 is below 35), SQCNT1 bits 30 and 29, the wells.
  rig.dev.regs.clear_log();
  CHECK(rig.oa.close(0) == OaStatus::Ok && !rig.oa.is_open(0));
  CHECK((rig.dev.regs.peek(kOagControl) & 1u) == 0 && rig.dev.regs.peek(kOagDebug) == 0x40004000u);
  CHECK(rig.dev.regs.peek(kRpmConfig1) == 0x1 && rig.dev.regs.peek(kSqcnt1) == 0x5);
  CHECK(!rig.wells_held(Gt::Primary));
  CHECK(rig.oa.close(0) == OaStatus::NotOpen && rig.oa.read(0, ByteView(out.data(), out.size())).status == OaStatus::NotOpen);
  CHECK(rig.oa.enable(0) == OaStatus::NotOpen && rig.oa.disable(0) == OaStatus::NotOpen &&
        rig.oa.set_config(0, ArrayView<const uint32_t>(second)) == OaStatus::NotOpen && rig.oa.ring_bytes(0) == 0);
  CHECK(rig.heap.live == 0);
}

void test_large_and_disabled() {
  Rig rig(Xe2Platform::LunarLake, 2004, 2000);
  std::vector<uint8_t> large(32u << 20, 0);
  Xe2OaStreamParams p = rig.params(0, OaFormat::Pec64u64, ArrayView<const uint32_t>(kSmallConfig), 32u << 20);
  p.buffer = ByteView(large.data(), large.size());
  p.sample = false;    // no reports: context-switch reports and the MMIO trigger off; the ring is the whole buffer
  p.disabled = true;
  CHECK(rig.oa.open(p) == OaStatus::Ok && rig.oa.is_open(0) && !rig.oa.is_enabled(0));
  CHECK(rig.dev.regs.peek(kOagDebug) == (0x71E2u << 16 | 0x21E0u | 0x4000u | 0x1000u | 0x2u));
  CHECK(rig.dev.regs.peek(kOagCtx) == 1u && rig.dev.regs.writes_to(kOagBuffer).empty() && rig.dev.regs.peek(kOagControl) == 0);
  CHECK(rig.oa.ring_bytes(0) == (32u << 20));
  std::vector<uint8_t> out(1024);
  CHECK(rig.oa.read(0, ByteView(out.data(), out.size())).status == OaStatus::BadArgument);   // a stream without samples is not read
  CHECK(rig.oa.enable(0) == OaStatus::Ok && rig.dev.regs.peek(kOagBuffer) == (kGgtt | (5u << 3) | 1u));
  CHECK(rig.oa.close(0) == OaStatus::Ok);
}

void test_context_counters() {
  Rig rig(Xe2Platform::LunarLake, 2004, 2000);
  // Render: OAR.
  Xe2OaStreamParams p = rig.params(0, OaFormat::Pec64u64, ArrayView<const uint32_t>(kSmallConfig));
  p.queue = 7;
  p.queue_engine = EngineId::Rcs0;
  CHECK(rig.oa.open(p) == OaStatus::Ok);
  std::vector<Runner::Run> runs = rig.runner.taken();
  CHECK(runs.size() == 2 && runs[0].queue == 7 && runs[1].queue == 7 && runs[0].engine == EngineId::Rcs0);
  const uint32_t rcs = engine_mmio_base(EngineId::Rcs0);
  auto on = lri_pairs(runs[0].dwords);
  CHECK(on.size() == 3 && on[0] == std::make_pair(rcs + 0x360, 1u) && on[1] == std::make_pair(0x2960u, 0x102u | 1u) &&
        on[2] == std::make_pair(rcs + 0x244, 0x01000100u));
  CHECK(runs[0].dwords.size() == 8 && runs[0].dwords.back() == 0x05000000u);
  CHECK((rig.dev.regs.peek(kOagControl) & (7u << 16)) == 0);
  CHECK(rig.oa.close(0) == OaStatus::Ok);
  runs = rig.runner.taken();
  auto off = lri_pairs(runs.back().dwords);
  CHECK(runs.size() == 3 && off.size() == 3 && off[0] == std::make_pair(rcs + 0x360, 0u) && off[1] == std::make_pair(0x2960u, 0x102u) &&
        off[2] == std::make_pair(rcs + 0x244, 0x01000000u));

  // Compute: OAC, the engine select written to OACONTROL first, run alone.
  rig.dev.regs.clear_log();
  p.queue = 9;
  p.queue_engine = EngineId::Ccs2;
  CHECK(rig.oa.open(p) == OaStatus::Ok);
  const uint32_t ccs = engine_mmio_base(EngineId::Ccs2);
  runs = rig.runner.taken();
  on = lri_pairs(runs[3].dwords);
  CHECK(runs[3].engine == EngineId::Ccs2 && runs[3].queue == 9 && on.size() == 3 && on[0] == std::make_pair(ccs + 0x360, 1u) &&
        on[1] == std::make_pair(0x15114u, 0x103u) && on[2] == std::make_pair(ccs + 0x244, 0x01800180u));
  CHECK(rig.dev.regs.writes_to(kOagControl).size() >= 2 && rig.dev.regs.writes_to(kOagControl)[0] == (2u << 16));
  CHECK(rig.dev.regs.peek(kOagControl) == (0x104u | 1u | (0x3Fu << 22) | (2u << 16)));   // step 9 with the compute select
  CHECK(rig.oa.close(0) == OaStatus::Ok);
  off = lri_pairs(rig.runner.taken().back().dwords);
  CHECK(off.size() == 3 && off[1] == std::make_pair(0x15114u, 0x102u) && off[2] == std::make_pair(ccs + 0x244, 0x01800000u));

  // A queue on an engine that is not the unit's.
  p.queue_engine = EngineId::Vcs0;
  CHECK(rig.oa.open(p) == OaStatus::BadArgument);
  p.queue_engine = EngineId::Count;
  CHECK(rig.oa.open(p) == OaStatus::BadArgument);

  // Video: OAM SCMI 0 with a video queue: no context counters, only the configuration on the queue.
  const size_t before = rig.runner.taken().size();
  Xe2OaStreamParams v = rig.params(2, OaFormat::Mpec8u32B8C8, ArrayView<const uint32_t>(kMediaConfig));
  v.queue = 11;
  v.queue_engine = EngineId::Vcs1;
  CHECK(rig.oa.open(v) == OaStatus::Ok);
  runs = rig.runner.taken();
  CHECK(runs.size() == before + 1 && runs.back().engine == EngineId::Vcs1 && runs.back().queue == 11);
  CHECK(rig.wells_held(Gt::Media) && !rig.wells_held(Gt::Primary));
  CHECK(rig.dev.regs.peek(kScmi0 + 0x194) == (4u | 1u));   // MPEC8u32: select 2 in 3:1
  CHECK(rig.dev.regs.peek(kMedia + kSqcnt1) == ((1u << 30) | (1u << 29)));
  CHECK(rig.oa.close(2) == OaStatus::Ok && rig.runner.taken().size() == before + 1 && !rig.wells_held(Gt::Media));
}

void test_oam_wrap() {
  // Panther Lake (graphics 30): the latency bit; a 192-byte format does not divide the ring, so reports wrap and are zeroed whole.
  Rig rig(Xe2Platform::PantherLake, 3000, 3000);
  rig.dev.regs.poke(kMedia + kRpmConfig1, 0x200);
  Xe2OaStreamParams p = rig.params(1, OaFormat::Mpec8u64B8C8, ArrayView<const uint32_t>(kMediaConfig));
  CHECK(rig.oa.open(p) == OaStatus::Ok);
  CHECK((rig.dev.regs.peek(kLatency) & (1u << 4)) != 0);
  CHECK(rig.runner.taken().back().engine == EngineId::Vcs0);   // SAG has no engines (13.2.1)
  CHECK(rig.dev.regs.peek(kSag + 0x194) == (2u | 1u) && rig.dev.regs.peek(kSag + 0x198) == 0x71E221E0u);
  const uint32_t ring = static_cast<uint32_t>(rig.oa.ring_bytes(1));
  CHECK(ring == 131072);   // only OAG sampling streams drop the remainder
  // Walk to the end: 682 reports end 128 bytes before the end; the 683rd wraps.
  const uint32_t reports = ring / 192;
  for (uint32_t k = 0; k < reports; ++k) rig.put_report(k * 192, 192, ring, static_cast<uint8_t>(k * 3));
  rig.set_tail(kSag + 0x1A4, reports * 192);
  std::vector<uint8_t> out(ring + 1024, 0);
  Xe2OaRead r = rig.oa.read(1, ByteView(out.data(), out.size()));
  CHECK(r.bytes == uint64_t{reports} * 192);
  rig.put_report(reports * 192, 192, ring, 0x99);
  rig.set_tail(kSag + 0x1A4, (reports * 192 + 192) % ring);
  r = rig.oa.read(1, ByteView(out.data(), out.size()));
  CHECK(r.bytes == 192 && out[0] == (0x99 | 1) && out[127] == static_cast<uint8_t>(0x99 + 127) && out[128] == static_cast<uint8_t>(0x99 + 128) &&
        out[191] == static_cast<uint8_t>(0x99 + 191));
  bool zero = true;
  for (uint32_t i = 0; i < 64; ++i) zero = zero && rig.buffer[i] == 0;
  for (uint32_t i = ring - 128; i < ring; ++i) zero = zero && rig.buffer[i] == 0;
  CHECK(zero);   // the whole wrapped report
  CHECK(rig.dev.regs.peek(kSag + 0x1A0) == kGgtt + 64);
  CHECK(rig.oa.close(1) == OaStatus::Ok);
  CHECK((rig.dev.regs.peek(kLatency) & (1u << 4)) != 0);   // never cleared (13.2.1)
  CHECK(rig.dev.regs.peek(kMedia + kRpmConfig1) == 0);     // media 30 is below 35

  // Formats the unit does not take, and bad buffers.
  CHECK(rig.oa.open(rig.params(1, OaFormat::Pec64u64, ArrayView<const uint32_t>(kMediaConfig))) == OaStatus::BadFormat);
  CHECK(rig.oa.open(rig.params(0, OaFormat::Mpec8u32B8C8, ArrayView<const uint32_t>(kSmallConfig))) == OaStatus::BadFormat);
  Xe2OaStreamParams bad = rig.params(1, OaFormat::Mpec8u32B8C8, ArrayView<const uint32_t>(kMediaConfig));
  bad.ggtt_address = kGgtt + 32;
  CHECK(rig.oa.open(bad) == OaStatus::BadArgument);
  bad = rig.params(1, OaFormat::Mpec8u32B8C8, ArrayView<const uint32_t>(kMediaConfig), 3u << 17);
  CHECK(rig.oa.open(bad) == OaStatus::BadArgument);
  bad = rig.params(1, OaFormat::Mpec8u32B8C8, ArrayView<const uint32_t>(kMediaConfig), 2u << 20);   // larger than the view
  CHECK(rig.oa.open(bad) == OaStatus::BadArgument);
  bad = rig.params(1, OaFormat::Mpec8u32B8C8, ArrayView<const uint32_t>(kMediaConfig));
  bad.ggtt_address = 0xFFFE0000u;   // 128 KiB from there passes 4 GiB? exactly reaches it: allowed
  CHECK(rig.oa.open(bad) == OaStatus::Ok && rig.oa.close(1) == OaStatus::Ok);
  bad.ggtt_address = 0xFFFF0000u;
  CHECK(rig.oa.open(bad) == OaStatus::BadArgument);
  bad = rig.params(1, OaFormat::Mpec8u32B8C8, ArrayView<const uint32_t>(kMediaConfig));
  bad.periodic = true;
  bad.period_exponent = 32;
  CHECK(rig.oa.open(bad) == OaStatus::BadArgument);
  bad.period_exponent = 31;
  CHECK(rig.oa.open(bad) == OaStatus::Ok && (rig.dev.regs.peek(kSag + 0x1BC) == (1u | 2u | (31u << 2))) && rig.oa.close(1) == OaStatus::Ok);
  bad = rig.params(9, OaFormat::Mpec8u32B8C8, ArrayView<const uint32_t>(kMediaConfig));
  CHECK(rig.oa.open(bad) == OaStatus::BadArgument);
  bad = rig.params(1, OaFormat::Count, ArrayView<const uint32_t>(kMediaConfig));
  CHECK(rig.oa.open(bad) == OaStatus::BadArgument);
  CHECK(rig.oa.open(rig.params(1, OaFormat::Mpec8u32B8C8, ArrayView<const uint32_t>())) == OaStatus::BadConfig);
  CHECK(!rig.wells_held(Gt::Media) && rig.heap.live == 0);
}

void test_mert() {
  Rig rig(Xe2Platform::CrescentIsland, 3511, 3503);
  CHECK(rig.oa.units().count == 5);
  CHECK(rig.oa.open(rig.params(1, OaFormat::Mpec8u64B8C8, ArrayView<const uint32_t>(kMertConfig))) == OaStatus::BadFormat);
  const uint32_t latency[] = {0x145194, 0x80000000u};
  CHECK(rig.oa.open(rig.params(1, OaFormat::Mpec8u32B8C8, ArrayView<const uint32_t>(latency))) == OaStatus::BadConfig);
  rig.dev.regs.poke(kRpmConfig1, 0x200);
  CHECK(rig.oa.open(rig.params(1, OaFormat::Mpec8u32B8C8, ArrayView<const uint32_t>(kMertConfig))) == OaStatus::Ok);
  CHECK(rig.dev.regs.peek(kMertControl) == (4u | 1u) && rig.dev.regs.peek(0x1453A4) == 0x71E221E0u &&
        rig.dev.regs.peek(0x1453B4) == (kGgtt | 1u) && rig.dev.regs.peek(0x145340) == 0x6400);
  CHECK(rig.runner.taken().back().engine == EngineId::Ccs0 && rig.wells_held(Gt::Primary));
  CHECK(rig.dev.regs.writes_to(kLatency).empty());   // MERT is not an OAM unit
  // OAG can run beside it.
  CHECK(rig.oa.open(rig.params(0, OaFormat::Pec64u64, ArrayView<const uint32_t>(kSmallConfig))) == OaStatus::Ok);
  CHECK(rig.oa.is_open(0) && rig.oa.is_open(1) && rig.oa.close(0) == OaStatus::Ok && rig.oa.is_open(1));
  CHECK(rig.oa.close(1) == OaStatus::Ok);
  CHECK(rig.dev.regs.peek(kRpmConfig1) == 0x200);   // graphics 35.11: RPM_CONFIG1 is left alone
  // The SAG unit on the media GT (35.03, graphics 35): latency bit set, RPM_CONFIG1 kept.
  rig.dev.regs.poke(kMedia + kRpmConfig1, 0x200);
  CHECK(rig.oa.open(rig.params(2, OaFormat::Mpec8u64B8C8, ArrayView<const uint32_t>(kMediaConfig))) == OaStatus::Ok);
  CHECK((rig.dev.regs.peek(kLatency) & (1u << 4)) != 0 && rig.oa.close(2) == OaStatus::Ok && rig.dev.regs.peek(kMedia + kRpmConfig1) == 0x200);
}

void test_failures() {
  // Wells that never acknowledge: nothing of the unit is touched.
  {
    Rig rig(Xe2Platform::LunarLake, 2004, 2000, FakeIntelXe2Device::Mode::Never);
    rig.dev.regs.clear_log();
    CHECK(rig.oa.open(rig.params(0, OaFormat::Pec64u64, ArrayView<const uint32_t>(kSmallConfig))) == OaStatus::Forcewake);
    CHECK(rig.dev.regs.writes_to(kOagDebug).empty() && rig.dev.regs.writes_to(kOagControl).empty() && !rig.oa.is_open(0));
    CHECK(rig.runner.taken().empty());
  }
  // The configuration batch fails: everything is undone.
  {
    Rig rig(Xe2Platform::LunarLake, 2004, 2000);
    rig.runner.fail_at = 0;
    CHECK(rig.oa.open(rig.params(0, OaFormat::Pec64u64, ArrayView<const uint32_t>(kSmallConfig))) == OaStatus::BatchFailed);
    CHECK(!rig.oa.is_open(0) && !rig.wells_held(Gt::Primary) && rig.dev.regs.peek(kSqcnt1) == 0 &&
          rig.dev.regs.peek(kOagDebug) == 0x40004000u && rig.dev.regs.writes_to(kOagControl).empty());
    // The context batch fails (render queue): the configuration never runs; the counters are not "turned off" either.
    rig.runner.fail_at = 1;
    Xe2OaStreamParams p = rig.params(0, OaFormat::Pec64u64, ArrayView<const uint32_t>(kSmallConfig));
    p.queue = 3;
    CHECK(rig.oa.open(p) == OaStatus::BatchFailed && rig.runner.taken().size() == 2 && !rig.oa.is_open(0));
    // The configuration fails after the context counters went on: they are turned off again.
    rig.runner.fail_at = 3;
    CHECK(rig.oa.open(p) == OaStatus::BatchFailed && !rig.oa.is_open(0));
    const std::vector<Runner::Run> runs = rig.runner.taken();
    CHECK(runs.size() == 5 && lri_pairs(runs[4].dwords).size() == 3 && lri_pairs(runs[4].dwords)[0].second == 0);
    // Out of memory for the configuration batch.
    rig.runner.fail_at = -1;
    rig.heap.fail_after = 0;
    CHECK(rig.oa.open(rig.params(0, OaFormat::Pec64u64, ArrayView<const uint32_t>(kSmallConfig))) == OaStatus::OutOfMemory);
    CHECK(!rig.oa.is_open(0) && !rig.wells_held(Gt::Primary));
    rig.heap.fail_after = -1;
    CHECK(rig.oa.open(rig.params(0, OaFormat::Pec64u64, ArrayView<const uint32_t>(kSmallConfig))) == OaStatus::Ok);
    rig.heap.fail_after = 0;
    CHECK(rig.oa.set_config(0, ArrayView<const uint32_t>(kSmallConfig)) == OaStatus::OutOfMemory && rig.oa.is_open(0));
    rig.heap.fail_after = -1;
    rig.runner.fail_at = rig.runner.count.load();
    CHECK(rig.oa.set_config(0, ArrayView<const uint32_t>(kSmallConfig)) == OaStatus::BatchFailed && rig.oa.is_open(0));
    CHECK(rig.oa.close(0) == OaStatus::Ok);
    CHECK(rig.heap.live == 0);
  }
  // The control register's bit 0 never clears: close waits 50 ms, reports it, and closes anyway.
  {
    Rig rig(Xe2Platform::LunarLake, 2004, 2000);
    CHECK(rig.oa.open(rig.params(0, OaFormat::Pec64u64, ArrayView<const uint32_t>(kSmallConfig))) == OaStatus::Ok);
    rig.dev.regs.define(kOagControl).on_write([&rig](uint64_t v) { rig.dev.regs.poke(kOagControl, v | 1u); });
    const uint64_t t0 = rig.time.now_us();
    CHECK(rig.oa.close(0) == OaStatus::DisableTimeout && !rig.oa.is_open(0) && !rig.wells_held(Gt::Primary));
    CHECK(rig.time.now_us() - t0 >= 50000 && rig.time.now_us() - t0 < 200000);
    CHECK(rig.dev.regs.peek(kOagDebug) == 0x40004000u && rig.dev.regs.peek(kSqcnt1) == 0);
  }
  // A media GT with no engine that has a unit: no stream there.
  {
    Rig rig(Xe2Platform::LunarLake, 2004, 2000, FakeIntelXe2Device::Mode::Follow, engine_bit(EngineId::Rcs0) | engine_bit(EngineId::Gsccs0));
    CHECK(rig.oa.open(rig.params(1, OaFormat::Mpec8u32B8C8, ArrayView<const uint32_t>(kMediaConfig))) == OaStatus::NoEngine);
    CHECK(!rig.wells_held(Gt::Media));
  }
  for (uint32_t s = 0; s <= static_cast<uint32_t>(OaStatus::Disabled); ++s) CHECK(oa_status_name(static_cast<OaStatus>(s))[0] != '?');
}

void test_destructor_closes() {
  FakeIntelXe2Device dev;
  dev.add_xe2_wells();
  FakeDriverTime time;
  IntelXe2Mmio mmio{dev.regs, false};
  const Xe2Identity id = make_identity(Xe2Platform::LunarLake, 2004, 2000);
  IntelXe2Forcewake forcewake(mmio, time, id, media_ip_engines(2000));
  HeapAllocator heap;
  Runner runner(dev);
  std::vector<uint8_t> buffer(128 * 1024);
  {
    IntelXe2Oa oa(mmio, forcewake, time, heap, runner, id, all_engines(id), 19200000);
    Xe2OaStreamParams p;
    p.unit = 1;
    p.format = OaFormat::Mpec8u32B8C8;
    p.ggtt_address = kGgtt;
    p.buffer = ByteView(buffer.data(), buffer.size());
    p.buffer_bytes = buffer.size();
    p.config = ArrayView<const uint32_t>(kMediaConfig);
    CHECK(oa.open(p) == OaStatus::Ok && forcewake.gt(Gt::Media).users(Domain::Gt) == 1);
    CHECK(oa.timestamp_hz() == 19200000);
  }
  CHECK(forcewake.gt(Gt::Media).users(Domain::Gt) == 0 && (dev.regs.peek(kSag + 0x194) & 1u) == 0);
}

// Streams on two units from their own threads (each thread is also "the hardware" of its unit), while a third polls both.
void test_threads() {
  Rig rig(Xe2Platform::LunarLake, 2004, 2000);
  std::vector<uint8_t> second(128 * 1024, 0);
  std::atomic<bool> stop{false};
  std::atomic<int> failures{0};
  auto worker = [&](uint32_t unit, OaFormat format, ArrayView<const uint32_t> config, std::vector<uint8_t>* mem, uint32_t ggtt,
                    uint32_t tail_reg) {
    const uint32_t size = oa_format_info(format).bytes;
    for (int round = 0; round < 20; ++round) {
      Xe2OaStreamParams p = rig.params(unit, format, config);
      p.buffer = ByteView(mem->data(), mem->size());
      p.buffer_bytes = mem->size();
      p.ggtt_address = ggtt;
      if (rig.oa.open(p) != OaStatus::Ok) {
        ++failures;
        continue;
      }
      const uint32_t ring = static_cast<uint32_t>(rig.oa.ring_bytes(unit));
      uint32_t offset = 0, got = 0;
      std::vector<uint8_t> out(4 * size);
      for (int k = 0; k < 10; ++k) {
        for (uint32_t i = 0; i < size; ++i) (*mem)[(offset + i) % ring] = static_cast<uint8_t>(k + 1);
        offset = (offset + size) % ring;
        rig.dev.regs.poke(tail_reg, ggtt + offset);
        const Xe2OaRead r = rig.oa.read(unit, ByteView(out.data(), out.size()));
        if (r.status != OaStatus::Ok || r.bytes != size || out[1] != static_cast<uint8_t>(k + 1)) ++failures;
        got += static_cast<uint32_t>(r.bytes);
      }
      if (got != 10 * size || rig.oa.close(unit) != OaStatus::Ok) ++failures;
    }
  };
  std::thread poller([&] {
    while (!stop.load()) {
      (void)rig.oa.available(0);
      (void)rig.oa.available(2);
      (void)rig.oa.is_open(0);
      (void)rig.oa.take_status(2);
    }
  });
  std::thread a(worker, 0u, OaFormat::Pec64u64, ArrayView<const uint32_t>(kSmallConfig), &rig.buffer, kGgtt, kOagTail);
  std::thread b(worker, 2u, OaFormat::Mpec8u32B8C8, ArrayView<const uint32_t>(kMediaConfig), &second, 0x00800000u, kScmi0 + 0x1A4);
  a.join();
  b.join();
  stop = true;
  poller.join();
  CHECK(failures.load() == 0);
  CHECK(!rig.wells_held(Gt::Primary) && !rig.wells_held(Gt::Media) && rig.heap.live == 0 && !rig.runner.malformed);
}

}  // namespace

int main() {
  test_formats();
  test_units();
  test_sizes();
  test_whitelist();
  test_batches();
  test_reports();
  test_oag_stream();
  test_large_and_disabled();
  test_context_counters();
  test_oam_wrap();
  test_mert();
  test_failures();
  test_destructor_closes();
  test_threads();
  if (g_failed) {
    printf("IntelXe2OaTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelXe2OaTest: all passed\n");
  return 0;
}
