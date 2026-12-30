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

// Host test of the GC 11 SMU (AmdNavi3xSmu; Navi3x.md 7.1 step 5, 15.4; FirmwarePspSmu.md 6.8, 7.3, 14.2, 15.6, 15.9, 15.10) against
// FirmwarePspSmu's PMFW model (tests/FakeAmdFwSmu.hpp, read only):
//   - the combined power-play table: the header facts, the PPTable_t copy, the board table overlay, truncation, every bad field and a
//     bit flip in every header byte;
//   - Navi 31 (MP1 13.0.0): the bring-up order with the combined table read before the swsmu start, the PPTable_t uploaded with the board
//     table, the capped PCIe levels, the DPM tables, the thermal range, BACO; suspend (the PMFW keeps its features), resume, stop;
//   - Navi 33 (MP1 13.0.7), Phoenix (13.0.4), Strix Halo (14.0.1), Strix Point (14.0.0): the APU power-up messages and arguments;
//   - every failure: an MP1 this unit does not drive, no PMFW, a refused address or transfer, a bad table, an interface mismatch, an
//     allocation failure at every index (no buffer left behind), start twice, resume without suspend;
//   - the mode-1 reset through the debug mailbox (13.0.0) and Mode1Reset (13.0.7), mode 2 (13.0.4), GFXOFF, the MP1 events;
//   - AmdNavi3xSmuBlock, the sequencer's block over it.
#include <stdio.h>
#include <string.h>
#include <string>
#include <vector>
#include "FakeAmdFwSmu.hpp"
#include "DmaArena.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwSmuTables.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xSmu.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xSmuBlock.hpp"

using namespace hardware::amd_navi3x;
namespace amd_fw = hardware::amd_fw;
namespace amd_core = hardware::amd_core;
using amd_fw::SmuStatus;
using amd_fw::swsmu::Clock;
using amd_fw::swsmu::Feature;
using amd_fw::swsmu::Message;
using amd_fw_test::SentMessage;
using amd_fw_test::SwsmuRig;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

drivertest::DmaArena g_alloc;

constexpr uint32_t kPptableOffset = 0x100;
constexpr uint16_t kShutdown = 118;

uint32_t pptable_bytes(amd_fw::swsmu::Backend backend) {
  amd_fw::SmuTableInfo info;
  return amd_fw::swsmu_table(backend, amd_fw::swsmu::Table::Pptable, &info) ? info.bytes : 0;
}

amd_fw::SmuField field(amd_fw::swsmu::Backend backend, const char* path) {
  amd_fw::SmuField f;
  if (!amd_fw::swsmu_table_field(backend, amd_fw::swsmu::Table::Pptable, StringView(path), &f)) {
    printf("no field %s\n", path);
    ++g_failed;
  }
  return f;
}

void put16(std::vector<uint8_t>& b, size_t at, uint16_t v) {
  b[at] = static_cast<uint8_t>(v);
  b[at + 1] = static_cast<uint8_t>(v >> 8);
}
void put32(std::vector<uint8_t>& b, size_t at, uint32_t v) {
  for (int i = 0; i < 4; ++i) b[at + i] = static_cast<uint8_t>(v >> (8 * i));
}

// A combined table: the header, then the PPTable_t at kPptableOffset filled with a pattern, its PCIe table set to the given levels.
std::vector<uint8_t> make_combo(amd_fw::swsmu::Backend backend, uint32_t caps, std::initializer_list<amd_fw::PcieLevel> pcie = {}) {
  const uint32_t pp = pptable_bytes(backend);
  std::vector<uint8_t> c(kComboPptableBytes, 0);
  put16(c, 0, static_cast<uint16_t>(kPptableOffset + pp));
  c[2] = kPowerplayFormatRevision;
  c[3] = 0;
  c[4] = 2;
  put16(c, kPowerplayTableSizeOffset, kPptableOffset);
  put32(c, kPowerplayCapsOffset, caps);
  put16(c, kPowerplayShutdownOffset, kShutdown);
  for (uint32_t i = 0; i < pp; ++i) c[kPptableOffset + i] = static_cast<uint8_t>(i * 13 + 5);
  uint32_t level = 0;
  for (const amd_fw::PcieLevel& l : pcie) {
    char gen[] = "SkuTable.PcieGenSpeed[0]";
    char lanes[] = "SkuTable.PcieLaneCount[0]";
    gen[sizeof(gen) - 3] = static_cast<char>('0' + level);
    lanes[sizeof(lanes) - 3] = static_cast<char>('0' + level);
    c[kPptableOffset + field(backend, gen).offset] = l.generation;
    c[kPptableOffset + field(backend, lanes).offset] = l.width;
    ++level;
  }
  return c;
}

// --- the table parser ---------------------------------------------------------------------------------------------------------------

