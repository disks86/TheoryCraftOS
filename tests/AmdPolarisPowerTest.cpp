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

// Host test of the power, reset and memory-controller firmware parts of the AmdPolaris unit, against register models written from
// docs/Hardware/AMD/VolcanicIslandsPolaris.md: the MC firmware load of 8.4 / 7.8 step 3 (both forms, every skip and failure), the
// default gating features of 15.1, graphics power gating of 15.2 (both forms, the SMU message), graphics clock gating of 15.3 (the
// direct RLC sequences in order, the SMC request words and their messages), the system clock gating through the SMC, the soft resets
// of 15.6 and the ASPM phases of 15.5.
#include <stdio.h>
#include <string.h>
#include <atomic>
#include <thread>
#include <vector>
#include "FakeAmdPolarisGpu.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwSmuMessages.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisAspm.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisGfxGating.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisMcFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisReset.hpp"

using namespace hardware::amd_polaris;
using fakepolaris::FakeAmdPolarisGpu;
namespace smu7 = hardware::amd_fw::ppsmc::smu7_ppsmc;

static std::atomic<int> g_failed{0};
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

// ------------------------------------------------------------------------------------------------------------------- MC firmware

struct McImage {
  std::vector<uint8_t> program, pairs;
  McV1 v1;
  McImage(std::vector<uint32_t> words, std::vector<std::pair<uint32_t, uint32_t>> io) {
    for (const uint32_t w : words) for (int b = 0; b < 4; ++b) program.push_back(static_cast<uint8_t>(w >> (8 * b)));
    for (const auto& p : io) {
      for (int b = 0; b < 4; ++b) pairs.push_back(static_cast<uint8_t>(p.first >> (8 * b)));
      for (int b = 0; b < 4; ++b) pairs.push_back(static_cast<uint8_t>(p.second >> (8 * b)));
    }
    v1.payload = ConstByteView(program.data(), program.size());
    v1.io_debug = ConstByteView(pairs.data(), pairs.size());
    v1.io_debug_pairs = static_cast<uint32_t>(io.size());
  }
};

// The register model's view of the load: the writes of the data registers in order.
std::vector<std::pair<uint32_t, uint32_t>> mc_writes(FakeAmdPolarisGpu& gpu) {
  std::vector<std::pair<uint32_t, uint32_t>> out;
  for (const auto& w : gpu.writes()) {
    if (w.index == reg::kMcSeqSupCntl || w.index == reg::kMcSeqSupPgm || w.index == reg::kMcSeqIoDebugIndex ||
        w.index == reg::kMcSeqIoDebugData || w.index == reg::kMcSeqMisc0) {
      out.push_back({w.index, w.value});
    }
  }
  return out;
}

void test_mc_firmware_tonga() {
  for (const Chip chip : {Chip::Tonga, Chip::Topaz}) {
    CHECK(mc_firmware_form(chip) == McFirmwareForm::Tonga);
    drivertest::FakeDriverTime time;
    FakeAmdPolarisGpu gpu;
    AmdPolarisAccess access(gpu, time, chip_info(chip));
    McImage image({0x11111111, 0x22222222, 0x33333333}, {{0x9F, 0xA0}, {0x5, 0x77}});
    // Training finishes 30 us after the sequencer runs (D0 first, D1 10 us later).
    time.at(30, [&] { gpu.poke(reg::kMcSeqTrainWakeupCntl, 1u << 30); });
    time.at(40, [&] { gpu.poke(reg::kMcSeqTrainWakeupCntl, 3u << 30); });
    CHECK(load_mc_firmware(access, image.v1, false) == McFirmwareResult::Loaded);
    const auto w = mc_writes(gpu);
    const std::vector<std::pair<uint32_t, uint32_t>> want = {
        {reg::kMcSeqSupCntl, 8}, {reg::kMcSeqSupCntl, 0x10},
        {reg::kMcSeqIoDebugIndex, 0x9F}, {reg::kMcSeqIoDebugData, 0xA0}, {reg::kMcSeqIoDebugIndex, 5}, {reg::kMcSeqIoDebugData, 0x77},
        {reg::kMcSeqSupPgm, 0x11111111}, {reg::kMcSeqSupPgm, 0x22222222}, {reg::kMcSeqSupPgm, 0x33333333},
        {reg::kMcSeqSupCntl, 8}, {reg::kMcSeqSupCntl, 4}, {reg::kMcSeqSupCntl, 1}};
    CHECK(w == want);
    CHECK_EQ(gpu.space(reg::kMcSeqIoDebugIndex, 0x9F), 0xA0);
    CHECK_EQ(gpu.space(reg::kMcSeqIoDebugIndex, 5), 0x77);

    // The BIOS ran it: nothing written.
    gpu.clear_log();
    gpu.poke(reg::kMcSeqSupCntl, 1);
    CHECK(load_mc_firmware(access, image.v1, false) == McFirmwareResult::AlreadyRunning);
    CHECK(mc_writes(gpu).empty());
    // Training never ends: reported, everything written.
    gpu.poke(reg::kMcSeqSupCntl, 0);
    gpu.poke(reg::kMcSeqTrainWakeupCntl, 1u << 30);   // D0 only
    gpu.clear_log();
    CHECK(load_mc_firmware(access, image.v1, false) == McFirmwareResult::TrainingTimeout);
    CHECK_EQ(mc_writes(gpu).size(), want.size());
    CHECK(mc_firmware_ok(McFirmwareResult::TrainingTimeout));
  }
}

