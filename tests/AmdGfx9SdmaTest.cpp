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

// Host test of SDMA 4 (docs/Hardware/AMD/Vega.md 13.1, 13.1.1-13.1.3, 10.12) against the register BAR of FakeAmdGfx9Gpu: the phase
// quantum encoding, the interrupt client IDs and ring IDs, the exact queue-resume sequence of the gfx and the page queue, the bare-metal
// start with a direct microcode load, the virtual-function order, the page queue of Vega 10 and Vega 20, the eight Arcturus engines with
// the utilisation counter, the APU power requests and power gating, refusals that write nothing, fini, clock gating, the trap enable and
// the idle test (with a device that reads all-ones).
#include <stdio.h>
#include <vector>
#include "FakeAmdGfx9Gpu.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Sdma.hpp"

using namespace hardware::amd_gfx9;
using amdgfx9test::FakeAmdGfx9Gpu;
namespace sr = hardware::amd_gfx9::reg::sdma;
using Write = drivertest::RegisterModel::Write;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

template <class T>
bool is(const Optional<T>& got, T wanted) {
  return got && got.value() == wanted;
}

class Power final : public ISdmaPowerControl {
 public:
  bool power_up_sdma() override {
    ++ups;
    return accept;
  }
  void power_down_sdma() override { ++downs; }
  bool accept = true;
  int ups = 0, downs = 0;
};

struct Rig {
  explicit Rig(Chip chip = Chip::kVega10, ISdmaPowerControl* power = nullptr)
      : chip_(chip), b(bases(chip)), mmio(gpu.bar, time), sdma(mmio, chip, b, power) {}
  uint64_t at(uint32_t engine, hardware::amd_gfx9::reg::Reg r) const { return 4ull * (b.sdma[engine] + r.offset); }
  Write w(uint32_t engine, hardware::amd_gfx9::reg::Reg r, uint64_t value) const { return {at(engine, r), value}; }
  hardware::amd_gfx9::reg::Reg page(hardware::amd_gfx9::reg::Reg r) const { return {r.segment, r.offset + 0x60}; }
  Chip chip_;
  Bases b;
  FakeAmdGfx9Gpu gpu;
  drivertest::FakeDriverTime time;
  hardware::amd_core::AmdCoreMmio mmio;
  AmdGfx9Sdma sdma;
};

SdmaQueueParams queue(uint32_t n, uint32_t doorbell) {
  SdmaQueueParams q;
  q.ring_address = 0x0000004500000000ull + 0x10000ull * n;
  q.ring_bytes = 4096;
  q.rptr_address = 0x0000004600001000ull + 0x10 * n;
  q.wptr_poll_address = 0x0000004600002000ull + 0x10 * n;
  q.doorbell_dword = doorbell;
  q.write_pointer = 0x123;
  return q;
}