void test_parse_powerplay() {
  const amd_fw::swsmu::Backend b = amd_fw::swsmu::Backend::Smu13_0_0;
  const uint32_t pp = pptable_bytes(b);
  CHECK_EQ(pp, 0xF84);   // FirmwarePspSmu.TablesSmu13.md: PPTable_t of 13.0.0 is 3972 bytes
  std::vector<uint8_t> combo = make_combo(b, kPlatformCapHardwareDc | kPlatformCapBaco | kPlatformCapMaco);
  std::vector<uint8_t> out(pp, 0xEE);
  PowerplayFacts f;
  CHECK(parse_powerplay(ConstByteView(combo.data(), combo.size()), &f, ByteView(out.data(), out.size())) == PowerplayError::kNone);
  CHECK(f.format_revision == 15 && f.table_revision == 2 && f.pptable_offset == kPptableOffset && f.shutdown_c == kShutdown);
  CHECK(f.acdc_by_gpio && f.baco && f.bamaco);
  CHECK(memcmp(out.data(), combo.data() + kPptableOffset, pp) == 0);

  // MACO without BACO is not BAMACO; no caps at all.
  put32(combo, kPowerplayCapsOffset, kPlatformCapMaco);
  CHECK(parse_powerplay(ConstByteView(combo.data(), combo.size()), &f, ByteView(out.data(), out.size())) == PowerplayError::kNone);
  CHECK(!f.baco && !f.bamaco && !f.acdc_by_gpio);

  const auto parse = [&](const std::vector<uint8_t>& c) {
    std::vector<uint8_t> o(pp, 0xEE);
    PowerplayFacts facts;
    const PowerplayError e = parse_powerplay(ConstByteView(c.data(), c.size()), &facts, ByteView(o.data(), o.size()));
    // Nothing written on failure.
    if (e != PowerplayError::kNone) {
      for (uint8_t v : o) {
        if (v != 0xEE) {
          printf("  written on failure\n");
          ++g_failed;
          break;
        }
      }
    }
    return e;
  };
  // Truncation at every length below the header, and a combined table shorter than its structure size.
  for (size_t n = 0; n < kPowerplayHeaderBytes; ++n) {
    std::vector<uint8_t> t(combo.begin(), combo.begin() + n);
    CHECK(parse(t) == PowerplayError::kTruncated);
  }
  {
    std::vector<uint8_t> t(combo.begin(), combo.begin() + kPptableOffset + pp - 1);
    CHECK(parse(t) == PowerplayError::kTruncated);
  }
  std::vector<uint8_t> bad = combo;
  bad[2] = 14;
  CHECK(parse(bad) == PowerplayError::kBadRevision);
  bad = combo;
  put16(bad, kPowerplayTableSizeOffset, 8);   // inside the header
  CHECK(parse(bad) == PowerplayError::kBadOffset);
  bad = combo;
  put16(bad, kPowerplayTableSizeOffset, kPptableOffset + 1);   // the PPTable_t would run past the structure
  CHECK(parse(bad) == PowerplayError::kBadOffset);
  bad = combo;
  put16(bad, 0, 10);   // structure size below the header
  CHECK(parse(bad) == PowerplayError::kTruncated);
  // A flip of every bit of the header: either a valid table or an error, never a read outside the buffer (ASan).
  for (uint32_t byte = 0; byte < kPowerplayHeaderBytes; ++byte) {
    for (uint32_t bit = 0; bit < 8; ++bit) {
      std::vector<uint8_t> flip = combo;
      flip[byte] ^= static_cast<uint8_t>(1u << bit);
      (void)parse(flip);
    }
  }

  // The board table overlay.
  const amd_fw::SmuField board = field(b, "BoardTable");
  CHECK_EQ(board.offset, 0xD9C);
  CHECK_EQ(board.element_bytes, 0x1E8);
  std::vector<uint8_t> dpm(kAtomTableHeaderBytes + board.element_bytes, 0);
  put16(dpm, 0, static_cast<uint16_t>(dpm.size()));
  for (size_t i = kAtomTableHeaderBytes; i < dpm.size(); ++i) dpm[i] = static_cast<uint8_t>(0xA0 + i);
  std::vector<uint8_t> table(pp, 0x11);
  CHECK(apply_board_table(ConstByteView(dpm.data(), dpm.size()), board.offset, board.element_bytes, ByteView(table.data(), table.size())) ==
        PowerplayError::kNone);
  CHECK(memcmp(table.data() + board.offset, dpm.data() + kAtomTableHeaderBytes, board.element_bytes) == 0);
  CHECK(table[board.offset - 1] == 0x11);
  std::vector<uint8_t> short_dpm(dpm.begin(), dpm.end() - 1);
  CHECK(apply_board_table(ConstByteView(short_dpm.data(), short_dpm.size()), board.offset, board.element_bytes,
                          ByteView(table.data(), table.size())) == PowerplayError::kBadBoardTable);
  std::vector<uint8_t> lying = dpm;
  put16(lying, 0, 8);   // a header that says the table is shorter than a board table
  CHECK(apply_board_table(ConstByteView(lying.data(), lying.size()), board.offset, board.element_bytes, ByteView(table.data(), table.size())) ==
        PowerplayError::kBadBoardTable);
  CHECK(apply_board_table(ConstByteView(dpm.data(), dpm.size()), pp - 4, board.element_bytes, ByteView(table.data(), table.size())) ==
        PowerplayError::kBadOffset);
  CHECK(apply_board_table(ConstByteView(dpm.data(), 2), board.offset, board.element_bytes, ByteView(table.data(), table.size())) ==
        PowerplayError::kBadBoardTable);
  CHECK(strcmp(powerplay_error_name(PowerplayError::kBadBoardTable), "bad board table") == 0);
}

// --- a PMFW --------------------------------------------------------------------------------------------------------------------------

// The model's answers for a whole bring-up: the PMFW running, the versions, the features, the DPM levels, the combined table.
struct Pmfw {
  SwsmuRig& rig;
  AmdNavi3xSmu& smu;
  std::vector<uint8_t> combo;
  uint64_t enabled = 0;
  uint32_t if_version = 0;
  bool combo_answers = true;
  int combo_reads = 0;

