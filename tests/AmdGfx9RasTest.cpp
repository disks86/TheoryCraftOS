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

// Host test of the GFX RAS code of docs/Hardware/AMD/Vega.md 15.8 and Vega.Ras.md (AmdGfx9Ras), against FakeAmdGfx9Gpu with a model of
// the counters: every counter register banked per GRBM_GFX_INDEX selection, clear-on-read on Vega 20 / Arcturus and cleared by a 0
// write on Aldebaran; the UTC index / count pairs (clear on read, or cleared by WRITE_COUNTERS); the Aldebaran error-status registers
// and the MMHUB 1.7 counters. Checked: the generated tables against the companion's counts and rules, the totals and the hits (with
// their names) for each chip, that every SE / instance the companion lists is read exactly once and the broadcast restored, the clears,
// the UTC preamble / restore order, the Aldebaran instance decode, a hit list too small, refusals on chips without GFX RAS and with a
// missing segment, the GDS clear packet and its register sequence, its time-out and refusals, and two threads querying at once.
#include <stdio.h>
#include <map>
#include <mutex>
#include <string.h>
#include <thread>
#include <vector>
#include "FakeAmdGfx9Gpu.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Ras.hpp"

using namespace hardware::amd_gfx9;
using amdgfx9test::FakeAmdGfx9Gpu;
using amdgfx9test::gc_byte;
namespace gcr = hardware::amd_gfx9::reg::gc;
namespace core = hardware::amd_core;
using W = drivertest::RegisterModel::Write;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kMmhubBase = 0x1A000;   // Aldebaran MMHUB segment 0 (Vega.Ras.md 6)
uint64_t mm_byte(uint32_t offset) { return 4ull * (kMmhubBase + offset); }

template <typename T, size_t N>
ArrayView<const T> tview(const T (&a)[N]) { return ArrayView<const T>(a, N); }

ArrayView<const ras::CounterRegister> registers_of(Chip chip) {
  switch (chip) {
    case Chip::kVega20: return tview(ras::vega20::kRegisters);
    case Chip::kArcturus: return tview(ras::arcturus::kRegisters);
    default: return tview(ras::aldebaran::kRegisters);
  }
}
ArrayView<const ras::CounterField> fields_of(Chip chip) {
  switch (chip) {
    case Chip::kVega20: return tview(ras::vega20::kFields);
    case Chip::kArcturus: return tview(ras::arcturus::kFields);
    default: return tview(ras::aldebaran::kFields);
  }
}
const char* const* register_names_of(Chip chip) {
  switch (chip) {
    case Chip::kVega20: return ras::vega20::kRegisterNames;
    case Chip::kArcturus: return ras::arcturus::kRegisterNames;
    default: return ras::aldebaran::kRegisterNames;
  }
}
uint32_t register_index(Chip chip, const char* name) {
  const auto regs = registers_of(chip);
  for (uint32_t i = 0; i < regs.size(); ++i)
    if (strcmp(register_names_of(chip)[i], name) == 0) return i;
  printf("no register %s\n", name);
  ++g_failed;
  return 0;
}

