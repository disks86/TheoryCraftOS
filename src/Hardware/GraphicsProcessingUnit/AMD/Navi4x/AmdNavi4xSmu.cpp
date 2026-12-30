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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xSmu.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::amd_navi4x {

namespace {

using amd_fw::SmuStatus;
using amd_fw::swsmu::Clock;
using amd_fw::swsmu::Feature;
using amd_fw::swsmu::Message;

constexpr uint64_t kPage = kGpuPageBytes;
constexpr uint64_t kToolTableBytes = 0x19000;   // SMU14_TOOL_SIZE (FirmwarePspSmu.md 6.8)

constexpr uint64_t page_round(uint64_t bytes) { return (bytes + kPage - 1) & ~(kPage - 1); }

amd_fw::IpVersion fw(IpVersion v) { return amd_fw::IpVersion{v.major, v.minor, v.revision}; }
bool supported_mp1(IpVersion mp1) { return mp1.major == 14 && mp1.minor == 0 && (mp1.revision == 2 || mp1.revision == 3); }

// The 15.7 DPM tables: each clock and the feature whose state decides whether it has levels (the 14.0.2 back end's feature map).
struct DpmClock {
  Clock clock;
  Feature feature;
};
constexpr DpmClock kDpmClockList[kDpmClocks] = {
    {Clock::Gfxclk, Feature::DpmGfxclk}, {Clock::Socclk, Feature::DpmSocclk}, {Clock::Uclk, Feature::DpmUclk},
    {Clock::Fclk, Feature::DpmFclk},     {Clock::Vclk, Feature::MmDpmPg},     {Clock::Dclk, Feature::MmDpmPg},
    {Clock::Dcefclk, Feature::DpmDcefclk},
};

}  // namespace

// --- AmdNavi4xSmuDevice -------------------------------------------------------------------------------------------------------------------

AmdNavi4xSmuDevice::~AmdNavi4xSmuDevice() {
  kernel::ScopedMutex guard(lock_);
  for (Slot& slot : slots_) {
    if (slot.live) (void)vram_.release(slot.offset);
    slot = Slot();
  }
}

void AmdNavi4xSmuDevice::write_out(const Slot& slot) {
  ByteReader reader(slot.copy->view());
  for (uint64_t at = 0; at < slot.bytes; at += 4) aperture_.write32(slot.offset + at, reader.le32());
}

void AmdNavi4xSmuDevice::read_back(Slot& slot) {
  ByteWriter writer(slot.copy->writable_view());
  for (uint64_t at = 0; at < slot.bytes; at += 4) writer.le32(aperture_.read32(slot.offset + at));
}

void AmdNavi4xSmuDevice::hdp_flush() {
  {
    kernel::ScopedMutex guard(lock_);
    for (const Slot& slot : slots_) {
      if (slot.live) write_out(slot);
    }
  }
  base_.hdp_flush();   // the BAR writes reach video memory through the HDP
}

void AmdNavi4xSmuDevice::hdp_invalidate() {
  base_.hdp_invalidate();
  kernel::ScopedMutex guard(lock_);
  for (Slot& slot : slots_) {
    if (slot.live) read_back(slot);
  }
}

bool AmdNavi4xSmuDevice::allocate(uint64_t bytes, uint64_t alignment, amd_fw::Placement placement, amd_fw::GpuBuffer* out) {
  if (placement == amd_fw::Placement::Gtt) return base_.allocate(bytes, alignment, placement, out);
  *out = amd_fw::GpuBuffer();
  if (alignment < kPage) alignment = kPage;
  if (bytes == 0 || (alignment & (alignment - 1)) != 0 || bytes > aperture_.length()) [[unlikely]] return false;
  const uint64_t rounded = page_round(bytes);

  kernel::ScopedMutex guard(lock_);
  uint64_t index = 0;
  while (index < kMaxVramBuffers && slots_[index].live) ++index;
  if (index == kMaxVramBuffers) [[unlikely]] return false;
  Slot& slot = slots_[index];
  slot.copy = UniquePointer<ByteBuffer>::make(allocator_, allocator_);
  if (!slot.copy || !slot.copy->put_zeros(rounded)) [[unlikely]] {
    slot = Slot();
    return false;
  }
  const Optional<uint64_t> offset = vram_.allocate(rounded, alignment);
  const uint64_t length = aperture_.length();
  if (!offset.has_value() || offset.value() > length || rounded > length - offset.value()) [[unlikely]] {
    if (offset.has_value()) (void)vram_.release(offset.value());   // outside the CPU-visible window
    slot = Slot();
    return false;
  }
  slot.offset = offset.value();
  slot.bytes = rounded;
  slot.live = true;
  for (uint64_t at = 0; at < rounded; at += 4) aperture_.write32(slot.offset + at, 0);
  out->cpu = slot.copy->writable_view().first(bytes);
  out->gpu_address = plan_.mc_address(slot.offset);
  out->vram_physical = plan_.physical(slot.offset);
  out->in_vram = true;
  out->cookie = kVramCookie | index;
  return true;
}

void AmdNavi4xSmuDevice::release(amd_fw::GpuBuffer& buffer) {
  if (!buffer.valid()) return;
  if ((buffer.cookie & kVramCookie) == 0) {
    base_.release(buffer);
    return;
  }
  const uint64_t index = buffer.cookie & ~kVramCookie;
  {
    kernel::ScopedMutex guard(lock_);
    if (index < kMaxVramBuffers && slots_[index].live) {
      (void)vram_.release(slots_[index].offset);
      slots_[index] = Slot();
    }
  }
  buffer = amd_fw::GpuBuffer();
}

bool AmdNavi4xSmuDevice::read_vram(const amd_fw::GpuBuffer& buffer, uint64_t offset, ByteView out) {
  if ((buffer.cookie & kVramCookie) == 0) [[unlikely]] return false;
  const uint64_t index = buffer.cookie & ~kVramCookie;
  kernel::ScopedMutex guard(lock_);
  if (index >= kMaxVramBuffers || !slots_[index].live) [[unlikely]] return false;
  const Slot& slot = slots_[index];
  if (offset > slot.bytes || out.size() > slot.bytes - offset || (offset & 3) != 0) [[unlikely]] return false;
  ByteView copy = slot.copy->writable_view();
  uint64_t at = 0;
  for (; at + 4 <= out.size(); at += 4) {
    const uint32_t value = aperture_.read32(slot.offset + offset + at);
    for (uint32_t b = 0; b < 4; ++b) out[at + b] = copy[offset + at + b] = static_cast<uint8_t>(value >> (8 * b));
  }
  if (at < out.size()) {   // a partial last dword (the buffer is page rounded, so the whole dword is inside it)
    const uint32_t value = aperture_.read32(slot.offset + offset + at);
    for (uint32_t b = 0; at + b < out.size(); ++b) out[at + b] = copy[offset + at + b] = static_cast<uint8_t>(value >> (8 * b));
  }
  return true;
}

uint32_t AmdNavi4xSmuDevice::live_vram_buffers() const {
  kernel::ScopedMutex guard(lock_);
  uint32_t n = 0;
  for (const Slot& slot : slots_) n += slot.live ? 1u : 0u;
  return n;
}

bool AmdNavi4xSmuDevice::allocate_device_only(uint64_t bytes, uint64_t alignment, uint64_t* offset, uint64_t* address) {
  if (bytes == 0 || alignment < kPage || (alignment & (alignment - 1)) != 0) [[unlikely]] return false;
  const Optional<uint64_t> at = vram_.allocate(page_round(bytes), alignment);
  if (!at.has_value()) [[unlikely]] return false;
  *offset = at.value();
  *address = plan_.mc_address(at.value());
  return true;
}

// --- 15.7 combined power-play table -------------------------------------------------------------------------------------------------------

const char* powerplay_error_name(PowerplayError error) {
  switch (error) {
    case PowerplayError::kNone: return "none";
    case PowerplayError::kTruncated: return "truncated power-play table";
    case PowerplayError::kBadPptable: return "power-play table without the fields the driver reads";
  }
  return "?";
}

PowerplayError parse_powerplay(ConstByteView combo, PowerplayFacts* facts, ByteView pptable) {
  using namespace smu14;
  static_assert(kSmcPptableOffset + kSmcPptableBytes == kPowerplayTableBytes, "smc_pptable ends the packed table");
  if (combo.size() < kPowerplayTableBytes || pptable.size() != kPptableBytes) [[unlikely]] return PowerplayError::kTruncated;
  ByteReader header(combo);
  const uint16_t structure_size = header.le16();
  if (structure_size < kPowerplayTableBytes || structure_size > combo.size()) [[unlikely]] return PowerplayError::kTruncated;

  PowerplayFacts f;
  f.structure_size = structure_size;
  f.table_revision = combo[kTableRevisionOffset];
  ByteReader caps(combo.subview(kPlatformCapsOffset, kPlatformCapsBytes));
  f.platform_caps = caps.le32();
  ByteReader shutdown(combo.subview(kSoftwareShutdownTempOffset, kSoftwareShutdownTempBytes));
  f.shutdown_c = shutdown.le16();
  f.acdc_by_gpio = (f.platform_caps & kPpPlatformCapHardwaredc) != 0;
  f.baco = (f.platform_caps & kPpPlatformCapBaco) != 0;
  f.bamaco = f.baco && (f.platform_caps & kPpPlatformCapMaco) != 0;

  // The embedded PPTable_t, read through the companion layouts of FirmwarePspSmu (the same structure, 4468 bytes in both).
  const ConstByteView embedded = combo.subview(kSmcPptableOffset, kSmcPptableBytes);
  const amd_fw::swsmu::Backend backend = amd_fw::swsmu::Backend::Smu14_0_2;
  amd_fw::SmuField min_mask, max_mask, features;
  if (!amd_fw::swsmu_table_field(backend, amd_fw::swsmu::Table::Pptable, "SkuTable.OverDriveLimitsBasicMin.FeatureCtrlMask", &min_mask) ||
      !amd_fw::swsmu_table_field(backend, amd_fw::swsmu::Table::Pptable, "SkuTable.OverDriveLimitsBasicMax.FeatureCtrlMask", &max_mask) ||
      !amd_fw::swsmu_table_field(backend, amd_fw::swsmu::Table::Pptable, "PFE_Settings.FeaturesToRun[0]", &features)) [[unlikely]]
    return PowerplayError::kBadPptable;
  int64_t min_value = 0, max_value = 0, run = 0;
  if (!amd_fw::read_field(embedded, min_mask, &min_value) || !amd_fw::read_field(embedded, max_mask, &max_value) ||
      !amd_fw::read_field(embedded, features, &run)) [[unlikely]]
    return PowerplayError::kBadPptable;
  f.overdrive = min_value != 0 && max_value != 0;
  static_assert(kFeatureFanControlBit < 32, "FEATURE_FAN_CONTROL is in FeaturesToRun[0]");
  f.fan_control = ((static_cast<uint64_t>(run) >> kFeatureFanControlBit) & 1) != 0;

  if (!pptable.copy_from(embedded)) [[unlikely]] return PowerplayError::kTruncated;
  *facts = f;
  return PowerplayError::kNone;
}

// --- AmdNavi4xSmu --------------------------------------------------------------------------------------------------------------------------

const char* smu_step_name(SmuStep step) {
  switch (step) {
    case SmuStep::kNone: return "none";
    case SmuStep::kConfig: return "SMU version not driven by this unit";
    case SmuStep::kOutOfMemory: return "out of memory for the SMU tables";
    case SmuStep::kNotRunning: return "SMU firmware not running";
    case SmuStep::kTableAddress: return "SMU driver table address";
    case SmuStep::kPowerplay: return "SMU power-play table";
    case SmuStep::kStart: return "SMU bring-up";
    case SmuStep::kNotReady: return "SMU not ready";
  }
  return "?";
}

SmuStep AmdNavi4xSmu::fail(SmuStep step, SmuStartReport& r) {
  release();
  r.step = step;
  return step;
}

SmuStep AmdNavi4xSmu::build(IpVersion mp1) {
  if (prepared_ && mp1.base() == mp1_.base()) return SmuStep::kNone;
  release();
  if (!supported_mp1(mp1)) [[unlikely]] return SmuStep::kConfig;
  if (!amd_fw::smu_traits(amd_fw::Chip::Other, fw(mp1), false, &traits_) || traits_.backend != amd_fw::swsmu::Backend::Smu14_0_2 ||
      !traits_.has_debug_mailbox) [[unlikely]]
    return SmuStep::kConfig;
  if (!amd_fw::resolve_mailbox(device_, traits_.mailbox, &mailbox_layout_) || !amd_fw::resolve_mailbox(device_, traits_.debug, &debug_layout_))
      [[unlikely]]
    return SmuStep::kConfig;   // no MP1 segment in the discovery table
  const amd_fw::swsmu::BackendMap& map = amd_fw::swsmu::kBackends[static_cast<uint32_t>(traits_.backend)];
  mailbox_ = UniquePointer<amd_fw::SwsmuMailbox>::make(allocator_, device_.registers(), time_, mailbox_layout_, map);
  if (mailbox_) control_ = UniquePointer<amd_fw::AmdFwSmuControl>::make(allocator_, *mailbox_, fw(mp1), traits_.backend);
  if (!mailbox_ || !control_) [[unlikely]] {
    release();
    return SmuStep::kOutOfMemory;
  }
  mp1_ = mp1;
  prepared_ = true;
  return SmuStep::kNone;
}

SmuStep AmdNavi4xSmu::prepare(IpVersion mp1) {
  if (running_) [[unlikely]] return SmuStep::kNotReady;
  return build(mp1);
}

void AmdNavi4xSmu::release() {
  if (thermal_on_ && thermal_) (void)thermal_->disable_interrupts();
  thermal_on_ = false;
  running_ = false;
  starter_.reset();
  thermal_.reset();
  control_.reset();
  mailbox_.reset();
  device_.release(driver_table_);
  if (tool_placed_) device_.release_device_only(tool_offset_);
  tool_placed_ = false;
  tool_offset_ = tool_address_ = 0;
  pptable_.reset();
  metrics_.reset();
  metrics_valid_ = false;
  for (DpmClockTable& table : dpm_) table = DpmClockTable();
  prepared_ = false;
}

SmuStep AmdNavi4xSmu::read_powerplay(SmuStartReport& r) {
  // FirmwarePspSmu 6.8 step 3 for TABLE_COMBO_PPTABLE, which the generic table list does not name: the transfer, then the table read
  // through the BAR. HDP 7.0 has no read cache, so the read needs no invalidate first (AmdNavi4xFwDevice::hdp_invalidate).
  r.smu = mailbox_->send(Message::TransferTableSmu2Dram, smu14::kTableComboPptable);
  if (r.smu != SmuStatus::Ok) [[unlikely]] return SmuStep::kPowerplay;
  UniquePointer<ByteBuffer> combo = UniquePointer<ByteBuffer>::make(allocator_, allocator_);
  if (!combo || !combo->put_zeros(driver_table_.cpu.size())) [[unlikely]] return SmuStep::kOutOfMemory;
  if (!device_.read_vram(driver_table_, 0, combo->writable_view())) [[unlikely]] return SmuStep::kPowerplay;
  pptable_ = UniquePointer<ByteBuffer>::make(allocator_, allocator_);
  if (!pptable_ || !pptable_->put_zeros(smu14::kPptableBytes)) [[unlikely]] return SmuStep::kOutOfMemory;
  r.powerplay = parse_powerplay(combo->view(), &facts_, pptable_->writable_view());
  if (r.powerplay != PowerplayError::kNone) [[unlikely]] return SmuStep::kPowerplay;
  return SmuStep::kNone;
}

SmuStep AmdNavi4xSmu::start(IpVersion mp1, IpVersion thm, const SmuConfig& config, SmuStartReport* report) {
  SmuStartReport local;
  SmuStartReport& r = report ? *report : local;
  r = SmuStartReport();
  if (running_) [[unlikely]] {
    r.step = SmuStep::kNotReady;
    return r.step;
  }
  SmuStep step = build(mp1);
  if (step != SmuStep::kNone) [[unlikely]] return fail(step, r);
  config_ = config;
  thm_ = thm;
  facts_ = PowerplayFacts();
  report_ = amd_fw::SwsmuStartReport();

  // 7.3 step 2 first, so that a card without PMFW does not wait for the mailbox.
  if (!amd_fw::pmfw_running(device_, traits_)) [[unlikely]] {
    r.smu = SmuStatus::Failed;
    return fail(SmuStep::kNotRunning, r);
  }
  // The driver table (one buffer, as large as the largest table: the 0x4000-byte combined table) and the tool table, both VRAM only.
  amd_fw::DriverTablePlan plan;
  if (!amd_fw::driver_table_plan(traits_.backend, false, 0, &plan)) [[unlikely]] return fail(SmuStep::kConfig, r);
  if (!device_.allocate(plan.bytes, amd_fw::kDriverTableAlignment, plan.placement, &driver_table_)) [[unlikely]]
    return fail(SmuStep::kOutOfMemory, r);
  if (plan.has_tool_table) {
    if (!device_.allocate_device_only(plan.tool_bytes ? plan.tool_bytes : kToolTableBytes, kPage, &tool_offset_, &tool_address_)) [[unlikely]]
      return fail(SmuStep::kOutOfMemory, r);
    tool_placed_ = true;
  }
  metrics_ = UniquePointer<ByteBuffer>::make(allocator_, allocator_);
  if (!metrics_) [[unlikely]] return fail(SmuStep::kOutOfMemory, r);

  // 15.7: the combined table comes from the SMU through the driver table, so its address goes first (7.3 step 5 sends it again).
  r.smu = mailbox_->set_driver_table(driver_table_.gpu_address);
  if (r.smu != SmuStatus::Ok) [[unlikely]] return fail(SmuStep::kTableAddress, r);
  step = read_powerplay(r);
  if (step != SmuStep::kNone) [[unlikely]] return fail(step, r);

  const amd_fw::thm::ThmLayout* layout = amd_fw::thm_layout(fw(thm));
  if (layout) {
    thermal_ = UniquePointer<amd_fw::AmdFwThermal>::make(allocator_, device_, *layout);
    if (!thermal_) [[unlikely]] return fail(SmuStep::kOutOfMemory, r);
  }
  // MP1 14.0.2 has no MP1 software-interrupt registers in the document (amd_fw::mp1_interrupt_registers): none is enabled.
  amd_fw::ISwsmuStartHooks& hooks = *this;
  starter_ = UniquePointer<amd_fw::AmdFwSwsmuStart>::make(allocator_, device_, traits_, *control_, hooks, thermal_ ? thermal_.get() : nullptr,
                                                          nullptr);
  if (!starter_) [[unlikely]] return fail(SmuStep::kOutOfMemory, r);

  amd_fw::SwsmuStartConfig c;
  c.apu = false;
  c.psp_loaded = config.psp_loaded;
  c.scpm = config.scpm;
  c.display_driver = config.display_driver;
  c.acdc_gpio = facts_.acdc_by_gpio;
  c.driver_table = driver_table_;
  c.tool_table_address = tool_address_;
  c.pptable = pptable_->view();
  c.allowed_features = config.allowed_features;
  r.smu = starter_->start(c, &r.start);
  report_ = r.start;
  if (r.smu != SmuStatus::Ok) [[unlikely]] return fail(SmuStep::kStart, r);
  thermal_on_ = r.start.thermal_interrupts;

  amd_fw::MetricsSource source;
  source.backend = traits_.backend;
  source.mp1 = fw(mp1);
  source.firmware_version = r.start.smu_version;
  source.driver_if_version = r.start.if_version;
  if (!metrics_reader_.init(source) || !metrics_->put_zeros(metrics_reader_.bytes())) [[unlikely]] {
    r.smu = SmuStatus::NotSupported;
    return fail(SmuStep::kStart, r);
  }
  // 15.8: BACO is usable when the platform supports it and, the back end having FEATURE_BACO, that feature is enabled.
  uint8_t baco_bit = 0;
  const bool baco_feature = control_->feature_bit(Feature::Baco, &baco_bit);
  baco_usable_ = facts_.baco && (!baco_feature || ((r.start.enabled_features >> baco_bit) & 1) != 0);
  bamaco_ = facts_.baco && facts_.bamaco;
  // 15.2: GFXOFF is the PMFW's when FEATURE_GFXOFF is enabled (a back end without the bit has no GFXOFF).
  uint8_t gfxoff_bit = 0;
  gfxoff_feature_ = control_->feature_bit(Feature::Gfxoff, &gfxoff_bit) && ((r.start.enabled_features >> gfxoff_bit) & 1) != 0;
  baco_ = BacoState::kNone;
  running_ = true;
  return SmuStep::kNone;
}

SmuStatus AmdNavi4xSmu::enter_baco(bool audio) {
  if (running_ || baco_ != BacoState::kNone || mp1_.major == 0) [[unlikely]] return SmuStatus::InvalidArgument;
  if (!baco_usable_) [[unlikely]] return SmuStatus::NotSupported;
  // suspend() gave the mailbox back with the rest; only the mailbox is needed (no table, no VRAM buffer).
  if (build(mp1_) != SmuStep::kNone) [[unlikely]] return SmuStatus::Failed;
  const uint32_t sequence = baco_sequence();
  const SmuStatus status = mailbox_->send(audio ? Message::ArmD3 : Message::EnterBaco, sequence);
  if (status != SmuStatus::Ok) [[unlikely]] return status;
  if (!audio) time_.delay_us(kBacoEnterWaitUs);
  baco_ = audio ? BacoState::kArmed : BacoState::kEntered;
  return SmuStatus::Ok;
}

SmuStatus AmdNavi4xSmu::exit_baco(uint32_t bios_scratch0) {
  if (baco_ == BacoState::kNone || !mailbox_) [[unlikely]] return SmuStatus::InvalidArgument;
  if (baco_ == BacoState::kArmed) {
    time_.delay_us(kBacoEnterWaitUs);
    const SmuStatus status = mailbox_->send(Message::ArmD3, kUlpsSequence);
    if (status != SmuStatus::Ok) [[unlikely]] return status;
    baco_ = BacoState::kNone;
    return SmuStatus::Ok;
  }
  driver::IRegisterSpace& registers = device_.registers();
  const uint64_t first = (uint64_t{bios_scratch0} + 6) * 4;   // BIOS_SCRATCH_6, then _7
  if (bios_scratch0 == 0 || first > registers.length() || registers.length() - first < 8) [[unlikely]] return SmuStatus::InvalidArgument;
  const SmuStatus status = mailbox_->send(Message::ExitBaco, 0);
  if (status != SmuStatus::Ok) [[unlikely]] return status;
  registers.write32(first, 0);
  registers.write32(first + 4, 0);
  baco_ = BacoState::kNone;
  return SmuStatus::Ok;
}

SmuStatus AmdNavi4xSmu::set_gfxoff(bool allow) {
  if (!running_ || !mailbox_) [[unlikely]] return SmuStatus::InvalidArgument;
  if (!gfxoff_feature_) [[unlikely]] return SmuStatus::NotSupported;
  return mailbox_->send(allow ? Message::AllowGfxOff : Message::DisallowGfxOff, 0);
}

SmuStatus AmdNavi4xSmu::apu_power_up(amd_fw::AmdFwSmuControl&) {
  return SmuStatus::NotSupported;   // never asked: Navi 4x is a discrete GPU (config.apu is false)
}

SmuStatus AmdNavi4xSmu::build_dpm_tables(amd_fw::AmdFwSmuControl& control, uint64_t enabled_features) {
  uint32_t index = 0;
  for (const DpmClock& entry : kDpmClockList) {
    DpmClockTable& table = dpm_[index++];
    table = DpmClockTable();
    uint8_t bit = 0;
    uint32_t id = 0;
    if (!control.feature_bit(entry.feature, &bit) || control.clock_id(entry.clock, &id) != SmuStatus::Ok) continue;   // not on this back end
    // A clock whose DPM feature is off runs at its video BIOS boot value (FirmwarePspSmu 15.3): one level, when the VBIOS gave it.
    if (((enabled_features >> bit) & 1) == 0) {
      const uint32_t boot = config_.boot_mhz[index - 1];
      if (boot != 0) {
        table.clock = entry.clock;
        table.count = 1;
        table.mhz[0] = boot;
      }
      continue;
    }
    uint32_t count = 0;
    bool fine = false;
    SmuStatus status = control.dpm_level_count(entry.clock, &count, &fine);
    if (status != SmuStatus::Ok) [[unlikely]] return status;
    if (count == 0 || count > smu14::kNumGfxclkDpmLevels) [[unlikely]] return SmuStatus::InvalidArgument;
    for (uint32_t level = 0; level < count; ++level) {
      status = control.dpm_frequency(entry.clock, level, &table.mhz[level]);
      if (status != SmuStatus::Ok) [[unlikely]] return status;
    }
    table.clock = entry.clock;
    table.count = count;
    table.fine_grained = fine;
  }
  return SmuStatus::Ok;
}

bool AmdNavi4xSmu::thermal_range(int32_t* minimum_c, int32_t* shutdown_c) {
  // The 14.0.2 table gives the software shutdown temperature and no lower limit, so the low threshold is 0 (FirmwarePspSmu 14.2 step 1:
  // max(0, minimum)); a table with no shutdown temperature leaves the range unknown.
  if (facts_.shutdown_c == 0) [[unlikely]] return false;
  *minimum_c = 0;
  *shutdown_c = facts_.shutdown_c;
  return true;
}

const DpmClockTable* AmdNavi4xSmu::dpm_table(Clock clock) const {
  for (const DpmClockTable& table : dpm_) {
    if (table.count != 0 && table.clock == clock) return &table;
  }
  return nullptr;
}

void AmdNavi4xSmu::stop() {
  if (running_ && mailbox_) {
    if (thermal_on_ && thermal_) (void)thermal_->disable_interrupts();
    thermal_on_ = false;
    (void)mailbox_->send(Message::PrepareMp1ForUnload, 0);   // FirmwarePspSmu 15.9; a refusal changes nothing about the teardown
  }
  release();
}

SmuStatus AmdNavi4xSmu::suspend() {
  if (!running_) [[unlikely]] return SmuStatus::InvalidArgument;
  // FirmwarePspSmu 15.10: disabling DPM on suspend is skipped on 14.0.2 and 14.0.3 (the PMFW handles it), so no message is sent.
  release();
  return SmuStatus::Ok;
}

SmuStep AmdNavi4xSmu::resume(SmuStartReport* report) {
  if (running_ || mp1_.major == 0) [[unlikely]] {
    if (report) report->step = SmuStep::kNotReady;
    return SmuStep::kNotReady;
  }
  return start(mp1_, thm_, config_, report);
}

SmuStatus AmdNavi4xSmu::mode1_reset(bool ras_fatal) {
  (void)ras_fatal;   // the RAS fatal-error bit (16) exists only on 13.0.0 and 13.0.10 firmware (FirmwarePspSmu 15.9)
  if (!prepared_ || !mailbox_) [[unlikely]] return SmuStatus::InvalidArgument;
  amd_fw::send_debug_message(device_.registers(), debug_layout_, amd_fw::kDebugMessageMode1Reset, 0);
  time_.delay_us(kMode1WaitUs);   // MMIO is off-limits while the reset runs
  mailbox_->firmware_reloaded();
  // Whatever the SMU had (tables, features, thermal set-up) is gone with the reset: start() again after the 7.2 bring-up.
  running_ = false;
  thermal_on_ = false;
  metrics_valid_ = false;
  return SmuStatus::Ok;
}

SmuStatus AmdNavi4xSmu::refresh_metrics(bool force) {
  const uint64_t now = time_.now_us();
  if (!force && metrics_valid_ && now - metrics_at_us_ < kMetricsIntervalUs) return SmuStatus::Ok;
  const uint16_t table = mailbox_->map().tables[static_cast<uint32_t>(amd_fw::swsmu::Table::SmuMetrics)].number;
  if (table == amd_fw::swsmu::kAbsent) [[unlikely]] return SmuStatus::NotSupported;
  const SmuStatus status = mailbox_->send(Message::TransferTableSmu2Dram, table);
  if (status != SmuStatus::Ok) [[unlikely]] return status;
  // Only the table's own bytes are read through the BAR (412 of the 16 KiB driver table).
  if (!device_.read_vram(driver_table_, 0, metrics_->writable_view())) [[unlikely]] return SmuStatus::Failed;
  metrics_at_us_ = now;
  metrics_valid_ = true;
  return SmuStatus::Ok;
}

SmuStatus AmdNavi4xSmu::sensor(amd_fw::MetricsSensor which, uint32_t* value, bool force) {
  if (!running_) [[unlikely]] return SmuStatus::InvalidArgument;
  kernel::ScopedMutex guard(metrics_lock_);
  const SmuStatus status = refresh_metrics(force);
  if (status != SmuStatus::Ok) [[unlikely]] return status;
  return metrics_reader_.read(metrics_->view(), which, value);
}

namespace {
// Element `index` (of `bytes` = 1, 2 or 4) of the field at `offset`; false when the copy is shorter than the field.
bool metrics_field(ConstByteView table, uint32_t offset, uint32_t bytes, uint32_t index, uint32_t* out) {
  ByteReader reader(table);
  if (!reader.seek(uint64_t{offset} + uint64_t{index} * bytes)) [[unlikely]] return false;
  const uint32_t value = bytes == 4 ? reader.le32() : bytes == 2 ? uint32_t{reader.le16()} : uint32_t{reader.u8()};
  if (!reader.ok()) [[unlikely]] return false;
  *out = value;
  return true;
}
}  // namespace

SmuStatus AmdNavi4xSmu::metric(SmuMetric which, uint32_t* value, bool force) {
  if (!running_) [[unlikely]] return SmuStatus::InvalidArgument;
  kernel::ScopedMutex guard(metrics_lock_);
  const SmuStatus status = refresh_metrics(force);
  if (status != SmuStatus::Ok) [[unlikely]] return status;
  const ConstByteView table = metrics_->view();
  uint32_t v = 0;
  bool ok = false;
  switch (which) {
    case SmuMetric::kGfxclkMhz: {
      uint32_t activity = 0, pre = 0, post = 0;
      ok = metrics_field(table, smu14::kMetricsAverageGfxActivityOffset, smu14::kMetricsAverageGfxActivityElementBytes, 0, &activity) &&
           metrics_field(table, smu14::kMetricsAverageGfxclkFrequencyPreDsOffset, smu14::kMetricsAverageGfxclkFrequencyPreDsElementBytes, 0,
                         &pre) &&
           metrics_field(table, smu14::kMetricsAverageGfxclkFrequencyPostDsOffset,
                         smu14::kMetricsAverageGfxclkFrequencyPostDsElementBytes, 0, &post);
      v = activity <= kGfxBusyThreshold ? post : pre;
      break;
    }
    case SmuMetric::kUclkMhz:
      ok = metrics_field(table, smu14::kMetricsCurrClockOffset, smu14::kMetricsCurrClockElementBytes, smu14::kPpclkUclk, &v);
      break;
    case SmuMetric::kGfxActivity:
      ok = metrics_field(table, smu14::kMetricsAverageGfxActivityOffset, smu14::kMetricsAverageGfxActivityElementBytes, 0, &v);
      break;
    case SmuMetric::kSocketPowerMw:
      ok = metrics_field(table, smu14::kMetricsAverageSocketPowerOffset, smu14::kMetricsAverageSocketPowerElementBytes, 0, &v);
      v *= 1000;   // a 16-bit watt count: at most 65535000, no wrap
      break;
    case SmuMetric::kVddgfxMv:
      ok = metrics_field(table, smu14::kMetricsAvgVoltageOffset, smu14::kMetricsAvgVoltageElementBytes, smu14::kSviPlaneVddGfx, &v);
      break;
  }
  if (!ok) [[unlikely]] return SmuStatus::NotSupported;
  *value = v;
  return SmuStatus::Ok;
}

SmuStatus AmdNavi4xSmu::pstate_clocks(PstateClocks* out) const {
  if (!running_ || !pptable_) [[unlikely]] return SmuStatus::InvalidArgument;
  const DpmClockTable* gfx = dpm_table(Clock::Gfxclk);
  const DpmClockTable* uclk = dpm_table(Clock::Uclk);
  if (!gfx || !uclk) [[unlikely]] return SmuStatus::NotSupported;
  ByteReader reader(pptable_->view());
  uint32_t base = 0, game = 0;
  if (reader.seek(smu14::kPptableBaseClockAcOffset)) base = reader.le16();
  if (reader.seek(smu14::kPptableGameClockAcOffset)) game = reader.le16();
  if (!reader.ok()) [[unlikely]] return SmuStatus::NotSupported;
  const uint32_t gfx_max = gfx->mhz[gfx->count - 1];   // count is 1..16 for a table dpm_table() returns
  const uint32_t uclk_max = uclk->mhz[uclk->count - 1];
  PstateClocks p;
  p.gfx_standard_mhz = base != 0 && base < gfx_max ? base : gfx_max;
  p.gfx_peak_mhz = game != 0 && game < gfx_max ? game : gfx_max;
  p.uclk_standard_mhz = uclk_max;
  p.uclk_peak_mhz = uclk_max;
  *out = p;
  return SmuStatus::Ok;
}

int32_t AmdNavi4xSmu::temperature_millicelsius() {
  uint32_t value = 0;
  if (sensor(amd_fw::MetricsSensor::EdgeTemperature, &value) != SmuStatus::Ok) return -1;
  return value > 0x7FFFFFFFu ? -1 : static_cast<int32_t>(value);
}

}  // namespace hardware::amd_navi4x