  Pmfw(SwsmuRig& r, AmdNavi3xSmu& s, uint32_t interface) : rig(r), smu(s), if_version(interface) {
    rig.gpu.smn[amd_fw::mp1_smn(rig.traits.firmware_flags)] = 1;
    rig.output(Message::GetDriverIfVersion, [this](uint32_t) { return if_version; });
    rig.output(Message::GetSmuVersion, [](uint32_t) { return 0x004E7300u; });
    if (rig.number(Message::GetEnabledSmuFeatures) != amd_fw::swsmu::kAbsent) {
      rig.output(Message::GetEnabledSmuFeatures, [this](uint32_t which) { return static_cast<uint32_t>(which ? enabled >> 32 : enabled); });
    } else {
      rig.output(Message::GetEnabledSmuFeaturesLow, [this](uint32_t) { return static_cast<uint32_t>(enabled); });
      rig.output(Message::GetEnabledSmuFeaturesHigh, [this](uint32_t) { return static_cast<uint32_t>(enabled >> 32); });
    }
    // Three levels per clock (500, 600, 700 MHz + clock id), GFXCLK fine grained.
    const uint32_t gfx_id = rig.clock(Clock::Gfxclk);
    rig.output(Message::GetDpmFreqByIndex, [gfx_id](uint32_t argument) -> uint32_t {
      const uint32_t clock = argument >> 16, level = argument & 0xFFFF;
      if (level == 0xFF) return clock == gfx_id ? 0x80000002u : 3u;
      return 500 + 100 * level + clock;
    });
    // TABLE_COMBO_PPTABLE into the driver table.
    rig.output(Message::TransferTableSmu2Dram, [this](uint32_t argument) -> uint32_t {
      if (argument == kComboPptableTable && combo_answers) {
        ++combo_reads;
        ByteView cpu = smu.driver_table().cpu;
        if (cpu.size() >= combo.size()) memcpy(cpu.data(), combo.data(), combo.size());
      }
      return 0;
    });
  }
  void feature(Feature f) {
    const uint8_t bit = rig.feature(f);
    if (bit < 64) enabled |= 1ull << bit;
  }
};

bool in_order(const SwsmuRig& rig, std::initializer_list<SentMessage> expected) {
  size_t at = 0;
  for (const SentMessage& want : expected) {
    while (at < rig.fw->sent.size() && !(rig.fw->sent[at] == want)) ++at;
    if (at == rig.fw->sent.size()) {
      printf("  missing (0x%x, 0x%x); sent:", want.number, want.argument);
      for (const auto& m : rig.fw->sent) printf(" (0x%x, 0x%x)", m.number, m.argument);
      printf("\n");
      return false;
    }
    ++at;
  }
  return true;
}
int count(const SwsmuRig& rig, Message m) {
  int n = 0;
  for (const auto& s : rig.fw->sent) n += s.number == rig.number(m);
  return n;
}

constexpr IpVersion kThm13 = IpVersion{13, 0, 2};

// --- Navi 31 ------------------------------------------------------------------------------------------------------------------------