// The counter model.
struct RasModel {
  RasModel(FakeAmdGfx9Gpu& gpu, Chip chip) : gpu(gpu), chip(chip) {
    const bool clear_on_read = chip != Chip::kAldebaran;
    for (const ras::CounterRegister& r : registers_of(chip)) {
      const uint64_t byte = gc_byte(hardware::amd_gfx9::reg::Reg{r.segment, r.offset});
      gpu.bar.define(byte)
          .on_read([this, byte, clear_on_read](uint64_t) -> uint64_t {
            std::lock_guard<std::mutex> guard(mutex);
            const uint32_t index = static_cast<uint32_t>(this->gpu.bar.peek(gc_byte(gcr::kGrbmGfxIndex)));
            const auto key = std::make_pair(byte, index);
            const uint32_t value = counters[key];
            ++reads[key];
            if (clear_on_read) counters[key] = 0;
            return value;
          })
          .on_write([this, byte](uint64_t v) {
            std::lock_guard<std::mutex> guard(mutex);
            const uint32_t index = static_cast<uint32_t>(this->gpu.bar.peek(gc_byte(gcr::kGrbmGfxIndex)));
            counters[{byte, index}] = static_cast<uint32_t>(v);
          });
    }
    if (chip == Chip::kAldebaran) {
      for (const ras::UtcGroupBanked& g : ras::aldebaran::kUtcGroups) utc_group(g.index_reg, g.count_reg, false, g.write_counters_bit);
    } else {
      const auto add = [&](const ras::UtcGroup& g) { utc_group(g.index_reg, g.count_reg, true, 0); };
      if (chip == Chip::kVega20) for (const auto& g : ras::vega20::kUtcGroups) add(g);
      else for (const auto& g : ras::arcturus::kUtcGroups) add(g);
    }
  }
  void utc_group(uint16_t index_reg, uint16_t count_reg, bool clear_on_read, uint8_t write_bit) {
    const uint64_t ib = gc_byte(hardware::amd_gfx9::reg::Reg{0, index_reg});
    const uint64_t cb = gc_byte(hardware::amd_gfx9::reg::Reg{0, count_reg});
    gpu.bar.define(cb)
        .on_read([this, ib, cb, clear_on_read](uint64_t) -> uint64_t {
          std::lock_guard<std::mutex> guard(mutex);
          const auto key = std::make_pair(cb, static_cast<uint32_t>(this->gpu.bar.peek(ib)));
          const uint32_t value = utc[key];
          if (clear_on_read) utc[key] = 0;
          return value;
        })
        .on_write([this, ib, cb, clear_on_read, write_bit](uint64_t v) {
          std::lock_guard<std::mutex> guard(mutex);
          const auto key = std::make_pair(cb, static_cast<uint32_t>(this->gpu.bar.peek(ib)));
          if (clear_on_read) {
            utc[key] = static_cast<uint32_t>(v);
          } else if (v & (1ull << write_bit)) {
            utc[key] = 0;
          }
        });
  }
  void set(const char* name, uint32_t se, uint32_t instance, uint32_t value) {
    const ras::CounterRegister& r = registers_of(chip)[register_index(chip, name)];
    std::lock_guard<std::mutex> guard(mutex);
    counters[{gc_byte(hardware::amd_gfx9::reg::Reg{r.segment, r.offset}), grbm_gfx_index_value(se, 0, instance)}] = value;
  }
  uint32_t get(const char* name, uint32_t se, uint32_t instance) {
    const ras::CounterRegister& r = registers_of(chip)[register_index(chip, name)];
    std::lock_guard<std::mutex> guard(mutex);
    return counters[{gc_byte(hardware::amd_gfx9::reg::Reg{r.segment, r.offset}), grbm_gfx_index_value(se, 0, instance)}];
  }
  void set_utc(uint16_t count_reg, uint32_t index, uint32_t value) {
    std::lock_guard<std::mutex> guard(mutex);
    utc[{gc_byte(hardware::amd_gfx9::reg::Reg{0, count_reg}), index}] = value;
  }
  uint32_t get_utc(uint16_t count_reg, uint32_t index) {
    std::lock_guard<std::mutex> guard(mutex);
    return utc[{gc_byte(hardware::amd_gfx9::reg::Reg{0, count_reg}), index}];
  }
  uint64_t total_reads() {
    std::lock_guard<std::mutex> guard(mutex);
    uint64_t n = 0;
    for (const auto& e : reads) n += e.second;
    return n;
  }
  uint32_t reads_of(const char* name, uint32_t se, uint32_t instance) {
    const ras::CounterRegister& r = registers_of(chip)[register_index(chip, name)];
    std::lock_guard<std::mutex> guard(mutex);
    return reads[{gc_byte(hardware::amd_gfx9::reg::Reg{r.segment, r.offset}), grbm_gfx_index_value(se, 0, instance)}];
  }

  FakeAmdGfx9Gpu& gpu;
  Chip chip;
  std::mutex mutex;
  std::map<std::pair<uint64_t, uint32_t>, uint32_t> counters, reads, utc;
};

struct Rig {
  explicit Rig(Chip chip) : mmio(gpu.bar, time), gc(mmio, chip, bases(chip)), ras(gc), model(gpu, chip) {}
  FakeAmdGfx9Gpu gpu;
  drivertest::FakeDriverTime time;
  core::AmdCoreMmio mmio;
  AmdGfx9Gc gc;
  AmdGfx9Ras ras;
  RasModel model;
};

uint64_t expected_reads(Chip chip) {
  uint64_t n = 0;
  for (const ras::CounterRegister& r : registers_of(chip)) n += uint64_t{r.ses} * r.instances;
  return n;
}

