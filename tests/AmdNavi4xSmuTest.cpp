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

// Host test of the Navi 4x SMU (docs/Hardware/AMD/Navi4x.md 7.2 step 5, 15.4 mode 1, 15.5, 15.7; FirmwarePspSmu.md 6.6, 6.8, 7.3, 14.2,
// 15.9, 15.10): the VRAM buffers of the SMU device with their CPU copies (flush, invalidate, narrow reads, slots, refusals), the combined
// power-play table (every fact, truncation, bit flips), the whole bring-up against an SMU model that reads and writes video memory (message
// order, the PPTable_t sent back, SCPM, the DPM tables, the THM thresholds), metrics (1 ms cache, four threads), every failing message,
// allocation failure at every point, stop, suspend / resume and the mode-1 reset through the debug mailbox.
#include <stdio.h>
#include <string.h>
#include <memory>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAmdNavi4xCp.hpp"
#include "FakeAmdNavi4xSmu.hpp"
#include "FakeAmdNavi4xVram.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xSmu.hpp"

using namespace hardware::amd_navi4x;
namespace amd_fw = hardware::amd_fw;
using amd_fw::SmuStatus;
using amd_fw::swsmu::Message;
using drivertest::DmaArena;
using drivertest::FakeNavi4xGpu;
using drivertest::FakeNavi4xPowerplay;
using drivertest::FakeNavi4xSmu;
using drivertest::FakeNavi4xVram;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

constexpr uint32_t kFbBaseField = 0x8000;
constexpr uint32_t kVramMib = 16384;
constexpr uint64_t kApertureBytes = 4ull << 20;
constexpr uint32_t kThmBase = 0x18800;
constexpr IpVersion kMp1{14, 0, 2}, kThm{14, 0, 2};
constexpr amd_fw::IpVersion kFwMp1{14, 0, 2};

uint32_t pptable_offset(const char* path) { return drivertest::navi4x_pptable_offset(path); }
std::vector<uint8_t> combo_bytes(const FakeNavi4xPowerplay& pp) { return drivertest::navi4x_combo_bytes(pp); }
uint32_t clock_id(amd_fw::swsmu::Clock clock) { return drivertest::navi4x_smu_clock_id(clock); }

struct Rig {
  FakeNavi4xGpu gpu;
  FakeNavi4xVram vram{kApertureBytes};
  DmaArena arena{64ull << 20};
  HdpRemap hdp;
  AmdNavi4xMemory memory;
  FwSegments segments;
  AmdNavi4xFwDevice base;
  AmdNavi4xSmuDevice device;
  amd_fw::SmuTraits traits;
  amd_fw::ResolvedMailbox mailbox, debug;
  std::unique_ptr<FakeNavi4xSmu> smu_model;
  AmdNavi4xSmu smu;

  static FwSegments make_segments(const SegmentBases& bases) {
    FwSegments s = fw_segments(bases);
    s.base[static_cast<uint32_t>(amd_fw::Ip::Thm)][0] = kThmBase;
    s.count[static_cast<uint32_t>(amd_fw::Ip::Thm)] = 1;
    return s;
  }

  Rig()
      : hdp(hdp_remap(gpu.mmio, 4096, false)),
        memory(gpu.mmio, vram, arena, hdp, false),
        segments(make_segments(gpu.mmio.bases())),
        base(gpu.mmio, arena, memory.gart(), hdp, segments, uint64_t{kVramMib} << 20),
        device(base, memory.vram(), vram, memory.plan(), arena),
        smu(device, arena, gpu.time) {
    gpu.regs.poke(gpu.at(reg::kMmmcVmFbLocationBase), kFbBaseField);
    gpu.regs.poke(gpu.at(reg::kRccDev0Epf0RccConfigMemsize), kVramMib);
    CHECK(memory.init(IpVersion{12, 0, 1}, 0xC0, 0x10000) == MemoryStatus::kOk);
    CHECK(amd_fw::smu_traits(amd_fw::Chip::Other, kFwMp1, false, &traits));
    CHECK(amd_fw::resolve_mailbox(base, traits.mailbox, &mailbox) && amd_fw::resolve_mailbox(base, traits.debug, &debug));
    smu_model = std::make_unique<FakeNavi4xSmu>(gpu, vram, [this] { return memory.plan().mc.vram_start; }, mailbox, debug,
                                                   amd_fw::mp1_smn(traits.firmware_flags));
    drivertest::navi4x_smu_defaults(model());
  }
  FakeNavi4xSmu& model() { return *smu_model; }

  void set_metric(const char* path, uint32_t value) { CHECK(drivertest::navi4x_set_metric(model(), path, value)); }
  uint64_t thm(uint32_t index) const { return (uint64_t{kThmBase} + index) * 4; }
};

// --- the SMU device's VRAM buffers