void test_mc_firmware_polaris() {
  for (const Chip chip : {Chip::Polaris10, Chip::Polaris11, Chip::Polaris12}) {
    drivertest::FakeDriverTime time;
    FakeAmdPolarisGpu gpu;
    AmdPolarisAccess access(gpu, time, chip_info(chip));
    McImage image({0xAAAA0001, 0xAAAA0002}, {{0x1, 0x2}});
    gpu.poke(reg::kMcSeqMisc0, 0x40 | 0x1 | (5u << 28));   // bit 6 set, other bits kept
    gpu.poke(reg::kMcSeqSupCntl, 1);                       // running already: Polaris reloads anyway
    time.at(20, [&] { gpu.poke(reg::kMcSeqMisc0, gpu.peek(reg::kMcSeqMisc0) | 0x80); });
    CHECK(load_mc_firmware(access, image.v1, false) == McFirmwareResult::Loaded);
    const std::vector<std::pair<uint32_t, uint32_t>> want = {
        {reg::kMcSeqMisc0, 0x1 | (5u << 28)},
        {reg::kMcSeqIoDebugIndex, 1}, {reg::kMcSeqIoDebugData, 2},
        {reg::kMcSeqSupCntl, 8}, {reg::kMcSeqSupCntl, 0x10},
        {reg::kMcSeqSupPgm, 0xAAAA0001}, {reg::kMcSeqSupPgm, 0xAAAA0002},
        {reg::kMcSeqSupCntl, 8}, {reg::kMcSeqSupCntl, 4}, {reg::kMcSeqSupCntl, 1}};
    CHECK(mc_writes(gpu) == want);
    // Timeout: bit 7 never comes.
    gpu.poke(reg::kMcSeqMisc0, 0);
    CHECK(load_mc_firmware(access, image.v1, false) == McFirmwareResult::TrainingTimeout);
  }
}

void test_mc_firmware_skips() {
  drivertest::FakeDriverTime time;
  McImage image({1}, {});
  for (const Chip chip : {Chip::Fiji, Chip::Carrizo, Chip::Stoney, Chip::VegaM}) {
    FakeAmdPolarisGpu gpu(chip_info(chip).apu);
    AmdPolarisAccess access(gpu, time, chip_info(chip));
    CHECK(load_mc_firmware(access, image.v1, false) == McFirmwareResult::NotNeeded);
    CHECK(gpu.writes().empty());
  }
  FakeAmdPolarisGpu gpu;
  AmdPolarisAccess access(gpu, time, chip_info(Chip::Polaris10));
  CHECK(load_mc_firmware(access, image.v1, true) == McFirmwareResult::SkippedSriov);
  CHECK(gpu.writes().empty());
  // An empty program, a pair count that does not match the array: refused, nothing written.
  McV1 empty;
  CHECK(load_mc_firmware(access, empty, false) == McFirmwareResult::BadImage);
  McImage odd({1, 2}, {{1, 2}});
  odd.v1.io_debug_pairs = 2;
  CHECK(load_mc_firmware(access, odd.v1, false) == McFirmwareResult::BadImage);
  CHECK(gpu.writes().empty());
  CHECK(!mc_firmware_ok(McFirmwareResult::BadImage));
  CHECK(strcmp(mc_firmware_result_name(McFirmwareResult::SkippedSriov), "skipped (SR-IOV)") == 0);
}

// ------------------------------------------------------------------------------------------------------------------- 15.1

void test_features() {
  const Variants none;
  CHECK_EQ(default_gating_features(Chip::Topaz, 1, none).cg, 0);
  CHECK_EQ(default_gating_features(Chip::VegaM, 1, none).cg, 0);
  CHECK_EQ(default_gating_features(Chip::VegaM, 1, none).pg, 0);
  const GatingFeatures tonga = default_gating_features(Chip::Tonga, 0, none);
  CHECK_EQ(tonga.cg, cg::kGfxMgcg | cg::kGfxCgcg | cg::kGfxCgls | cg::kSdmaMgcg | cg::kSdmaLs | cg::kBifLs | cg::kHdpMgcg |
                         cg::kHdpLs | cg::kRomMgcg | cg::kMcMgcg | cg::kMcLs | cg::kDrmLs | cg::kUvdMgcg);
  CHECK_EQ(tonga.pg, 0);
  const GatingFeatures fiji = default_gating_features(Chip::Fiji, 0, none);
  CHECK((fiji.cg & cg::kGfxCgts) && (fiji.cg & cg::kGfxCgtsLs) && !(fiji.cg & cg::kDrmLs) && !(fiji.cg & cg::kVceMgcg));
  const GatingFeatures p10 = default_gating_features(Chip::Polaris10, 0, none);
  CHECK((p10.cg & cg::kGfx3dCgcg) && (p10.cg & cg::kBifMgcg) && (p10.cg & cg::kVceMgcg) && !(p10.cg & cg::kGfxMgls));
  // Carrizo: power gating only off rev 0 or on Bristol Ridge.
  CHECK_EQ(default_gating_features(Chip::Carrizo, 0, none).pg, 0);
  Variants bristol;
  bristol.bristol_ridge = true;
  const uint32_t apu_pg = pg::kGfxSmg | pg::kGfxPipeline | pg::kCp | pg::kUvd | pg::kVce;
  CHECK_EQ(default_gating_features(Chip::Carrizo, 0, bristol).pg, apu_pg);
  CHECK_EQ(default_gating_features(Chip::Carrizo, 1, none).pg, apu_pg);
  CHECK(default_gating_features(Chip::Carrizo, 1, none).cg & cg::kGfxCgcg);
  // Stoney: Carrizo without CGCG, with full graphics power gating.
  CHECK_EQ(default_gating_features(Chip::Stoney, 0, none).cg, default_gating_features(Chip::Carrizo, 0, none).cg & ~cg::kGfxCgcg);
  CHECK_EQ(default_gating_features(Chip::Stoney, 0, none).pg, apu_pg | pg::kGfxPg);
}

// ------------------------------------------------------------------------------------------------------------------- 15.2

GatingContext context_of(Chip chip, uint32_t rev_id = 1) {
  GatingContext c;
  c.features = default_gating_features(chip, rev_id, Variants{});
  c.shader_engines = 1;
  c.sh_per_se = 1;
  return c;
}