void test_tables() {
  // The companion's counts (the generator checks them too; this keeps the header honest).
  CHECK_EQ(sizeof(ras::vega20::kRegisters) / sizeof(ras::vega20::kRegisters[0]), 33);
  CHECK_EQ(sizeof(ras::vega20::kFields) / sizeof(ras::vega20::kFields[0]), 108);
  CHECK_EQ(sizeof(ras::arcturus::kRegisters) / sizeof(ras::arcturus::kRegisters[0]), 35);
  CHECK_EQ(sizeof(ras::arcturus::kFields) / sizeof(ras::arcturus::kFields[0]), 135);
  CHECK_EQ(sizeof(ras::aldebaran::kRegisters) / sizeof(ras::aldebaran::kRegisters[0]), 32);
  CHECK_EQ(sizeof(ras::aldebaran::kFields) / sizeof(ras::aldebaran::kFields[0]), 164);
  for (Chip chip : {Chip::kVega20, Chip::kArcturus, Chip::kAldebaran}) {
    const auto regs = registers_of(chip);
    for (const ras::CounterField& f : fields_of(chip)) {
      CHECK(f.reg < regs.size());
      CHECK(f.sec_width + f.ded_width > 0);
      CHECK(f.sec_shift + f.sec_width <= 32 && f.ded_shift + f.ded_width <= 32);
    }
  }
  // A few rows checked by hand against Vega.Ras.md.
  const ras::CounterRegister& sq = ras::vega20::kRegisters[register_index(Chip::kVega20, "SQ_EDC_SEC_CNT")];
  CHECK(sq.segment == 0 && sq.offset == 0x03A3 && sq.ses == 4 && sq.instances == 16);
  const ras::CounterRegister& rlc = ras::arcturus::kRegisters[register_index(Chip::kArcturus, "RLC_EDC_CNT2")];
  CHECK(rlc.segment == 1 && rlc.offset == 0x4D41 && rlc.ses == 1 && rlc.instances == 1);
  const ras::CounterRegister& tci = ras::aldebaran::kRegisters[register_index(Chip::kAldebaran, "TCI_EDC_CNT")];
  CHECK(tci.offset == 0x0B60 && tci.instances == 69);
  CHECK_EQ(ras::vega20::kFields[0].sec_shift, 2);
  CHECK_EQ(ras::vega20::kFields[0].sec_width, 2);
  CHECK_EQ(ras::vega20::kFields[0].ded_shift, 0);
  CHECK_EQ(ras::vega20::kFields[0].ded_width, 2);
  CHECK_EQ(ras::vega20::kUtcGroups[2].ded_width, 0);   // Vega 20 2M: "(none read)"
  CHECK_EQ(ras::aldebaran::kUtcGroups[5].blocks, 8);
  CHECK_EQ(ras::aldebaran::kUtcGroups[5].write_counters_bit, 12);
  CHECK_EQ(ras::mmhub17::kRegisters[17].offset, 0x0A54);
  // Instance decode of Aldebaran UTC groups: j = (bank x ways + way) x blocks + block.
  const ras::UtcGroupBanked& g4k = ras::aldebaran::kUtcGroups[5];   // 8 banks, 2 ways, 8 blocks
  const UtcPlace p = utc_instance_place(g4k, 5 * 16 + 1 * 8 + 3);
  CHECK(p.bank == 5 && p.way == 1 && p.block == 3);
  CHECK_EQ(ras_field(0xF0u, 4, 2), 3);
  CHECK_EQ(ras_field(0xFFFFFFFFu, 31, 1), 1);
  CHECK_EQ(ras_field(0xFFFFFFFFu, 0, 0), 0);
  CHECK(AmdGfx9Ras::supported(Chip::kVega20) && AmdGfx9Ras::supported(Chip::kArcturus) && AmdGfx9Ras::supported(Chip::kAldebaran));
  for (Chip c : {Chip::kVega10, Chip::kVega12, Chip::kRaven, Chip::kPicasso, Chip::kRaven2, Chip::kRenoir, Chip::kGreenSardine})
    CHECK(!AmdGfx9Ras::supported(c));
}

void test_vega20_query() {
  Rig rig(Chip::kVega20);
  rig.model.set("CPC_EDC_SCRATCH_CNT", 0, 0, 0xE);           // SEC (3:2) = 3, DED (1:0) = 2
  rig.model.set("SQ_EDC_SEC_CNT", 3, 15, 0x00030001u);        // the last SE / instance
  rig.model.set("TCI_EDC_CNT", 0, 71, 0x1);                  // instance 71 of 72
  rig.model.set_utc(0x0862, 7, (3u << 12) | (1u << 14));    // VM_L2_MEM_ECC_CNT memory 7: SEC 3, DED 1
  rig.model.set_utc(0x0811, 2, (2u << 13) | (3u << 15));    // ATC 2M: SEC 2, DED not read
  rig.gpu.bar.clear_log();
  RasQuery q;
  RasHit hits[32];
  CHECK(rig.ras.query(&q, ArrayView<RasHit>(hits)) == GcStatus::kOk);
  CHECK_EQ(rig.model.total_reads(), expected_reads(Chip::kVega20));
  CHECK_EQ(rig.model.reads_of("SQ_EDC_SEC_CNT", 3, 15), 1);
  CHECK_EQ(rig.model.reads_of("TCI_EDC_CNT", 0, 71), 1);
  CHECK_EQ(rig.model.reads_of("TCI_EDC_CNT", 1, 0), 0);      // only SE 0 for a one-SE register
  CHECK_EQ(rig.gpu.bar.peek(gc_byte(gcr::kGrbmGfxIndex)), kGrbmGfxIndexBroadcast);
  // Expected totals from the field tables.
  uint64_t sec = 3, ded = 2;   // CPC scratch
  // SQ_EDC_SEC_CNT 0x00030001 and TCI_EDC_CNT 0x1: count through the table.
  for (const char* name : {"SQ_EDC_SEC_CNT", "TCI_EDC_CNT"}) {
    const uint32_t value = strcmp(name, "TCI_EDC_CNT") == 0 ? 0x1u : 0x00030001u;
    const uint32_t r = register_index(Chip::kVega20, name);
    for (const ras::CounterField& f : ras::vega20::kFields) {
      if (f.reg != r) continue;
      sec += ras_field(value, f.sec_shift, f.sec_width);
      ded += ras_field(value, f.ded_shift, f.ded_width);
    }
  }
  CHECK(sec > 3);   // the SQ / TCI values hit at least one field
  sec += 3 + 2;     // UTC
  ded += 1;
  CHECK_EQ(q.counts.correctable, sec);
  CHECK_EQ(q.counts.uncorrectable, ded);
  CHECK(q.hits >= 4 && q.hits <= 32);
  // The first hit is the CPC scratch field, named from the companion.
  CHECK(hits[0].source == RasSource::kGfxCounter && hits[0].correctable == 3 && hits[0].uncorrectable == 2);
  CHECK(strcmp(AmdGfx9Ras::hit_name(Chip::kVega20, hits[0]), "CPC_SCRATCH") == 0);
  bool saw_utc = false;
  for (uint32_t i = 0; i < q.hits; ++i) {
    if (hits[i].source != RasSource::kUtc || hits[i].index != 0) continue;
    saw_utc = true;
    CHECK(hits[i].instance == 7 && hits[i].correctable == 3 && hits[i].uncorrectable == 1);
    CHECK(strcmp(AmdGfx9Ras::hit_name(Chip::kVega20, hits[i]), "VM_L2_MEM") == 0);
  }
  CHECK(saw_utc);
  // The UTC preamble and restore: every index register 255 first and last, every count register written 0 once.
  for (const ras::UtcGroup& g : ras::vega20::kUtcGroups) {
    const auto writes = rig.gpu.bar.writes_to(gc_byte(hardware::amd_gfx9::reg::Reg{0, g.index_reg}));
    CHECK_EQ(writes.size(), g.memories + 2u);
    CHECK_EQ(writes.front(), kUtcIndexIdle);
    CHECK_EQ(writes.back(), kUtcIndexIdle);
    for (uint32_t i = 0; i < g.memories; ++i) CHECK_EQ(writes[i + 1], i);
    const auto counts = rig.gpu.bar.writes_to(gc_byte(hardware::amd_gfx9::reg::Reg{0, g.count_reg}));
    CHECK_EQ(counts.size(), 1);
    CHECK_EQ(counts[0], 0);
  }
  // Vega 20 never writes a counter register (they clear on read), and a second query finds nothing.
  CHECK_EQ(rig.gpu.bar.writes_to(gc_byte(hardware::amd_gfx9::reg::Reg{0, 0x118E})).size(), 0);
  CHECK(rig.ras.query(&q, ArrayView<RasHit>(hits)) == GcStatus::kOk);
  CHECK_EQ(q.counts.correctable, 0);
  CHECK_EQ(q.counts.uncorrectable, 0);
  CHECK_EQ(q.hits, 0);
}

