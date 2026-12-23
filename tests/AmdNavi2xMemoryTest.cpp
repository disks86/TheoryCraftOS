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

// Register-model test of the GFX10.3 memory controller (docs/Hardware/AMD/Navi2x.md 9.1 to 9.6, after Navi1x.md 9.3 to 9.6): the
// three hub tables against the KernelRegisters companion, the hub init on GFXHUB 2.1, MMHUB 2.1 and MMHUB 2.3 (exact values, the
// virtual-function rules, missing segments), the fault defaults, the engine 17 flush with and without the semaphore and its time-outs,
// the page-table base, the fault read and client names, the UTCL2 harvest, the halt, the mode-2 save and restore, the MMHUB gating, the
// HDP 5.0 / 5.2 sequences, the ATHUB gating, the page-table entries, and the enable order of 9.3 with its failure paths. One case runs
// flushes from four threads.
#include <stdio.h>
#include <string.h>
#include <atomic>
#include <mutex>
#include <thread>
#include <vector>
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xGmc.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xPte.hpp"
#include "RegisterModel.hpp"

using namespace hardware::amd_navi2x;
using drivertest::RegisterModel;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kBarBytes = 0x80000;
constexpr uint32_t kGcBases[3] = {0x1260, 0xA000, 0x1C000};
constexpr uint32_t kMm21Bases[3] = {0x1A000, 0, 0};
constexpr uint32_t kMm23Bases[3] = {0x13200, 0x1A000, 0};

// Byte offsets of the companion (KernelRegisters 2, 3, 4) the tests look at.
namespace gfx {
constexpr uint64_t kL2Cntl = 0x0A070, kL2Cntl2 = 0x0A074, kL2Cntl3 = 0x0A078, kFaultCntl = 0x0A090, kFaultCntl2 = 0x0A094;
constexpr uint64_t kFaultStatus = 0x0A0A0, kFaultDefaultLo = 0x0A0AC, kIdentityLowLo = 0x0A0B8, kIdentityLowHi = 0x0A0BC;
constexpr uint64_t kContext0Cntl = 0x0A170, kEng0Sem = 0x0A1B4, kEng0Req = 0x0A1FC, kEng0Ack = 0x0A244, kEng0RangeLo = 0x0A28C;
constexpr uint64_t kBaseLo = 0x0A31C, kBaseHi = 0x0A320, kStartLo = 0x0A39C, kStartHi = 0x0A3A0, kEndLo = 0x0A41C, kEndHi = 0x0A420;
constexpr uint64_t kAgpTop = 0x0A578, kAgpBot = 0x0A57C, kAgpBase = 0x0A580, kApertureLow = 0x0A584, kApertureHigh = 0x0A588;
constexpr uint64_t kL1Tlb = 0x0A58C, kFbBase = 0x0A570, kFbTop = 0x0A574, kHarvest = 0x0A560, kDefaultLsb = 0x0A520;
constexpr uint64_t kCcSa = 0x08924, kUserSa = 0x08928, kGrbmStatus2 = 0x08008;
}  // namespace gfx
namespace mm21 {
constexpr uint64_t kL2Cntl = 0x69A00, kContext0Cntl = 0x69B00, kEng0Sem = 0x69B44, kEng0Req = 0x69B8C, kEng0Ack = 0x69BD4;
constexpr uint64_t kEng0RangeLo = 0x69C1C, kBaseLo = 0x69CAC, kEndLo = 0x69DAC, kL1Tlb = 0x6A1CC, kFaultCntl = 0x69A20;
constexpr uint64_t kDagb = 0x681C0;
}  // namespace mm21
namespace mm23 {
constexpr uint64_t kL2Cntl = 0x69C00, kContext0Cntl = 0x69D00, kBaseLo = 0x6A500, kStartLo = 0x6A508, kEndLo = 0x6A510;
constexpr uint64_t kEng0Sem = 0x6A800, kEng0Req = 0x6A804, kEng0Ack = 0x6A808, kEng0RangeLo = 0x6A80C, kEng0RangeHi = 0x6A810;
constexpr uint64_t kFbBase = 0x6A3B0, kAtc = 0x69B3C, kDagb = 0x68258, kDagbWr = 0x68194, kDagbRd = 0x68090;
}  // namespace mm23

uint64_t value_at(const RegisterModel& m, uint64_t offset) { return m.peek(offset); }
bool wrote(const RegisterModel& m, uint64_t offset) { return !m.writes_to(offset).empty(); }
uint64_t last_write(const RegisterModel& m, uint64_t offset) {
  const std::vector<uint64_t> w = m.writes_to(offset);
  return w.empty() ? ~uint64_t{0} : w.back();
}
// Index of the first write to `offset` in the write log (or SIZE_MAX).
uint64_t first_write_index(const RegisterModel& m, uint64_t offset) {
  const std::vector<RegisterModel::Write> all = m.writes();
  for (uint64_t i = 0; i < all.size(); ++i)
    if (all[i].offset == offset) return i;
  return ~uint64_t{0};
}

struct Rig {
  Rig() : bar("bar", kBarBytes), mmio(bar, time) {}
  RegisterModel bar;
  drivertest::FakeDriverTime time;
  hardware::amd_core::AmdCoreMmio mmio;
};

// Every invalidation-request write answers with the matching ACK bits (the hub completing the flush).
void auto_ack(RegisterModel& bar, uint64_t req0, uint64_t ack0, uint64_t engine_bytes) {
  for (uint32_t e = 0; e < kHubEngines; ++e) {
    const uint64_t ack = ack0 + e * engine_bytes;
    bar.define(req0 + e * engine_bytes).on_write([&bar, ack](uint64_t v) { bar.poke(ack, v & 0xFFFF); });
  }
}

// A semaphore that a read takes (returns 1) when it is free and that a write of 0 frees.
struct Semaphore {
  std::mutex lock;
  bool taken = false;
  int double_grants = 0;
  void attach(RegisterModel& bar, uint64_t offset) {
    bar.define(offset)
        .on_read([this](uint64_t) -> uint64_t {
          std::lock_guard<std::mutex> g(lock);
          if (taken) return 0;
          taken = true;
          return 1;
        })
        .on_write([this](uint64_t v) {
          std::lock_guard<std::mutex> g(lock);
          if (v == 0) taken = false;
        });
  }
};

HubConfig navi21_config() {
  HubConfig c;
  c.fb_start = 0x0000008000000000ull;
  c.fb_end = 0x00000083FFFFFFFFull;      // 16 GiB
  c.gart_pde = 0x0000008000100000ull | 1;
  c.gart_start = 0x0000FFFF00000000ull;
  c.gart_end = c.gart_start + (512ull << 20) - 1;
  c.scratch_page = 0x0000000123456000ull;
  c.dummy_page = 0x0000000234567000ull;
  return c;
}