void test_power_gating_apu() {
  drivertest::FakeDriverTime time;
  FakeAmdPolarisGpu gpu(true);
  AmdPolarisAccess access(gpu, time, chip_info(Chip::Stoney));
  gpu.poke(reg::kRlcCntl, reg::kRlcCntl_RlcEnableF32.mask());   // RLC running: safe mode is entered
  GatingContext c = context_of(Chip::Stoney);
  c.features.pg |= pg::kRlcSmuHs | pg::kGfxDmg;
  gpu.poke(reg::kRlcPgCntl, reg::kRlcPgCntl_CpPgDisable.mask() | (1u << 22));
  CHECK(set_gfx_power_gating(access, c, true, 8) == GatingStatus::Done);
  const uint32_t on = gpu.peek(reg::kRlcPgCntl);
  CHECK_EQ(on, (1u << 22) | (1u << 17) | (1u << 18) | (1u << 0) | (1u << 4) | (1u << 3) | (1u << 2));   // CP_PG_DISABLE cleared
  CHECK(gpu.writes_to(reg::kRlcSafeMode).size() == 2);   // entered and left
  CHECK(gpu.messages().empty());                         // no SMU message on the APUs
  CHECK_EQ(gpu.read_count(reg::kDbRenderControl), 0);
  // Ungate: bits 0, 4, 3, 2 cleared, the block woken by one read; the handshake and CP bits follow the features only.
  CHECK(set_gfx_power_gating(access, c, false, 8) == GatingStatus::Done);
  CHECK_EQ(gpu.peek(reg::kRlcPgCntl), (1u << 22) | (1u << 17) | (1u << 18));
  CHECK_EQ(gpu.read_count(reg::kDbRenderControl), 1);
  // Carrizo defaults: no GFX_PG feature, so gating does not set bit 0 but does set SMG; no handshake.
  FakeAmdPolarisGpu cz(true);
  AmdPolarisAccess cza(cz, time, chip_info(Chip::Carrizo));
  CHECK(set_gfx_power_gating(cza, context_of(Chip::Carrizo), true, 8) == GatingStatus::Done);
  CHECK_EQ(cz.peek(reg::kRlcPgCntl), 1u << 3);
  CHECK_EQ(cz.read_count(reg::kDbRenderControl), 1);
  // A virtual function touches nothing.
  FakeAmdPolarisGpu vf(true);
  AmdPolarisAccess vfa(vf, time, chip_info(Chip::Stoney));
  c.virtual_function = true;
  CHECK(set_gfx_power_gating(vfa, c, true, 8) == GatingStatus::Done);
  CHECK(vf.writes().empty());
  // Safe mode that never acknowledges.
  FakeAmdPolarisGpu stuck(true);
  AmdPolarisAccess sa(stuck, time, chip_info(Chip::Stoney));
  stuck.poke(reg::kRlcCntl, reg::kRlcCntl_RlcEnableF32.mask());
  stuck.safe_mode_stuck = true;
  c.virtual_function = false;
  CHECK(set_gfx_power_gating(sa, c, true, 8) == GatingStatus::SafeModeTimeout);
  CHECK(stuck.peek(reg::kRlcPgCntl) & 1u);   // the sequence still ran
}

void test_power_gating_polaris() {
  for (const Chip chip : {Chip::Polaris11, Chip::Polaris12, Chip::VegaM}) {
    drivertest::FakeDriverTime time;
    FakeAmdPolarisGpu gpu;
    AmdPolarisAccess access(gpu, time, chip_info(chip));
    gpu.poke(reg::kRlcPgCntl, (1u << 2) | (1u << 3) | (1u << 20) | (1u << 15));
    // The default (empty) features: bits 2, 3, 20 cleared and CU_PG_DISABLE sent, gating or not.
    CHECK(set_gfx_power_gating(access, context_of(chip), true, 10) == GatingStatus::Done);
    CHECK_EQ(gpu.peek(reg::kRlcPgCntl), 1u << 15);
    CHECK(gpu.messages().size() == 1 && gpu.messages()[0].first == smu7::PPSMC_MSG_GFX_CU_PG_DISABLE);
    CHECK(gpu.writes_to(reg::kRlcSafeMode).empty());
    // With SMG, DMG and quick MG: CU_PG_ENABLE with the CU count, then the bits.
    GatingContext c = context_of(chip);
    c.features.pg = pg::kGfxSmg | pg::kGfxDmg | pg::kGfxQuickMg;
    gpu.clear_log();
    CHECK(set_gfx_power_gating(access, c, true, 10) == GatingStatus::Done);
    CHECK(gpu.messages().size() == 2 && gpu.messages()[1].first == smu7::PPSMC_MSG_GFX_CU_PG_ENABLE && gpu.messages()[1].second == 10);
    CHECK_EQ(gpu.peek(reg::kRlcPgCntl), (1u << 15) | (1u << 2) | (1u << 3) | (1u << 20));
    // The message must come before the bit (15.2 step 1): the first RLC_PG_CNTL write follows the message write.
    {
      const auto w = gpu.writes();
      size_t message = w.size(), first_pg = w.size();
      for (size_t i = 0; i < w.size(); ++i) {
        if (w[i].index == reg::kSmcMessage0 && message == w.size()) message = i;
        if (w[i].index == reg::kRlcPgCntl && first_pg == w.size()) first_pg = i;
      }
      CHECK(message < first_pg);
    }
    // The SMU refuses: reported, the bits still written.
    gpu.unsupported.insert(smu7::PPSMC_MSG_GFX_CU_PG_DISABLE);
    CHECK(set_gfx_power_gating(access, c, false, 10) == GatingStatus::SmcFailed);
    CHECK_EQ(gpu.peek(reg::kRlcPgCntl), 1u << 15);
  }
  // Chips without power gating write nothing.
  for (const Chip chip : {Chip::Topaz, Chip::Tonga, Chip::Fiji, Chip::Polaris10}) {
    drivertest::FakeDriverTime time;
    FakeAmdPolarisGpu gpu;
    AmdPolarisAccess access(gpu, time, chip_info(chip));
    CHECK(set_gfx_power_gating(access, context_of(chip), true, 4) == GatingStatus::Done);
    CHECK(gpu.writes().empty());
  }
}