void test_arcturus_segment1_and_small_output() {
  Rig rig(Chip::kArcturus);
  rig.model.set("RLC_EDC_CNT2", 0, 0, 0xFFFFFFFFu);   // every field of RLC_EDC_CNT2 saturated
  rig.model.set("SQ_EDC_CNT", 7, 0, 0x1);            // SE 7: Arcturus has 8 SEs for SQ
  RasQuery q;
  RasHit hits[2];
  CHECK(rig.ras.query(&q, ArrayView<RasHit>(hits)) == GcStatus::kOk);
  uint32_t rlc_fields = 0;
  uint64_t sec = 0, ded = 0;
  const uint32_t r = register_index(Chip::kArcturus, "RLC_EDC_CNT2");
  const uint32_t s = register_index(Chip::kArcturus, "SQ_EDC_CNT");
  for (const ras::CounterField& f : ras::arcturus::kFields) {
    if (f.reg == r) {
      ++rlc_fields;
      sec += ras_field(0xFFFFFFFFu, f.sec_shift, f.sec_width);
      ded += ras_field(0xFFFFFFFFu, f.ded_shift, f.ded_width);
    }
    if (f.reg == s) {
      rlc_fields += (ras_field(1, f.sec_shift, f.sec_width) | ras_field(1, f.ded_shift, f.ded_width)) != 0;
      sec += ras_field(1, f.sec_shift, f.sec_width);
      ded += ras_field(1, f.ded_shift, f.ded_width);
    }
  }
  CHECK(rlc_fields > 2);
  CHECK_EQ(q.hits, rlc_fields);          // counted past the two the output holds
  CHECK_EQ(q.counts.correctable, sec);
  CHECK_EQ(q.counts.uncorrectable, ded);
  CHECK_EQ(rig.model.reads_of("SQ_EDC_CNT", 7, 15), 1);
  CHECK_EQ(rig.model.total_reads(), expected_reads(Chip::kArcturus));
  // An empty output still counts.
  rig.model.set("RLC_EDC_CNT2", 0, 0, 0x30000);
  CHECK(rig.ras.query(&q, ArrayView<RasHit>()) == GcStatus::kOk);
  CHECK(q.hits >= 1 && q.counts.correctable + q.counts.uncorrectable > 0);
  // Arcturus UTC: five groups, the 4K count register written 0 in the preamble (the procedure, not the driver's slip).
  rig.gpu.bar.clear_log();
  CHECK(rig.ras.reset() == GcStatus::kOk);
  const auto k4 = rig.gpu.bar.writes_to(gc_byte(hardware::amd_gfx9::reg::Reg{0, 0x0810}));
  CHECK_EQ(k4.size(), 1);
  CHECK_EQ(rig.gpu.bar.writes_to(gc_byte(hardware::amd_gfx9::reg::Reg{0, 0x0811})).size(), 1);
}