void test_navi31() {
  SwsmuRig rig(amd_fw::Chip::Other, amd_fw::ip(13, 0, 0));
  CHECK(rig.ok);
  AmdNavi3xSmu smu(rig.gpu, rig.time, g_alloc);
  Pmfw pmfw(rig, smu, 0x3D);
  const amd_fw::swsmu::Backend b = rig.traits.backend;
  pmfw.combo = make_combo(b, kPlatformCapBaco, {{1, 3}, {3, 5}, {4, 6}});
  pmfw.feature(Feature::DpmGfxclk);
  pmfw.feature(Feature::DpmUclk);
  pmfw.feature(Feature::Baco);

  const amd_fw::SmuField board = field(b, "BoardTable");
  std::vector<uint8_t> dpm(kAtomTableHeaderBytes + board.element_bytes, 0);
  put16(dpm, 0, static_cast<uint16_t>(dpm.size()));
  for (size_t i = kAtomTableHeaderBytes; i < dpm.size(); ++i) dpm[i] = static_cast<uint8_t>(0x5A ^ i);

  SmuConfig config;
  config.smc_dpm_info = ConstByteView(dpm.data(), dpm.size());
  config.pcie_cap = amd_fw::PcieLevel{3, 6};   // Gen4 x16 slot
  config.pcie_dpm = true;
  config.bios_scratch0_dword = 0x5C9;
  SmuReport report;
  CHECK(smu.start(IpVersion{13, 0, 0}, kThm13, false, config, &report) == SmuStep::kNone);
  if (!smu.running()) {
    printf("  start: %s, smu %s, powerplay %s, step %s\n", smu_step_name(report.step), amd_fw::smu_status_name(report.smu),
           powerplay_error_name(report.powerplay), amd_fw::swsmu_start_step_name(report.start.failed_step));
    return;
  }
  CHECK(smu.running() && report.step == SmuStep::kNone && report.smu == SmuStatus::Ok);
  CHECK(pmfw.combo_reads == 1);

  // The combined table is read through the driver table before the swsmu start, whose own steps follow (7.3 steps 3, 5, 6, 8, 10).
  const uint64_t table = smu.driver_table().gpu_address;
  CHECK(in_order(rig, {rig.msg(Message::SetDriverDramAddrHigh, static_cast<uint32_t>(table >> 32)),
                       rig.msg(Message::SetDriverDramAddrLow, static_cast<uint32_t>(table)),
                       rig.msg(Message::TransferTableSmu2Dram, kComboPptableTable),
                       rig.msg(Message::GetDriverIfVersion, 0),
                       rig.msg(Message::GetSmuVersion, 0),
                       rig.msg(Message::SetDriverDramAddrLow, static_cast<uint32_t>(table)),
                       rig.msg(Message::TransferTableDram2Smu, rig.traits.backend == b ? 0u : 0u),
                       rig.msg(Message::SetAllowedFeaturesMaskHigh, 0xFFFFFFFF),
                       rig.msg(Message::EnableAllSmuFeatures, 0)}));
  CHECK(count(rig, Message::EnableGfxImu) == 0 && count(rig, Message::PowerUpVcn) == 0);
  // The tool table: its own VRAM buffer of 0x19000 bytes.
  CHECK(count(rig, Message::SetToolsDramAddrLow) == 1);
  // The uploaded PPTable_t: the PMFW's with the VBIOS board table laid over it (the driver table holds what was sent).
  ConstByteView sent = smu.driver_table().cpu;
  CHECK(memcmp(sent.data(), pmfw.combo.data() + kPptableOffset, board.offset) == 0);
  CHECK(memcmp(sent.data() + board.offset, dpm.data() + kAtomTableHeaderBytes, board.element_bytes) == 0);
  CHECK(smu.pptable().size() == pptable_bytes(b));
  // 7.3 step 9: the firmware's levels capped to Gen4 x16; with PCIe DPM only the level the cap changed (level 2: Gen5 x16 -> Gen4 x16).
  CHECK(count(rig, Message::OverridePcieParameters) == 1);
  CHECK(in_order(rig, {rig.msg(Message::OverridePcieParameters, (2u << 16) | (3u << 8) | 6u)}));
  // 14.2: 0 .. the software shutdown temperature.
  CHECK(report.start.thermal_interrupts && report.start.shutdown_c == kShutdown && report.start.thermal_minimum_c == 0);
  CHECK(report.start.mp1_interrupt);
  // DPM: GFXCLK fine grained (two ends), UCLK three levels, SOCCLK off (no table).
  const DpmClockTable* gfx = smu.dpm_table(Clock::Gfxclk);
  const DpmClockTable* uclk = smu.dpm_table(Clock::Uclk);
  CHECK(gfx && gfx->fine_grained && gfx->count == 2 && gfx->mhz[0] == 500u + rig.clock(Clock::Gfxclk) &&
        gfx->mhz[1] == 600u + rig.clock(Clock::Gfxclk));
  CHECK(uclk && !uclk->fine_grained && uclk->count == 3 && uclk->mhz[2] == 700u + rig.clock(Clock::Uclk));
  CHECK(smu.dpm_table(Clock::Socclk) == nullptr);
  CHECK(smu.baco_usable() && smu.powerplay().baco && !smu.powerplay().bamaco);
  CHECK(smu.firmware_version() == 0x004E7300u);

  // GFXOFF on 13.0.0 by message (15.6).
  rig.fw->sent.clear();
  CHECK(smu.set_gfxoff(false) == SmuStatus::Ok && smu.set_gfxoff(true) == SmuStatus::Ok);
  CHECK(in_order(rig, {rig.msg(Message::DisallowGfxOff, 0), rig.msg(Message::AllowGfxOff, 0)}));

  // An MP1 AC event: acknowledged, then ReenableAcDcInterrupt (14.2).
  rig.fw->sent.clear();
  CHECK(smu.handle_mp1_event(3) == SmuStatus::Ok);
  CHECK(in_order(rig, {rig.msg(Message::ReenableAcDcInterrupt, 0)}));

  // A second start is refused.
  CHECK(smu.start(IpVersion{13, 0, 0}, kThm13, false, config, &report) == SmuStep::kNotReady);

  // 15.10: 13.0.0 keeps its features (no DisableAllSmuFeatures); resume runs 7.3 again and uploads the kept table without a new read.
  rig.fw->sent.clear();
  CHECK(smu.suspend() == SmuStatus::Ok && !smu.running());
  CHECK(count(rig, Message::DisableAllSmuFeatures) == 0);
  CHECK(smu.set_gfxoff(true) == SmuStatus::InvalidArgument);
  rig.fw->sent.clear();
  CHECK(smu.resume(&report) == SmuStep::kNone && smu.running());
  CHECK(pmfw.combo_reads == 1 && count(rig, Message::TransferTableDram2Smu) == 1 && count(rig, Message::EnableAllSmuFeatures) == 1);
  CHECK(smu.resume(&report) == SmuStep::kNotReady);

  // stop: PrepareMp1ForUnload, every buffer back.
  rig.fw->sent.clear();
  smu.stop();
  CHECK(!smu.running() && !smu.prepared() && rig.gpu.live_buffers() == 0);
  CHECK(count(rig, Message::PrepareMp1ForUnload) == 1);
  smu.stop();   // twice: nothing more
  CHECK(count(rig, Message::PrepareMp1ForUnload) == 1);
}