// ------------------------------------------------------------------------------------------------------------------- 15.3

// The writes of the registers the direct sequences touch, with the SERDES commands (RLC_SERDES_WR_CTRL) and delays in between.
std::vector<uint32_t> sequence_registers(FakeAmdPolarisGpu& gpu) {
  std::vector<uint32_t> out;
  for (const auto& w : gpu.writes()) {
    if (w.index == reg::kRlcCgttMgcgOverride || w.index == reg::kRlcMemSlpCntl || w.index == reg::kCpMemSlpCntl ||
        w.index == reg::kCgtsSmCtrlReg || w.index == reg::kRlcCgcgCglsCtrl || w.index == reg::kRlcSerdesWrCtrl ||
        w.index == reg::kCpIntCntlRing0) {
      out.push_back(w.index);
    }
  }
  return out;
}

void test_clock_gating_direct() {
  drivertest::FakeDriverTime time;
  FakeAmdPolarisGpu gpu;
  AmdPolarisAccess access(gpu, time, chip_info(Chip::Fiji));
  gpu.poke(reg::kRlcCntl, reg::kRlcCntl_RlcEnableF32.mask());
  gpu.poke(reg::kRlcCgttMgcgOverride, 0xFFFFFFFF);
  gpu.poke(reg::kCgtsSmCtrlReg, reg::kCgtsSmCtrlReg_Override.mask() | reg::kCgtsSmCtrlReg_LsOverride.mask() | 0xF);
  const GatingContext c = context_of(Chip::Fiji);
  CHECK(set_gfx_clock_gating(access, c, true) == GatingStatus::Done);
  // MGCG: light sleep, the overrides (GRBM too on a discrete part), SERDES clear of BPM MGCG, CGTS; then CGCG.
  CHECK_EQ(gpu.peek(reg::kRlcMemSlpCntl) & 1u, 1);
  CHECK_EQ(gpu.peek(reg::kCpMemSlpCntl) & 1u, 1);
  CHECK_EQ(gpu.peek(reg::kRlcCgttMgcgOverride), 0xFFFFFFFFu & ~0x3Fu);   // CPF, RLC, MGCG, GRBM, CGCG, CGLS cleared
  CHECK_EQ(gpu.peek(reg::kCgtsSmCtrlReg), 0xF | (2u << 17) | (1u << 20) | (1u << 23) | (0x96u << 24));
  CHECK_EQ(gpu.peek(reg::kRlcCgcgCglsCtrl) & 3u, 3);
  CHECK_EQ(gpu.peek(reg::kCpIntCntlRing0) & idle_busy_interrupt_bits(), idle_busy_interrupt_bits());
  const std::vector<uint32_t> want = {reg::kRlcMemSlpCntl, reg::kCpMemSlpCntl, reg::kRlcCgttMgcgOverride, reg::kRlcSerdesWrCtrl,
                                      reg::kCgtsSmCtrlReg, reg::kRlcCgttMgcgOverride, reg::kRlcSerdesWrCtrl, reg::kRlcSerdesWrCtrl,
                                      reg::kRlcCgttMgcgOverride, reg::kRlcCgcgCglsCtrl, reg::kCpIntCntlRing0};
  CHECK(sequence_registers(gpu) == want);
  CHECK(time.total_delay_us() >= 50);
  CHECK_EQ(gpu.writes_to(reg::kRlcSafeMode).size(), 2);
  // Gating again changes nothing in the RMW registers (write only on change), apart from the SERDES commands and interrupt enables.
  gpu.clear_log();
  CHECK(set_gfx_clock_gating(access, c, true) == GatingStatus::Done);
  CHECK(gpu.writes_to(reg::kRlcMemSlpCntl).empty() && gpu.writes_to(reg::kCgtsSmCtrlReg).empty() &&
        gpu.writes_to(reg::kRlcCgcgCglsCtrl).empty());
  // Ungate: CGCG off first (interrupts off, overrides set, CB_CGTT_SCLK_CTRL read four times), then MGCG off.
  gpu.clear_log();
  CHECK(set_gfx_clock_gating(access, c, false) == GatingStatus::Done);
  CHECK_EQ(gpu.read_count(reg::kCbCgttSclkCtrl), 4);
  CHECK_EQ(gpu.peek(reg::kRlcCgcgCglsCtrl) & 3u, 0);
  CHECK_EQ(gpu.peek(reg::kRlcCgttMgcgOverride) & 0x3Fu, 0x3F);
  CHECK_EQ(gpu.peek(reg::kRlcMemSlpCntl) & 1u, 0);
  CHECK_EQ(gpu.peek(reg::kCpMemSlpCntl) & 1u, 0);
  CHECK_EQ(gpu.peek(reg::kCgtsSmCtrlReg) & (3u << 21), 3u << 21);
  const std::vector<uint32_t> off = {reg::kCpIntCntlRing0,   reg::kRlcCgttMgcgOverride, reg::kRlcSerdesWrCtrl, reg::kRlcSerdesWrCtrl,
                                     reg::kRlcCgcgCglsCtrl, reg::kCpIntCntlRing0,      reg::kRlcCgttMgcgOverride, reg::kRlcMemSlpCntl,
                                     reg::kCpMemSlpCntl,    reg::kCgtsSmCtrlReg,       reg::kRlcSerdesWrCtrl};
  CHECK(sequence_registers(gpu) == off);
  // The SERDES masters stay busy: reported, the sequence completes.
  gpu.cu_busy_stuck = true;
  CHECK(set_gfx_clock_gating(access, c, true) == GatingStatus::SerdesTimeout);
  gpu.cu_busy_stuck = false;

  // An APU leaves the GRBM override alone; Stoney (no CGCG feature) runs the CGCG disable sequence when gating.
  FakeAmdPolarisGpu st(true);
  AmdPolarisAccess sta(st, time, chip_info(Chip::Stoney));
  st.poke(reg::kRlcCgttMgcgOverride, 0x3F);
  st.poke(reg::kRlcCgcgCglsCtrl, 3);
  CHECK(set_gfx_clock_gating(sta, context_of(Chip::Stoney), true) == GatingStatus::Done);
  CHECK_EQ(st.peek(reg::kRlcCgttMgcgOverride), 0x20 | 0x18);   // GRBM kept; CGCG/CGLS overrides set by the disable sequence
  CHECK_EQ(st.peek(reg::kRlcCgcgCglsCtrl) & 3u, 0);
  CHECK_EQ(st.read_count(reg::kCbCgttSclkCtrl), 4);
}