void test_aldebaran_query_and_reset() {
  Rig rig(Chip::kAldebaran);
  rig.model.set("GCEA_EDC_CNT3", 0, 15, 0xC0000000u);   // EA_MAM_AFMEM DED (31:30) = 3
  rig.model.set("TA_EDC_CNT", 7, 13, 0x1);
  // UTC 4K group, bank 5 way 1 block 3: SEC 1, DED 2.
  const ras::UtcGroupBanked& g4k = ras::aldebaran::kUtcGroups[5];
  const uint32_t j = 5 * 16 + 1 * 8 + 3;
  rig.model.set_utc(g4k.count_reg, j, (1u << 13) | (2u << 15));
  rig.gpu.bar.clear_log();
  RasQuery q;
  RasHit hits[16];
  CHECK(rig.ras.query(&q, ArrayView<RasHit>(hits)) == GcStatus::kOk);
  CHECK_EQ(rig.model.total_reads(), expected_reads(Chip::kAldebaran));
  // Every counter of every SE / instance is written 0 after its read.
  for (const ras::CounterRegister& r : ras::aldebaran::kRegisters) {
    CHECK_EQ(rig.gpu.bar.writes_to(gc_byte(hardware::amd_gfx9::reg::Reg{r.segment, r.offset})).size(), uint64_t{r.ses} * r.instances);
  }
  CHECK_EQ(rig.model.get("GCEA_EDC_CNT3", 0, 15), 0);
  CHECK_EQ(rig.model.get("TA_EDC_CNT", 7, 13), 0);
  CHECK_EQ(rig.model.get_utc(g4k.count_reg, j), 0);
  bool saw_mam = false, saw_utc = false;
  for (uint32_t i = 0; i < q.hits && i < 16; ++i) {
    const char* name = AmdGfx9Ras::hit_name(Chip::kAldebaran, hits[i]);
    if (strcmp(name, "EA_MAM_AFMEM") == 0) {
      saw_mam = true;
      CHECK(hits[i].instance == 15 && hits[i].uncorrectable == 3 && hits[i].correctable == 0);
    }
    if (hits[i].source == RasSource::kUtc) {
      saw_utc = true;
      CHECK(strcmp(name, "ATC_L2_CACHE_4K") == 0);
      CHECK(hits[i].instance == j && hits[i].correctable == 1 && hits[i].uncorrectable == 2);
      const UtcPlace p = utc_instance_place(g4k, hits[i].instance);
      CHECK(p.bank == 5 && p.way == 1 && p.block == 3);
    }
  }
  CHECK(saw_mam && saw_utc);
  // The UTC walk: each instance written to the index register, then WRITE_COUNTERS to the count register.
  for (const ras::UtcGroupBanked& g : ras::aldebaran::kUtcGroups) {
    const uint32_t n = uint32_t{g.banks} * g.ways * g.blocks;
    const auto idx = rig.gpu.bar.writes_to(gc_byte(hardware::amd_gfx9::reg::Reg{0, g.index_reg}));
    CHECK_EQ(idx.size(), n);
    const auto cnt = rig.gpu.bar.writes_to(gc_byte(hardware::amd_gfx9::reg::Reg{0, g.count_reg}));
    CHECK_EQ(cnt.size(), n);
    for (uint64_t v : cnt) CHECK_EQ(v, 1u << g.write_counters_bit);
  }
  CHECK_EQ(rig.gpu.bar.peek(gc_byte(gcr::kGrbmGfxIndex)), kGrbmGfxIndexBroadcast);
  // Reset: the same walk, values ignored.
  rig.model.set("SQC_EDC_CNT", 2, 6, 0x5);
  rig.model.set_utc(g4k.count_reg, 0, 0x3u << 13);
  CHECK(rig.ras.reset() == GcStatus::kOk);
  CHECK_EQ(rig.model.get("SQC_EDC_CNT", 2, 6), 0);
  CHECK_EQ(rig.model.get_utc(g4k.count_reg, 0), 0);
  CHECK(rig.ras.query(&q, ArrayView<RasHit>(hits)) == GcStatus::kOk);
  CHECK_EQ(q.hits, 0);
}