// Without a VBIOS board table and without a slot limit: the PMFW's table goes back unchanged and no PCIe override is sent.
void test_navi33_plain() {
  SwsmuRig rig(amd_fw::Chip::Other, amd_fw::ip(13, 0, 7));
  CHECK(rig.ok);
  AmdNavi3xSmu smu(rig.gpu, rig.time, g_alloc);
  Pmfw pmfw(rig, smu, 0x35);
  pmfw.combo = make_combo(rig.traits.backend, kPlatformCapHardwareDc);
  SmuReport report;
  CHECK(smu.start(IpVersion{13, 0, 7}, IpVersion{}, false, SmuConfig{}, &report) == SmuStep::kNone);
  CHECK(memcmp(smu.driver_table().cpu.data(), pmfw.combo.data() + kPptableOffset, pptable_bytes(rig.traits.backend)) == 0);
  CHECK(count(rig, Message::OverridePcieParameters) == 0);
  CHECK(!report.start.thermal_interrupts);   // no THM in the table
  CHECK(smu.powerplay().acdc_by_gpio && !smu.baco_usable());
  // AC/DC by GPIO with the AC/DC feature off: no AllowIHHostInterrupt.
  CHECK(!report.start.ih_host_interrupt_allowed);
  smu.stop();
  CHECK(rig.gpu.live_buffers() == 0);
}

// --- APUs ---------------------------------------------------------------------------------------------------------------------------

void test_apu(amd_fw::IpVersion fwv, IpVersion v, uint8_t vcn, uint8_t vcn_harvest, uint8_t jpeg, std::initializer_list<SentMessage> want,
              std::initializer_list<Message> absent) {
  SwsmuRig rig(amd_fw::Chip::Other, fwv, true);
  CHECK(rig.ok);
  AmdNavi3xSmu smu(rig.gpu, rig.time, g_alloc);
  uint32_t if_version = 0;
  for (uint32_t i = 0; i < 0x10000; ++i) {
    if (amd_fw::check_driver_if_version(rig.traits.backend, i) != amd_fw::IfVersionCheck::Mismatch) {
      if_version = i;
      break;
    }
  }
  Pmfw pmfw(rig, smu, if_version);
  SmuConfig config;
  config.vcn_instances = vcn;
  config.vcn_harvest = vcn_harvest;
  config.jpeg_instances = jpeg;
  SmuReport report;
  CHECK(smu.start(v, IpVersion{}, true, config, &report) == SmuStep::kNone);
  CHECK(smu.apu() && smu.running());
  CHECK(pmfw.combo_reads == 0 && count(rig, Message::TransferTableDram2Smu) == 0);
  CHECK(in_order(rig, want));
  for (Message m : absent) CHECK(rig.number(m) == amd_fw::swsmu::kAbsent || count(rig, m) == 0);
  CHECK(smu.dpm_table(Clock::Gfxclk) == nullptr);
  CHECK(smu.suspend() == SmuStatus::Ok);
  CHECK(smu.resume(&report) == SmuStep::kNone);
  smu.stop();
  CHECK(rig.gpu.live_buffers() == 0);
}

void test_apus() {
  {
    // Phoenix (13.0.4): EnableGfxImu 1, PowerUpVcn per instance, one PowerUpJpeg 0.
    SwsmuRig probe(amd_fw::Chip::Other, amd_fw::ip(13, 0, 4), true);
    test_apu(amd_fw::ip(13, 0, 4), IpVersion{13, 0, 4}, 1, 0, 1,
             {probe.msg(Message::EnableGfxImu, 1), probe.msg(Message::PowerUpVcn, 0), probe.msg(Message::PowerUpJpeg, 0)},
             {Message::MALLPowerController});
  }
  {
    // Strix Halo (14.0.1): both VCNs and both JPEGs by name with the instance in the high half, UMSCH, the MALL.
    SwsmuRig probe(amd_fw::Chip::Other, amd_fw::ip(14, 0, 1), true);
    test_apu(amd_fw::ip(14, 0, 1), IpVersion{14, 0, 1}, 2, 0, 2,
             {probe.msg(Message::EnableGfxImu, 1), probe.msg(Message::PowerUpVcn0, 0), probe.msg(Message::PowerUpVcn1, 0x10000),
              probe.msg(Message::PowerUpJpeg0, 0), probe.msg(Message::PowerUpJpeg1, 0x10000), probe.msg(Message::PowerUpUmsch, 0),
              probe.msg(Message::MALLPowerController, 1), probe.msg(Message::MALLPowerState, 0)},
             {});
  }
  {
    // Strix Point (14.0.0) with VCN 0 harvested: only VCN 1; JPEG 1 is not powered (14.0.1 only); no MALL.
    SwsmuRig probe(amd_fw::Chip::Other, amd_fw::ip(14, 0, 0), true);
    test_apu(amd_fw::ip(14, 0, 0), IpVersion{14, 0, 0}, 2, 1, 2,
             {probe.msg(Message::EnableGfxImu, 1), probe.msg(Message::PowerUpVcn1, 0x10000), probe.msg(Message::PowerUpJpeg0, 0)},
             {Message::PowerUpVcn0, Message::PowerUpJpeg1, Message::MALLPowerController});
  }
}

// --- failures -----------------------------------------------------------------------------------------------------------------------