void test_clock_gating_smc() {
  // Tonga: CG (CGCG + CGLS), MG (MGCG only).
  uint32_t words[kMaxCgRequests];
  const GatingFeatures tonga = default_gating_features(Chip::Tonga, 0, Variants{});
  CHECK_EQ(gfx_cg_requests(Chip::Tonga, tonga, true, ArrayView<uint32_t>(words, kMaxCgRequests)), 2);
  CHECK_EQ(words[0], 0x10000133);   // group 1, block 1, supported 0x30, requested 0x3
  CHECK_EQ(words[1], 0x10000211);
  CHECK_EQ(gfx_cg_requests(Chip::Tonga, tonga, false, ArrayView<uint32_t>(words, kMaxCgRequests)), 2);
  CHECK_EQ(words[0], 0x10000130);
  CHECK_EQ(words[1], 0x10000210);
  // Polaris: CG, 3D, MG, RLC LS, CP LS.
  const GatingFeatures p = default_gating_features(Chip::Polaris11, 0, Variants{});
  CHECK_EQ(gfx_cg_requests(Chip::Polaris11, p, true, ArrayView<uint32_t>(words, kMaxCgRequests)), 5);
  CHECK_EQ(words[0], 0x10000133);
  CHECK_EQ(words[1], 0x10000433);
  CHECK_EQ(words[2], 0x10000211);
  CHECK_EQ(words[3], 0x10000822);
  CHECK_EQ(words[4], 0x10001022);
  // System: MC, SDMA, HDP, BIF LS, BIF CG, DRM LS, ROM CG.
  CHECK_EQ(system_cg_requests(Chip::Polaris10, p, true, ArrayView<uint32_t>(words, kMaxCgRequests)), 7);
  const uint32_t sys[] = {0x20000233, 0x20002033, 0x20001033, 0x20000122, 0x20000111, 0x20000822, 0x20000411};
  for (uint32_t i = 0; i < 7; ++i) CHECK_EQ(words[i], sys[i]);
  CHECK_EQ(system_cg_requests(Chip::Tonga, tonga, false, ArrayView<uint32_t>(words, kMaxCgRequests)), 6);   // no BIF CG on Tonga
  CHECK_EQ(words[3], 0x20000120);
  CHECK_EQ(system_cg_requests(Chip::Fiji, tonga, true, ArrayView<uint32_t>(words, kMaxCgRequests)), 0);
  // A small output array is not overrun.
  CHECK_EQ(system_cg_requests(Chip::Polaris10, p, true, ArrayView<uint32_t>(words, 2)), 2);

  // Translation into messages.
  SmcCgMessage m[2];
  CHECK_EQ(translate_cg_request(0x10000133, m), 2);
  CHECK(m[0].message == smu7::PPSMC_MSG_EnableClockGatingFeature && m[0].mask == 0x10000);
  CHECK(m[1].message == smu7::PPSMC_MSG_EnableClockGatingFeature && m[1].mask == 0x20000);
  CHECK_EQ(translate_cg_request(0x10000211, m), 1);
  CHECK_EQ(m[0].mask, 0x1C0000);
  CHECK_EQ(translate_cg_request(0x10000820, m), 1);
  CHECK(m[0].message == smu7::PPSMC_MSG_DisableClockGatingFeature && m[0].mask == 0x800000);
  CHECK_EQ(translate_cg_request(0x20000411, m), 1);
  CHECK_EQ(m[0].mask, 0x2);
  CHECK_EQ(translate_cg_request(0x20000111, m), 1);
  CHECK_EQ(m[0].mask, 0x400);
  CHECK_EQ(translate_cg_request(0x30000111, m), 0);   // unknown group
  CHECK_EQ(translate_cg_request(0x10004011, m), 0);   // unknown block

  // Sent through the mailbox.
  drivertest::FakeDriverTime time;
  FakeAmdPolarisGpu gpu;
  AmdPolarisAccess access(gpu, time, chip_info(Chip::Polaris10));
  GatingContext c = context_of(Chip::Polaris10);
  CHECK(set_gfx_clock_gating(access, c, true) == GatingStatus::Done);
  const auto msgs = gpu.messages();
  CHECK_EQ(msgs.size(), 7);   // CG 2, 3D 2, MG 1, RLC 1, CP 1
  CHECK(msgs[0].first == smu7::PPSMC_MSG_EnableClockGatingFeature && msgs[0].second == 0x10000);
  CHECK(msgs[6].second == 0x1000000);
  CHECK(gpu.writes_to(reg::kRlcSafeMode).empty());
  CHECK(set_system_clock_gating(access, c, false) == GatingStatus::Done);
  const auto sys_msgs = gpu.messages();
  CHECK_EQ(sys_msgs.size(), 7 + 10);   // MC 2, SDMA 2, HDP 2, BIF LS, BIF CG, DRM LS, ROM
  for (size_t i = 7; i < sys_msgs.size(); ++i) CHECK(sys_msgs[i].first == smu7::PPSMC_MSG_DisableClockGatingFeature);
  CHECK(sys_msgs[7].second == 0x4 && sys_msgs[8].second == 0x8 && sys_msgs[16].second == 0x2);
  // Without the power-play feature nothing is sent; a refusal is reported.
  c.cg_through_smu = false;
  CHECK(set_gfx_clock_gating(access, c, true) == GatingStatus::Done);
  CHECK(set_system_clock_gating(access, c, true) == GatingStatus::Done);
  CHECK_EQ(gpu.messages().size(), 17);
  c.cg_through_smu = true;
  gpu.unsupported.insert(smu7::PPSMC_MSG_EnableClockGatingFeature);
  CHECK(set_gfx_clock_gating(access, c, true) == GatingStatus::SmcFailed);
  CHECK_EQ(gpu.messages().size(), 17 + 7);   // every message still sent
}