// The 13.1 queue resume writes for one queue (registers of the gfx queue; `page` moves them by 0x60).
std::vector<Write> resume_writes(const Rig& rig, uint32_t engine, bool page, const SdmaQueueParams& q, bool vf, uint32_t cntl_preset,
                                 uint32_t doorbell_preset, uint32_t poll_preset, uint32_t ib_preset) {
  auto R = [&](hardware::amd_gfx9::reg::Reg r) { return page ? rig.page(r) : r; };
  const uint32_t size = 10;   // log2(4096 / 4)
  const uint32_t cntl1 = (cntl_preset & ~0x3Fu) | (size << 1);
  const uint32_t cntl3 = cntl1 | (1u << 12);
  return {
      rig.w(engine, R(sr::kSdma0GfxRbCntl), cntl1),
      rig.w(engine, R(sr::kSdma0GfxRbRptr), 0),
      rig.w(engine, R(sr::kSdma0GfxRbRptrHi), 0),
      rig.w(engine, R(sr::kSdma0GfxRbWptr), 0),
      rig.w(engine, R(sr::kSdma0GfxRbWptrHi), 0),
      rig.w(engine, R(sr::kSdma0GfxRbRptrAddrHi), static_cast<uint32_t>(q.rptr_address >> 32)),
      rig.w(engine, R(sr::kSdma0GfxRbRptrAddrLo), static_cast<uint32_t>(q.rptr_address)),
      rig.w(engine, R(sr::kSdma0GfxRbCntl), cntl3),
      rig.w(engine, R(sr::kSdma0GfxRbBase), static_cast<uint32_t>(q.ring_address >> 8)),
      rig.w(engine, R(sr::kSdma0GfxRbBaseHi), static_cast<uint32_t>(q.ring_address >> 40)),
      rig.w(engine, R(sr::kSdma0GfxMinorPtrUpdate), 1),
      rig.w(engine, R(sr::kSdma0GfxDoorbell), doorbell_preset | (q.use_doorbell ? 1u << 28 : 0)),
      rig.w(engine, R(sr::kSdma0GfxDoorbellOffset), q.use_doorbell ? q.doorbell_dword << 2 : 0),
      rig.w(engine, R(sr::kSdma0GfxRbWptr), static_cast<uint32_t>(q.write_pointer << 2)),
      rig.w(engine, R(sr::kSdma0GfxRbWptrHi), static_cast<uint32_t>((q.write_pointer << 2) >> 32)),
      rig.w(engine, R(sr::kSdma0GfxMinorPtrUpdate), 0),
      rig.w(engine, R(sr::kSdma0GfxRbWptrPollAddrLo), static_cast<uint32_t>(q.wptr_poll_address)),
      rig.w(engine, R(sr::kSdma0GfxRbWptrPollAddrHi), static_cast<uint32_t>(q.wptr_poll_address >> 32)),
      rig.w(engine, R(sr::kSdma0GfxRbWptrPollCntl), (poll_preset & ~4u) | (vf ? 4u : 0u)),
      rig.w(engine, R(sr::kSdma0GfxRbCntl), cntl3 | 1u),
      rig.w(engine, R(sr::kSdma0GfxIbCntl), ib_preset | 1u),
  };
}

void append(std::vector<Write>* to, const std::vector<Write>& more) { to->insert(to->end(), more.begin(), more.end()); }