void test_device_buffers() {
  Rig rig;
  amd_fw::GpuBuffer a;
  CHECK(rig.device.allocate(0x1800, 0x1000, amd_fw::Placement::Vram, &a));
  CHECK(a.valid() && a.in_vram && a.cpu.size() == 0x1800 && (a.cookie >> 63) == 1);
  const uint64_t offset = a.gpu_address - rig.memory.plan().mc.vram_start;
  CHECK(a.vram_physical == rig.memory.plan().physical(offset));
  CHECK(offset % 0x1000 == 0 && offset + 0x2000 <= kApertureBytes);
  // Zeroed in video memory (the aperture starts as 0xA5) and in the copy, over the whole rounded page.
  bool zero = true;
  for (uint64_t at = 0; at < 0x2000; at += 4) zero &= rig.vram.read(offset + at, 4) == 0;
  CHECK(zero);
  // The CPU writes the copy; the flush writes it through the BAR.
  a.cpu[0] = 0x11;
  a.cpu[0x17FF] = 0x22;
  rig.device.hdp_flush();
  CHECK(rig.vram.read(offset, 4) == 0x11 && ((rig.vram.read(offset + 0x17FC, 4) >> 24) & 0xFF) == 0x22);
  // The device writes video memory; invalidate reads it back into the copy.
  rig.vram.write(offset + 0x100, 4, 0xCAFEF00D);
  CHECK(a.cpu[0x100] == 0);
  rig.device.hdp_invalidate();
  CHECK(a.cpu[0x100] == 0x0D && a.cpu[0x103] == 0xCA);
  // A narrow read: only the asked bytes, straight from the BAR (partial last dword included), into the copy too.
  rig.vram.write(offset + 0x200, 4, 0x04030201);
  rig.vram.write(offset + 0x204, 4, 0x08070605);
  uint8_t out[6] = {};
  CHECK(rig.device.read_vram(a, 0x200, ByteView(out, 6)));
  CHECK(out[0] == 1 && out[3] == 4 && out[4] == 5 && out[5] == 6 && a.cpu[0x205] == 6);
  CHECK(!rig.device.read_vram(a, 0x1FFC, ByteView(out, 6)));   // past the buffer
  CHECK(!rig.device.read_vram(a, 0x201, ByteView(out, 2)));    // unaligned
  // GTT goes to the base device (system memory through the GART).
  amd_fw::GpuBuffer g;
  CHECK(rig.device.allocate(0x1000, 0x1000, amd_fw::Placement::Gtt, &g) && !g.in_vram && (g.cookie >> 63) == 0);
  CHECK(!rig.device.read_vram(g, 0, ByteView(out, 4)));
  CHECK(rig.base.live_buffers() == 1);
  rig.device.release(g);
  CHECK(rig.base.live_buffers() == 0 && !g.valid());
  // Slots, sizes and alignments.
  amd_fw::GpuBuffer more[AmdNavi4xSmuDevice::kMaxVramBuffers];
  for (uint32_t i = 1; i < AmdNavi4xSmuDevice::kMaxVramBuffers; ++i) CHECK(rig.device.allocate(0x1000, 0x1000, amd_fw::Placement::VramOrGtt, &more[i]));
  amd_fw::GpuBuffer refused;
  CHECK(!rig.device.allocate(0x1000, 0x1000, amd_fw::Placement::Vram, &refused) && !refused.valid());   // no slot left
  CHECK(rig.device.live_vram_buffers() == AmdNavi4xSmuDevice::kMaxVramBuffers);
  for (uint32_t i = 1; i < AmdNavi4xSmuDevice::kMaxVramBuffers; ++i) rig.device.release(more[i]);
  CHECK(!rig.device.allocate(0, 0x1000, amd_fw::Placement::Vram, &refused));
  CHECK(!rig.device.allocate(0x1000, 0x3000, amd_fw::Placement::Vram, &refused));
  CHECK(!rig.device.allocate(kApertureBytes + 0x1000, 0x1000, amd_fw::Placement::Vram, &refused));
  CHECK(!rig.device.allocate(kApertureBytes - 0x1000, 0x1000, amd_fw::Placement::Vram, &refused));   // no such room below the GART table
  // The CPU copy cannot be had: nothing kept.
  rig.arena.fail_after(0);
  CHECK(!rig.device.allocate(0x1000, 0x1000, amd_fw::Placement::Vram, &refused));
  rig.arena.clear_failures();
  rig.device.release(a);
  CHECK(rig.device.live_vram_buffers() == 0 && !a.valid());
  // The same range is handed out again once released.
  amd_fw::GpuBuffer again;
  CHECK(rig.device.allocate(0x1800, 0x1000, amd_fw::Placement::Vram, &again) && again.gpu_address - rig.memory.plan().mc.vram_start == offset);
  rig.device.release(again);
  // Device-only ranges (the tool table).
  uint64_t tool = 0, address = 0;
  CHECK(rig.device.allocate_device_only(0x19000, 0x1000, &tool, &address) && address == rig.memory.plan().mc_address(tool));
  CHECK(!rig.device.allocate_device_only(0, 0x1000, &tool, &address));
  CHECK(!rig.device.allocate_device_only(0x1000, 0x800, &tool, &address));
  rig.device.release_device_only(tool);
}

// --- 15.7 the combined power-play table