void test_failures() {
  {
    // An MP1 this unit does not drive (Navi 2x's 11.0.7, Aldebaran's 13.0.2), and an APU flag that does not match the version.
    SwsmuRig rig(amd_fw::Chip::Other, amd_fw::ip(13, 0, 0));
    AmdNavi3xSmu smu(rig.gpu, rig.time, g_alloc);
    SmuReport r;
    CHECK(smu.start(IpVersion{11, 0, 7}, kThm13, false, SmuConfig{}, &r) == SmuStep::kConfig && r.step == SmuStep::kConfig);
    CHECK(smu.start(IpVersion{13, 0, 2}, kThm13, false, SmuConfig{}, &r) == SmuStep::kConfig);
    CHECK(smu.prepare(IpVersion{13, 0, 0}, true) == SmuStep::kConfig);
    CHECK(smu.prepare(IpVersion{13, 0, 4}, false) == SmuStep::kConfig);
    SmuConfig too_many;
    too_many.vcn_instances = 3;
    CHECK(smu.start(IpVersion{13, 0, 0}, kThm13, false, too_many, &r) == SmuStep::kConfig);
    // Calls that need a running SMU.
    CHECK(smu.suspend() == SmuStatus::InvalidArgument && smu.handle_mp1_event(3) == SmuStatus::InvalidArgument);
    CHECK(smu.prepare_for_reset() == SmuStatus::InvalidArgument);
    CHECK(rig.gpu.live_buffers() == 0);
  }
  {
    // No PMFW: nothing is sent and nothing allocated.
    SwsmuRig rig(amd_fw::Chip::Other, amd_fw::ip(13, 0, 0));
    AmdNavi3xSmu smu(rig.gpu, rig.time, g_alloc);
    SmuReport r;
    CHECK(smu.start(IpVersion{13, 0, 0}, kThm13, false, SmuConfig{}, &r) == SmuStep::kNotRunning && r.smu == SmuStatus::Failed);
    CHECK(rig.fw->sent.empty() && rig.gpu.live_buffers() == 0 && !smu.prepared());
  }
  {
    // The address refused, the transfer refused, a bad table, an interface mismatch: everything given back each time.
    SwsmuRig rig(amd_fw::Chip::Other, amd_fw::ip(13, 0, 0));
    AmdNavi3xSmu smu(rig.gpu, rig.time, g_alloc);
    Pmfw pmfw(rig, smu, 0x3D);
    pmfw.combo = make_combo(rig.traits.backend, 0);
    SmuReport r;
    rig.respond(Message::SetDriverDramAddrHigh, 0xFF);
    CHECK(smu.start(IpVersion{13, 0, 0}, kThm13, false, SmuConfig{}, &r) == SmuStep::kTableAddress && r.smu == SmuStatus::Failed);
    CHECK(rig.gpu.live_buffers() == 0);
    rig.respond(Message::SetDriverDramAddrHigh, 1);
    rig.respond(Message::TransferTableSmu2Dram, 0xFE);
    CHECK(smu.start(IpVersion{13, 0, 0}, kThm13, false, SmuConfig{}, &r) == SmuStep::kPowerplay && r.smu == SmuStatus::NotSupported);
    CHECK(rig.gpu.live_buffers() == 0);
    rig.respond(Message::TransferTableSmu2Dram, 1);
    pmfw.combo[2] = 3;
    CHECK(smu.start(IpVersion{13, 0, 0}, kThm13, false, SmuConfig{}, &r) == SmuStep::kPowerplay && r.powerplay == PowerplayError::kBadRevision);
    CHECK(rig.gpu.live_buffers() == 0);
    pmfw.combo[2] = kPowerplayFormatRevision;
    // A VBIOS board table that is too short.
    SmuConfig bad_board;
    const uint8_t stub[8] = {8, 0, 1, 1, 0, 0, 0, 0};
    bad_board.smc_dpm_info = ConstByteView(stub, sizeof(stub));
    CHECK(smu.start(IpVersion{13, 0, 0}, kThm13, false, bad_board, &r) == SmuStep::kPowerplay && r.powerplay == PowerplayError::kBadBoardTable);
    CHECK(rig.gpu.live_buffers() == 0);
    // The interface version the PMFW answers is not the one the layouts were written for: the start stops (FirmwarePspSmu 18).
    pmfw.if_version = 0x3C;
    CHECK(smu.start(IpVersion{13, 0, 0}, kThm13, false, SmuConfig{}, &r) == SmuStep::kStart &&
          r.start.failed_step == amd_fw::SwsmuStartStep::Version);
    CHECK(rig.gpu.live_buffers() == 0 && !smu.running());
    pmfw.if_version = 0x3D;
    // A shutdown temperature of 0: the thermal range is unknown and the start stops at the thermal step.
    put16(pmfw.combo, kPowerplayShutdownOffset, 0);
    CHECK(smu.start(IpVersion{13, 0, 0}, kThm13, false, SmuConfig{}, &r) == SmuStep::kStart &&
          r.start.failed_step == amd_fw::SwsmuStartStep::Thermal);
    CHECK(rig.gpu.live_buffers() == 0);
    put16(pmfw.combo, kPowerplayShutdownOffset, kShutdown);
    // And then it starts.
    CHECK(smu.start(IpVersion{13, 0, 0}, kThm13, false, SmuConfig{}, &r) == SmuStep::kNone);
    smu.stop();
  }
  {
    // An allocation failure at every index (the device's buffers): kOutOfMemory and nothing left behind; the run after succeeds.
    SwsmuRig rig(amd_fw::Chip::Other, amd_fw::ip(13, 0, 0));
    AmdNavi3xSmu smu(rig.gpu, rig.time, g_alloc);
    Pmfw pmfw(rig, smu, 0x3D);
    pmfw.combo = make_combo(rig.traits.backend, 0);
    for (int at = 0; at < 2; ++at) {
      rig.gpu.fail_allocations_after = at;
      SmuReport r;
      CHECK(smu.start(IpVersion{13, 0, 0}, kThm13, false, SmuConfig{}, &r) == SmuStep::kOutOfMemory);
      CHECK(rig.gpu.live_buffers() == 0 && !smu.prepared());
    }
    rig.gpu.fail_allocations_after = -1;
    CHECK(smu.start(IpVersion{13, 0, 0}, kThm13, false, SmuConfig{}, nullptr) == SmuStep::kNone);
    smu.stop();
    CHECK(rig.gpu.live_buffers() == 0);
  }
  {
    // An allocation failure of the unit's own objects at every index (mailbox, control, power-play copy, thermal, MP1 interrupt,
    // starter): kOutOfMemory, nothing left behind.
    SwsmuRig rig(amd_fw::Chip::Other, amd_fw::ip(13, 0, 0));
    AmdNavi3xSmu smu(rig.gpu, rig.time, g_alloc);
    Pmfw pmfw(rig, smu, 0x3D);
    pmfw.combo = make_combo(rig.traits.backend, 0);
    int failures = 0;
    for (uint32_t n = 0; n < 32; ++n) {
      const uint64_t before = g_alloc.live_heap_allocations();
      g_alloc.fail_after(n);
      SmuReport r;
      const SmuStep step = smu.start(IpVersion{13, 0, 0}, kThm13, false, SmuConfig{}, &r);
      g_alloc.clear_failures();
      if (step == SmuStep::kNone) {
        smu.stop();
        break;
      }
      ++failures;
      CHECK(step == SmuStep::kOutOfMemory);
      CHECK(rig.gpu.live_buffers() == 0 && g_alloc.live_heap_allocations() == before && !smu.prepared());
    }
    CHECK(failures >= 6);
    CHECK(rig.gpu.live_buffers() == 0);
  }
  {
    // The PMFW gone between suspend and resume.
    SwsmuRig rig(amd_fw::Chip::Other, amd_fw::ip(13, 0, 0));
    AmdNavi3xSmu smu(rig.gpu, rig.time, g_alloc);
    Pmfw pmfw(rig, smu, 0x3D);
    pmfw.combo = make_combo(rig.traits.backend, 0);
    CHECK(smu.start(IpVersion{13, 0, 0}, kThm13, false, SmuConfig{}) == SmuStep::kNone);
    CHECK(smu.suspend() == SmuStatus::Ok);
    rig.gpu.smn[amd_fw::mp1_smn(rig.traits.firmware_flags)] = 0;
    SmuReport r;
    CHECK(smu.resume(&r) == SmuStep::kNotRunning && rig.gpu.live_buffers() == 0 && !smu.prepared());
  }
  CHECK(strcmp(smu_step_name(SmuStep::kPowerplay), "power-play table") == 0);
}