void test_helpers() {
  CHECK_EQ(sdma_phase_quantum(32), 0x2000);
  CHECK_EQ(sdma_phase_quantum(0), 0);
  CHECK_EQ(sdma_phase_quantum(0xFFFF), 0xFFFF00);
  CHECK_EQ(sdma_phase_quantum(0x10000), 0x800001);     // (0x10000 + 1) >> 1 = 0x8000, UNIT 1
  CHECK_EQ(sdma_phase_quantum(0x2FFFF), 0xC00002);     // 0x18000, then 0xC000: UNIT 2
  CHECK_EQ(sdma_phase_quantum(0xFFFFFFFFu), 0xFFFF0F); // would need UNIT 17: clamped
  CHECK(is(sdma_engine_of_client(Chip::kVega10, 0x08), uint32_t(0u)));
  CHECK(is(sdma_engine_of_client(Chip::kVega10, 0x09), uint32_t(1u)));
  CHECK(!sdma_engine_of_client(Chip::kVega10, 0x01));   // SDMA2 does not exist there
  CHECK(!sdma_engine_of_client(Chip::kRaven, 0x09));
  CHECK(is(sdma_engine_of_client(Chip::kArcturus, 0x18), uint32_t(7u)));
  CHECK(is(sdma_engine_of_client(Chip::kAldebaran, 0x05), uint32_t(4u)));
  CHECK(!sdma_engine_of_client(Chip::kAldebaran, 0x11));
  CHECK_EQ(sdma_client_id(5), 0x11);
  CHECK_EQ(sdma_client_id(8), 0);
  CHECK(is(sdma_queue_of_ring_id(Chip::kVega20, 0), SdmaQueue(SdmaQueue::kGfx)));
  CHECK(is(sdma_queue_of_ring_id(Chip::kVega20, 1), SdmaQueue(SdmaQueue::kPage)));
  CHECK(!sdma_queue_of_ring_id(Chip::kVega20, 3));
  CHECK(is(sdma_queue_of_ring_id(Chip::kVega10, 3), SdmaQueue(SdmaQueue::kPage)));
  CHECK(!sdma_queue_of_ring_id(Chip::kVega10, 1));
  CHECK(!sdma_queue_of_ring_id(Chip::kArcturus, 2));
  CHECK(sdma_power_gating_supported(Chip::kRaven) && sdma_power_gating_supported(Chip::kRaven2) && sdma_power_gating_supported(Chip::kRenoir));
  CHECK(!sdma_power_gating_supported(Chip::kVega10) && !sdma_power_gating_supported(Chip::kArcturus));
  CHECK(sdma_page_queue_used(Chip::kVega10, 430, false) && !sdma_page_queue_used(Chip::kVega10, 429, false));
  CHECK(!sdma_page_queue_used(Chip::kVega10, 500, true));
  CHECK(sdma_page_queue_used(Chip::kVega20, 123, true));
  CHECK(!sdma_page_queue_used(Chip::kArcturus, 1000, false));
  Rig arcturus(Chip::kArcturus);
  CHECK_EQ(arcturus.sdma.engines(), 8);
  uint32_t word = 0;
  CHECK(arcturus.sdma.word(7, sr::kSdma0GfxRbCntl, &word));
  CHECK_EQ(word, 0x1E000 + 0x400 * 5 + 0x80);
  CHECK(!arcturus.sdma.word(8, sr::kSdma0GfxRbCntl, &word));
  Rig raven(Chip::kRaven);
  CHECK_EQ(raven.sdma.engines(), 1);
  CHECK(!raven.sdma.word(1, sr::kSdma0Cntl, &word));
}

void test_resume() {
  Rig rig;
  const uint32_t cntl = 0x00040001, doorbell = 0x40000000, poll = 0x00400004, ib = 0x10;
  for (bool page : {false, true}) {
    auto R = [&](hardware::amd_gfx9::reg::Reg r) { return page ? rig.page(r) : r; };
    rig.gpu.bar.poke(rig.at(1, R(sr::kSdma0GfxRbCntl)), cntl);
    rig.gpu.bar.poke(rig.at(1, R(sr::kSdma0GfxDoorbell)), doorbell);
    rig.gpu.bar.poke(rig.at(1, R(sr::kSdma0GfxRbWptrPollCntl)), poll);
    rig.gpu.bar.poke(rig.at(1, R(sr::kSdma0GfxIbCntl)), ib);
    const SdmaQueueParams q = queue(1, 0xF2);
    rig.gpu.bar.clear_log();
    CHECK(rig.sdma.resume_queue(1, page ? SdmaQueue::kPage : SdmaQueue::kGfx, q, false) == SdmaStatus::kOk);
    const bool exact = rig.gpu.bar.wrote_exactly(resume_writes(rig, 1, page, q, false, cntl, doorbell, poll, ib));
    if (!exact) rig.gpu.bar.dump_writes();
    CHECK(exact);
  }
  // Without a doorbell, on a VF (F32 polling on).
  SdmaQueueParams q = queue(0, 0x10);
  q.use_doorbell = false;
  q.write_pointer = 0x4000000000ull;   // a write pointer above 32 bits of bytes
  rig.gpu.bar.reset();
  rig.gpu.bar.clear_log();
  CHECK(rig.sdma.resume_queue(0, SdmaQueue::kGfx, q, true) == SdmaStatus::kOk);
  CHECK(rig.gpu.bar.wrote_exactly(resume_writes(rig, 0, false, q, true, 0, 0, 0, 0)));
  CHECK_EQ(rig.gpu.bar.peek(rig.at(0, sr::kSdma0GfxRbWptrHi)), 0x100);   // 2^38 dwords = 2^40 bytes
  // Refusals write nothing.
  std::vector<SdmaQueueParams> bad(7, queue(0, 0x10));
  bad[0].ring_bytes = 3000;
  bad[1].ring_bytes = 128;
  bad[2].ring_address += 0x80;
  bad[3].rptr_address += 2;
  bad[4].wptr_poll_address = 1ull << 48;
  bad[5].doorbell_dword = 1u << 26;
  bad[6].write_pointer = 1ull << 62;
  for (const SdmaQueueParams& b : bad) {
    rig.gpu.bar.clear_log();
    CHECK(rig.sdma.resume_queue(0, SdmaQueue::kGfx, b, false) == SdmaStatus::kBadArgument);
    CHECK_EQ(rig.gpu.bar.write_count(), 0);
  }
  CHECK(rig.sdma.resume_queue(2, SdmaQueue::kGfx, queue(0, 0x10), false) == SdmaStatus::kBadArgument);
  CHECK_EQ(rig.gpu.bar.write_count(), 0);
}