void test_system_gating_direct() {
  drivertest::FakeDriverTime time;
  FakeAmdPolarisGpu gpu;
  AmdPolarisAccess access(gpu, time, chip_info(Chip::Fiji));
  gpu.poke(reg::kHdpHostPathCntl, reg::kHdpHostPathCntl_ClockGatingDis.mask());
  CHECK(set_system_clock_gating(access, context_of(Chip::Fiji), true) == GatingStatus::Done);
  CHECK_EQ(gpu.peek(reg::kHdpHostPathCntl) & reg::kHdpHostPathCntl_ClockGatingDis.mask(), 0);
  CHECK(gpu.messages().empty());
  // Topaz, VegaM: nothing.
  for (const Chip chip : {Chip::Topaz, Chip::VegaM}) {
    FakeAmdPolarisGpu g;
    AmdPolarisAccess a(g, time, chip_info(chip));
    CHECK(set_system_clock_gating(a, context_of(chip), true) == GatingStatus::Done);
    CHECK(set_gfx_clock_gating(a, context_of(chip), true) == GatingStatus::Done);
    CHECK(g.writes().empty());
  }
}

// ------------------------------------------------------------------------------------------------------------------- 15.6

void test_idle() {
  CHECK(gfx_idle(0, 8));
  CHECK(!gfx_idle(reg::kGrbmStatus_GuiActive.mask(), 8));
  CHECK(!gfx_idle(0, 9));
  CHECK(!gfx_idle(0, 0));
  drivertest::FakeDriverTime time;
  FakeAmdPolarisGpu gpu;
  AmdPolarisAccess access(gpu, time, chip_info(Chip::Tonga));
  gpu.poke(reg::kGrbmStatus2, 8);
  gpu.poke(reg::kGrbmStatus, reg::kGrbmStatus_GuiActive.mask());
  time.at(40, [&] { gpu.poke(reg::kGrbmStatus, 0); });
  CHECK(wait_gfx_idle(access));
  gpu.poke(reg::kGrbmStatus2, 0x9);
  CHECK(!wait_gfx_idle(access));
}

void test_gfx_soft_reset() {
  for (const Chip chip : {Chip::Fiji, Chip::Polaris10, Chip::Stoney}) {
    drivertest::FakeDriverTime time;
    FakeAmdPolarisGpu gpu(chip_info(chip).apu);
    gpu.bank_srbm(reg::kCpHqdActive);
    gpu.bank_srbm(reg::kCpHqdDequeueRequest);
    AmdPolarisAccess access(gpu, time, chip_info(chip));
    AmdPolarisCp cp(access, nullptr);
    CHECK(cp.assign() == CpStatus::Done);
    // Queue 2 never goes inactive.
    const CpQueueId stuck = cp.queues().compute[2];
    const uint32_t stuck_srbm = AmdPolarisAccess::srbm_value(stuck.me, stuck.pipe, stuck.queue, 0);
    gpu.poke_srbm(reg::kCpHqdActive, stuck_srbm, 1);
    gpu.poke(reg::kGmconDebug, 0x100);
    gpu.poke(reg::kGrbmSoftReset, 1u << 24);
    GfxConfig gfx;
    gfx.shader_engines = 1;
    gfx.sh_per_se = 1;
    const GfxResetReport report = gfx_soft_reset(access, cp, gfx, context_of(chip));
    CHECK_EQ(report.queues_not_drained, 1);
    CHECK(!report.clean());
    CHECK(report.stop == CpStatus::Done);
    // The active queue got dequeue request 2 under its own selection, then 0; the idle ones only the 0.
    for (uint32_t i = 0; i < cp.compute_count(); ++i) {
      const CpQueueId& id = cp.queues().compute[i];
      const uint32_t srbm = AmdPolarisAccess::srbm_value(id.me, id.pipe, id.queue, 0);
      const auto w = gpu.writes_to_srbm(reg::kCpHqdDequeueRequest, srbm);
      if (srbm == stuck_srbm) CHECK(w == std::vector<uint32_t>({kDequeueResetWaves, 0}));
      else CHECK(w == std::vector<uint32_t>({0}));
    }
    // The pulses: GRBM_SOFT_RESET bits on then off (other bits kept); SRBM_SOFT_RESET GRBM | SEM; GMCON_DEBUG stall around them.
    CHECK(gpu.writes_to(reg::kGrbmSoftReset) == std::vector<uint32_t>({(1u << 24) | kGfxGrbmResetBits, 1u << 24}));
    CHECK(gpu.writes_to(reg::kSrbmSoftReset) == std::vector<uint32_t>({kGfxSrbmResetBits, 0}));
    CHECK(gpu.writes_to(reg::kGmconDebug) == std::vector<uint32_t>({0x103, 0x100}));
    CHECK_EQ(kGfxGrbmResetBits, 0xF0005);
    CHECK_EQ(kGfxSrbmResetBits, (1u << 8) | (1u << 15));
    // Order: GMCON stall before the GRBM pulse, the GRBM pulse before the SRBM pulse, the CP halted before any of them.
    const auto all = gpu.writes();
    size_t halt = all.size(), stall = all.size(), grbm = all.size(), srbm = all.size(), release = all.size();
    for (size_t i = 0; i < all.size(); ++i) {
      if (all[i].index == reg::kCpMecCntl && halt == all.size()) halt = i;
      if (all[i].index == reg::kGmconDebug && stall == all.size()) stall = i;
      if (all[i].index == reg::kGrbmSoftReset && grbm == all.size()) grbm = i;
      if (all[i].index == reg::kSrbmSoftReset && srbm == all.size()) srbm = i;
      if (all[i].index == reg::kGmconDebug) release = i;
    }
    CHECK(halt < stall && stall < grbm && grbm < srbm && srbm < release);
    // The shutdown of a reset skips the idle waits: a busy block does not delay it.
    gpu.poke(reg::kGrbmStatus, reg::kGrbmStatus_GuiActive.mask());
    gpu.poke_srbm(reg::kCpHqdActive, stuck_srbm, 0);
    const uint64_t before = time.total_delay_us();
    const GfxResetReport again = gfx_soft_reset(access, cp, gfx, context_of(chip));
    CHECK(again.stop == CpStatus::Done);
    CHECK_EQ(again.queues_not_drained, 0);
    CHECK(time.total_delay_us() - before < kUsecTimeout);
  }
}