void test_tables() {
  const HubRegs& g = gfxhub21_regs();
  CHECK_EQ(g.context_cntl_distance, 1);
  CHECK_EQ(g.context_pair_distance, 2);
  CHECK_EQ(g.engine_distance, 1);
  CHECK_EQ(g.engine_range_distance, 2);
  const HubRegs& a = mmhub21_regs();
  CHECK_EQ(a.context_pair_distance, 2);
  CHECK_EQ(a.engine_distance, 1);
  CHECK(!a.fb_location_base.present);
  const HubRegs& b = mmhub23_regs();
  CHECK_EQ(b.context_cntl_distance, 1);
  CHECK_EQ(b.context_pair_distance, 8);
  CHECK_EQ(b.engine_distance, 8);
  CHECK_EQ(b.engine_range_distance, 8);
  CHECK(mmhub_regs(MmhubSequences::kMmhub21) == &a);
  CHECK(mmhub_regs(MmhubSequences::kMmhub23) == &b);
  CHECK(mmhub_regs(MmhubSequences::kUnknown) == nullptr);
  Rig rig;
  AmdNavi2xHub hub(rig.mmio, g, kGcBases);
  uint32_t w = 0;
  CHECK(hub.word(g.context0_cntl, &w));
  CHECK_EQ(uint64_t{w} * 4, gfx::kContext0Cntl);
  CHECK(hub.word(g.l1_tlb_cntl, &w));
  CHECK_EQ(uint64_t{w} * 4, gfx::kL1Tlb);
  AmdNavi2xHub m23(rig.mmio, b, kMm23Bases);
  CHECK(m23.word(b.eng0_req, &w));
  CHECK_EQ(uint64_t{w} * 4, mm23::kEng0Req);
  CHECK(m23.word(b.fb_location_base, &w));
  CHECK_EQ(uint64_t{w} * 4, mm23::kFbBase);
  CHECK(!m23.word(b.fb_offset, &w));
  CHECK_EQ(hub_flush_request(0), 0x00F80001u);
  CHECK_EQ(hub_flush_request(15), 0x00F88000u);
}

void test_gfxhub_init() {
  Rig rig;
  rig.bar.poke(gfx::kL2Cntl3, 0x80009000);   // a reset default: only the two fields change
  AmdNavi2xHub hub(rig.mmio, gfxhub21_regs(), kGcBases);
  const HubConfig c = navi21_config();
  CHECK(hub.init(c) == HubStatus::kOk);
  // 1. GART in context 0.
  CHECK_EQ(value_at(rig.bar, gfx::kBaseLo), 0x00100001u);
  CHECK_EQ(value_at(rig.bar, gfx::kBaseHi), 0x80u);
  CHECK_EQ(value_at(rig.bar, gfx::kStartLo), static_cast<uint32_t>(c.gart_start >> 12));
  CHECK_EQ(value_at(rig.bar, gfx::kStartHi), c.gart_start >> 44);
  CHECK_EQ(value_at(rig.bar, gfx::kEndLo), static_cast<uint32_t>(c.gart_end >> 12));
  // 2. System aperture: no AGP (bottom above top), FB window.
  CHECK_EQ(value_at(rig.bar, gfx::kAgpBase), 0);
  CHECK_EQ(value_at(rig.bar, gfx::kAgpBot), static_cast<uint32_t>(0xFFFFFFFFFFFFull >> 24));
  CHECK_EQ(value_at(rig.bar, gfx::kAgpTop), 0);
  CHECK_EQ(value_at(rig.bar, gfx::kApertureLow), static_cast<uint32_t>(c.fb_start >> 18));
  CHECK_EQ(value_at(rig.bar, gfx::kApertureHigh), static_cast<uint32_t>(c.fb_end >> 18));
  CHECK_EQ(value_at(rig.bar, gfx::kDefaultLsb), 0x123456u);
  CHECK_EQ(value_at(rig.bar, gfx::kFaultDefaultLo), 0x234567u);
  CHECK_EQ(value_at(rig.bar, gfx::kFaultCntl2) & (3u << 18), 3u << 18);
  // 3. L1: ENABLE_L1_TLB, SYSTEM_ACCESS_MODE 3, ADVANCED_DRIVER_MODEL, MTYPE UC.
  CHECK_EQ(value_at(rig.bar, gfx::kL1Tlb), 0x1u | (3u << 3) | (1u << 6) | (3u << 11));
  // 4. L2.
  CHECK_EQ(value_at(rig.bar, gfx::kL2Cntl), 0x1u | (1u << 11) | (1u << 19));
  CHECK_EQ(value_at(rig.bar, gfx::kL2Cntl2), 0x3u);
  CHECK_EQ(value_at(rig.bar, gfx::kL2Cntl3), (0x80009000u & ~0x000F803Fu) | 9u | (6u << 15));
  // 5. Context 0: enabled, depth 0.
  CHECK_EQ(value_at(rig.bar, gfx::kContext0Cntl), 1u);
  // 6. Identity aperture off.
  CHECK_EQ(value_at(rig.bar, gfx::kIdentityLowLo), 0xFFFFFFFFu);
  CHECK_EQ(value_at(rig.bar, gfx::kIdentityLowHi), 0xFu);
  // 7. Contexts 1-15: depth 3, block size 0, retry, every fault default.
  const uint32_t cn = 1u | (3u << 1) | (1u << 7) | (1u << 10) | (1u << 12) | (1u << 14) | (1u << 16) | (1u << 18) | (1u << 20) | (1u << 22);
  for (uint32_t n = 1; n < 16; ++n) {
    CHECK_EQ(value_at(rig.bar, gfx::kContext0Cntl + 4 * n), cn);
    CHECK_EQ(value_at(rig.bar, gfx::kEndLo + 8 * n), 0xFFFFFFFFu);
    CHECK_EQ(value_at(rig.bar, gfx::kEndHi + 8 * n), 0xFu);
    CHECK(wrote(rig.bar, gfx::kStartLo + 8 * n));
  }
  // 8. Engine ranges.
  for (uint32_t e = 0; e < 18; ++e) {
    CHECK_EQ(value_at(rig.bar, gfx::kEng0RangeLo + 8 * e), 0xFFFFFFFFu);
    CHECK_EQ(value_at(rig.bar, gfx::kEng0RangeLo + 8 * e + 4), 0x1Fu);
  }
  // Order: context 0, aperture, L1, L2, context 0 control, identity, contexts, engines.
  CHECK(first_write_index(rig.bar, gfx::kBaseLo) < first_write_index(rig.bar, gfx::kAgpBase));
  CHECK(first_write_index(rig.bar, gfx::kFaultCntl2) < first_write_index(rig.bar, gfx::kL1Tlb));
  CHECK(first_write_index(rig.bar, gfx::kL1Tlb) < first_write_index(rig.bar, gfx::kL2Cntl));
  CHECK(first_write_index(rig.bar, gfx::kL2Cntl) < first_write_index(rig.bar, gfx::kContext0Cntl));
  CHECK(first_write_index(rig.bar, gfx::kIdentityLowLo) < first_write_index(rig.bar, gfx::kContext0Cntl + 4));
  CHECK(first_write_index(rig.bar, gfx::kContext0Cntl + 60) < first_write_index(rig.bar, gfx::kEng0RangeLo));
  // No FB location on bare metal; translate-further values.
  CHECK(!wrote(rig.bar, gfx::kFbBase));
  Rig rig2;
  AmdNavi2xHub hub2(rig2.mmio, gfxhub21_regs(), kGcBases);
  HubConfig tf = c;
  tf.translate_further = true;
  tf.retry_faults = false;
  CHECK(hub2.init(tf) == HubStatus::kOk);
  CHECK_EQ(value_at(rig2.bar, gfx::kL2Cntl3), 12u | (9u << 15));
  CHECK_EQ(value_at(rig2.bar, gfx::kContext0Cntl + 4) & (1u << 7), 0);
  CHECK(rig.bar.violations().empty());
}