void test_refusals() {
  for (Chip chip : {Chip::kVega10, Chip::kRaven, Chip::kRenoir}) {
    FakeAmdGfx9Gpu gpu;
    drivertest::FakeDriverTime time;
    core::AmdCoreMmio mmio(gpu.bar, time);
    AmdGfx9Gc gc(mmio, chip, bases(chip));
    AmdGfx9Ras ras(gc);
    RasQuery q;
    q.hits = 99;
    CHECK(ras.query(&q, ArrayView<RasHit>()) == GcStatus::kBadArgument);
    CHECK_EQ(q.hits, 0);
    CHECK(ras.reset() == GcStatus::kBadArgument);
    RasErrorStatus status;
    CHECK(ras.query_error_status(&status) == GcStatus::kBadArgument);
    CHECK(ras.query_mmhub(&q, ArrayView<RasHit>()) == GcStatus::kBadArgument);
    CHECK(ras.reset_mmhub() == GcStatus::kBadArgument);
    CHECK_EQ(gpu.bar.write_count(), 0);
  }
  // Arcturus without its GC segment 1 (the RLC counters live there): refused before anything is read or written.
  {
    FakeAmdGfx9Gpu gpu;
    drivertest::FakeDriverTime time;
    core::AmdCoreMmio mmio(gpu.bar, time);
    Bases b = bases(Chip::kArcturus);
    b.gc[1] = 0;
    AmdGfx9Gc gc(mmio, Chip::kArcturus, b);
    AmdGfx9Ras ras(gc);
    RasQuery q;
    CHECK(ras.query(&q, ArrayView<RasHit>()) == GcStatus::kBadRegister);
    CHECK(ras.reset() == GcStatus::kBadRegister);
    CHECK_EQ(gpu.bar.write_count(), 0);
  }
  // Aldebaran without an MMHUB base.
  {
    FakeAmdGfx9Gpu gpu;
    drivertest::FakeDriverTime time;
    core::AmdCoreMmio mmio(gpu.bar, time);
    Bases b = bases(Chip::kAldebaran);
    b.mmhub[0] = 0;
    AmdGfx9Gc gc(mmio, Chip::kAldebaran, b);
    AmdGfx9Ras ras(gc);
    RasQuery q;
    RasErrorStatus status;
    CHECK(ras.query_mmhub(&q, ArrayView<RasHit>()) == GcStatus::kBadRegister);
    CHECK(ras.reset_mmhub() == GcStatus::kBadRegister);
    CHECK(ras.query_error_status(&status) == GcStatus::kBadRegister);
    CHECK_EQ(gpu.bar.write_count(), 0);
  }
}

void test_error_status() {
  Rig rig(Chip::kAldebaran);
  CHECK_EQ(rig.gc.bases().mmhub[0], kMmhubBase);
  // GCEA_ERR_STATUS banked per instance.
  std::mutex mutex;
  std::map<uint32_t, uint32_t> gcea;
  gcea[grbm_gfx_index_value(0, 0, 3)] = 0x1;          // read-response status
  gcea[grbm_gfx_index_value(0, 0, 9)] = 0x400;        // data parity
  gcea[grbm_gfx_index_value(0, 0, 12)] = 0x1000;      // BUSY_ON_ERROR only: not an error
  std::vector<std::pair<uint32_t, uint32_t>> gcea_writes;
  rig.gpu.bar.define(gc_byte(hardware::amd_gfx9::reg::Reg{0, 0x0712}))
      .on_read([&](uint64_t) -> uint64_t {
        std::lock_guard<std::mutex> guard(mutex);
        return gcea[static_cast<uint32_t>(rig.gpu.bar.peek(gc_byte(gcr::kGrbmGfxIndex)))];
      })
      .on_write([&](uint64_t v) {
        std::lock_guard<std::mutex> guard(mutex);
        gcea_writes.push_back({static_cast<uint32_t>(rig.gpu.bar.peek(gc_byte(gcr::kGrbmGfxIndex))), static_cast<uint32_t>(v)});
      });
  rig.gpu.bar.poke(gc_byte(hardware::amd_gfx9::reg::Reg{0, 0x0867}), 0x2);   // VML2 latched
  rig.gpu.bar.poke(mm_byte(0x0411 + 2 * 0x140), 0x20);                       // MMEA2 write-response status
  rig.gpu.bar.poke(mm_byte(0x0411 + 5 * 0x140), 0x1);                        // MMEA5 read-response status
  rig.gpu.bar.clear_log();
  RasErrorStatus status;
  CHECK(rig.ras.query_error_status(&status) == GcStatus::kOk);
  CHECK_EQ(status.gcea_in_error, (1u << 3) | (1u << 9));
  CHECK(status.vml2 && !status.vml2_walker && !status.utcl2);
  CHECK_EQ(status.mmea_in_error, (1u << 2) | (1u << 5));
  {
    std::lock_guard<std::mutex> guard(mutex);
    CHECK_EQ(gcea_writes.size(), 16);   // every instance written back with CLEAR_ERROR_STATUS
    for (uint32_t k = 0; k < gcea_writes.size(); ++k) {
      CHECK_EQ(gcea_writes[k].first, grbm_gfx_index_value(0, 0, k));
      CHECK_EQ(gcea_writes[k].second, gcea[grbm_gfx_index_value(0, 0, k)] | 0x800u);
    }
  }
  CHECK_EQ(rig.gpu.bar.peek(gc_byte(hardware::amd_gfx9::reg::Reg{0, 0x0867})), kUtcEccStatusClear);
  CHECK_EQ(rig.gpu.bar.writes_to(gc_byte(hardware::amd_gfx9::reg::Reg{0, 0x0868})).size(), 0);   // zero: not written
  CHECK_EQ(rig.gpu.bar.writes_to(gc_byte(hardware::amd_gfx9::reg::Reg{0, 0x0869})).size(), 0);
  for (uint32_t n = 0; n < kMmeaBlocks; ++n) {
    const auto writes = rig.gpu.bar.writes_to(mm_byte(0x0411 + n * 0x140));
    CHECK_EQ(writes.size(), 1);
    CHECK_EQ(writes[0], (n == 2 ? 0x20u : n == 5 ? 0x1u : 0u) | 0x800u);
  }
  CHECK_EQ(rig.gpu.bar.peek(gc_byte(gcr::kGrbmGfxIndex)), kGrbmGfxIndexBroadcast);
}