void test_start_bare_metal() {
  // Vega 10, direct load, page queue (firmware 430), the default time slice.
  Rig rig;
  for (uint32_t e = 0; e < 2; ++e) rig.gpu.bar.poke(rig.at(e, sr::kSdma0F32Cntl), 1);   // the engines come out of reset halted
  const DoorbellIndices doorbells = doorbell_indices(Chip::kVega10);
  const uint32_t ucode0[3] = {0x11, 0x22, 0x33}, ucode1[2] = {0x44, 0x55};
  SdmaEngineSetup setups[2];
  for (uint32_t e = 0; e < 2; ++e) {
    setups[e].gfx = queue(e, doorbell_dword(doorbells.sdma_engine[e]));
    setups[e].has_page = true;
    setups[e].page = queue(4 + e, sdma_page_doorbell_dword(Chip::kVega10, e));
  }
  setups[0].microcode = ArrayView<const uint32_t>(ucode0, 3);
  setups[1].microcode = ArrayView<const uint32_t>(ucode1, 2);
  SdmaStartOptions options;
  options.direct_load = true;
  options.firmware_version = 430;
  rig.gpu.bar.clear_log();
  CHECK(rig.sdma.start(ArrayView<const SdmaEngineSetup>(setups, 2), options) == SdmaStatus::kOk);
  std::vector<Write> expected;
  // Step 1.
  for (uint32_t e = 0; e < 2; ++e) {
    append(&expected, {rig.w(e, sr::kSdma0F32Cntl, 1), rig.w(e, sr::kSdma0UcodeAddr, 0)});
    const uint32_t* words = e == 0 ? ucode0 : ucode1;
    for (uint32_t i = 0; i < (e == 0 ? 3u : 2u); ++i) expected.push_back(rig.w(e, sr::kSdma0UcodeData, words[i]));
    expected.push_back(rig.w(e, sr::kSdma0UcodeAddr, 430));
  }
  // Step 2.
  append(&expected, {rig.w(0, sr::kSdma0F32Cntl, 0), rig.w(1, sr::kSdma0F32Cntl, 0)});
  // Step 3: no utilisation counter on SDMA 4.0.0.
  for (uint32_t e = 0; e < 2; ++e) {
    append(&expected, {rig.w(e, sr::kSdma0Phase0Quantum, 0x2000), rig.w(e, sr::kSdma0Phase1Quantum, 0x2000),
                       rig.w(e, sr::kSdma0Phase2Quantum, 0x2000), rig.w(e, sr::kSdma0Cntl, 1u << 18),
                       rig.w(e, sr::kSdma0Utcl1Timeout, 0x00800080)});
  }
  // Step 4.
  for (uint32_t e = 0; e < 2; ++e) {
    expected.push_back(rig.w(e, sr::kSdma0SemWaitFailTimerCntl, 0));
    append(&expected, resume_writes(rig, e, false, setups[e].gfx, false, 0, 0, 0, 0));
    append(&expected, resume_writes(rig, e, true, setups[e].page, false, 0, 0, 0, 0));
    append(&expected, {rig.w(e, sr::kSdma0Cntl, (1u << 18) | 2u), rig.w(e, sr::kSdma0F32Cntl, 0)});
  }
  const bool exact = rig.gpu.bar.wrote_exactly(expected);
  if (!exact) rig.gpu.bar.dump_writes();
  CHECK(exact);

  // Without direct load and without a time slice; firmware too old for the page queue.
  Rig plain;
  options.direct_load = false;
  options.time_slice = 0;
  options.firmware_version = 100;
  SdmaEngineSetup no_page[2] = {setups[0], setups[1]};
  no_page[0].has_page = no_page[1].has_page = false;
  CHECK(plain.sdma.start(ArrayView<const SdmaEngineSetup>(no_page, 2), options) == SdmaStatus::kOk);
  CHECK(plain.gpu.bar.writes_to(plain.at(0, sr::kSdma0UcodeData)).empty());
  CHECK(plain.gpu.bar.writes_to(plain.at(0, sr::kSdma0Phase0Quantum)).empty());
  CHECK(plain.gpu.bar.writes_to(plain.at(1, plain.page(sr::kSdma0GfxRbCntl))).empty());
  CHECK_EQ(plain.gpu.bar.peek(plain.at(1, sr::kSdma0Cntl)), (1u << 18) | 2u);

  // Refusals write nothing: the page queue missing, a bad queue, a wrong count, direct load without microcode.
  Rig refused;
  options.firmware_version = 430;
  CHECK(refused.sdma.start(ArrayView<const SdmaEngineSetup>(no_page, 2), options) == SdmaStatus::kBadArgument);
  CHECK(refused.sdma.start(ArrayView<const SdmaEngineSetup>(setups, 1), options) == SdmaStatus::kBadArgument);
  SdmaEngineSetup broken[2] = {setups[0], setups[1]};
  broken[1].gfx.ring_bytes = 100;
  CHECK(refused.sdma.start(ArrayView<const SdmaEngineSetup>(broken, 2), options) == SdmaStatus::kBadArgument);
  options.direct_load = true;
  SdmaEngineSetup no_code[2] = {setups[0], setups[1]};
  no_code[1].microcode = {};
  CHECK(refused.sdma.start(ArrayView<const SdmaEngineSetup>(no_code, 2), options) == SdmaStatus::kBadArgument);
  CHECK_EQ(refused.gpu.bar.write_count(), 0);
  CHECK(refused.sdma.load_microcode(0, {}, 1) == SdmaStatus::kBadArgument);
  CHECK(refused.sdma.load_microcode(2, ArrayView<const uint32_t>(ucode0, 3), 1) == SdmaStatus::kBadArgument);
  CHECK_EQ(refused.gpu.bar.write_count(), 0);
}