void test_powerplay() {
  std::vector<uint8_t> pptable(smu14::kPptableBytes);
  ByteView out(pptable.data(), pptable.size());
  FakeNavi4xPowerplay pp;
  std::vector<uint8_t> combo = combo_bytes(pp);
  PowerplayFacts f;
  CHECK(parse_powerplay(ConstByteView(combo.data(), combo.size()), &f, out) == PowerplayError::kNone);
  CHECK(f.structure_size == 5812 && f.table_revision == 23 && f.platform_caps == 0x1C && f.shutdown_c == 118);
  CHECK(f.acdc_by_gpio && f.baco && f.bamaco && f.overdrive && f.fan_control);
  CHECK(memcmp(pptable.data(), combo.data() + 0x540, smu14::kPptableBytes) == 0);
  // MACO only counts with BACO; no caps at all.
  pp.platform_caps = 0x10;
  combo = combo_bytes(pp);
  CHECK(parse_powerplay(ConstByteView(combo.data(), combo.size()), &f, out) == PowerplayError::kNone && !f.baco && !f.bamaco && !f.acdc_by_gpio);
  pp.platform_caps = 0x8;
  combo = combo_bytes(pp);
  CHECK(parse_powerplay(ConstByteView(combo.data(), combo.size()), &f, out) == PowerplayError::kNone && f.baco && !f.bamaco);
  // Overdrive off when either basic limit's FeatureCtrlMask is 0; no fan control without the bit.
  pp.od_min_mask = 0;
  combo = combo_bytes(pp);
  CHECK(parse_powerplay(ConstByteView(combo.data(), combo.size()), &f, out) == PowerplayError::kNone && !f.overdrive);
  pp.od_min_mask = 1;
  pp.od_max_mask = 0;
  combo = combo_bytes(pp);
  CHECK(parse_powerplay(ConstByteView(combo.data(), combo.size()), &f, out) == PowerplayError::kNone && !f.overdrive);
  pp.od_max_mask = 1;
  pp.features_to_run0 = ~(1u << 29);
  combo = combo_bytes(pp);
  CHECK(parse_powerplay(ConstByteView(combo.data(), combo.size()), &f, out) == PowerplayError::kNone && f.overdrive && !f.fan_control);

  // Truncation: every length below the table, a header size below the table or past the buffer, a PPTable_t buffer of the wrong size.
  combo = combo_bytes(FakeNavi4xPowerplay());
  std::vector<uint8_t> before = pptable;
  for (uint32_t n = 0; n < smu14::kPowerplayTableBytes; n += 97) {
    PowerplayFacts g;
    g.shutdown_c = 7;
    CHECK(parse_powerplay(ConstByteView(combo.data(), n), &g, out) == PowerplayError::kTruncated && g.shutdown_c == 7);
  }
  CHECK(parse_powerplay(ConstByteView(combo.data(), smu14::kPowerplayTableBytes), &f, out) == PowerplayError::kNone);
  FakeNavi4xPowerplay small;
  small.structure_size = 5811;
  std::vector<uint8_t> bad = combo_bytes(small);
  CHECK(parse_powerplay(ConstByteView(bad.data(), bad.size()), &f, out) == PowerplayError::kTruncated);
  small.structure_size = 6000;
  bad = combo_bytes(small);
  CHECK(parse_powerplay(ConstByteView(bad.data(), 5900), &f, out) == PowerplayError::kTruncated);
  CHECK(parse_powerplay(ConstByteView(bad.data(), bad.size()), &f, out) == PowerplayError::kNone);
  std::vector<uint8_t> short_pp(smu14::kPptableBytes - 1);
  CHECK(parse_powerplay(ConstByteView(combo.data(), combo.size()), &f, ByteView(short_pp.data(), short_pp.size())) == PowerplayError::kTruncated);
  // Bit flips anywhere in the header and in the fields read: a result, never a read outside the table.
  for (uint32_t byte = 0; byte < 0x60; ++byte) {
    for (uint32_t bit = 0; bit < 8; ++bit) {
      std::vector<uint8_t> flipped = combo;
      flipped[byte] ^= static_cast<uint8_t>(1u << bit);
      const PowerplayError e = parse_powerplay(ConstByteView(flipped.data(), flipped.size()), &f, out);
      CHECK(e == PowerplayError::kNone || e == PowerplayError::kTruncated);
      if (byte < 2 && e == PowerplayError::kNone) CHECK(f.structure_size >= 5812);
    }
  }
  const uint32_t fields[3] = {pptable_offset("SkuTable.OverDriveLimitsBasicMin.FeatureCtrlMask"),
                              pptable_offset("SkuTable.OverDriveLimitsBasicMax.FeatureCtrlMask"), pptable_offset("PFE_Settings.FeaturesToRun[0]")};
  for (uint32_t field : fields) {
    for (uint32_t bit = 0; bit < 32; ++bit) {
      std::vector<uint8_t> flipped = combo;
      flipped[0x540 + field + bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
      CHECK(parse_powerplay(ConstByteView(flipped.data(), flipped.size()), &f, out) == PowerplayError::kNone);
    }
  }
  CHECK(strcmp(powerplay_error_name(PowerplayError::kTruncated), "truncated power-play table") == 0);
}

// --- the bring-up

std::vector<Message> filtered(const std::vector<Message>& in) {
  std::vector<Message> out;
  for (Message m : in)
    if (m != Message::GetDpmFreqByIndex) out.push_back(m);
  return out;
}

void test_start() {
  Rig rig;
  SmuStartReport report;
  CHECK(rig.smu.start(kMp1, kThm, SmuConfig(), &report) == SmuStep::kNone);
  if (report.step != SmuStep::kNone)
    printf("  start: %s, %s, step %s\n", smu_step_name(report.step), amd_fw::smu_status_name(report.smu),
           amd_fw::swsmu_start_step_name(report.start.failed_step));
  CHECK(report.step == SmuStep::kNone && report.smu == SmuStatus::Ok && rig.smu.running());
  CHECK(rig.model().errors.empty());
  for (const std::string& e : rig.model().errors) printf("  model: %s\n", e.c_str());
  // The order: the driver table, the combined table read, then FirmwarePspSmu 7.3 steps 3-12 (14.0.2 has no NumOfDisplays, RunBtc or
  // DALNotPresent; the AC/DC check reads the features again).
  const std::vector<Message> expected = {
      Message::SetDriverDramAddrHigh, Message::SetDriverDramAddrLow, Message::TransferTableSmu2Dram, Message::GetDriverIfVersion,
      Message::GetSmuVersion, Message::SetDriverDramAddrHigh, Message::SetDriverDramAddrLow, Message::SetToolsDramAddrHigh,
      Message::SetToolsDramAddrLow, Message::TransferTableDram2Smu, Message::SetAllowedFeaturesMaskHigh, Message::SetAllowedFeaturesMaskLow,
      Message::EnableAllSmuFeatures, Message::GetEnabledSmuFeaturesHigh, Message::GetEnabledSmuFeaturesLow};
  const std::vector<Message> seen = filtered(rig.model().messages);
  CHECK(seen.size() >= expected.size() && std::vector<Message>(seen.begin(), seen.begin() + expected.size()) == expected);
  // The buffers: driver table in VRAM inside the BAR, the tool table elsewhere in VRAM.
  const uint64_t vram_start = rig.memory.plan().mc.vram_start;
  CHECK(rig.model().driver_table >= vram_start && rig.model().driver_table % 4096 == 0);
  CHECK(rig.model().tool_table >= vram_start && rig.model().tool_table != rig.model().driver_table);
  CHECK(rig.device.live_vram_buffers() == 1);
  // The PPTable_t sent back is the embedded one, unchanged.
  const std::vector<uint8_t> combo = rig.model().combo;
  CHECK(rig.model().uploaded.size() == 4468 && memcmp(rig.model().uploaded.data(), combo.data() + 0x540, 4468) == 0);
  CHECK(rig.model().allowed == ~uint64_t{0} && rig.model().enabled == rig.model().supported_features);
  // Facts, versions.
  CHECK(rig.smu.powerplay().shutdown_c == 118 && rig.smu.powerplay().bamaco && rig.smu.powerplay().fan_control);
  CHECK(rig.smu.start_report().if_version == 0x2E && rig.smu.start_report().smu_version == 0x00685000);
  CHECK(rig.smu.start_report().enabled_features == rig.model().supported_features);
  // DPM tables: every level of each clock with DPM on; fine-grained GFXCLK.
  const DpmClockTable* gfx = rig.smu.dpm_table(amd_fw::swsmu::Clock::Gfxclk);
  CHECK(gfx && gfx->count == 3 && gfx->fine_grained && gfx->mhz[0] == 500 && gfx->mhz[2] == 2970);
  const DpmClockTable* uclk = rig.smu.dpm_table(amd_fw::swsmu::Clock::Uclk);
  CHECK(uclk && uclk->count == 3 && !uclk->fine_grained && uclk->mhz[1] == 456);
  const DpmClockTable* soc = rig.smu.dpm_table(amd_fw::swsmu::Clock::Socclk);
  CHECK(soc && soc->count == 2 && soc->mhz[1] == 1200);
  // THM 14.0.2: high = the shutdown temperature, low = 0, the clear bits; AC/DC by GPIO with the AC/DC feature on: AllowIHHostInterrupt.
  const uint64_t ctrl = rig.gpu.regs.peek(rig.thm(amd_fw::thm::kThm14_0_2.thm_thermal_int_ctrl));
  CHECK((ctrl & 0xFF) == 118 && ((ctrl >> 8) & 0xFF) == 0);
  CHECK(rig.gpu.regs.peek(rig.thm(amd_fw::thm::kThm14_0_2.thm_thermal_int_ena)) == 0x38);
  CHECK(rig.smu.start_report().thermal_interrupts && rig.smu.start_report().shutdown_c == 118);
  CHECK(rig.model().count(Message::AllowIHHostInterrupt) == 1 && rig.smu.start_report().ih_host_interrupt_allowed);
  CHECK(rig.smu.start(kMp1, kThm, SmuConfig(), &report) == SmuStep::kNotReady);

  // Metrics: the edge temperature, re-read only after 1 ms unless forced.
  CHECK(rig.smu.temperature_millicelsius() == 45000);
  const int reads = rig.model().count(Message::TransferTableSmu2Dram);
  rig.set_metric("SmuMetrics.AvgTemperature[0]", 50);
  CHECK(rig.smu.temperature_millicelsius() == 45000 && rig.model().count(Message::TransferTableSmu2Dram) == reads);
  rig.gpu.time.advance(1000);
  CHECK(rig.smu.temperature_millicelsius() == 50000 && rig.model().count(Message::TransferTableSmu2Dram) == reads + 1);
  rig.set_metric("SmuMetrics.AvgTemperature[0]", 51);
  uint32_t value = 0;
  CHECK(rig.smu.sensor(amd_fw::MetricsSensor::EdgeTemperature, &value, true) == SmuStatus::Ok && value == 51000);
  // A failing transfer: no reading.
  rig.gpu.time.advance(1000);
  rig.model().failing.insert(Message::TransferTableSmu2Dram);
  CHECK(rig.smu.temperature_millicelsius() == -1);
  rig.model().failing.clear();

  // Stop: the thermal interrupts masked, PrepareMp1ForUnload, every buffer given back.
  rig.smu.stop();
  CHECK(!rig.smu.running() && rig.model().count(Message::PrepareMp1ForUnload) == 1);
  CHECK(rig.device.live_vram_buffers() == 0 && rig.base.live_buffers() == 0);
  CHECK(rig.smu.temperature_millicelsius() == -1);
  CHECK(rig.smu.sensor(amd_fw::MetricsSensor::EdgeTemperature, &value) == SmuStatus::InvalidArgument);
}

void test_start_variants() {
  {   // SCPM: the PSP delivered the table: no upload, no allowed mask, no EnableAllSmuFeatures.
    Rig rig;
    SmuConfig c;
    c.scpm = true;
    rig.model().enabled = 0x1234;
    CHECK(rig.smu.start(kMp1, kThm, c) == SmuStep::kNone);
    CHECK(rig.model().count(Message::TransferTableDram2Smu) == 0 && rig.model().count(Message::SetAllowedFeaturesMaskHigh) == 0 &&
          rig.model().count(Message::EnableAllSmuFeatures) == 0);
    CHECK(rig.smu.start_report().enabled_features == 0x1234);
    // DPM features off: no tables (the boot values would come from the video BIOS).
    CHECK(rig.smu.dpm_table(amd_fw::swsmu::Clock::Gfxclk) == nullptr);
  }
  {   // A THM version without the thresholds: none written; no AC/DC GPIO: no AllowIHHostInterrupt; 14.0.3 uses the same back end.
    Rig rig;
    FakeNavi4xPowerplay pp;
    pp.platform_caps = 0;
    rig.model().combo = combo_bytes(pp);
    CHECK(rig.smu.start(IpVersion{14, 0, 3}, IpVersion{13, 0, 9}, SmuConfig()) == SmuStep::kNone);
    CHECK(!rig.smu.start_report().thermal_interrupts && rig.gpu.regs.writes_to(rig.thm(amd_fw::thm::kThm14_0_2.thm_thermal_int_ctrl)).empty());
    CHECK(rig.model().count(Message::AllowIHHostInterrupt) == 0);
  }
  {   // MP1 versions this unit does not drive.
    Rig rig;
    SmuStartReport report;
    CHECK(rig.smu.start(IpVersion{13, 0, 0}, kThm, SmuConfig(), &report) == SmuStep::kConfig && rig.model().messages.empty());
    CHECK(rig.smu.start(IpVersion{14, 0, 5}, kThm, SmuConfig(), &report) == SmuStep::kConfig);
    CHECK(strcmp(smu_step_name(SmuStep::kConfig), "SMU version not driven by this unit") == 0);
  }
  {   // No PMFW: nothing sent, nothing kept.
    Rig rig;
    rig.model().pmfw_running = false;
    SmuStartReport report;
    CHECK(rig.smu.start(kMp1, kThm, SmuConfig(), &report) == SmuStep::kNotRunning && rig.model().messages.empty());
    CHECK(rig.device.live_vram_buffers() == 0);
  }
  {   // A combined table the SMU cut short: the power-play step, nothing kept.
    Rig rig;
    FakeNavi4xPowerplay pp;
    pp.structure_size = 1000;
    rig.model().combo = combo_bytes(pp);
    SmuStartReport report;
    CHECK(rig.smu.start(kMp1, kThm, SmuConfig(), &report) == SmuStep::kPowerplay && report.powerplay == PowerplayError::kTruncated);
    CHECK(rig.device.live_vram_buffers() == 0 && rig.model().count(Message::GetDriverIfVersion) == 0);
  }
  {   // No shutdown temperature: the thermal range is unknown.
    Rig rig;
    FakeNavi4xPowerplay pp;
    pp.shutdown_c = 0;
    rig.model().combo = combo_bytes(pp);
    SmuStartReport report;
    CHECK(rig.smu.start(kMp1, kThm, SmuConfig(), &report) == SmuStep::kStart);
    CHECK(report.start.failed_step == amd_fw::SwsmuStartStep::Thermal && report.smu == SmuStatus::NotSupported);
  }
  {   // A DPM level count the table cannot hold.
    Rig rig;
    rig.model().levels[clock_id(amd_fw::swsmu::Clock::Fclk)] = std::vector<uint32_t>(17, 100);
    SmuStartReport report;
    CHECK(rig.smu.start(kMp1, kThm, SmuConfig(), &report) == SmuStep::kStart && report.start.failed_step == amd_fw::SwsmuStartStep::DpmTables);
    CHECK(rig.device.live_vram_buffers() == 0);
  }
}

void test_failing_messages() {
  // Every message of the bring-up refused in turn (0xFF): the step that sent it, every buffer given back, and a clean start afterwards
  // at the same addresses.
  uint64_t first_table = 0;
  {
    Rig rig;
    CHECK(rig.smu.start(kMp1, kThm, SmuConfig()) == SmuStep::kNone);
    first_table = rig.model().driver_table;
  }
  const Message messages[] = {Message::SetDriverDramAddrHigh, Message::TransferTableSmu2Dram, Message::GetDriverIfVersion, Message::GetSmuVersion,
                              Message::SetToolsDramAddrHigh, Message::TransferTableDram2Smu, Message::SetAllowedFeaturesMaskLow,
                              Message::EnableAllSmuFeatures, Message::GetEnabledSmuFeaturesLow, Message::GetDpmFreqByIndex,
                              Message::AllowIHHostInterrupt};
  for (Message m : messages) {
    Rig rig;
    rig.model().failing.insert(m);
    SmuStartReport report;
    const SmuStep step = rig.smu.start(kMp1, kThm, SmuConfig(), &report);
    CHECK(step != SmuStep::kNone && report.smu == SmuStatus::Failed);
    if (m == Message::SetDriverDramAddrHigh) CHECK(step == SmuStep::kTableAddress);
    else if (m == Message::TransferTableSmu2Dram) CHECK(step == SmuStep::kPowerplay);
    else CHECK(step == SmuStep::kStart);
    CHECK(!rig.smu.running() && rig.device.live_vram_buffers() == 0 && rig.base.live_buffers() == 0);
    rig.model().failing.clear();
    rig.model().driver_table = 0;
    CHECK(rig.smu.start(kMp1, kThm, SmuConfig()) == SmuStep::kNone && rig.model().driver_table == first_table);
  }
  // An interface version the layouts were not written for is only noted (15.7): the bring-up continues.
  Rig rig;
  rig.model().if_version = 0x2D;
  CHECK(rig.smu.start(kMp1, kThm, SmuConfig()) == SmuStep::kNone && rig.smu.start_report().if_version == 0x2D);
}

void test_allocation_failures() {
  for (uint32_t n = 0;; ++n) {
    Rig rig;
    const uint64_t heap = rig.arena.live_heap_allocations(), device = rig.arena.live_device_allocations();
    rig.arena.fail_after(n);
    SmuStartReport report;
    const SmuStep step = rig.smu.start(kMp1, kThm, SmuConfig(), &report);
    rig.arena.clear_failures();
    if (step == SmuStep::kNone) {
      rig.smu.stop();
      CHECK(rig.arena.live_heap_allocations() == heap && rig.arena.live_device_allocations() == device);
      break;
    }
    CHECK(step == SmuStep::kOutOfMemory || step == SmuStep::kStart);
    CHECK(rig.device.live_vram_buffers() == 0 && rig.arena.live_heap_allocations() == heap && rig.arena.live_device_allocations() == device);
    if (n > 64) {
      CHECK(false);
      break;
    }
  }
}

void test_suspend_resume_reset() {
  Rig rig;
  CHECK(rig.smu.suspend() == SmuStatus::InvalidArgument);
  CHECK(rig.smu.resume() == SmuStep::kNotReady);
  CHECK(rig.smu.mode1_reset(false) == SmuStatus::InvalidArgument);   // neither prepared nor started
  CHECK(rig.smu.start(kMp1, kThm, SmuConfig()) == SmuStep::kNone);
  // 15.10 on 14.0.2: the features stay (nothing sent), the buffers go.
  const size_t sent = rig.model().messages.size();
  CHECK(rig.smu.suspend() == SmuStatus::Ok && rig.model().messages.size() == sent && !rig.smu.running());
  CHECK(rig.device.live_vram_buffers() == 0);
  // Resume: the whole bring-up again (the combined table read again).
  const int combos = rig.model().count(Message::TransferTableSmu2Dram);
  CHECK(rig.smu.resume() == SmuStep::kNone && rig.smu.running() && rig.model().count(Message::TransferTableSmu2Dram) == combos + 1);
  CHECK(rig.smu.temperature_millicelsius() == 45000);
  CHECK(rig.smu.resume() == SmuStep::kNotReady);
  // Mode 1 through the debug mailbox: message 2, parameter 0, then 1000 ms without MMIO; the SMU must be started again.
  const uint64_t before = rig.gpu.time.now_us();
  CHECK(rig.smu.mode1_reset(true) == SmuStatus::Ok);
  CHECK(rig.model().debug_messages.size() == 1 && rig.model().debug_messages[0].first == 2 && rig.model().debug_messages[0].second == 0);
  CHECK(rig.gpu.time.now_us() - before >= 1'000'000);
  CHECK(!rig.smu.running());
  rig.smu.stop();
  CHECK(rig.device.live_vram_buffers() == 0);

  // prepare() alone is enough for the reset of 7.1 (before anything else is up).
  Rig early;
  CHECK(early.smu.prepare(IpVersion{13, 0, 0}) == SmuStep::kConfig);
  CHECK(early.smu.prepare(kMp1) == SmuStep::kNone);
  CHECK(early.smu.mode1_reset(false) == SmuStatus::Ok && early.model().debug_messages.size() == 1 && early.model().messages.empty());
  // Then the bring-up on the same objects.
  CHECK(early.smu.start(kMp1, kThm, SmuConfig()) == SmuStep::kNone);
  CHECK(early.smu.prepare(kMp1) == SmuStep::kNotReady);
}

// --- 15.4 / FirmwarePspSmu 15.8: BACO for runtime PM; 15.3: the boot clocks of DPM-off clocks

void test_baco() {
  constexpr uint32_t kScratch0 = 0x5C9;
  const uint64_t scratch6 = (uint64_t{kScratch0} + 6) * 4, scratch7 = scratch6 + 4;
  {
    Rig rig;
    CHECK(!rig.smu.baco_usable() && !rig.smu.in_baco());
    CHECK(rig.smu.enter_baco(false) == SmuStatus::InvalidArgument);   // never started
    CHECK(rig.smu.exit_baco(kScratch0) == SmuStatus::InvalidArgument);
    CHECK(rig.smu.start(kMp1, kThm, SmuConfig()) == SmuStep::kNone);
    // The default table has BACO and MACO, FEATURE_BACO is enabled: BAMACO.
    CHECK(rig.smu.baco_usable() && rig.smu.baco_sequence() == 2);
    CHECK(rig.smu.enter_baco(false) == SmuStatus::InvalidArgument);   // running: suspend first
    CHECK(rig.smu.suspend() == SmuStatus::Ok);
    const uint64_t before = rig.gpu.time.now_us();
    CHECK(rig.smu.enter_baco(false) == SmuStatus::Ok && rig.smu.in_baco());
    CHECK(rig.model().arguments_of(Message::EnterBaco) == std::vector<uint32_t>({2}) && rig.model().count(Message::ArmD3) == 0);
    CHECK(rig.gpu.time.now_us() - before >= AmdNavi4xSmu::kBacoEnterWaitUs);
    CHECK(rig.smu.enter_baco(false) == SmuStatus::InvalidArgument);   // already in BACO
    rig.gpu.regs.poke(scratch6, 0xAB);
    rig.gpu.regs.poke(scratch7, 0xCD);
    CHECK(rig.smu.exit_baco(0) == SmuStatus::InvalidArgument && rig.smu.in_baco());            // no scratch base
    CHECK(rig.smu.exit_baco(0x40000000u) == SmuStatus::InvalidArgument && rig.smu.in_baco());  // outside the BAR
    CHECK(rig.model().count(Message::ExitBaco) == 0);
    CHECK(rig.smu.exit_baco(kScratch0) == SmuStatus::Ok && !rig.smu.in_baco());
    CHECK(rig.model().count(Message::ExitBaco) == 1 && rig.gpu.regs.peek(scratch6) == 0 && rig.gpu.regs.peek(scratch7) == 0);
    CHECK(rig.smu.resume() == SmuStep::kNone && rig.smu.running() && rig.smu.baco_usable());
    CHECK(rig.model().errors.empty());
    rig.smu.stop();
    CHECK(rig.device.live_vram_buffers() == 0 && rig.base.live_buffers() == 0);
  }
  {   // With audio: ArmD3 with the sequence; out: 10 ms, then ArmD3 ULPS. The scratch registers are left alone.
    Rig rig;
    CHECK(rig.smu.start(kMp1, kThm, SmuConfig()) == SmuStep::kNone && rig.smu.suspend() == SmuStatus::Ok);
    CHECK(rig.smu.enter_baco(true) == SmuStatus::Ok && rig.smu.in_baco() && rig.model().count(Message::EnterBaco) == 0);
    rig.gpu.regs.poke(scratch6, 0xAB);
    const uint64_t before = rig.gpu.time.now_us();
    CHECK(rig.smu.exit_baco(kScratch0) == SmuStatus::Ok && !rig.smu.in_baco());
    CHECK(rig.gpu.time.now_us() - before >= AmdNavi4xSmu::kBacoEnterWaitUs);
    CHECK(rig.model().arguments_of(Message::ArmD3) == std::vector<uint32_t>({2, 3}) && rig.model().count(Message::ExitBaco) == 0);
    CHECK(rig.gpu.regs.peek(scratch6) == 0xAB);
  }
  {   // BACO without MACO: sequence 0.
    Rig rig;
    FakeNavi4xPowerplay pp;
    pp.platform_caps = 0x4 | 0x8;
    rig.model().combo = combo_bytes(pp);
    CHECK(rig.smu.start(kMp1, kThm, SmuConfig()) == SmuStep::kNone && rig.smu.baco_usable() && rig.smu.baco_sequence() == 0);
    CHECK(rig.smu.suspend() == SmuStatus::Ok && rig.smu.enter_baco(false) == SmuStatus::Ok);
    CHECK(rig.model().arguments_of(Message::EnterBaco) == std::vector<uint32_t>({0}));
  }
  {   // No BACO on the platform: not usable, nothing sent.
    Rig rig;
    FakeNavi4xPowerplay pp;
    pp.platform_caps = 0x4 | 0x10;   // MACO alone means nothing
    rig.model().combo = combo_bytes(pp);
    CHECK(rig.smu.start(kMp1, kThm, SmuConfig()) == SmuStep::kNone && !rig.smu.baco_usable());
    CHECK(rig.smu.suspend() == SmuStatus::Ok && rig.smu.enter_baco(false) == SmuStatus::NotSupported && !rig.smu.in_baco());
    CHECK(rig.model().count(Message::EnterBaco) == 0);
  }
  {   // FEATURE_BACO present but not enabled: not usable.
    Rig rig;
    CHECK(rig.smu.prepare(kMp1) == SmuStep::kNone);
    uint8_t bit = 0;
    CHECK(rig.smu.control() && rig.smu.control()->feature_bit(amd_fw::swsmu::Feature::Baco, &bit) && bit == 19);
    rig.model().supported_features &= ~(uint64_t{1} << bit);
    CHECK(rig.smu.start(kMp1, kThm, SmuConfig()) == SmuStep::kNone && !rig.smu.baco_usable());
  }
  {   // The SMU refuses: EnterBaco fails (not in BACO); ExitBaco fails (still in BACO, scratch untouched), then succeeds.
    Rig rig;
    CHECK(rig.smu.start(kMp1, kThm, SmuConfig()) == SmuStep::kNone && rig.smu.suspend() == SmuStatus::Ok);
    rig.model().failing.insert(Message::EnterBaco);
    CHECK(rig.smu.enter_baco(false) != SmuStatus::Ok && !rig.smu.in_baco());
    CHECK(rig.smu.exit_baco(kScratch0) == SmuStatus::InvalidArgument);
    rig.model().failing.clear();
    CHECK(rig.smu.enter_baco(false) == SmuStatus::Ok);
    rig.model().failing.insert(Message::ExitBaco);
    rig.gpu.regs.poke(scratch6, 0x11);
    CHECK(rig.smu.exit_baco(kScratch0) != SmuStatus::Ok && rig.smu.in_baco() && rig.gpu.regs.peek(scratch6) == 0x11);
    rig.model().failing.clear();
    CHECK(rig.smu.exit_baco(kScratch0) == SmuStatus::Ok && !rig.smu.in_baco() && rig.gpu.regs.peek(scratch6) == 0);
    // ArmD3 refused with audio.
    rig.model().failing.insert(Message::ArmD3);
    CHECK(rig.smu.enter_baco(true) != SmuStatus::Ok && !rig.smu.in_baco());
  }
}

void test_boot_clocks() {
  Rig rig;
  CHECK(rig.smu.prepare(kMp1) == SmuStep::kNone);
  uint8_t fclk = 0, soc = 0;
  CHECK(rig.smu.control()->feature_bit(amd_fw::swsmu::Feature::DpmFclk, &fclk) &&
        rig.smu.control()->feature_bit(amd_fw::swsmu::Feature::DpmSocclk, &soc));
  rig.model().supported_features &= ~((uint64_t{1} << fclk) | (uint64_t{1} << soc));
  SmuConfig c;
  c.boot_mhz[0] = 1234;   // GFXCLK: DPM on, the SMU's levels win
  c.boot_mhz[3] = 1000;   // FCLK: DPM off, the boot value is the one level
  CHECK(rig.smu.start(kMp1, kThm, c) == SmuStep::kNone);
  const DpmClockTable* f = rig.smu.dpm_table(amd_fw::swsmu::Clock::Fclk);
  CHECK(f && f->count == 1 && f->mhz[0] == 1000 && !f->fine_grained);
  CHECK(rig.smu.dpm_table(amd_fw::swsmu::Clock::Socclk) == nullptr);   // DPM off and no boot value
  const DpmClockTable* gfx = rig.smu.dpm_table(amd_fw::swsmu::Clock::Gfxclk);
  CHECK(gfx && gfx->count == 3 && gfx->mhz[2] == 2970);
  // No GetDpmFreqByIndex for the clocks whose DPM is off.
  for (uint32_t arg : rig.model().arguments_of(Message::GetDpmFreqByIndex)) {
    CHECK((arg >> 16) != clock_id(amd_fw::swsmu::Clock::Fclk) && (arg >> 16) != clock_id(amd_fw::swsmu::Clock::Socclk));
  }
}

void test_threads() {
  Rig rig;
  CHECK(rig.smu.start(kMp1, kThm, SmuConfig()) == SmuStep::kNone);
  int bad = 0;
  std::vector<std::thread> threads;
  for (int t = 0; t < 4; ++t) {
    threads.emplace_back([&rig, &bad] {
      for (int i = 0; i < 200; ++i) {
        uint32_t value = 0;
        if (rig.smu.sensor(amd_fw::MetricsSensor::EdgeTemperature, &value, i % 7 == 0) != SmuStatus::Ok || value != 45000)
          __atomic_fetch_add(&bad, 1, __ATOMIC_RELAXED);
      }
    });
  }
  for (std::thread& th : threads) th.join();
  CHECK(bad == 0 && rig.model().errors.empty());
  rig.smu.stop();
}

}  // namespace

int main() {
  test_device_buffers();
  test_powerplay();
  test_start();
  test_start_variants();
  test_failing_messages();
  test_allocation_failures();
  test_suspend_resume_reset();
  test_baco();
  test_boot_clocks();
  test_threads();
  if (g_failed) {
    printf("AmdNavi4xSmuTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi4xSmuTest: all passed\n");
  return 0;
}