// --- resets ---------------------------------------------------------------------------------------------------------------------------

constexpr uint32_t kMemsizeWord = 0x0DE3;

struct Host final : IResetHost {
  std::vector<std::string> log;
  void set_engine_hung_flag(bool h) override { log.push_back(h ? "hung" : "unhung"); }
  bool save_pci_config() override {
    log.push_back("save");
    return true;
  }
  bool restore_pci_config() override {
    log.push_back("restore");
    return true;
  }
  void set_bus_master(bool enabled) override { log.push_back(enabled ? "bm on" : "bm off"); }
  bool wait_psp_bootloader() override {
    log.push_back("bootloader");
    return true;
  }
};

void test_reset() {
  {
    // Navi 31 before anything else (7.2 step 6): prepare only, then mode 1 through the debug mailbox: message 2 in C2PMSG_75, parameter
    // 0 in C2PMSG_53, C2PMSG_54 cleared (FirmwarePspSmu 6.6, 15.9).
    SwsmuRig rig(amd_fw::Chip::Other, amd_fw::ip(13, 0, 0));
    AmdNavi3xSmu smu(rig.gpu, rig.time, g_alloc);
    CHECK(smu.prepare(IpVersion{13, 0, 0}, false) == SmuStep::kNone && smu.prepared() && !smu.running());
    amd_core::AmdCoreMmio mmio(rig.gpu.mmio, rig.time);
    Host host;
    int reads = 0;
    rig.gpu.mmio.define(uint64_t{kMemsizeWord} * 4).on_read([&](uint64_t) -> uint64_t { return ++reads <= 5 ? 0xFFFFFFFFu : 0x6000u; });
    const uint64_t c2pmsg75 = 4 * (uint64_t{amd_fw_test::kRigMp1Seg0} + 0x28B);
    uint32_t debug_message = 0;
    rig.gpu.mmio.define(c2pmsg75).on_write([&](uint64_t v) { debug_message = static_cast<uint32_t>(v); });
    ResetReport report;
    CHECK(smu.reset(amd_core::ResetMethod::kMode1, false, mmio, host, kMemsizeWord, &report) == ResetStatus::kOk);
    CHECK(debug_message == amd_fw::kDebugMessageMode1Reset && report.smu == SmuStatus::Ok && !report.through_psp);
    CHECK(rig.fw->sent.empty());   // nothing through the message mailbox
    CHECK(host.log.size() == 6 && host.log.front() == "hung" && host.log.back() == "unhung");
    // Mode 2 is not a method of the discrete chips' back end: GfxDeviceDriverReset is absent and nothing is reset.
    CHECK(smu.reset(amd_core::ResetMethod::kPci, false, mmio, host, kMemsizeWord, &report) == ResetStatus::kNotSupported);
    // BACO needs BIOS_SCRATCH_0.
    CHECK(smu.reset(amd_core::ResetMethod::kBaco, false, mmio, host, kMemsizeWord, &report) == ResetStatus::kNotSupported);
  }
  {
    // Navi 33 running: Mode1Reset through the message mailbox; the SMU must start again afterwards.
    SwsmuRig rig(amd_fw::Chip::Other, amd_fw::ip(13, 0, 7));
    AmdNavi3xSmu smu(rig.gpu, rig.time, g_alloc);
    Pmfw pmfw(rig, smu, 0x35);
    pmfw.combo = make_combo(rig.traits.backend, 0);
    CHECK(smu.start(IpVersion{13, 0, 7}, IpVersion{}, false, SmuConfig{}) == SmuStep::kNone);
    amd_core::AmdCoreMmio mmio(rig.gpu.mmio, rig.time);
    rig.gpu.mmio.define(uint64_t{kMemsizeWord} * 4).on_read([](uint64_t) -> uint64_t { return 0x2000u; });
    Host host;
    rig.fw->sent.clear();
    CHECK(smu.prepare_for_reset() == SmuStatus::Ok || smu.prepare_for_reset() == SmuStatus::NotSupported);
    CHECK(smu.reset(amd_core::ResetMethod::kMode1, false, mmio, host, kMemsizeWord) == ResetStatus::kOk);
    CHECK(count(rig, Message::Mode1Reset) == 1 && !smu.running() && smu.prepared());
    SmuReport r;
    CHECK(smu.start(IpVersion{13, 0, 7}, IpVersion{}, false, SmuConfig{}, &r) == SmuStep::kNone);
    smu.stop();
    CHECK(rig.gpu.live_buffers() == 0);
  }
  {
    // Phoenix: mode 2 (GfxDeviceDriverReset 2) keeps the SMU running.
    SwsmuRig rig(amd_fw::Chip::Other, amd_fw::ip(13, 0, 4), true);
    AmdNavi3xSmu smu(rig.gpu, rig.time, g_alloc);
    uint32_t if_version = 0;
    for (uint32_t i = 0; i < 0x10000; ++i) {
      if (amd_fw::check_driver_if_version(rig.traits.backend, i) != amd_fw::IfVersionCheck::Mismatch) {
        if_version = i;
        break;
      }
    }
    Pmfw pmfw(rig, smu, if_version);
    CHECK(smu.start(IpVersion{13, 0, 4}, IpVersion{}, true, SmuConfig{}) == SmuStep::kNone);
    amd_core::AmdCoreMmio mmio(rig.gpu.mmio, rig.time);
    Host host;
    rig.fw->sent.clear();
    CHECK(smu.reset(amd_core::ResetMethod::kMode2, false, mmio, host, kMemsizeWord) == ResetStatus::kOk);
    CHECK(in_order(rig, {rig.msg(Message::GfxDeviceDriverReset, 2)}) && smu.running());
    smu.stop();
  }
}