void test_start_virtual_function() {
  Rig rig(Chip::kVega20);
  const DoorbellIndices doorbells = doorbell_indices(Chip::kVega20);
  SdmaEngineSetup setups[2];
  for (uint32_t e = 0; e < 2; ++e) {
    setups[e].gfx = queue(e, doorbell_dword(doorbells.sdma_engine[e]));
    setups[e].has_page = true;
    setups[e].page = queue(4 + e, sdma_page_doorbell_dword(Chip::kVega20, e));
  }
  SdmaStartOptions options;
  options.virtual_function = true;
  options.firmware_version = 123;   // the page queue on SDMA 4.2.0 also on a VF
  rig.gpu.bar.clear_log();
  CHECK(rig.sdma.start(ArrayView<const SdmaEngineSetup>(setups, 2), options) == SdmaStatus::kOk);
  std::vector<Write> expected;
  for (uint32_t e = 0; e < 2; ++e) expected.push_back(rig.w(e, sr::kSdma0Cntl, 0));   // context switching off
  for (uint32_t e = 0; e < 2; ++e) {
    append(&expected, {rig.w(e, sr::kSdma0GfxRbCntl, 0), rig.w(e, sr::kSdma0GfxIbCntl, 0), rig.w(e, rig.page(sr::kSdma0GfxRbCntl), 0),
                       rig.w(e, rig.page(sr::kSdma0GfxIbCntl), 0)});
  }
  append(&expected, {rig.w(0, sr::kSdma0F32Cntl, 1), rig.w(1, sr::kSdma0F32Cntl, 1)});
  for (uint32_t e = 0; e < 2; ++e) {
    expected.push_back(rig.w(e, sr::kSdma0SemWaitFailTimerCntl, 0));
    append(&expected, resume_writes(rig, e, false, setups[e].gfx, true, 0, 0, 0, 0));
    append(&expected, resume_writes(rig, e, true, setups[e].page, true, 0, 0, 0, 0));
    expected.push_back(rig.w(e, sr::kSdma0Cntl, 2u));   // UTC L1, no un-halt yet
  }
  for (uint32_t e = 0; e < 2; ++e) {
    append(&expected, {rig.w(e, sr::kSdma0Phase0Quantum, 0x2000), rig.w(e, sr::kSdma0Phase1Quantum, 0x2000),
                       rig.w(e, sr::kSdma0Phase2Quantum, 0x2000), rig.w(e, sr::kSdma0Cntl, (1u << 18) | 2u),
                       rig.w(e, sr::kSdma0Utcl1Timeout, 0x00800080)});
  }
  append(&expected, {rig.w(0, sr::kSdma0F32Cntl, 0), rig.w(1, sr::kSdma0F32Cntl, 0)});
  const bool exact = rig.gpu.bar.wrote_exactly(expected);
  if (!exact) rig.gpu.bar.dump_writes();
  CHECK(exact);
  // A VF never loads microcode, even when asked to.
  Rig direct(Chip::kVega20);
  options.direct_load = true;
  CHECK(direct.sdma.start(ArrayView<const SdmaEngineSetup>(setups, 2), options) == SdmaStatus::kOk);
  CHECK(direct.gpu.bar.writes_to(direct.at(0, sr::kSdma0UcodeAddr)).empty());
}