void test_mmhub() {
  Rig rig(Chip::kAldebaran);
  rig.gpu.bar.poke(mm_byte(0x0406), 0x3u << 2);           // MMEA0_EDC_CNT DRAMRD_CMDMEM DED = 3
  rig.gpu.bar.poke(mm_byte(0x0A47), 0x1u << 30);          // MMEA5_EDC_CNT2 MAM_D3MEM DED = 1
  rig.gpu.bar.poke(mm_byte(0x0554), 0x2u);                // MMEA1_EDC_CNT3 DRAMRD_PAGEMEM DED = 2
  RasQuery q;
  RasHit hits[8];
  CHECK(rig.ras.query_mmhub(&q, ArrayView<RasHit>(hits)) == GcStatus::kOk);
  CHECK_EQ(q.hits, 3);
  CHECK_EQ(q.counts.correctable, 0);
  CHECK_EQ(q.counts.uncorrectable, 6);
  CHECK(strcmp(AmdGfx9Ras::hit_name(Chip::kAldebaran, hits[0]), "MMEA0_DRAMRD_CMDMEM") == 0);
  CHECK(strcmp(AmdGfx9Ras::hit_name(Chip::kAldebaran, hits[1]), "MMEA1_DRAMRD_PAGEMEM") == 0);
  CHECK(strcmp(AmdGfx9Ras::hit_name(Chip::kAldebaran, hits[2]), "MMEA5_MAM_D3MEM") == 0);
  // Not cleared by the read; the reset writes 0 to all 18.
  CHECK_EQ(rig.gpu.bar.peek(mm_byte(0x0406)), 0x3u << 2);
  rig.gpu.bar.clear_log();
  CHECK(rig.ras.reset_mmhub() == GcStatus::kOk);
  CHECK_EQ(rig.gpu.bar.write_count(), 18);
  for (const ras::CounterRegister& r : ras::mmhub17::kRegisters) CHECK_EQ(rig.gpu.bar.peek(mm_byte(r.offset)), 0);
  CHECK(rig.ras.query_mmhub(&q, ArrayView<RasHit>(hits)) == GcStatus::kOk);
  CHECK_EQ(q.hits, 0);
  // Out-of-range names.
  RasHit bad;
  bad.source = RasSource::kMmhub;
  bad.index = 999;
  CHECK(strcmp(AmdGfx9Ras::hit_name(Chip::kAldebaran, bad), "") == 0);
  bad.source = RasSource::kGfxCounter;
  CHECK(strcmp(AmdGfx9Ras::hit_name(Chip::kVega10, bad), "") == 0);
}

// The compute ring for the GDS clear: write pointer by register (no doorbell); `consume` makes the "CP" move the read pointer.
struct GdsRig {
  static constexpr uint64_t kWritebackGpu = 0x100000;
  static constexpr uint64_t kRingGpu = 0x200000;
  static constexpr uint32_t kWptrWord = 0x3000;   // a free word of the model BAR
  explicit GdsRig(Chip chip, core::RingType type = core::RingType::kCompute)
      : rig(chip),
        writeback_words(core::AmdCoreWriteback::kWords, 0),
        ring_words(1024, 0),
        writeback(ArrayView<uint32_t>(writeback_words.data(), writeback_words.size()), kWritebackGpu),
        ring(config(type), ArrayView<uint32_t>(ring_words.data(), ring_words.size()), kRingGpu, writeback, rig.mmio, nullptr) {
    ok = ring.init() == core::RingError::kNone;
    rig.gpu.bar.define(4ull * kWptrWord).on_write([this](uint64_t v) {
      if (consume) writeback.write(ring.rptr_slot(), static_cast<uint32_t>(v));
    });
  }
  static core::RingConfig config(core::RingType type) {
    core::RingConfig c;
    c.type = type;
    c.wptr_reg = kWptrWord;
    return c;
  }
  Rig rig;
  std::vector<uint32_t> writeback_words, ring_words;
  core::AmdCoreWriteback writeback;
  core::AmdCoreRing ring;
  bool ok = false;
  bool consume = true;
};