// The block of the sequencer: sw_init prepares, hw_init starts, suspend / resume / hw_fini pass through; a bad MP1 fails sw_init.
void test_block() {
  SwsmuRig rig(amd_fw::Chip::Other, amd_fw::ip(13, 0, 0));
  AmdNavi3xSmu smu(rig.gpu, rig.time, g_alloc);
  Pmfw pmfw(rig, smu, 0x3D);
  pmfw.combo = make_combo(rig.traits.backend, kPlatformCapBaco);
  SmuBlockConfig config;
  config.mp1 = IpVersion{13, 0, 0};
  config.thm = kThm13;
  AmdNavi3xSmuBlock block(smu, config);
  CHECK(block.group() == amd_core::BlockGroup::kSmu);
  CHECK(block.suspend());   // nothing started yet: nothing to do
  CHECK(block.sw_init() && smu.prepared() && !smu.running() && rig.fw->sent.empty());
  CHECK(!block.late_init());
  CHECK(block.hw_init() && smu.running() && block.report().step == SmuStep::kNone);
  CHECK(block.hw_init() && count(rig, Message::EnableAllSmuFeatures) == 1);   // already running: not started twice
  CHECK(block.late_init());
  block.set_clock_gating(true);
  block.set_power_gating(true);
  CHECK(block.suspend() && !smu.running() && block.suspend_status() == SmuStatus::Ok);
  CHECK(block.resume() && smu.running() && count(rig, Message::EnableAllSmuFeatures) == 2);
  block.hw_fini();
  CHECK(!smu.running() && rig.gpu.live_buffers() == 0 && count(rig, Message::PrepareMp1ForUnload) == 1);
  block.sw_fini();
  CHECK(count(rig, Message::PrepareMp1ForUnload) == 1);

  // PMFW not running at hw_init: the block fails and says why; nothing is left.
  SwsmuRig cold(amd_fw::Chip::Other, amd_fw::ip(13, 0, 0));
  AmdNavi3xSmu cold_smu(cold.gpu, cold.time, g_alloc);
  AmdNavi3xSmuBlock cold_block(cold_smu, config);
  CHECK(cold_block.sw_init() && !cold_block.hw_init() && cold_block.report().step == SmuStep::kNotRunning);
  CHECK(cold.gpu.live_buffers() == 0);

  SmuBlockConfig bad = config;
  bad.mp1 = IpVersion{11, 0, 7};
  AmdNavi3xSmuBlock bad_block(cold_smu, bad);
  CHECK(!bad_block.sw_init() && bad_block.report().step == SmuStep::kConfig);
}

}  // namespace

int main() {
  setvbuf(stdout, nullptr, _IONBF, 0);
  test_parse_powerplay();
  test_navi31();
  test_navi33_plain();
  test_apus();
  test_failures();
  test_reset();
  test_block();
  if (g_failed) {
    printf("AmdNavi3xSmuTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi3xSmuTest: all passed\n");
  return 0;
}