void test_vf_and_failures() {
  {
    Rig rig;
    AmdNavi2xHub hub(rig.mmio, gfxhub21_regs(), kGcBases);
    HubConfig c = navi21_config();
    c.virtual_function = true;
    CHECK(hub.init(c) == HubStatus::kOk);
    CHECK_EQ(last_write(rig.bar, gfx::kFbBase), 0x8000u);
    CHECK_EQ(last_write(rig.bar, gfx::kFbTop), 0x83FFu);
    CHECK(first_write_index(rig.bar, gfx::kFbBase) < first_write_index(rig.bar, gfx::kBaseLo));
    CHECK(!wrote(rig.bar, gfx::kAgpBase) && !wrote(rig.bar, gfx::kApertureLow) && !wrote(rig.bar, gfx::kL1Tlb));
    CHECK(!wrote(rig.bar, gfx::kL2Cntl) && !wrote(rig.bar, gfx::kL2Cntl3) && !wrote(rig.bar, gfx::kFaultDefaultLo));
    CHECK(wrote(rig.bar, gfx::kFaultCntl2) && wrote(rig.bar, gfx::kContext0Cntl + 4));
    // A VF disable leaves L1 / L2 to the host.
    rig.bar.clear_log();
    hub.disable(true);
    CHECK(!wrote(rig.bar, gfx::kL1Tlb) && !wrote(rig.bar, gfx::kL2Cntl3));
    CHECK_EQ(rig.bar.writes().size(), 16);
  }
  {
    // Bad configurations write nothing.
    Rig rig;
    AmdNavi2xHub hub(rig.mmio, gfxhub21_regs(), kGcBases);
    HubConfig c = navi21_config();
    c.gart_start |= 0x800;
    CHECK(hub.init(c) == HubStatus::kBadArgument);
    c = navi21_config();
    c.gart_pde &= ~uint64_t{1};
    CHECK(hub.init(c) == HubStatus::kBadArgument);
    c = navi21_config();
    c.fb_end = c.fb_start - 1;
    CHECK(hub.init(c) == HubStatus::kBadArgument);
    c = navi21_config();
    c.vm_pages = 0;
    CHECK(hub.init(c) == HubStatus::kBadArgument);
    CHECK(rig.bar.writes().empty());
  }
  {
    // A segment without a base: nothing is written.
    Rig rig;
    const uint32_t no_bases[3] = {0, 0, 0};
    AmdNavi2xHub hub(rig.mmio, mmhub23_regs(), no_bases);
    CHECK(hub.init(navi21_config()) == HubStatus::kNotSupported);
    CHECK(hub.flush(0) == HubStatus::kNotSupported);
    CHECK(rig.bar.writes().empty());
  }
  {
    // Disable on bare metal.
    Rig rig;
    AmdNavi2xHub hub(rig.mmio, gfxhub21_regs(), kGcBases);
    rig.bar.poke(gfx::kL1Tlb, 0x1859);
    rig.bar.poke(gfx::kL2Cntl, 0x80001);
    rig.bar.poke(gfx::kL2Cntl3, 0x80009);
    hub.disable(false);
    for (uint32_t n = 0; n < 16; ++n) CHECK_EQ(last_write(rig.bar, gfx::kContext0Cntl + 4 * n), 0);
    CHECK_EQ(value_at(rig.bar, gfx::kL1Tlb), 0x1859u & ~0x41u);
    CHECK_EQ(value_at(rig.bar, gfx::kL2Cntl), 0x80000u);
    CHECK_EQ(last_write(rig.bar, gfx::kL2Cntl3), 0);
  }
}

void test_mmhub_init() {
  {
    Rig rig;
    AmdNavi2xHub hub(rig.mmio, mmhub23_regs(), kMm23Bases);
    CHECK(hub.init(navi21_config()) == HubStatus::kOk);
    CHECK_EQ(value_at(rig.bar, mm23::kL2Cntl) & 1u, 1u);
    CHECK_EQ(value_at(rig.bar, mm23::kBaseLo), 0x00100001u);
    for (uint32_t n = 1; n < 16; ++n) {
      CHECK_EQ(value_at(rig.bar, mm23::kContext0Cntl + 4 * n) & 0x7u, 0x7u);
      CHECK_EQ(value_at(rig.bar, mm23::kEndLo + 0x20 * n), 0xFFFFFFFFu);
      CHECK(wrote(rig.bar, mm23::kStartLo + 0x20 * n));
    }
    for (uint32_t e = 0; e < 18; ++e) {
      CHECK_EQ(value_at(rig.bar, mm23::kEng0RangeLo + 0x20 * e), 0xFFFFFFFFu);
      CHECK_EQ(value_at(rig.bar, mm23::kEng0RangeHi + 0x20 * e), 0x1Fu);
    }
    CHECK(!wrote(rig.bar, mm23::kFbBase));
    CHECK(rig.bar.violations().empty());
  }
  {
    Rig rig;
    AmdNavi2xHub hub(rig.mmio, mmhub21_regs(), kMm21Bases);
    CHECK(hub.init(navi21_config()) == HubStatus::kOk);
    CHECK_EQ(value_at(rig.bar, mm21::kL1Tlb), 0x1u | (3u << 3) | (1u << 6) | (3u << 11));
    for (uint32_t n = 1; n < 16; ++n) CHECK_EQ(value_at(rig.bar, mm21::kEndLo + 8 * n), 0xFFFFFFFFu);
    CHECK_EQ(value_at(rig.bar, mm21::kEng0RangeLo + 8 * 17), 0xFFFFFFFFu);
    // VF on MMHUB 2.1: it has no FB location registers; the rest as on the GFXHUB.
    Rig vf;
    AmdNavi2xHub hub_vf(vf.mmio, mmhub21_regs(), kMm21Bases);
    HubConfig c = navi21_config();
    c.virtual_function = true;
    CHECK(hub_vf.init(c) == HubStatus::kOk);
    CHECK(!wrote(vf.bar, mm21::kL1Tlb) && !wrote(vf.bar, mm21::kL2Cntl));
  }
}