void test_arcturus() {
  Rig rig(Chip::kArcturus);
  const DoorbellIndices doorbells = doorbell_indices(Chip::kArcturus);
  std::vector<SdmaEngineSetup> setups(8);
  for (uint32_t e = 0; e < 8; ++e) setups[e].gfx = queue(e, doorbell_dword(doorbells.sdma_engine[e]));
  SdmaStartOptions options;
  options.firmware_version = 14;   // SDMA 4.2.2 with firmware >= 14: the utilisation counter
  CHECK(rig.sdma.start(ArrayView<const SdmaEngineSetup>(setups.data(), 8), options) == SdmaStatus::kOk);
  for (uint32_t e = 0; e < 8; ++e) {
    CHECK(rig.gpu.bar.writes_to(rig.at(e, sr::kSdma0PubDummyReg2)) == std::vector<uint64_t>{1});
    CHECK_EQ(rig.gpu.bar.peek(rig.at(e, sr::kSdma0GfxRbCntl)) & 1, 1);
    CHECK_EQ(rig.gpu.bar.peek(rig.at(e, sr::kSdma0GfxDoorbellOffset)), doorbell_dword(doorbells.sdma_engine[e]) << 2);
  }
  CHECK(rig.gpu.bar.violations().empty());
  Rig old(Chip::kArcturus);
  options.firmware_version = 13;
  CHECK(old.sdma.start(ArrayView<const SdmaEngineSetup>(setups.data(), 8), options) == SdmaStatus::kOk);
  CHECK(old.gpu.bar.writes_to(old.at(3, sr::kSdma0PubDummyReg2)).empty());
}