void test_mc_soft_reset() {
  CHECK_EQ(mc_soft_reset_bits(0, false), 0);
  CHECK_EQ(mc_soft_reset_bits(reg::kSrbmStatus_VmcBusy.mask(), false), reg::kSrbmSoftReset_SoftResetVmc.mask());
  CHECK_EQ(mc_soft_reset_bits(reg::kSrbmStatus_MccBusy.mask(), false), reg::kSrbmSoftReset_SoftResetMc.mask());
  CHECK_EQ(mc_soft_reset_bits(reg::kSrbmStatus_MccBusy.mask(), true), 0);   // MC only on discrete parts
  CHECK_EQ(mc_soft_reset_bits(reg::kSrbmStatus_McbNonDisplayBusy.mask() | reg::kSrbmStatus_VmcBusy.mask(), false),
           reg::kSrbmSoftReset_SoftResetMc.mask() | reg::kSrbmSoftReset_SoftResetVmc.mask());
  drivertest::FakeDriverTime time;
  FakeAmdPolarisGpu gpu;
  AmdPolarisAccess access(gpu, time, chip_info(Chip::Polaris10));
  McAddressMap map;
  map.vram_start = 0xF400000000ull;
  map.vram_end = 0xF4FFFFFFFFull;
  CHECK(mc_soft_reset(access, map) == McResetResult::NotBusy);
  CHECK(gpu.writes().empty());
  // Busy at the start; idle once the reset has been pulsed.
  gpu.poke(reg::kSrbmStatus, reg::kSrbmStatus_VmcBusy.mask());
  time.at(10, [&] { gpu.poke(reg::kSrbmStatus, 0); });
  CHECK(mc_soft_reset(access, map) == McResetResult::Reset);
  CHECK(gpu.writes_to(reg::kSrbmSoftReset) == std::vector<uint32_t>({reg::kSrbmSoftReset_SoftResetVmc.mask(), 0}));
  CHECK_EQ(gpu.peek(reg::kMcVmSystemApertureLowAddr), map.vram_start >> 12);
  // Still busy: the address map cannot be programmed.
  gpu.poke(reg::kSrbmStatus, reg::kSrbmStatus_MccBusy.mask());
  CHECK(mc_soft_reset(access, map) == McResetResult::ProgramFailed);
}

// ------------------------------------------------------------------------------------------------------------------- 15.5

