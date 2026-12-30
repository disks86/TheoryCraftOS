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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xSmu.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwSmuPower.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwSmuTables.hpp"

namespace hardware::amd_navi3x {

using amd_fw::SmuStatus;
using amd_fw::swsmu::Backend;
using amd_fw::swsmu::Clock;
using amd_fw::swsmu::Feature;
using amd_fw::swsmu::Message;

const char* powerplay_error_name(PowerplayError error) {
  switch (error) {
    case PowerplayError::kNone: return "none";
    case PowerplayError::kTruncated: return "truncated";
    case PowerplayError::kBadRevision: return "bad format revision";
    case PowerplayError::kBadOffset: return "bad PPTable offset";
    case PowerplayError::kBadBoardTable: return "bad board table";
  }
  return "unknown";
}

const char* smu_step_name(SmuStep step) {
  switch (step) {
    case SmuStep::kNone: return "none";
    case SmuStep::kConfig: return "SMU configuration";
    case SmuStep::kOutOfMemory: return "out of memory";
    case SmuStep::kNotRunning: return "PMFW not running";
    case SmuStep::kTableAddress: return "driver table address";
    case SmuStep::kPowerplay: return "power-play table";
    case SmuStep::kStart: return "SMU bring-up";
    case SmuStep::kNotReady: return "SMU not ready";
  }
  return "unknown";
}

namespace {

constexpr amd_fw::IpVersion fw(IpVersion v) { return amd_fw::ip(v.major, v.minor, v.revision); }

uint16_t le16(ConstByteView b, uint32_t at) { return static_cast<uint16_t>(b[at] | (uint32_t{b[at + 1]} << 8)); }
uint32_t le32(ConstByteView b, uint32_t at) {
  return uint32_t{b[at]} | (uint32_t{b[at + 1]} << 8) | (uint32_t{b[at + 2]} << 16) | (uint32_t{b[at + 3]} << 24);
}

// The discrete back ends carry a power-play table the driver uploads; the APU back ends do not (their firmware owns it).
bool combo_backend(Backend b) { return b == Backend::Smu13_0_0 || b == Backend::Smu13_0_7; }

struct DpmClock {
  Clock clock;
  Feature feature;
};
// 7.3 step 12: the clocks with a DPM feature on the 13.0.0 / 13.0.7 back ends (VCLK / DCLK under the multimedia DPM feature).
constexpr DpmClock kDpmClockList[kDpmClocks] = {
    {Clock::Gfxclk, Feature::DpmGfxclk}, {Clock::Socclk, Feature::DpmSocclk}, {Clock::Uclk, Feature::DpmUclk},
    {Clock::Fclk, Feature::DpmFclk},     {Clock::Vclk, Feature::DpmVclk},     {Clock::Dclk, Feature::DpmDclk},
    {Clock::Dcefclk, Feature::DpmDcefclk},
};

}  // namespace

// --- the combined power-play table --------------------------------------------------------------------------------------------------

PowerplayError parse_powerplay(ConstByteView combo, PowerplayFacts* facts, ByteView pptable) {
  if (combo.size() < kPowerplayHeaderBytes) [[unlikely]] return PowerplayError::kTruncated;
  PowerplayFacts f;
  f.structure_size = le16(combo, 0);
  f.format_revision = combo[2];
  f.content_revision = combo[3];
  f.table_revision = combo[4];
  f.pptable_offset = le16(combo, kPowerplayTableSizeOffset);
  f.platform_caps = le32(combo, kPowerplayCapsOffset);
  f.shutdown_c = le16(combo, kPowerplayShutdownOffset);
  if (f.structure_size < kPowerplayHeaderBytes || f.structure_size > combo.size()) [[unlikely]] return PowerplayError::kTruncated;
  if (f.format_revision != kPowerplayFormatRevision) [[unlikely]] return PowerplayError::kBadRevision;
  // The PPTable_t ends the structure: it starts at table_size and must fit inside the structure size the header gives.
  if (f.pptable_offset < kPowerplayHeaderBytes || f.pptable_offset > f.structure_size ||
      pptable.size() > uint64_t{f.structure_size} - f.pptable_offset) [[unlikely]] {
    return PowerplayError::kBadOffset;
  }
  f.acdc_by_gpio = (f.platform_caps & kPlatformCapHardwareDc) != 0;
  f.baco = (f.platform_caps & kPlatformCapBaco) != 0;
  f.bamaco = f.baco && (f.platform_caps & kPlatformCapMaco) != 0;
  if (!pptable.copy_from(combo.subview(f.pptable_offset, pptable.size()))) [[unlikely]] return PowerplayError::kBadOffset;
  *facts = f;
  return PowerplayError::kNone;
}

PowerplayError apply_board_table(ConstByteView smc_dpm_info, uint32_t board_offset, uint32_t board_bytes, ByteView pptable) {
  if (smc_dpm_info.size() < kAtomTableHeaderBytes || board_bytes > smc_dpm_info.size() - kAtomTableHeaderBytes) [[unlikely]]
    return PowerplayError::kBadBoardTable;
  // The header's own structure size must cover the board table too (a VBIOS table cut short).
  if (le16(smc_dpm_info, 0) < uint64_t{kAtomTableHeaderBytes} + board_bytes) [[unlikely]] return PowerplayError::kBadBoardTable;
  ByteView target;
  if (!pptable.try_subview(board_offset, board_bytes, &target)) [[unlikely]] return PowerplayError::kBadOffset;
  if (!target.copy_from(smc_dpm_info.subview(kAtomTableHeaderBytes, board_bytes))) [[unlikely]] return PowerplayError::kBadBoardTable;
  return PowerplayError::kNone;
}

// --- the SMU ------------------------------------------------------------------------------------------------------------------------

AmdNavi3xSmu::~AmdNavi3xSmu() { release(); }

bool AmdNavi3xSmu::supported_mp1(IpVersion mp1) {
  const amd_fw::IpVersion v = fw(mp1);
  switch (v.packed()) {
    case 0x0D0000: case 0x0D000A: case 0x0D0007:                 // Navi 31 / 32, Navi 33
    case 0x0D0004: case 0x0D000B:                                // Phoenix, Hawk Point
    case 0x0E0000: case 0x0E0001: case 0x0E0004: case 0x0E0005:  // Strix Point, Strix Halo, Krackan
    case 0x0F0000: case 0x0F0005: case 0x0F0009:                 // GC 11.7
      return true;
    default:
      return false;
  }
}

bool AmdNavi3xSmu::has(Message message) const {
  if (!mailbox_) return false;
  return mailbox_->map().messages[static_cast<uint32_t>(message)].number != amd_fw::swsmu::kAbsent;
}

SmuStatus AmdNavi3xSmu::send_if_present(Message message, uint32_t argument) {
  if (!has(message)) return SmuStatus::NotSupported;
  return mailbox_->send(message, argument);
}

SmuStep AmdNavi3xSmu::fail(SmuStep step, SmuReport& r) {
  release();
  r.step = step;
  return step;
}

void AmdNavi3xSmu::interrupts_off() {
  if (thermal_on_ && thermal_) (void)thermal_->disable_interrupts();
  if (thermal_on_ && mp1_interrupt_) (void)mp1_interrupt_->disable();
  thermal_on_ = false;
}

void AmdNavi3xSmu::release_run() {
  interrupts_off();
  metrics_cache_.invalidate();
  running_ = false;
  suspended_ = false;
  starter_.reset();
  mp1_interrupt_.reset();
  thermal_.reset();
  device_.release(driver_table_);
  device_.release(tool_table_);
  driver_table_ = amd_fw::GpuBuffer{};
  tool_table_ = amd_fw::GpuBuffer{};
  pptable_.reset();
  pcie_level_count_ = 0;
  for (DpmClockTable& t : dpm_) t = DpmClockTable{};
  baco_usable_ = false;
}

void AmdNavi3xSmu::release() {
  release_run();
  control_.reset();
  mailbox_.reset();
  has_debug_ = false;
  prepared_ = false;
}

SmuStep AmdNavi3xSmu::prepare(IpVersion mp1, bool apu) {
  if (running_) [[unlikely]] return SmuStep::kNotReady;
  if (prepared_ && mp1.base() == mp1_.base() && apu == apu_) return SmuStep::kNone;
  release();
  if (!supported_mp1(mp1)) [[unlikely]] return SmuStep::kConfig;
  if (!amd_fw::smu_traits(amd_fw::Chip::Other, fw(mp1), apu, &traits_) || traits_.family != amd_fw::SmuFamily::Swsmu ||
      traits_.backend == Backend::Count || traits_.apu != apu) [[unlikely]] {
    return SmuStep::kConfig;
  }
  if (!amd_fw::resolve_mailbox(device_, traits_.mailbox, &mailbox_layout_)) [[unlikely]] return SmuStep::kConfig;
  has_debug_ = traits_.has_debug_mailbox && amd_fw::resolve_mailbox(device_, traits_.debug, &debug_layout_);
  if (traits_.has_debug_mailbox && !has_debug_) [[unlikely]] return SmuStep::kConfig;
  const amd_fw::swsmu::BackendMap& map = amd_fw::swsmu::kBackends[static_cast<uint32_t>(traits_.backend)];
  mailbox_ = UniquePointer<amd_fw::SwsmuMailbox>::make(allocator_, device_.registers(), time_, mailbox_layout_, map);
  if (mailbox_) control_ = UniquePointer<amd_fw::AmdFwSmuControl>::make(allocator_, *mailbox_, fw(mp1), traits_.backend);
  if (!mailbox_ || !control_) [[unlikely]] {
    release();
    return SmuStep::kOutOfMemory;
  }
  mp1_ = mp1;
  apu_ = apu;
  prepared_ = true;
  return SmuStep::kNone;
}

SmuStep AmdNavi3xSmu::read_powerplay(SmuReport& r) {
  // 6.8 step 3 for TABLE_COMBO_PPTABLE, which the generic table list does not name: the transfer, the HDP invalidate, the copy out.
  r.smu = mailbox_->send(Message::TransferTableSmu2Dram, kComboPptableTable);
  if (r.smu != SmuStatus::Ok) [[unlikely]] return SmuStep::kPowerplay;
  device_.hdp_invalidate();
  amd_fw::SmuTableInfo info;
  if (!amd_fw::swsmu_table(traits_.backend, amd_fw::swsmu::Table::Pptable, &info) || info.bytes == 0) [[unlikely]] return SmuStep::kConfig;
  pptable_ = UniquePointer<ByteBuffer>::make(allocator_, allocator_);
  if (!pptable_ || !pptable_->put_zeros(info.bytes)) [[unlikely]] return SmuStep::kOutOfMemory;
  ConstByteView combo;
  if (!ConstByteView(driver_table_.cpu).try_subview(0, kComboPptableBytes, &combo)) [[unlikely]] return SmuStep::kConfig;
  r.powerplay = parse_powerplay(combo, &facts_, pptable_->writable_view());
  if (r.powerplay != PowerplayError::kNone) [[unlikely]] return SmuStep::kPowerplay;
  // The VBIOS board table over the PMFW's (looked up: status file "Open gaps").
  if (!config_.smc_dpm_info.empty()) {
    amd_fw::SmuField board;
    if (!amd_fw::swsmu_table_field(traits_.backend, amd_fw::swsmu::Table::Pptable, "BoardTable", &board)) [[unlikely]] return SmuStep::kConfig;
    r.powerplay = apply_board_table(config_.smc_dpm_info, board.offset, board.element_bytes, pptable_->writable_view());
    if (r.powerplay != PowerplayError::kNone) [[unlikely]] return SmuStep::kPowerplay;
  }
  // The firmware's PCIe table (7.3 step 9): SkuTable.PcieGenSpeed / PcieLaneCount, NUM_LINK_LEVELS entries.
  pcie_level_count_ = 0;
  for (uint32_t level = 0; level < 3; ++level) {
    char gen_path[] = "SkuTable.PcieGenSpeed[0]";
    char lane_path[] = "SkuTable.PcieLaneCount[0]";
    gen_path[sizeof(gen_path) - 3] = static_cast<char>('0' + level);
    lane_path[sizeof(lane_path) - 3] = static_cast<char>('0' + level);
    amd_fw::SmuField gen_field, lane_field;
    int64_t gen = 0, lanes = 0;
    if (!amd_fw::swsmu_table_field(traits_.backend, amd_fw::swsmu::Table::Pptable, StringView(gen_path), &gen_field) ||
        !amd_fw::swsmu_table_field(traits_.backend, amd_fw::swsmu::Table::Pptable, StringView(lane_path), &lane_field) ||
        !amd_fw::read_field(pptable_->view(), gen_field, &gen) || !amd_fw::read_field(pptable_->view(), lane_field, &lanes)) [[unlikely]] {
      return SmuStep::kConfig;
    }
    pcie_levels_[level] = amd_fw::PcieLevel{static_cast<uint8_t>(gen), static_cast<uint8_t>(lanes)};
    ++pcie_level_count_;
  }
  return SmuStep::kNone;
}

SmuStep AmdNavi3xSmu::run_start(SmuReport& r) {
  amd_fw::SwsmuStartConfig c;
  c.apu = apu_;
  c.psp_loaded = config_.psp_loaded;
  c.gfxoff = config_.gfxoff;
  c.scpm = false;   // FirmwarePspSmu 8.8: 13.0.0, 13.0.7 and 13.0.10 never use SCPM; the APU back ends have no power-play table
  c.wbrf = config_.wbrf;
  c.display_driver = config_.display_driver;
  c.acdc_gpio = facts_.acdc_by_gpio;
  c.driver_table = driver_table_;
  c.tool_table_address = tool_table_.valid() ? tool_table_.gpu_address : 0;
  if (pptable_) c.pptable = pptable_->view();
  c.allowed_features = config_.allowed_features;
  if (config_.pcie_cap.generation != 0xFF && pcie_level_count_ != 0) {
    c.pcie_levels = ArrayView<const amd_fw::PcieLevel>(pcie_levels_, pcie_level_count_);
    c.pcie_cap = config_.pcie_cap;
    c.pcie_dpm = config_.pcie_dpm;
  }
  r.smu = starter_->start(c, &r.start);
  report_ = r.start;
  thermal_on_ = r.start.thermal_interrupts || r.start.mp1_interrupt;
  if (r.smu != SmuStatus::Ok) [[unlikely]] return SmuStep::kStart;
  // 15.8: BACO is usable when the platform supports it and, the back end having FEATURE_BACO, that feature is enabled.
  uint8_t bit = 0;
  const bool feature = control_->feature_bit(Feature::Baco, &bit) && bit < 64;
  baco_usable_ = amd_fw::baco_usable(facts_.baco, feature, feature && ((r.start.enabled_features >> bit) & 1) != 0);
  running_ = true;
  suspended_ = false;
  return SmuStep::kNone;
}

SmuStep AmdNavi3xSmu::start(IpVersion mp1, IpVersion thm, bool apu, const SmuConfig& config, SmuReport* report) {
  SmuReport local;
  SmuReport& r = report ? *report : local;
  r = SmuReport{};
  if (running_ || suspended_) [[unlikely]] {
    r.step = SmuStep::kNotReady;
    return r.step;
  }
  SmuStep step = prepare(mp1, apu);
  if (step != SmuStep::kNone) [[unlikely]] return fail(step, r);
  if (config.vcn_instances > kMaxMmInstances || config.jpeg_instances > kMaxMmInstances) [[unlikely]] return fail(SmuStep::kConfig, r);
  config_ = config;
  thm_ = thm;
  facts_ = PowerplayFacts{};
  report_ = amd_fw::SwsmuStartReport{};

  // 7.3 step 2 first, so that a part without a PMFW does not wait for the mailbox.
  if (!amd_fw::pmfw_running(device_, traits_)) [[unlikely]] {
    r.smu = SmuStatus::Failed;
    return fail(SmuStep::kNotRunning, r);
  }
  // 6.8: one driver table as large as the largest table, and the tool table. The 13.0.0 / 13.0.7 table lists end with WIFIBAND, whose
  // WifiBandEntryTable_t the companion does not give: it is transferred only with WBRF, which is therefore refused, and the combined
  // table (0x4000 bytes) stands in as the largest table.
  if (config.wbrf) [[unlikely]] return fail(SmuStep::kConfig, r);
  amd_fw::DriverTablePlan plan;
  const uint64_t runtime_bytes = combo_backend(traits_.backend) ? kComboPptableBytes : 0;
  if (!amd_fw::driver_table_plan(traits_.backend, apu_, runtime_bytes, &plan)) [[unlikely]] return fail(SmuStep::kConfig, r);
  uint64_t table_bytes = plan.bytes;
  if (combo_backend(traits_.backend) && table_bytes < kComboPptableBytes) table_bytes = kComboPptableBytes;
  if (!device_.allocate(table_bytes, amd_fw::kDriverTableAlignment, plan.placement, &driver_table_)) [[unlikely]]
    return fail(SmuStep::kOutOfMemory, r);
  if (plan.has_tool_table) {
    const uint64_t tool = plan.tool_bytes ? plan.tool_bytes : kToolTableBytes;
    if (!device_.allocate(tool, amd_fw::kDriverTableAlignment, amd_fw::Placement::Vram, &tool_table_)) [[unlikely]]
      return fail(SmuStep::kOutOfMemory, r);
  }

  if (combo_backend(traits_.backend)) {
    // The combined table comes from the PMFW through the driver table, so its address goes first (7.3 step 5 sends it again).
    r.smu = mailbox_->set_driver_table(driver_table_.gpu_address);
    if (r.smu != SmuStatus::Ok) [[unlikely]] return fail(SmuStep::kTableAddress, r);
    step = read_powerplay(r);
    if (step != SmuStep::kNone) [[unlikely]] return fail(step, r);
  }

  // The THM interrupts on the discrete chips (the APUs have no power-play table to give the range: status file); the MP1 software
  // interrupt where FirmwarePspSmu documents its registers.
  if (!apu_ && thm.present()) {
    if (const amd_fw::thm::ThmLayout* layout = amd_fw::thm_layout(fw(thm))) {
      thermal_ = UniquePointer<amd_fw::AmdFwThermal>::make(allocator_, device_, *layout);
      if (!thermal_) [[unlikely]] return fail(SmuStep::kOutOfMemory, r);
    }
  }
  amd_fw::RegisterName sw_int, sw_int_ctrl;
  if (amd_fw::mp1_interrupt_registers(fw(mp1), &sw_int, &sw_int_ctrl)) {
    mp1_interrupt_ = UniquePointer<amd_fw::AmdFwMp1Interrupt>::make(allocator_, device_, fw(mp1));
    if (!mp1_interrupt_) [[unlikely]] return fail(SmuStep::kOutOfMemory, r);
  }
  amd_fw::ISwsmuStartHooks& hooks = *this;
  starter_ = UniquePointer<amd_fw::AmdFwSwsmuStart>::make(allocator_, device_, traits_, *control_, hooks, thermal_.get(),
                                                          mp1_interrupt_.get());
  if (!starter_) [[unlikely]] return fail(SmuStep::kOutOfMemory, r);
  step = run_start(r);
  if (step != SmuStep::kNone) [[unlikely]] return fail(step, r);
  return SmuStep::kNone;
}

SmuStatus AmdNavi3xSmu::suspend() {
  if (!running_) [[unlikely]] return SmuStatus::InvalidArgument;
  amd_fw::SuspendInputs in;
  in.mp1 = fw(mp1_);
  in.gc = amd_fw::ip(11, 0, 0);
  in.backend = traits_.backend;
  in.reason = amd_fw::SuspendReason::System;
  in.apu = apu_;
  in.apu_has_imu = apu_;   // every GC 11 APU has an IMU (Navi3x.md 8.3)
  const amd_fw::SuspendPlan plan = amd_fw::suspend_plan(in);
  interrupts_off();
  amd_fw::AmdFwSmuPower power(device_, time_, *control_, nullptr, has_debug_ ? &debug_layout_ : nullptr, config_.bios_scratch0_dword);
  SmuStatus status = SmuStatus::Ok;
  if (plan.features != amd_fw::SuspendFeatures::Keep && has(Message::DisableAllSmuFeatures)) status = power.suspend(plan);
  // The firmware stays loaded; the RLC steps of the plan belong to the GC block (GC 11 APUs have an IMU: no RLC stop).
  running_ = false;
  suspended_ = status == SmuStatus::Ok;
  metrics_cache_.invalidate();
  return status;
}

uint32_t AmdNavi3xSmu::metrics_bytes() const {
  amd_fw::SmuTableInfo info;
  if (traits_.backend == Backend::Count || !amd_fw::swsmu_table(traits_.backend, amd_fw::swsmu::Table::SmuMetrics, &info)) return 0;
  return info.size == amd_fw::SmuTableSize::Fixed ? info.bytes : 0;
}

SmuStatus AmdNavi3xSmu::read_metrics(ByteView out, bool force) {
  const uint32_t bytes = metrics_bytes();
  if (!running_ || !mailbox_ || !driver_table_.valid() || bytes == 0 || out.size() != bytes) [[unlikely]] return SmuStatus::InvalidArgument;
  bool refreshed = false;
  return metrics_cache_.read(*mailbox_, device_, driver_table_.cpu, out, force, &refreshed);
}

SmuStep AmdNavi3xSmu::resume(SmuReport* report) {
  SmuReport local;
  SmuReport& r = report ? *report : local;
  r = SmuReport{};
  if (!suspended_ || !starter_) [[unlikely]] {
    r.step = SmuStep::kNotReady;
    return r.step;
  }
  if (!amd_fw::pmfw_running(device_, traits_)) [[unlikely]] {
    r.smu = SmuStatus::Failed;
    return fail(SmuStep::kNotRunning, r);
  }
  const SmuStep step = run_start(r);
  if (step != SmuStep::kNone) [[unlikely]] return fail(step, r);
  return SmuStep::kNone;
}

void AmdNavi3xSmu::stop() {
  if (running_) {
    interrupts_off();
    // 15.9: before unload. A refusal changes nothing of the teardown.
    (void)send_if_present(Message::PrepareMp1ForUnload, 0);
  }
  release();
}

ResetStatus AmdNavi3xSmu::reset(amd_core::ResetMethod method, bool ras, amd_core::AmdCoreMmio& mmio, IResetHost& host, uint32_t memsize_word,
                                ResetReport* report) {
  if (!prepared_ || !control_) [[unlikely]] return ResetStatus::kNotSupported;
  const bool whole_chip = method == amd_core::ResetMethod::kMode1 || method == amd_core::ResetMethod::kBaco;
  if (!whole_chip && method != amd_core::ResetMethod::kMode2) [[unlikely]] return ResetStatus::kNotSupported;
  if (method == amd_core::ResetMethod::kBaco && config_.bios_scratch0_dword == 0) [[unlikely]] return ResetStatus::kNotSupported;
  if (whole_chip) interrupts_off();   // a mode-2 reset leaves the THM and MP1 interrupts alone
  amd_fw::AmdFwSmuPower power(device_, time_, *control_, nullptr, has_debug_ ? &debug_layout_ : nullptr, config_.bios_scratch0_dword);
  AmdNavi3xReset resetter(mmio, host, &power, nullptr, memsize_word);
  const ResetStatus status = resetter.reset(method, ras, report);
  // A whole-chip reset (mode 1, BACO) restarts the PMFW and loses VRAM: the next message skips the pre-poll, the tables are given back
  // and 7.3 must run again (start()); the mailbox stays. Mode 2 keeps the PMFW running.
  if (whole_chip) {
    mailbox_->firmware_reloaded();
    release_run();
  }
  return status;
}

SmuStatus AmdNavi3xSmu::prepare_for_reset() {
  if (!prepared_) [[unlikely]] return SmuStatus::InvalidArgument;
  return send_if_present(Message::PrepareMp1ForReset, 0);
}

SmuStatus AmdNavi3xSmu::set_gfxoff(bool allow) {
  if (!running_) [[unlikely]] return SmuStatus::InvalidArgument;
  if (!amd_fw::AmdFwSmuControl::gfxoff_by_message(fw(mp1_))) [[unlikely]] return SmuStatus::NotSupported;
  return control_->set_gfxoff(allow);
}

SmuStatus AmdNavi3xSmu::handle_mp1_event(uint32_t context_id) {
  if (!running_) [[unlikely]] return SmuStatus::InvalidArgument;
  // The fan-abnormal offset of the power-play table (SkuTable.FanAbnormalTempLimitOffset); 0 on a table without it (the APUs).
  int64_t offset = 0;
  amd_fw::SmuField field;
  if (pptable_ && amd_fw::swsmu_table_field(traits_.backend, amd_fw::swsmu::Table::Pptable, "SkuTable.FanAbnormalTempLimitOffset", &field) &&
      !amd_fw::read_field(pptable_->view(), field, &offset)) [[unlikely]] {
    return SmuStatus::InvalidArgument;
  }
  if (mp1_interrupt_) {
    const amd_fw::ThermalStatus ack = mp1_interrupt_->ack();
    if (ack != amd_fw::ThermalStatus::Ok) [[unlikely]] return SmuStatus::Failed;
  }
  return starter_->handle_mp1_event(amd_fw::decode_mp1_context(context_id), static_cast<int32_t>(offset));
}

const DpmClockTable* AmdNavi3xSmu::dpm_table(Clock clock) const {
  for (const DpmClockTable& t : dpm_) {
    if (t.count != 0 && t.clock == clock) return &t;
  }
  return nullptr;
}

// --- hooks --------------------------------------------------------------------------------------------------------------------------

SmuStatus AmdNavi3xSmu::apu_power_up(amd_fw::AmdFwSmuControl& control) {
  amd_fw::SwsmuMailbox& mb = control.mailbox();
  SmuStatus status = SmuStatus::Ok;
  // VCN: each instance that is not harvested, argument instance << 16. The MP1 14 APUs name the instances (PowerUpVcn0 / 1).
  const bool per_instance_vcn = has(Message::PowerUpVcn0);
  for (uint32_t i = 0; i < config_.vcn_instances; ++i) {
    if ((config_.vcn_harvest >> i) & 1) continue;
    const Message m = per_instance_vcn ? (i == 0 ? Message::PowerUpVcn0 : Message::PowerUpVcn1) : Message::PowerUpVcn;
    if (!has(m)) continue;
    if ((status = mb.send(m, i << 16)) != SmuStatus::Ok) [[unlikely]] return status;
  }
  // JPEG: MP1 13 powers every JPEG with one PowerUpJpeg 0; MP1 14 names instance 0 and (14.0.1 only) instance 1; MP1 15 sends
  // PowerUpJpeg with instance << 16 for each one.
  if (config_.jpeg_instances != 0) {
    if (mp1_.major == 13) {
      if ((status = send_if_present(Message::PowerUpJpeg, 0)) != SmuStatus::Ok && status != SmuStatus::NotSupported) [[unlikely]]
        return status;
    } else {
      const bool per_instance_jpeg = has(Message::PowerUpJpeg0);
      for (uint32_t i = 0; i < config_.jpeg_instances; ++i) {
        if ((config_.jpeg_harvest >> i) & 1) continue;
        Message m = Message::PowerUpJpeg;
        if (per_instance_jpeg) {
          if (i == 1 && !(mp1_.major == 14 && mp1_.minor == 0 && mp1_.revision == 1)) continue;
          m = i == 0 ? Message::PowerUpJpeg0 : Message::PowerUpJpeg1;
        }
        if (!has(m)) continue;
        if ((status = mb.send(m, i << 16)) != SmuStatus::Ok) [[unlikely]] return status;
      }
    }
  }
  // UMSCH where the back end has it (MP1 14 and 15).
  if ((status = send_if_present(Message::PowerUpUmsch, 0)) != SmuStatus::Ok && status != SmuStatus::NotSupported) [[unlikely]] return status;
  // MALL on Strix Halo (MP1 14.0.1): driver control, then out of power gating (the default "always on" configuration).
  if (mp1_.major == 14 && mp1_.minor == 0 && mp1_.revision == 1) {
    if ((status = send_if_present(Message::MALLPowerController, 1)) != SmuStatus::Ok) [[unlikely]] return status;
    if ((status = send_if_present(Message::MALLPowerState, 0)) != SmuStatus::Ok) [[unlikely]] return status;
  }
  return SmuStatus::Ok;
}

SmuStatus AmdNavi3xSmu::build_dpm_tables(amd_fw::AmdFwSmuControl& control, uint64_t enabled_features) {
  uint32_t index = 0;
  for (const DpmClock& entry : kDpmClockList) {
    DpmClockTable& table = dpm_[index++];
    table = DpmClockTable{};
    if (apu_) continue;   // the APUs report their levels through the DPMCLOCKS table (status file)
    uint8_t bit = 0;
    uint32_t id = 0;
    if (!control.feature_bit(entry.feature, &bit) || bit >= 64 || control.clock_id(entry.clock, &id) != SmuStatus::Ok) continue;
    if (((enabled_features >> bit) & 1) == 0) continue;   // DPM off for this clock: no levels
    uint32_t count = 0;
    bool fine = false;
    SmuStatus status = control.dpm_level_count(entry.clock, &count, &fine);
    if (status != SmuStatus::Ok) [[unlikely]] return status;
    if (count == 0 || (!fine && count > kMaxDpmLevels)) [[unlikely]] return SmuStatus::InvalidArgument;
    if (fine) {
      if ((status = control.dpm_frequency(entry.clock, 0, &table.mhz[0])) != SmuStatus::Ok) [[unlikely]] return status;
      if ((status = control.dpm_frequency(entry.clock, count - 1, &table.mhz[1])) != SmuStatus::Ok) [[unlikely]] return status;
      table.count = 2;
    } else {
      for (uint32_t level = 0; level < count; ++level) {
        if ((status = control.dpm_frequency(entry.clock, level, &table.mhz[level])) != SmuStatus::Ok) [[unlikely]] return status;
      }
      table.count = count;
    }
    table.clock = entry.clock;
    table.fine_grained = fine;
  }
  return SmuStatus::Ok;
}

bool AmdNavi3xSmu::thermal_range(int32_t* minimum_c, int32_t* shutdown_c) {
  // The SMU 13 table gives the software shutdown temperature and no lower limit, so the low threshold is 0 (14.2 step 1: max(0,
  // minimum)). A table without a shutdown temperature leaves the range unknown.
  if (facts_.shutdown_c == 0) [[unlikely]] return false;
  *minimum_c = 0;
  *shutdown_c = facts_.shutdown_c;
  return true;
}

}  // namespace hardware::amd_navi3x