void test_apu_power() {
  const DoorbellIndices doorbells = doorbell_indices(Chip::kRaven);
  SdmaEngineSetup setup;
  setup.gfx = queue(0, doorbell_dword(doorbells.sdma_engine[0]));
  const SdmaStartOptions options;
  {
    // No SMU owner: refused before anything is written.
    Rig rig(Chip::kRaven);
    CHECK(rig.sdma.start(ArrayView<const SdmaEngineSetup>(&setup, 1), options) == SdmaStatus::kNoPowerControl);
    CHECK_EQ(rig.gpu.bar.write_count(), 0);
  }
  {
    Power power;
    power.accept = false;
    Rig rig(Chip::kRaven, &power);
    CHECK(rig.sdma.start(ArrayView<const SdmaEngineSetup>(&setup, 1), options) == SdmaStatus::kPowerFailed);
    CHECK_EQ(power.ups, 1);
    CHECK_EQ(rig.gpu.bar.write_count(), 0);
  }
  {
    Power power;
    Rig rig(Chip::kRaven, &power);
    rig.gpu.bar.poke(rig.at(0, sr::kSdma0PowerCntl), 0x0C000040);   // hold and duration times at their (reset) values
    CHECK(rig.sdma.start(ArrayView<const SdmaEngineSetup>(&setup, 1), options) == SdmaStatus::kOk);
    CHECK_EQ(power.ups, 1);
    // 13.1.2 power gating: PG_CNTL_ENABLE and the context-empty interrupt, the hold and duration times untouched.
    CHECK_EQ(rig.gpu.bar.peek(rig.at(0, sr::kSdma0PowerCntl)), 0x0C000041);
    CHECK_EQ(rig.gpu.bar.peek(rig.at(0, sr::kSdma0Cntl)), (1u << 28) | (1u << 18) | 2u);
    CHECK(rig.gpu.bar.wrote_in_order({rig.w(0, sr::kSdma0F32Cntl, 0), rig.w(0, sr::kSdma0PowerCntl, 0x0C000041)}));
    rig.sdma.fini();
    CHECK_EQ(power.downs, 1);
    // Without power gating.
    Rig no_pg(Chip::kRaven, &power);
    SdmaStartOptions off = options;
    off.power_gating = false;
    CHECK(no_pg.sdma.start(ArrayView<const SdmaEngineSetup>(&setup, 1), off) == SdmaStatus::kOk);
    CHECK(no_pg.gpu.bar.writes_to(no_pg.at(0, sr::kSdma0PowerCntl)).empty());
  }
  Rig discrete(Chip::kVega10);
  CHECK(discrete.sdma.init_power_gating() == SdmaStatus::kAbsent);
  CHECK_EQ(discrete.gpu.bar.write_count(), 0);
}