void test_aspm() {
  CHECK(l1_substates_in_use(0x3, 0));
  CHECK(!l1_substates_in_use(0x1, 0));    // override enable without an override
  CHECK(!l1_substates_in_use(0x1E, 0));   // overrides without the enable
  CHECK(l1_substates_in_use(0, 0x4));
  CHECK(!l1_substates_in_use(0, 0x10));
  for (const Chip chip : {Chip::Topaz, Chip::Tonga, Chip::Fiji, Chip::Carrizo, Chip::Stoney}) CHECK(!aspm_supported(chip));
  {
    drivertest::FakeDriverTime time;
    FakeAmdPolarisGpu gpu;
    AmdPolarisAccess access(gpu, time, chip_info(Chip::Fiji));
    CHECK(!program_aspm(access, AspmInputs{}));
    CHECK(gpu.writes().empty());
  }
  // Polaris 10 with clock power management and no sub-states.
  {
    drivertest::FakeDriverTime time;
    FakeAmdPolarisGpu gpu;
    AmdPolarisAccess access(gpu, time, chip_info(Chip::Polaris10));
    const auto pcie = [&](uint32_t a) { return gpu.space(reg::kPcieIndex, a); };
    gpu.set_space(reg::kPcieIndex, reg::kPcieLcCntl, (0xFu << 8) | (0xFu << 12) | 1u);
    gpu.set_space(reg::kPcieIndex, reg::kPcieLcTrainingCntl, 1u << 13);
    gpu.set_smc(reg::kCgClkpinCntl2, 0x100);
    AspmInputs in;
    in.link_capabilities = kLinkCapClockPowerManagement;
    CHECK(program_aspm(access, in));
    CHECK_EQ(pcie(reg::kPcieLcCntl), 1u | (7u << 8) | (9u << 12) | (1u << 28));
    CHECK_EQ(pcie(reg::kPcieLcNFtsCntl), 0x24 | 0x100);
    CHECK_EQ(pcie(reg::kPcieLcCntl3), 1u << 30);
    CHECK_EQ(pcie(reg::kPciePCntl), 1u << 6);
    CHECK_EQ(pcie(reg::kPcieLcCntl6), 1u << 21);
    CHECK_EQ(pcie(reg::kPcieLcLinkWidthCntl), 3u << 21);
    CHECK_EQ(gpu.smc(reg::kThmClkCntl), 0x101);
    CHECK_EQ(gpu.smc(reg::kMiscClkCtrl), 0x200101);
    CHECK_EQ(gpu.smc(reg::kCgClkpinCntl), 0x101);   // CG_CLKPIN_CNTL_2 | ENABLE_XCLK written to CG_CLKPIN_CNTL (15.5)
    CHECK_EQ(gpu.smc(reg::kCgClkpinCntl2), 0x100);
    CHECK_EQ(gpu.smc(reg::kMpllBypassclkSel), 4u << 8);
    CHECK_EQ(pcie(reg::kCpmControl), (1u << 22) | (1u << 24));
    CHECK_EQ(pcie(reg::kPcieConfigCntl), 0xE);
    CHECK_EQ(gpu.peek(reg::kBifClkCtrl), 1);
    CHECK_EQ(pcie(reg::kPcieLcCntl7), 1u << 10);
    CHECK_EQ(pcie(reg::kPcieHwDebug), 2);
    CHECK_EQ(pcie(reg::kPcieLcCntl2), (1u << 17) | (1u << 18));
    CHECK_EQ(pcie(reg::kPcieLcTrainingCntl), 1u << 13);   // Polaris 10: the training bit stays
    // Again: the same end state (phase 1 clears the timers that phase 2 sets again), and the SMC registers are not rewritten.
    gpu.clear_log();
    CHECK(program_aspm(access, in));
    CHECK_EQ(pcie(reg::kPcieLcCntl), 1u | (7u << 8) | (9u << 12) | (1u << 28));
    CHECK_EQ(pcie(reg::kCpmControl), (1u << 22) | (1u << 24));
    CHECK_EQ(gpu.writes_to(reg::kBifClkCtrl).size(), 0);
  }
  // Polaris 12 (not P23) with L1 sub-states, reversed lanes and all-ones N_FTS, no clock power management.
  {
    drivertest::FakeDriverTime time;
    FakeAmdPolarisGpu gpu;
    AmdPolarisAccess access(gpu, time, chip_info(Chip::Polaris12));
    const auto pcie = [&](uint32_t a) { return gpu.space(reg::kPcieIndex, a); };
    gpu.set_space(reg::kPcieIndex, reg::kPcieLcNFtsCntl, 0xFFu << 24);
    gpu.set_space(reg::kPcieIndex, reg::kPcieLcStatus1, 3);
    gpu.set_space(reg::kPcieIndex, reg::kPcieLcTrainingCntl, (1u << 13) | 1u);
    AspmInputs in;
    in.l1_pm_substates_control = 0x2;
    CHECK(program_aspm(access, in));
    CHECK_EQ(pcie(reg::kPcieLcCntl), (9u << 12) | (1u << 28));   // L0s off on reversed lanes
    CHECK_EQ(pcie(reg::kPcieLcTrainingCntl), 1);
    CHECK_EQ(pcie(reg::kPcieLcCntl2), 0);   // only with clock power management
    CHECK_EQ(gpu.smc(reg::kThmClkCntl), 0);
    // A P23 kicker keeps the bit, a P22 part clears it whatever the chip.
    gpu.set_space(reg::kPcieIndex, reg::kPcieLcTrainingCntl, 1u << 13);
    in.variants.p23 = true;
    CHECK(program_aspm(access, in));
    CHECK_EQ(pcie(reg::kPcieLcTrainingCntl), 1u << 13);
    FakeAmdPolarisGpu g11;
    AmdPolarisAccess a11(g11, time, chip_info(Chip::Polaris11));
    g11.set_space(reg::kPcieIndex, reg::kPcieLcTrainingCntl, 1u << 13);
    AspmInputs p22;
    p22.variants.p22 = true;
    p22.link_capabilities = kLinkCapClockPowerManagement;
    g11.set_space(reg::kPcieIndex, reg::kPcieLcL1PmSubstate, 0x9);   // sub-states through the override
    CHECK(program_aspm(a11, p22));
    CHECK_EQ(g11.space(reg::kPcieIndex, reg::kPcieLcTrainingCntl), 0);
    CHECK_EQ(g11.space(reg::kPcieIndex, reg::kPcieLcCntl2), 1u << 18);   // no power-down in L1 with sub-states
  }
}

// Gating and the SMC from two threads: the mailbox and the pair locks keep the messages whole.
void test_threads() {
  drivertest::FakeDriverTime time;
  FakeAmdPolarisGpu gpu;
  AmdPolarisAccess access(gpu, time, chip_info(Chip::Polaris10));
  const GatingContext c = context_of(Chip::Polaris10);
  std::atomic<int> failures{0};
  std::thread a([&] {
    for (int i = 0; i < 50; ++i) if (set_gfx_clock_gating(access, c, (i & 1) == 0) != GatingStatus::Done) ++failures;
  });
  std::thread b([&] {
    for (int i = 0; i < 50; ++i) if (set_system_clock_gating(access, c, (i & 1) == 0) != GatingStatus::Done) ++failures;
  });
  a.join();
  b.join();
  CHECK_EQ(failures.load(), 0);
  CHECK_EQ(gpu.messages().size(), 50u * 7 + 50u * 10);
}

}  // namespace

int main() {
  test_mc_firmware_tonga();
  test_mc_firmware_polaris();
  test_mc_firmware_skips();
  test_features();
  test_power_gating_apu();
  test_power_gating_polaris();
  test_clock_gating_direct();
  test_clock_gating_smc();
  test_system_gating_direct();
  test_idle();
  test_gfx_soft_reset();
  test_mc_soft_reset();
  test_aspm();
  test_threads();
  if (g_failed) {
    printf("AmdPolarisPowerTest: %d failed\n", g_failed.load());
    return 1;
  }
  printf("AmdPolarisPowerTest: all passed\n");
  return 0;
}