void test_fault_defaults() {
  Rig rig;
  AmdNavi2xHub hub(rig.mmio, gfxhub21_regs(), kGcBases);
  rig.bar.poke(gfx::kFaultCntl, 0xC0000003u);
  CHECK(hub.set_fault_defaults(true) == HubStatus::kOk);
  CHECK_EQ(value_at(rig.bar, gfx::kFaultCntl), 0x3u | 0x1FFCu);
  CHECK(hub.set_fault_defaults(false) == HubStatus::kOk);
  CHECK_EQ(value_at(rig.bar, gfx::kFaultCntl), 0x3u | 0xC0000000u);
}

void test_flush() {
  {
    // GFXHUB: no semaphore, no read-back of the request.
    Rig rig;
    auto_ack(rig.bar, gfx::kEng0Req, gfx::kEng0Ack, 4);
    AmdNavi2xHub hub(rig.mmio, gfxhub21_regs(), kGcBases);
    CHECK(hub.flush(3) == HubStatus::kOk);
    CHECK(rig.bar.wrote_exactly({{gfx::kEng0Req + 17 * 4, 0x00F80008}}));
    CHECK_EQ(rig.bar.read_count(gfx::kEng0Req + 17 * 4), 0);
    CHECK_EQ(rig.bar.read_count(gfx::kEng0Sem + 17 * 4), 0);
    CHECK(hub.flush(16) == HubStatus::kBadArgument);
    CHECK(hub.flush(0, 18) == HubStatus::kBadArgument);
  }
  {
    // MMHUB 2.3: semaphore taken, request, ACK, semaphore released; engine distance 8 dwords.
    Rig rig;
    Semaphore sem;
    sem.attach(rig.bar, mm23::kEng0Sem + 17 * 0x20);
    auto_ack(rig.bar, mm23::kEng0Req, mm23::kEng0Ack, 0x20);
    AmdNavi2xHub hub(rig.mmio, mmhub23_regs(), kMm23Bases);
    CHECK(hub.flush(0) == HubStatus::kOk);
    CHECK(rig.bar.wrote_exactly({{mm23::kEng0Req + 17 * 0x20, 0x00F80001}, {mm23::kEng0Sem + 17 * 0x20, 0}}));
    CHECK(!sem.taken);
  }
  {
    // ACK never comes: time-out after 100 ms, the semaphore given back.
    Rig rig;
    Semaphore sem;
    sem.attach(rig.bar, mm21::kEng0Sem + 17 * 4);
    AmdNavi2xHub hub(rig.mmio, mmhub21_regs(), kMm21Bases);
    CHECK(hub.flush(2) == HubStatus::kAckTimeout);
    CHECK(rig.time.total_delay_us() >= 99'999);   // 100 ms of 1 us polls
    CHECK(!sem.taken);
    CHECK_EQ(last_write(rig.bar, mm21::kEng0Sem + 17 * 4), 0);
  }
  {
    // The semaphore is never granted: no request is written.
    Rig rig;
    AmdNavi2xHub hub(rig.mmio, mmhub21_regs(), kMm21Bases);
    CHECK(hub.flush(2) == HubStatus::kSemaphoreTimeout);
    CHECK(!wrote(rig.bar, mm21::kEng0Req + 17 * 4));
  }
  {
    // A dead device: all-ones looks like a granted semaphore and a set ACK bit.
    Rig rig;
    rig.bar.set_dead(true);
    AmdNavi2xHub mm(rig.mmio, mmhub21_regs(), kMm21Bases);
    CHECK(mm.flush(0) == HubStatus::kDeviceLost);
    AmdNavi2xHub gh(rig.mmio, gfxhub21_regs(), kGcBases);
    CHECK(gh.flush(0) == HubStatus::kDeviceLost);
  }
}

void test_flush_threads() {
  Rig rig;
  Semaphore sem;
  sem.attach(rig.bar, mm21::kEng0Sem + 17 * 4);
  auto_ack(rig.bar, mm21::kEng0Req, mm21::kEng0Ack, 4);
  AmdNavi2xHub hub(rig.mmio, mmhub21_regs(), kMm21Bases);
  std::atomic<int> failures{0};
  auto worker = [&](uint32_t vmid) {
    for (int i = 0; i < 200; ++i) {
      if (hub.flush(vmid) != HubStatus::kOk) ++failures;
      if (hub.set_context_base(vmid, 0x1000ull * (i + 1) | 1) != HubStatus::kOk) ++failures;
    }
  };
  std::vector<std::thread> threads;
  for (uint32_t t = 0; t < 4; ++t) threads.emplace_back(worker, t + 1);
  for (std::thread& t : threads) t.join();
  CHECK_EQ(failures.load(), 0);
  CHECK(!sem.taken);
  CHECK_EQ(rig.bar.writes_to(mm21::kEng0Req + 17 * 4).size(), 800);
}

void test_context_base_and_fault() {
  Rig rig;
  AmdNavi2xHub hub(rig.mmio, gfxhub21_regs(), kGcBases);
  CHECK(hub.set_context_base(5, 0x0000001234567000ull | 1) == HubStatus::kOk);
  CHECK_EQ(value_at(rig.bar, gfx::kBaseLo + 8 * 5), 0x34567001u);
  CHECK_EQ(value_at(rig.bar, gfx::kBaseHi + 8 * 5), 0x12u);
  CHECK(hub.set_context_base(5, 0x0001000000000001ull) == HubStatus::kBadArgument);   // bit 48
  CHECK(hub.set_context_base(5, 0x1000ull | 0x20) == HubStatus::kBadArgument);         // bit 5
  CHECK(hub.set_context_base(16, 0x1001) == HubStatus::kBadArgument);
  // Fault: CID 5 (CPC), write, VMID 3, permission faults 0x4, more faults; acknowledged by bit 0 of the control.
  const uint32_t raw = 1u | (2u << 1) | (4u << 4) | (5u << 9) | (1u << 18) | (3u << 20) | (1u << 24) | (7u << 25);
  rig.bar.poke(gfx::kFaultStatus, raw);
  HubFault f;
  CHECK(hub.read_fault(&f) == HubStatus::kOk);
  CHECK_EQ(rig.bar.read_count(gfx::kFaultStatus), 1);
  CHECK(f.more_faults && f.write && !f.atomic && f.vf);
  CHECK_EQ(f.walker_error, 2);
  CHECK_EQ(f.permission_faults, 4);
  CHECK_EQ(f.cid, 5);
  CHECK_EQ(f.vmid, 3);
  CHECK_EQ(f.vfid, 7);
  CHECK_EQ(value_at(rig.bar, gfx::kFaultCntl) & 1u, 1u);
  CHECK(strcmp(gfxhub_client_name(f.cid), "CPC") == 0);
  rig.bar.set_dead(true);
  CHECK(hub.read_fault(&f) == HubStatus::kDeviceLost);
  // 9.6 vector decode.
  CHECK_EQ(fault_address(0x12345, 0x8F), (0x12345ull << 12) | (0xFull << 44));
  CHECK(fault_is_retry(0x80) && !fault_is_retry(0x40));
}

void test_client_names() {
  CHECK(gfxhub_client_name(1) == nullptr);
  CHECK(strcmp(gfxhub_client_name(17), "SDMA3") == 0);
  CHECK(gfxhub_client_name(18) == nullptr);
  CHECK(strcmp(mmhub_client_name(MmhubClients::kMmhub21, false, 43), "VCN0") == 0);
  CHECK(strcmp(mmhub_client_name(MmhubClients::kMmhub21, true, 11), "VCN0") == 0);
  CHECK(mmhub_client_name(MmhubClients::kMmhub21, false, 11) == nullptr);
  CHECK(strcmp(mmhub_client_name(MmhubClients::kMmhub21, true, 0), "DBGU0") == 0);
  CHECK(mmhub_client_name(MmhubClients::kMmhub212, false, 10) == nullptr);   // Navi 24 has no JPEG
  CHECK(strcmp(mmhub_client_name(MmhubClients::kMmhub212, false, 11), "VCN0") == 0);
  CHECK(strcmp(mmhub_client_name(MmhubClients::kMmhubApu, false, 13), "UTCL2") == 0);
  CHECK(mmhub_client_name(MmhubClients::kMmhubApu, true, 13) == nullptr);
  CHECK(strcmp(mmhub_client_name(MmhubClients::kMmhubApu, true, 5), "XDP") == 0);
  CHECK(mmhub_client_name(MmhubClients::kMmhubApu, false, 5) == nullptr);
  CHECK(strcmp(mmhub_client_name(MmhubClients::kMmhubApu, true, 30), "JPEG") == 0);
  CHECK(mmhub_client_name(MmhubClients::kMmhubApu, true, 31) == nullptr);
  CHECK(mmhub_client_name(MmhubClients::kUnknown, false, 3) == nullptr);
  CHECK(mmhub_client_name(MmhubClients::kMmhub21, false, 400) == nullptr);
}

void test_utcl2_and_halt() {
  {
    Rig rig;
    AmdNavi2xHub hub(rig.mmio, gfxhub21_regs(), kGcBases);
    rig.bar.poke(gfx::kCcSa, 0x0100);     // SA 0
    rig.bar.poke(gfx::kUserSa, 0x0C00);   // SA 2, SA 3
    uint32_t mask = 0;
    CHECK(hub.program_utcl2_harvest(4, &mask) == HubStatus::kOk);
    CHECK_EQ(mask, 0xF3u);
    CHECK_EQ(last_write(rig.bar, gfx::kHarvest), 0xF3u);
    CHECK(hub.program_utcl2_harvest(2, &mask) == HubStatus::kOk);   // limited to the SAs the chip has
    CHECK_EQ(mask, 0x3u);
    CHECK(hub.program_utcl2_harvest(0, &mask) == HubStatus::kBadArgument);
    AmdNavi2xHub mm(rig.mmio, mmhub21_regs(), kMm21Bases);
    CHECK(mm.program_utcl2_harvest(4, &mask) == HubStatus::kNotSupported);
    CHECK(mm.halt() == HubStatus::kNotSupported);
  }
  {
    Rig rig;
    AmdNavi2xHub hub(rig.mmio, gfxhub21_regs(), kGcBases);
    rig.bar.define(gfx::kGrbmStatus2).script({1u << 16, 1u << 20, 0});
    CHECK(hub.halt() == HubStatus::kOk);
    CHECK_EQ(rig.bar.read_count(gfx::kGrbmStatus2), 3);
    CHECK_EQ(rig.time.total_delay_us(), 200);
    CHECK_EQ(value_at(rig.bar, gfx::kFaultCntl) & 0x1FFCu, 0);
    for (uint32_t n = 1; n < 16; ++n) {
      CHECK_EQ(value_at(rig.bar, gfx::kStartLo + 8 * n), 0xFFFFFFFFu);
      CHECK_EQ(value_at(rig.bar, gfx::kStartHi + 8 * n), 0xFFFFFFFFu);
      CHECK_EQ(last_write(rig.bar, gfx::kEndLo + 8 * n), 0);
    }
    CHECK(!wrote(rig.bar, gfx::kStartLo));   // context 0 (the GART) keeps its range
    CHECK(first_write_index(rig.bar, gfx::kFaultCntl) < first_write_index(rig.bar, gfx::kStartLo + 8));
  }
  {
    Rig rig;
    AmdNavi2xHub hub(rig.mmio, gfxhub21_regs(), kGcBases);
    rig.bar.poke(gfx::kGrbmStatus2, 1u << 20);
    CHECK(hub.halt() == HubStatus::kBusyTimeout);
    CHECK_EQ(rig.bar.read_count(gfx::kGrbmStatus2), kHaltPolls);
    CHECK_EQ(rig.time.total_delay_us(), (kHaltPolls - 1) * kHaltPollIntervalUs);
  }
}

void test_save_restore() {
  Rig rig;
  AmdNavi2xHub hub(rig.mmio, gfxhub21_regs(), kGcBases);
  rig.bar.poke(gfx::kL2Cntl, 0x11);
  rig.bar.poke(gfx::kFaultCntl2, 0xC0000);
  rig.bar.poke(gfx::kL1Tlb, 0x1859);
  for (uint32_t n = 0; n < 16; ++n) {
    rig.bar.poke(gfx::kContext0Cntl + 4 * n, 0x100 + n);
    rig.bar.poke(gfx::kBaseLo + 8 * n, 0x1000 * n + 1);
    rig.bar.poke(gfx::kEndLo + 8 * n, 0x7000 + n);
  }
  HubSaveArea area;
  HubSaveArea empty;
  CHECK(hub.restore(empty, 0, 0) == HubStatus::kBadArgument);
  CHECK(hub.save(&area) == HubStatus::kOk);
  CHECK(area.valid);
  rig.bar.reset();
  rig.bar.clear_log();
  CHECK(hub.restore(area, 0x8000000000ull, 0x83FFFFFFFFull) == HubStatus::kOk);
  CHECK_EQ(value_at(rig.bar, gfx::kL2Cntl), 0x11);
  CHECK_EQ(value_at(rig.bar, gfx::kFaultCntl2), 0xC0000);
  for (uint32_t n = 0; n < 16; ++n) {
    CHECK_EQ(value_at(rig.bar, gfx::kContext0Cntl + 4 * n), 0x100 + n);
    CHECK_EQ(value_at(rig.bar, gfx::kBaseLo + 8 * n), 0x1000 * n + 1);
    CHECK_EQ(value_at(rig.bar, gfx::kEndLo + 8 * n), 0x7000 + n);
  }
  const std::vector<RegisterModel::Write> w = rig.bar.writes();
  CHECK_EQ(w.size(), 17 + 16 * 7 + 3);
  CHECK(w[0].offset == gfx::kL2Cntl);
  CHECK(w[w.size() - 3].offset == gfx::kFbBase && w[w.size() - 3].value == 0x8000);
  CHECK(w[w.size() - 2].offset == gfx::kFbTop && w[w.size() - 2].value == 0x83FF);
  CHECK(w[w.size() - 1].offset == gfx::kL1Tlb && w[w.size() - 1].value == 0x1859);
  rig.bar.set_dead(true);
  CHECK(hub.save(&area) == HubStatus::kDeviceLost);
  AmdNavi2xHub mm(rig.mmio, mmhub21_regs(), kMm21Bases);
  CHECK(mm.save(&area) == HubStatus::kNotSupported);
}

void test_mmhub_gating() {
  {
    Rig rig;
    AmdNavi2xHub hub(rig.mmio, mmhub21_regs(), kMm21Bases);
    rig.bar.poke(mm21::kDagb, 0x803);
    CHECK(hub.set_medium_grain_gating(false) == HubStatus::kOk);
    CHECK_EQ(value_at(rig.bar, mm21::kDagb), 0x803u | 0xFCu);
    CHECK(hub.set_medium_grain_gating(false) == HubStatus::kOk);   // no change: no write
    CHECK_EQ(rig.bar.writes_to(mm21::kDagb).size(), 1);
    CHECK(hub.set_medium_grain_gating(true) == HubStatus::kOk);
    CHECK_EQ(value_at(rig.bar, mm21::kDagb), 0x803u);
    CHECK(hub.set_light_sleep(true) == HubStatus::kNotSupported);
    CHECK(!wrote(rig.bar, 0x681C4));   // the other DAGB0_CNTL_MISC2 location is not the 2.1 one
  }
  {
    Rig rig;
    AmdNavi2xHub hub(rig.mmio, mmhub23_regs(), kMm23Bases);
    rig.bar.poke(mm23::kAtc, 0xFF008000u | 0x12);
    rig.bar.poke(mm23::kDagb, 0xFC);
    rig.bar.poke(mm23::kDagbWr, 0xF8000005u);
    rig.bar.poke(mm23::kDagbRd, 0xF8000007u);
    CHECK(hub.set_medium_grain_gating(true) == HubStatus::kOk);
    CHECK_EQ(value_at(rig.bar, mm23::kAtc), 0x00008012u);
    CHECK_EQ(value_at(rig.bar, mm23::kDagb), 0);
    CHECK(hub.set_light_sleep(true) == HubStatus::kOk);
    CHECK_EQ(value_at(rig.bar, mm23::kAtc), 0x00000012u);
    CHECK_EQ(value_at(rig.bar, mm23::kDagbWr), 5u);
    CHECK_EQ(value_at(rig.bar, mm23::kDagbRd), 7u);
    CHECK(hub.set_light_sleep(false) == HubStatus::kOk);
    CHECK_EQ(value_at(rig.bar, mm23::kDagbWr), 0xF8000005u);
    CHECK_EQ(value_at(rig.bar, mm23::kAtc), 0x00008012u);
    CHECK(hub.set_medium_grain_gating(false) == HubStatus::kOk);
    CHECK_EQ(value_at(rig.bar, mm23::kAtc), 0xFF008012u);
    CHECK_EQ(value_at(rig.bar, mm23::kDagb), 0xFCu);
    rig.bar.set_dead(true);
    CHECK(hub.set_medium_grain_gating(true) == HubStatus::kDeviceLost);
    CHECK(hub.set_light_sleep(true) == HubStatus::kDeviceLost);
  }
  Rig rig;
  AmdNavi2xHub gh(rig.mmio, gfxhub21_regs(), kGcBases);
  CHECK(gh.set_medium_grain_gating(true) == HubStatus::kNotSupported);
  CHECK(gh.set_light_sleep(true) == HubStatus::kNotSupported);
}

void test_hdp() {
  constexpr uint64_t kMisc = 0x03FCC, kPower = 0x03FD0, kClk = 0x03FE0, kInvalidate = 0x03FC4;
  {
    Rig rig;
    AmdNavi2xHdp hdp(rig.mmio, HdpSequences::kHdp50);
    hdp.init();
    CHECK_EQ(value_at(rig.bar, kMisc) & 1u, 1u);
    rig.bar.clear_log();
    hdp.flush(false);
    CHECK(rig.bar.wrote_exactly({{0x7F000, 0}}));
    CHECK(rig.bar.accesses().size() == 1);   // 5.0: no posting read
    hdp.invalidate_read_cache();
    CHECK_EQ(last_write(rig.bar, kInvalidate), 1);
    CHECK_EQ(rig.bar.read_count(kInvalidate), 1);
  }
  {
    Rig rig;
    AmdNavi2xHdp hdp(rig.mmio, HdpSequences::kHdp52);
    hdp.flush(false);
    CHECK(rig.bar.wrote_exactly({{0x7F000, 0}}));
    CHECK_EQ(rig.bar.read_count(0x7F000), 0);
    CHECK_EQ(rig.bar.read_count(0x0378C), 1);
    rig.bar.clear_log();
    hdp.flush(true);
    CHECK(rig.bar.wrote_exactly({{0x0385C, 0}}));
    CHECK_EQ(rig.bar.read_count(0x0385C), 1);
    CHECK_EQ(AmdNavi2xHdp::flush_word(false), 0x7F000u / 4);
    CHECK_EQ(AmdNavi2xHdp::flush_word(true), 0x0385Cu / 4);
  }
  {
    // 5.2 memory power with light sleep: clocks forced, every mode off, LS on with both CTRL_EN, clocks released.
    Rig rig;
    AmdNavi2xHdp hdp(rig.mmio, HdpSequences::kHdp52);
    rig.bar.poke(kClk, 0x10);
    rig.bar.poke(kPower, 0x00F000FFu);
    HdpMemoryModes modes;
    modes.light_sleep = true;
    CHECK(hdp.set_memory_power(true, modes) == HdpStatus::kOk);
    CHECK(rig.bar.wrote_exactly({{kClk, 0x0C000010}, {kPower, 0x00F000F0}, {kPower, 0x00F300F3}, {kClk, 0x10}}));
    rig.bar.clear_log();
    CHECK(hdp.set_memory_power(false, modes) == HdpStatus::kOk);
    CHECK(rig.bar.wrote_exactly({{kClk, 0x0C000010}, {kPower, 0x00F000F0}, {kClk, 0x10}}));
    rig.bar.clear_log();
    CHECK(hdp.set_memory_power(true, HdpMemoryModes{}) == HdpStatus::kOk);   // no mode: nothing
    CHECK(rig.bar.writes().empty());
    HdpMemoryModes all{true, true, true};
    CHECK_EQ(AmdNavi2xHdp::memory_power_value(HdpSequences::kHdp52, all), 0x00090009u);   // SD first on 5.2
    CHECK_EQ(AmdNavi2xHdp::memory_power_value(HdpSequences::kHdp50, all), 0x00030003u);   // LS first on 5.0
    HdpMemoryModes sd;
    sd.shut_down = true;
    CHECK_EQ(AmdNavi2xHdp::memory_power_value(HdpSequences::kHdp50, sd), 0x00050009u);    // RC in deep sleep
    HdpMemoryModes ds;
    ds.deep_sleep = true;
    CHECK_EQ(AmdNavi2xHdp::memory_power_value(HdpSequences::kHdp52, ds), 0x00050005u);
    // MGCG: clear the six overrides to gate, write only on change.
    rig.bar.poke(kClk, 0xFC000010u);
    CHECK(hdp.set_medium_grain_gating(true) == HdpStatus::kOk);
    CHECK_EQ(value_at(rig.bar, kClk), 0x10u);
    CHECK(hdp.set_medium_grain_gating(true) == HdpStatus::kOk);
    CHECK_EQ(rig.bar.writes_to(kClk).size(), 1);
    CHECK(hdp.set_medium_grain_gating(false) == HdpStatus::kOk);
    CHECK_EQ(value_at(rig.bar, kClk), 0xFC000010u);
    rig.bar.set_dead(true);
    CHECK(hdp.set_medium_grain_gating(true) == HdpStatus::kDeviceLost);
    CHECK(hdp.set_memory_power(true, modes) == HdpStatus::kDeviceLost);
  }
  {
    Rig rig;
    AmdNavi2xHdp hdp(rig.mmio, HdpSequences::kUnknown);
    CHECK(hdp.set_medium_grain_gating(true) == HdpStatus::kNotSupported);
  }
  {
    // ATHUB: CG_ENABLE [6], CG_MEM_LS_ENABLE [7]; not on a VF; only on change.
    Rig rig;
    rig.bar.poke(0x03024, 0x3F);
    CHECK(set_athub_clock_gating(rig.mmio, true, false, false) == HdpStatus::kOk);
    CHECK_EQ(value_at(rig.bar, 0x03024), 0x7Fu);
    CHECK(set_athub_clock_gating(rig.mmio, true, true, false) == HdpStatus::kOk);
    CHECK_EQ(value_at(rig.bar, 0x03024), 0xFFu);
    CHECK(set_athub_clock_gating(rig.mmio, true, true, false) == HdpStatus::kOk);
    CHECK_EQ(rig.bar.writes_to(0x03024).size(), 2);
    CHECK(set_athub_clock_gating(rig.mmio, false, false, false) == HdpStatus::kOk);
    CHECK_EQ(value_at(rig.bar, 0x03024), 0x3Fu);
    CHECK(set_athub_clock_gating(rig.mmio, true, true, true) == HdpStatus::kNotSupported);
    CHECK_EQ(rig.bar.writes_to(0x03024).size(), 3);
  }
}

void test_pte() {
  uint64_t e = 0;
  pte::Mapping m;
  m.mtype = pte::Mtype::kWc;
  m.no_alloc = true;
  m.fragment = 4;
  CHECK(pte::leaf(0x0000123456789000ull, m, false, false, &e));
  CHECK_EQ(e, 0x0000123456789000ull | 1 | (1u << 5) | (1u << 6) | (4u << 7) | (1ull << 48) | (1ull << 58));
  CHECK(pte::entry_mtype(e) == pte::Mtype::kWc);
  CHECK_EQ(pte::entry_address(e), 0x0000123456789000ull);
  CHECK(pte::leaf(0x200000, pte::Mapping{}, true, false, &e));
  CHECK((e & pte::kPdePte) && !(e & pte::kTranslateFurther));
  CHECK(pte::leaf(0x200000, pte::Mapping{}, true, true, &e));
  CHECK(!(e & pte::kPdePte) && (e & pte::kTranslateFurther));
  CHECK(!pte::leaf(0x1001, pte::Mapping{}, false, false, &e));
  CHECK(!pte::leaf(0x0001000000000000ull, pte::Mapping{}, false, false, &e));
  pte::Mapping big;
  big.fragment = 32;
  CHECK(!pte::leaf(0x1000, big, false, false, &e));
  CHECK_EQ(pte::sparse(), (1ull << 51) | 4 | (1ull << 55) | 2);
  CHECK_EQ(pte::sparse() & pte::kValid, 0);
  CHECK(pte::gart(0x5000, true, &e));
  CHECK_EQ(e, 0x5000ull | 1 | 2 | 4 | 0x10 | 0x20 | 0x40 | (3ull << 48));
  CHECK(pte::directory(0x7000, 9, &e));
  CHECK_EQ(e, 0x7000ull | 1 | (9ull << 59));
  CHECK(!pte::directory(0x7020, 0, &e));
  CHECK(!pte::directory(0x0001000000000000ull, 0, &e));
  CHECK(!pte::directory(0x7000, 32, &e));
  CHECK_EQ(pte::index(0x0000FFFFFFFFF000ull, 0), 511);
  CHECK_EQ(pte::index(0x0000000000201000ull, 2), 1);
  CHECK_EQ(pte::index(0x0000000000201000ull, 3), 1);
  CHECK_EQ(pte::index(0x0000008000000000ull, 0), 1);
}

Navi2xIdentity identity(Chip chip) {
  Navi2xIdentity id;
  id.chip = chip;
  id.info = chip_info(chip);
  const bool apu = id.info->apu;
  id.mmhub_sequences = apu ? MmhubSequences::kMmhub23 : MmhubSequences::kMmhub21;
  id.mmhub_clients = apu ? MmhubClients::kMmhubApu : MmhubClients::kMmhub21;
  id.hdp_sequences = HdpSequences::kHdp52;
  for (uint32_t i = 0; i < 3; ++i) id.mmhub_bases[i] = apu ? kMm23Bases[i] : kMm21Bases[i];
  id.hdp_base = 0x0F20;
  return id;
}

struct GmcRig : Rig {
  explicit GmcRig(Chip chip) : id(identity(chip)), gmc(mmio, id) {
    const bool apu = id.info->apu;
    auto_ack(bar, gfx::kEng0Req, gfx::kEng0Ack, 4);
    if (apu) {
      sem.attach(bar, mm23::kEng0Sem + 17 * 0x20);
      auto_ack(bar, mm23::kEng0Req, mm23::kEng0Ack, 0x20);
    } else {
      sem.attach(bar, mm21::kEng0Sem + 17 * 4);
      auto_ack(bar, mm21::kEng0Req, mm21::kEng0Ack, 4);
    }
  }
  Navi2xIdentity id;
  Semaphore sem;
  AmdNavi2xGmc gmc;
};

GmcConfig gmc_config() {
  GmcConfig c;
  c.hub = navi21_config();
  c.shader_arrays = 4;
  return c;
}

void test_gmc_order() {
  {
    GmcRig rig(Chip::kNavi21);
    CHECK(rig.gmc.supported());
    GmcStep step = GmcStep::kUtcl2Harvest;
    CHECK(rig.gmc.enable(gmc_config(), &step) == HubStatus::kOk);
    CHECK(step == GmcStep::kNone);
    CHECK(!wrote(rig.bar, gfx::kHarvest));   // Navi 21 has no UTCL2 harvest step
    const uint64_t gfx_on = first_write_index(rig.bar, gfx::kBaseLo);
    const uint64_t mm_on = first_write_index(rig.bar, mm21::kBaseLo);
    const uint64_t hdp_init = first_write_index(rig.bar, 0x03FCC);
    const uint64_t hdp_flush = first_write_index(rig.bar, 0x7F000);
    const uint64_t mm_fault = first_write_index(rig.bar, mm21::kFaultCntl);
    const uint64_t gfx_fault = first_write_index(rig.bar, gfx::kFaultCntl);
    const uint64_t mm_flush = first_write_index(rig.bar, mm21::kEng0Req + 17 * 4);
    const uint64_t gfx_flush = first_write_index(rig.bar, gfx::kEng0Req + 17 * 4);
    CHECK(gfx_on < mm_on && mm_on < hdp_init && hdp_init < hdp_flush && hdp_flush < mm_fault && mm_fault < gfx_fault &&
          gfx_fault < mm_flush && mm_flush < gfx_flush);
    CHECK_EQ(last_write(rig.bar, gfx::kEng0Req + 17 * 4), 0x00F80001u);
    CHECK(rig.bar.violations().empty());
    CHECK(strcmp(rig.gmc.client_name(HubKind::kMm, false, 43), "VCN0") == 0);
    CHECK(strcmp(rig.gmc.client_name(HubKind::kGfx, false, 0), "CB/DB") == 0);
  }
  {
    // Van Gogh: the UTCL2 harvest first; MMHUB 2.3 at its own places.
    GmcRig rig(Chip::kVanGogh);
    rig.bar.poke(gfx::kCcSa, 0x0200);   // SA 1
    GmcStep step = GmcStep::kNone;
    CHECK(rig.gmc.enable(gmc_config(), &step) == HubStatus::kOk);
    CHECK_EQ(rig.gmc.utcl2_bypass_mask(), 0xCu);
    CHECK_EQ(first_write_index(rig.bar, gfx::kHarvest), 0);
    CHECK(first_write_index(rig.bar, mm23::kBaseLo) > first_write_index(rig.bar, gfx::kBaseLo));
    CHECK(first_write_index(rig.bar, mm23::kEng0Req + 17 * 0x20) < first_write_index(rig.bar, gfx::kEng0Req + 17 * 4));
    CHECK(!rig.sem.taken);
  }
  {
    // S0ix resume: the GFXHUB is not touched at all.
    GmcRig rig(Chip::kRembrandt);
    GmcConfig c = gmc_config();
    c.s0ix_resume = true;
    GmcStep step = GmcStep::kNone;
    CHECK(rig.gmc.enable(c, &step) == HubStatus::kOk);
    for (const RegisterModel::Write& w : rig.bar.writes()) CHECK(!(w.offset >= 0x08000 && w.offset < 0x0B000));
    CHECK(wrote(rig.bar, mm23::kBaseLo));
    CHECK_EQ(rig.gmc.utcl2_bypass_mask(), 0);
  }
}

void test_gmc_failures() {
  {
    // The MMHUB flush times out: both hubs disabled again, the step named.
    GmcRig rig(Chip::kNavi22);
    rig.bar.define(mm21::kEng0Req + 17 * 4).on_write([](uint64_t) {});   // no ACK
    GmcStep step = GmcStep::kNone;
    CHECK(rig.gmc.enable(gmc_config(), &step) == HubStatus::kAckTimeout);
    CHECK(step == GmcStep::kMmhubFlush);
    CHECK_EQ(last_write(rig.bar, gfx::kContext0Cntl), 0);
    CHECK_EQ(last_write(rig.bar, mm21::kContext0Cntl), 0);
    CHECK_EQ(value_at(rig.bar, gfx::kL2Cntl) & 1u, 0);
    CHECK(!rig.sem.taken);
    CHECK(!wrote(rig.bar, gfx::kEng0Req + 17 * 4));
    CHECK(strcmp(gmc_step_name(step), "MMHUB VMID 0 flush") == 0);
  }
  {
    // The GFXHUB flush times out after the MMHUB one succeeded.
    GmcRig rig(Chip::kNavi23);
    rig.bar.define(gfx::kEng0Req + 17 * 4).on_write([](uint64_t) {});
    GmcStep step = GmcStep::kNone;
    CHECK(rig.gmc.enable(gmc_config(), &step) == HubStatus::kAckTimeout);
    CHECK(step == GmcStep::kGfxhubFlush);
    CHECK_EQ(last_write(rig.bar, mm21::kContext0Cntl), 0);
  }
  {
    // The MMHUB has no segment base: refused before the MMHUB is written, the GFXHUB disabled again.
    Rig r;
    Navi2xIdentity id = identity(Chip::kNavi21);
    id.mmhub_bases[0] = 0;
    AmdNavi2xGmc gmc(r.mmio, id);
    GmcStep step = GmcStep::kNone;
    CHECK(gmc.enable(gmc_config(), &step) == HubStatus::kNotSupported);
    CHECK(step == GmcStep::kMmhub);
    CHECK_EQ(last_write(r.bar, gfx::kContext0Cntl), 0);
  }
  {
    // A dead device during the harvest (Rembrandt).
    GmcRig rig(Chip::kRembrandt);
    rig.bar.set_dead(true);
    GmcStep step = GmcStep::kNone;
    CHECK(rig.gmc.enable(gmc_config(), &step) == HubStatus::kDeviceLost);
    CHECK(step == GmcStep::kUtcl2Harvest);
  }
  {
    Rig r;
    Navi2xIdentity id = identity(Chip::kNavi21);
    id.mmhub_sequences = MmhubSequences::kUnknown;
    AmdNavi2xGmc gmc(r.mmio, id);
    CHECK(!gmc.supported());
    GmcStep step = GmcStep::kNone;
    CHECK(gmc.enable(gmc_config(), &step) == HubStatus::kNotSupported);
    CHECK(r.bar.writes().empty());
  }
}

}  // namespace

int main() {
  test_tables();
  test_gfxhub_init();
  test_vf_and_failures();
  test_mmhub_init();
  test_fault_defaults();
  test_flush();
  test_flush_threads();
  test_context_base_and_fault();
  test_client_names();
  test_utcl2_and_halt();
  test_save_restore();
  test_mmhub_gating();
  test_hdp();
  test_pte();
  test_gmc_order();
  test_gmc_failures();
  if (g_failed) {
    printf("AmdNavi2xMemoryTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi2xMemoryTest: all passed\n");
  return 0;
}