void test_fini_gating_trap_idle() {
  Rig rig;
  for (uint32_t e = 0; e < 2; ++e) {
    rig.gpu.bar.poke(rig.at(e, sr::kSdma0Cntl), (1u << 18) | 3u);
    rig.gpu.bar.poke(rig.at(e, sr::kSdma0GfxRbCntl), 0x1015);
    rig.gpu.bar.poke(rig.at(e, sr::kSdma0GfxIbCntl), 0x11);
    rig.gpu.bar.poke(rig.at(e, rig.page(sr::kSdma0GfxRbCntl)), 0x1015);
    rig.gpu.bar.poke(rig.at(e, rig.page(sr::kSdma0GfxIbCntl)), 0x1);
  }
  rig.gpu.bar.clear_log();
  rig.sdma.fini();
  std::vector<Write> expected = {rig.w(0, sr::kSdma0Cntl, 3), rig.w(1, sr::kSdma0Cntl, 3)};
  for (uint32_t e = 0; e < 2; ++e) {
    append(&expected, {rig.w(e, sr::kSdma0GfxRbCntl, 0x1014), rig.w(e, sr::kSdma0GfxIbCntl, 0x10),
                       rig.w(e, rig.page(sr::kSdma0GfxRbCntl), 0x1014), rig.w(e, rig.page(sr::kSdma0GfxIbCntl), 0)});
  }
  append(&expected, {rig.w(0, sr::kSdma0F32Cntl, 1), rig.w(1, sr::kSdma0F32Cntl, 1)});
  CHECK(rig.gpu.bar.wrote_exactly(expected));

  // 13.1.1: medium grain clears the soft overrides, light sleep sets MEM_POWER_OVERRIDE; unchanged values are not written again.
  rig.gpu.bar.poke(rig.at(0, sr::kSdma0ClkCtrl), 0xFF000123);
  rig.gpu.bar.poke(rig.at(1, sr::kSdma0ClkCtrl), 0x00000123);
  rig.gpu.bar.clear_log();
  CHECK(rig.sdma.set_medium_grain_clock_gating(true) == SdmaStatus::kOk);
  CHECK(rig.gpu.bar.wrote_exactly({rig.w(0, sr::kSdma0ClkCtrl, 0x123)}));
  CHECK(rig.sdma.set_medium_grain_clock_gating(false) == SdmaStatus::kOk);
  CHECK_EQ(rig.gpu.bar.peek(rig.at(1, sr::kSdma0ClkCtrl)), 0xFF000123u);
  CHECK(rig.sdma.set_light_sleep(true) == SdmaStatus::kOk);
  CHECK_EQ(rig.gpu.bar.peek(rig.at(0, sr::kSdma0PowerCntl)) & 0x100, 0x100);
  CHECK(rig.sdma.set_light_sleep(false) == SdmaStatus::kOk);
  CHECK_EQ(rig.gpu.bar.peek(rig.at(1, sr::kSdma0PowerCntl)) & 0x100, 0);

  // Trap enable, idle.
  CHECK(rig.sdma.set_trap_interrupt(1, true) == SdmaStatus::kOk);
  CHECK_EQ(rig.gpu.bar.peek(rig.at(1, sr::kSdma0Cntl)) & 1, 1);
  CHECK(rig.sdma.set_trap_interrupt(1, false) == SdmaStatus::kOk);
  CHECK_EQ(rig.gpu.bar.peek(rig.at(1, sr::kSdma0Cntl)) & 1, 0);
  CHECK(rig.sdma.set_trap_interrupt(2, true) == SdmaStatus::kBadArgument);
  rig.gpu.bar.poke(rig.at(0, sr::kSdma0StatusReg), 0x1);
  rig.gpu.bar.poke(rig.at(1, sr::kSdma0StatusReg), 0x0);
  CHECK(!rig.sdma.idle());
  rig.gpu.bar.poke(rig.at(1, sr::kSdma0StatusReg), 0x46);   // other bits do not matter, IDLE (bit 0) does
  CHECK(!rig.sdma.idle());
  rig.gpu.bar.poke(rig.at(1, sr::kSdma0StatusReg), 0x47);
  CHECK(rig.sdma.idle());
  rig.gpu.bar.set_dead(true);
  CHECK(!rig.sdma.idle());
}

}  // namespace

int main() {
  test_helpers();
  test_resume();
  test_start_bare_metal();
  test_start_virtual_function();
  test_arcturus();
  test_apu_power();
  test_fini_gating_trap_idle();
  if (g_failed) {
    printf("AmdGfx9SdmaTest: %d failure(s)\n", g_failed);
    return 1;
  }
  printf("AmdGfx9SdmaTest: all passed\n");
  return 0;
}