void test_gds_clear() {
  uint32_t words[7];
  AmdGfx9Ras::gds_clear_packet(0x10000, words);
  CHECK_EQ(words[0], 0xC0055000u);                                   // type 3, DMA_DATA, count 5
  CHECK_EQ(words[1], (1u << 31) | (1u << 20) | (2u << 29));          // CP_SYNC, DST_SEL GDS, SRC_SEL data
  CHECK(words[2] == 0 && words[3] == 0 && words[4] == 0 && words[5] == 0);
  CHECK_EQ(words[6], (1u << 30) | 0x10000u);                         // RAW_WAIT | bytes

  for (Chip chip : {Chip::kVega20, Chip::kArcturus, Chip::kAldebaran}) {
    GdsRig g(chip);
    CHECK(g.ok);
    const uint32_t bytes = gds_info(chip).gds_bytes;
    g.rig.gpu.bar.clear_log();
    CHECK(g.rig.ras.clear_gds(g.ring) == GcStatus::kOk);
    if (bytes == 0) {
      CHECK_EQ(g.rig.gpu.bar.write_count(), 0);
      continue;
    }
    CHECK(g.rig.gpu.bar.wrote_exactly({W{gc_byte(gcr::kGdsVmid0Base), 0}, W{gc_byte(gcr::kGdsVmid0Size), bytes},
                                       W{4ull * GdsRig::kWptrWord, g.ring.write_pointer()}, W{gc_byte(gcr::kGdsVmid0Size), 0}}));
    AmdGfx9Ras::gds_clear_packet(bytes, words);
    for (uint32_t i = 0; i < 7; ++i) CHECK_EQ(g.ring_words[i], words[i]);
    CHECK_EQ(g.ring.read_position(), g.ring.position());
  }
  // Time-out: the CP never moves; GDS_VMID0_SIZE is still put back to 0.
  {
    GdsRig g(Chip::kVega20);
    g.consume = false;
    g.rig.gpu.bar.clear_log();
    CHECK(g.rig.ras.clear_gds(g.ring, 1000) == GcStatus::kTimeout);
    CHECK(g.rig.time.now_us() >= 1000);
    const auto sizes = g.rig.gpu.bar.writes_to(gc_byte(gcr::kGdsVmid0Size));
    CHECK_EQ(sizes.size(), 2);
    CHECK_EQ(sizes.back(), 0);
  }
  // Refusals: no GFX RAS, a ring that is not compute, not ready, or full. Nothing is written.
  {
    GdsRig g(Chip::kVega10);
    g.rig.gpu.bar.clear_log();
    CHECK(g.rig.ras.clear_gds(g.ring) == GcStatus::kBadArgument);
    CHECK_EQ(g.rig.gpu.bar.write_count(), 0);
  }
  {
    GdsRig g(Chip::kVega20, core::RingType::kGfx);
    g.rig.gpu.bar.clear_log();
    CHECK(g.rig.ras.clear_gds(g.ring) == GcStatus::kBadArgument);
    CHECK_EQ(g.rig.gpu.bar.write_count(), 0);
  }
  {
    GdsRig g(Chip::kVega20);
    g.ring.set_ready(false);
    g.rig.gpu.bar.clear_log();
    CHECK(g.rig.ras.clear_gds(g.ring) == GcStatus::kBadArgument);
    CHECK_EQ(g.rig.gpu.bar.write_count(), 0);
  }
  {
    GdsRig g(Chip::kVega20);
    g.consume = false;
    // Fill the ring: the read pointer stays at 0 while the write pointer advances.
    uint32_t start = 0;
    while (g.ring.begin(64, &start) == core::RingError::kNone) g.ring.commit(64);
    g.rig.gpu.bar.clear_log();
    CHECK(g.rig.ras.clear_gds(g.ring) == GcStatus::kBadArgument);
    CHECK_EQ(g.rig.gpu.bar.write_count(), 0);
  }
}

void test_threads() {
  // Two threads query while the counters hold values: the clear-on-read model hands each count to exactly one of them.
  Rig rig(Chip::kVega20);
  rig.model.set("CPC_EDC_UCODE_CNT", 0, 0, 0x5);      // SEC 1, DED 1
  rig.model.set("TCC_EDC_CNT", 0, 9, 0x1);
  rig.model.set_utc(0x0863, 3, 1u << 12);
  RasQuery first, a, b;
  {
    Rig probe(Chip::kVega20);
    probe.model.set("CPC_EDC_UCODE_CNT", 0, 0, 0x5);
    probe.model.set("TCC_EDC_CNT", 0, 9, 0x1);
    probe.model.set_utc(0x0863, 3, 1u << 12);
    CHECK(probe.ras.query(&first, ArrayView<RasHit>()) == GcStatus::kOk);
  }
  std::thread t1([&] { CHECK(rig.ras.query(&a, ArrayView<RasHit>()) == GcStatus::kOk); });
  std::thread t2([&] { CHECK(rig.ras.query(&b, ArrayView<RasHit>()) == GcStatus::kOk); });
  t1.join();
  t2.join();
  CHECK_EQ(a.counts.correctable + b.counts.correctable, first.counts.correctable);
  CHECK_EQ(a.counts.uncorrectable + b.counts.uncorrectable, first.counts.uncorrectable);
  CHECK_EQ(a.hits + b.hits, first.hits);
  CHECK(a.hits == 0 || b.hits == 0);   // the lock makes one query see everything
  CHECK_EQ(rig.gpu.bar.peek(gc_byte(gcr::kGrbmGfxIndex)), kGrbmGfxIndexBroadcast);
}

}  // namespace

int main() {
  test_tables();
  test_vega20_query();
  test_arcturus_segment1_and_small_output();
  test_aldebaran_query_and_reset();
  test_refusals();
  test_error_status();
  test_mmhub();
  test_gds_clear();
  test_threads();
  if (g_failed) {
    printf("AmdGfx9RasTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdGfx9RasTest: all passed\n");
  return 0;
}
