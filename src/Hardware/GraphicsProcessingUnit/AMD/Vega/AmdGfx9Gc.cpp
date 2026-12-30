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

#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Gc.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Gc942Registers.hpp"

namespace hardware::amd_gfx9 {
namespace {

using namespace reg::gc;

// Registers 6.4 and 15.5 name that the kernel-register companion does not list.
constexpr reg::Reg kGoldenTscCountUpper{1, 0x0025};   // SMUIO (Renoir family)
constexpr reg::Reg kGoldenTscCountLower{1, 0x0026};
constexpr reg::Reg kSmuioGfxMiscCntl{0, 0x00C8};      // SMUIO 12.0: PWR_GFXOFF_STATUS bits 2:1
constexpr reg::Field kPwrGfxoffStatus{1, 2};
constexpr uint32_t kGfxoffStatusOn = 2;                // 15.5: 2 = not in GFXOFF (graphics on)

constexpr bool renoir_family(Chip chip) { return chip == Chip::kRenoir || chip == Chip::kGreenSardine; }
constexpr bool raven_family(Chip chip) { return chip == Chip::kRaven || chip == Chip::kPicasso || chip == Chip::kRaven2; }

// The golden tables by companion name.
const golden::Table* find_table(const char* name) {
  const StringView wanted(name);
  for (const golden::Table& table : golden::kTables) {
    if (StringView(table.name) == wanted) return &table;
  }
  return nullptr;
}

}  // namespace

bool AmdGfx9Gc::block_word(ArrayView<const uint32_t> segment_bases, reg::Reg r, uint32_t* word) const {
  uint64_t byte = 0;
  if (!register_byte(segment_bases, r.segment, r.offset, &byte)) [[unlikely]] return false;
  *word = static_cast<uint32_t>(byte / 4);
  return true;
}

bool AmdGfx9Gc::gc_word(reg::Reg r, uint32_t* word) const { return block_word(ArrayView<const uint32_t>(bases_.gc, 3), r, word); }

bool AmdGfx9Gc::smuio_word(reg::Reg r, uint32_t* word) const {
  return block_word(ArrayView<const uint32_t>(bases_.smuio, 2), r, word);
}

bool AmdGfx9Gc::pwr_word(reg::Reg r, uint32_t* word) const {
  if (bases_.pwr == 0) [[unlikely]] return false;
  return block_word(ArrayView<const uint32_t>(&bases_.pwr, 1), r, word);
}

bool AmdGfx9Gc::golden_word(const golden::Entry& entry, uint32_t* word) const {
  const reg::Reg r{entry.segment, entry.index};
  switch (entry.block) {
    case golden::Block::Gc: return gc_word(r, word);
    case golden::Block::Sdma: {
      if (entry.instance >= 8 || entry.instance >= chip_info(chip_).ip.sdma_count) return false;
      const uint32_t base = bases_.sdma[entry.instance];
      if (base == 0) [[unlikely]] return false;
      *word = base + entry.index;
      return true;
    }
    case golden::Block::Mmhub: {
      // The golden MMHUB rows are MMHUB 9.0/9.4 registers at base 0x1A000 (segment 0 of the Vega 10/20 MMHUB).
      *word = 0x1A000 + entry.index;
      return true;
    }
    case golden::Block::Athub:
      if (bases_.athub == 0) [[unlikely]] return false;
      *word = bases_.athub + entry.index;
      return true;
  }
  return false;
}

uint32_t AmdGfx9Gc::read(reg::Reg r) {
  uint32_t word = 0;
  if (!gc_word(r, &word)) [[unlikely]] return 0xFFFFFFFFu;
  return mmio_.read(word);
}

void AmdGfx9Gc::write(reg::Reg r, uint32_t value) {
  uint32_t word = 0;
  if (!gc_word(r, &word)) [[unlikely]] return;
  mmio_.write(word, value);
}

uint32_t AmdGfx9Gc::update(reg::Reg r, uint32_t mask, uint32_t value) {
  uint32_t word = 0;
  if (!gc_word(r, &word)) [[unlikely]] return 0xFFFFFFFFu;
  return mmio_.update(word, mask, value);
}

GcStatus AmdGfx9Gc::write_rlc(reg::Reg r, uint32_t value) {
  uint32_t word = 0;
  if (!gc_word(r, &word)) [[unlikely]] return GcStatus::kBadRegister;
  if (!rlcg_) {
    mmio_.write(word, value);
    return GcStatus::kOk;
  }
  const amd_core::RlcgStatus status = rlcg_->write(word, value, amd_core::RlcCommand::kLegacyGcWrite);
  if (status == amd_core::RlcgStatus::kOk) return GcStatus::kOk;
  return status == amd_core::RlcgStatus::kTimeout ? GcStatus::kTimeout : GcStatus::kRlcRefused;
}

GcStatus AmdGfx9Gc::update_rlc(reg::Reg r, uint32_t mask, uint32_t value) {
  if (!rlcg_) {
    uint32_t word = 0;
    if (!gc_word(r, &word)) [[unlikely]] return GcStatus::kBadRegister;
    mmio_.update(word, mask, value);
    return GcStatus::kOk;
  }
  // 6.2: reads stay plain MMIO on the GFX9 path.
  const uint32_t old = read(r);
  return write_rlc(r, (old & ~mask) | (value & mask));
}

void AmdGfx9Gc::write_grbm_gfx_index(uint32_t value) {
  // GRBM_GFX_INDEX is in the RLCG list (6.2); the legacy path also writes the register itself, so a refusal leaves plain MMIO behind.
  if (rlcg_) {
    (void)write_rlc(kGrbmGfxIndex, value);
    return;
  }
  write(kGrbmGfxIndex, value);
}

void AmdGfx9Gc::write_grbm_gfx_cntl(uint32_t value) {
  if (rlcg_) {
    (void)write_rlc(kGrbmGfxCntl, value);
    return;
  }
  write(kGrbmGfxCntl, value);
}

AmdGfx9Gc::IndexSelection::IndexSelection(AmdGfx9Gc& gc, uint32_t se, uint32_t sh, uint32_t instance) : gc_(gc) {
  gc_.index_mutex_.lock();
  gc_.write_grbm_gfx_index(grbm_gfx_index_value(se, sh, instance));
}

AmdGfx9Gc::IndexSelection::~IndexSelection() {
  gc_.write_grbm_gfx_index(kGrbmGfxIndexBroadcast);
  gc_.index_mutex_.unlock();
}

void AmdGfx9Gc::IndexSelection::select(uint32_t se, uint32_t sh, uint32_t instance) {
  gc_.write_grbm_gfx_index(grbm_gfx_index_value(se, sh, instance));
}

AmdGfx9Gc::QueueSelection::QueueSelection(AmdGfx9Gc& gc, uint32_t me, uint32_t pipe, uint32_t queue, uint32_t vmid) : gc_(gc) {
  gc_.cntl_mutex_.lock();
  gc_.write_grbm_gfx_cntl(grbm_gfx_cntl_value(me, pipe, queue, vmid));
}

AmdGfx9Gc::QueueSelection::~QueueSelection() {
  gc_.write_grbm_gfx_cntl(0);
  gc_.cntl_mutex_.unlock();
}

void AmdGfx9Gc::QueueSelection::select(uint32_t me, uint32_t pipe, uint32_t queue, uint32_t vmid) {
  gc_.write_grbm_gfx_cntl(grbm_gfx_cntl_value(me, pipe, queue, vmid));
}

bool AmdGfx9Gc::poll(reg::Reg r, uint32_t mask, uint32_t expected, uint64_t timeout_us, uint64_t interval_us) {
  uint32_t word = 0;
  if (!gc_word(r, &word)) [[unlikely]] return false;
  driver::ITimeSource& clock = mmio_.time();
  const uint64_t start = clock.now_us();
  for (;;) {
    if ((mmio_.read(word) & mask) == expected) return true;
    if (clock.now_us() - start >= timeout_us) [[unlikely]] return (mmio_.read(word) & mask) == expected;
    clock.delay_us(interval_us);
  }
}

GcStatus AmdGfx9Gc::enter_safe_mode() {
  kernel::ScopedMutex guard(safe_mode_mutex_);
  if (safe_mode_depth_ > 0) {
    ++safe_mode_depth_;
    return GcStatus::kOk;
  }
  // 6.3 step 1: an RLC that is not running needs no safe mode; the call still counts so that exit pairs with it.
  if (kRlcCntl_RlcEnableF32.take(read(kRlcCntl)) == 0) {
    ++safe_mode_depth_;
    return GcStatus::kOk;
  }
  write(kRlcSafeMode, kRlcSafeMode_Cmd.place(1) | kRlcSafeMode_Message.place(1));
  if (!poll(kRlcSafeMode, kRlcSafeMode_Cmd.mask(), 0, kUsualTimeoutUs, 1)) [[unlikely]] return GcStatus::kTimeout;
  ++safe_mode_depth_;
  return GcStatus::kOk;
}

void AmdGfx9Gc::exit_safe_mode() {
  kernel::ScopedMutex guard(safe_mode_mutex_);
  if (safe_mode_depth_ == 0) [[unlikely]] return;
  if (--safe_mode_depth_ > 0) return;
  if (kRlcCntl_RlcEnableF32.take(read(kRlcCntl)) == 0) return;
  write(kRlcSafeMode, kRlcSafeMode_Cmd.place(1));   // 6.3 step 4: MESSAGE = 0, no wait
}

uint64_t AmdGfx9Gc::gpu_clock_counter(IGfxoffControl* gfxoff) {
  if (renoir_family(chip_)) {
    uint32_t upper_word = 0, lower_word = 0;
    if (!smuio_word(kGoldenTscCountUpper, &upper_word) || !smuio_word(kGoldenTscCountLower, &lower_word)) [[unlikely]] return 0;
    const uint32_t upper0 = mmio_.read(upper_word);
    uint32_t lower = mmio_.read(lower_word);
    const uint32_t upper1 = mmio_.read(upper_word);
    if (upper0 != upper1) lower = mmio_.read(lower_word);
    return uint64_t{upper1} << 32 | lower;
  }
  if (gfxoff) gfxoff->disallow_gfxoff();
  uint64_t value;
  {
    kernel::ScopedMutex guard(clock_mutex_);
    write(kRlcCaptureGpuClockCount, kRlcCaptureGpuClockCount_Capture.place(1));
    const uint32_t lsb = read(kRlcGpuClockCountLsb);
    const uint32_t msb = read(kRlcGpuClockCountMsb);
    value = uint64_t{msb} << 32 | lsb;
  }
  if (gfxoff) gfxoff->allow_gfxoff();
  return value;
}

GcStatus AmdGfx9Gc::apply_golden(ArrayView<const golden::Entry> table, uint32_t* skipped) {
  uint32_t missing = 0;
  for (const golden::Entry& entry : table) {
    uint32_t word = 0;
    if (!golden_word(entry, &word)) {
      ++missing;
      continue;
    }
    const bool rlc = entry.rlc_path && entry.block == golden::Block::Gc && rlcg_;
    uint32_t value = entry.or_value;
    if (entry.and_mask != 0xFFFFFFFFu) {
      // 6.5: new = (old & ~and) | (or & and).
      value = (mmio_.read(word) & ~entry.and_mask) | (entry.or_value & entry.and_mask);
    }
    if (rlc) {
      const amd_core::RlcgStatus status = rlcg_->write(word, value, amd_core::RlcCommand::kLegacyGcWrite);
      if (status != amd_core::RlcgStatus::kOk) [[unlikely]] {
        if (skipped) *skipped = missing;
        return status == amd_core::RlcgStatus::kTimeout ? GcStatus::kTimeout : GcStatus::kRlcRefused;
      }
    } else {
      mmio_.write(word, value);
    }
  }
  if (skipped) *skipped = missing;
  return GcStatus::kOk;
}

GcStatus AmdGfx9Gc::apply_golden_step(GoldenStep step, uint32_t die_id) {
  const GoldenOrder order = golden_order(chip_, step, die_id, virtual_function());
  for (uint32_t i = 0; i < order.count; ++i) {
    const golden::Table* table = find_table(order.tables[i]);
    if (!table) [[unlikely]] return GcStatus::kBadArgument;
    const GcStatus status = apply_golden(table->entries());
    if (status != GcStatus::kOk) [[unlikely]] return status;
  }
  return GcStatus::kOk;
}

uint32_t AmdGfx9Gc::read_gb_addr_config() {
  const GbAddrConfigRule rule = gb_addr_config_rule(chip_);
  if (rule.fixed) return rule.value;
  return gb_addr_config(chip_, read(kGbAddrConfig));
}

GcStatus AmdGfx9Gc::init_grbm_read_timeout() {
  if (chip_ == Chip::kAldebaran && virtual_function()) return GcStatus::kOk;
  return update_rlc(kGrbmCntl, kGrbmCntl_ReadTimeout.mask(), kGrbmCntl_ReadTimeout.place(0xFF));
}

uint32_t AmdGfx9Gc::read_active_rb_mask(const GcConfig& config) {
  if (!chip_info(chip_).graphics || config.sh_per_se == 0 || config.shader_engines == 0) return 0;
  const uint32_t rb_per_sh = config.rb_per_se / config.sh_per_se;
  if (rb_per_sh == 0 || rb_per_sh > 8) [[unlikely]] return 0;
  const uint32_t keep = (1u << rb_per_sh) - 1;
  uint32_t mask = 0;
  IndexSelection selection(*this, 0, 0, kBroadcast);
  for (uint32_t se = 0; se < config.shader_engines; ++se) {
    for (uint32_t sh = 0; sh < config.sh_per_se; ++sh) {
      selection.select(se, sh, kBroadcast);
      const uint32_t disabled = kCcRbBackendDisable_BackendDisable.take(read(kCcRbBackendDisable) | read(kGcUserRbBackendDisable));
      const uint32_t active = ~disabled & keep;
      const uint32_t shift = (se * config.sh_per_se + sh) * rb_per_sh;
      if (shift < 32) mask |= active << shift;
    }
  }
  return mask;
}

CuInfo AmdGfx9Gc::read_cu_info(const GcConfig& config, ArrayView<const uint32_t> disable_masks) {
  CuInfo info{};
  if (config.cu_per_sh == 0 || config.cu_per_sh > 16) [[unlikely]] return info;
  const uint32_t keep = (1u << config.cu_per_sh) - 1;
  // 15.3: the always-active candidates per SH: 4 on an APU, 8 on Vega 12, 12 otherwise.
  const ChipInfo& chip = chip_info(chip_);
  const uint32_t always_on_count = chip.apu ? 4 : (chip_ == Chip::kVega12 ? 8 : 12);
  uint32_t combos = 0;
  IndexSelection selection(*this, 0, 0, kBroadcast);
  for (uint32_t se = 0; se < config.shader_engines; ++se) {
    for (uint32_t sh = 0; sh < config.sh_per_se; ++sh) {
      if (combos >= 16) break;   // 11.8: at most 16 SE x SH combinations
      ++combos;
      selection.select(se, sh, 0xFFFFFFFFu);
      const uint32_t index = se * config.sh_per_se + sh;
      const uint32_t user = index < disable_masks.size() ? disable_masks[index] : 0;
      write(kGcUserShaderArrayConfig, kGcUserShaderArrayConfig_InactiveCus.place(user));
      const uint32_t inactive = kCcGcShaderArrayConfig_InactiveCus.take(read(kCcGcShaderArrayConfig)) |
                                kGcUserShaderArrayConfig_InactiveCus.take(read(kGcUserShaderArrayConfig));
      const uint32_t active = ~inactive & keep;
      const uint32_t row = se % 4;
      const uint32_t column = sh + se / 4;
      if (column < 4) info.bitmap[row][column] = active;
      info.active_cus += static_cast<uint32_t>(__builtin_popcount(active));
      // The always-on mask: the first `always_on_count` active CUs, for SE 0-1 and SH 0-1.
      uint32_t ao = 0, counted = 0;
      for (uint32_t bit = 0; bit < config.cu_per_sh; ++bit) {
        if ((active >> bit) & 1) {
          if (counted < always_on_count) ao |= 1u << bit;
          ++counted;
        }
      }
      if (se < 2 && sh < 2) info.ao_cu_mask |= ao << (se * 16 + sh * 8);
      if (se == 0 && sh == 0) info.always_on_lb_mask = ao;
    }
  }
  return info;
}

GcStatus AmdGfx9Gc::init_vmid_apertures(bool retry_disable) {
  const uint32_t first_kfd = first_kfd_vmid(chip_);
  constexpr uint32_t kAlignmentUnaligned = 3;
  const uint32_t gfx_config = kShMemConfig_AlignmentMode.place(kAlignmentUnaligned) | kShMemConfig_RetryDisable.place(retry_disable ? 1 : 0);
  const uint32_t gfx_bases = kShMemBases_PrivateBase.place(static_cast<uint32_t>(kPrivateAperture >> 48)) |
                             kShMemBases_SharedBase.place(static_cast<uint32_t>(kSharedAperture >> 48));
  const uint32_t kfd_config = kShMemConfig_AddressMode.place(1) | kShMemConfig_AlignmentMode.place(kAlignmentUnaligned);
  constexpr uint32_t kKfdBases = 0x60006000u;
  QueueSelection selection(*this, 0, 0, 0, 0);
  for (uint32_t vmid = 0; vmid < kVmidCount; ++vmid) {
    selection.select(0, 0, 0, vmid);
    uint32_t config = gfx_config;
    uint32_t bases_value = 0;
    if (vmid >= first_kfd) {
      config = kfd_config;
      bases_value = kKfdBases;
    } else if (vmid > 0) {
      bases_value = gfx_bases;
    }
    GcStatus status = write_rlc(kShMemConfig, config);
    if (status != GcStatus::kOk) [[unlikely]] return status;
    status = write_rlc(kShMemBases, bases_value);
    if (status != GcStatus::kOk) [[unlikely]] return status;
  }
  // 7.5 steps 3.7 and 3.8: GDS, GWS and OA cleared for VMIDs 1 to 15.
  for (uint32_t vmid = 1; vmid < kVmidCount; ++vmid) {
    write(reg::Reg{kGdsVmid0Base.segment, kGdsVmid0Base.offset + 2 * vmid}, 0);
    write(reg::Reg{kGdsVmid0Size.segment, kGdsVmid0Size.offset + 2 * vmid}, 0);
    write(reg::Reg{kGdsGwsVmid0.segment, kGdsGwsVmid0.offset + vmid}, 0);
    write(reg::Reg{kGdsOaVmid0.segment, kGdsOaVmid0.offset + vmid}, 0);
  }
  return GcStatus::kOk;
}

void AmdGfx9Gc::init_sq_config(bool compiler_inserts_barrier_wait, uint32_t mec_version) {
  if (chip_ == Chip::kArcturus) {
    update(kSqConfig, kSqConfig_DisableBarrierWaitcnt.mask(), kSqConfig_DisableBarrierWaitcnt.place(compiler_inserts_barrier_wait ? 0 : 1));
  }
  // 7.5 step 3.9 / 15.4: GC 9.4.2 with MEC firmware 98 or newer sets SQ_CONFIG1.DISABLE_XNACK_CHECK_IN_RETRY_DISABLE (register index
  // and bit from 15.4, AmdGfx9Gc942Registers.hpp).
  if (chip_ == Chip::kAldebaran && mec_version >= kAldebaranXnackMec) {
    using namespace reg::gc942;
    update(kSqConfig1, kSqConfig1_DisableXnackCheckInRetryDisable.mask(), kSqConfig1_DisableXnackCheckInRetryDisable.mask());
  }
}

void AmdGfx9Gc::init_tcp_hash(bool hash_64k, bool hash_2m, bool hash_1g) {
  if (chip_ != Chip::kArcturus && chip_ != Chip::kAldebaran) return;
  const uint32_t mask = kTcpAddrConfig_Enable64khash.mask() | kTcpAddrConfig_Enable2mhash.mask() | kTcpAddrConfig_Enable1ghash.mask();
  const uint32_t value = kTcpAddrConfig_Enable64khash.place(hash_64k) | kTcpAddrConfig_Enable2mhash.place(hash_2m) |
                         kTcpAddrConfig_Enable1ghash.place(hash_1g);
  update(kTcpAddrConfig, mask, value);
}

GcStatus AmdGfx9Gc::cp_gfx_enable(bool enable) {
  const uint32_t bits = kCpMeCntl_CeInvalidateIcache.mask() | kCpMeCntl_PfpInvalidateIcache.mask() | kCpMeCntl_MeInvalidateIcache.mask() |
                        kCpMeCntl_CePipe0Reset.mask() | kCpMeCntl_CePipe1Reset.mask() | kCpMeCntl_PfpPipe0Reset.mask() |
                        kCpMeCntl_PfpPipe1Reset.mask() | kCpMeCntl_MePipe0Reset.mask() | kCpMeCntl_MePipe1Reset.mask() |
                        kCpMeCntl_MeHalt.mask() | kCpMeCntl_PfpHalt.mask() | kCpMeCntl_CeHalt.mask();
  const GcStatus status = update_rlc(kCpMeCntl, bits, enable ? 0 : bits);
  mmio_.time().delay_us(kCpSettleUs);
  return status;
}

GcStatus AmdGfx9Gc::cp_compute_enable(bool enable) {
  const uint32_t stop = kCpMecCntl_MecInvalidateIcache.mask() | kCpMecCntl_MecMe1Pipe0Reset.mask() | kCpMecCntl_MecMe1Pipe1Reset.mask() |
                        kCpMecCntl_MecMe1Pipe2Reset.mask() | kCpMecCntl_MecMe1Pipe3Reset.mask() | kCpMecCntl_MecMe2Pipe0Reset.mask() |
                        kCpMecCntl_MecMe2Pipe1Reset.mask() | kCpMecCntl_MecMe1Halt.mask() | kCpMecCntl_MecMe2Halt.mask();
  const GcStatus status = write_rlc(kCpMecCntl, enable ? 0 : stop);
  mmio_.time().delay_us(kCpSettleUs);
  return status;
}

void AmdGfx9Gc::gui_idle_interrupts(bool enable) {
  const uint32_t bits = kCpIntCntlRing0_CntxBusyIntEnable.mask() | kCpIntCntlRing0_CntxEmptyIntEnable.mask() |
                        kCpIntCntlRing0_CmpBusyIntEnable.mask() | kCpIntCntlRing0_GfxIdleIntEnable.mask();
  update(kCpIntCntlRing0, bits, enable ? bits : 0);
}

GcStatus AmdGfx9Gc::rlc_stop(const GcConfig& config) {
  update(kRlcCntl, kRlcCntl_RlcEnableF32.mask(), 0);
  gui_idle_interrupts(false);
  bool timed_out = false;
  {
    IndexSelection selection(*this, 0, 0, kBroadcast);
    for (uint32_t se = 0; se < config.shader_engines; ++se) {
      for (uint32_t sh = 0; sh < config.sh_per_se; ++sh) {
        selection.select(se, sh, kBroadcast);
        if (!poll(kRlcSerdesCuMasterBusy, 0xFFFFFFFFu, 0, kUsualTimeoutUs, 1)) [[unlikely]] timed_out = true;
      }
    }
  }
  const uint32_t noncu = kRlcSerdesNoncuMasterBusy_SeMasterBusy.mask() | kRlcSerdesNoncuMasterBusy_GcMasterBusy.mask() |
                         kRlcSerdesNoncuMasterBusy_Tc0MasterBusy.mask() | kRlcSerdesNoncuMasterBusy_Tc1MasterBusy.mask();
  if (!poll(kRlcSerdesNoncuMasterBusy, noncu, 0, kUsualTimeoutUs, 1)) [[unlikely]] timed_out = true;
  return timed_out ? GcStatus::kTimeout : GcStatus::kOk;
}

void AmdGfx9Gc::rlc_start(bool discrete) {
  update(kRlcCntl, kRlcCntl_RlcEnableF32.mask(), kRlcCntl_RlcEnableF32.mask());
  mmio_.time().delay_us(kCpSettleUs);
  if (discrete) {
    gui_idle_interrupts(true);
    mmio_.time().delay_us(kCpSettleUs);
  }
}

bool AmdGfx9Gc::program_rlc_debug_build() {
  if (read(kRlcGpmGeneral6) != kRlcDebugBuild) return false;
  write(kRlcGpmTimerInt3, kRlcDebugTimerInterval);
  write(kRlcGpmGeneral12, kRlcDebugIdleGap);
  return true;
}

GcStatus AmdGfx9Gc::program_csb(uint64_t address, uint32_t bytes) {
  if ((address & 3) != 0 || bytes == 0) [[unlikely]] return GcStatus::kBadArgument;
  GcStatus status = write_rlc(kRlcCsibAddrHi, static_cast<uint32_t>(address >> 32));
  if (status != GcStatus::kOk) [[unlikely]] return status;
  status = write_rlc(kRlcCsibAddrLo, static_cast<uint32_t>(address) & 0xFFFFFFFCu);
  if (status != GcStatus::kOk) [[unlikely]] return status;
  return write_rlc(kRlcCsibLength, bytes);
}

uint32_t AmdGfx9Gc::soft_reset_bits() {
  const uint32_t status = read(kGrbmStatus);
  const uint32_t gfx_busy = kGrbmStatus_PaBusy.mask() | kGrbmStatus_ScBusy.mask() | kGrbmStatus_BciBusy.mask() | kGrbmStatus_SxBusy.mask() |
                            kGrbmStatus_TaBusy.mask() | kGrbmStatus_VgtBusy.mask() | kGrbmStatus_DbBusy.mask() | kGrbmStatus_CbBusy.mask() |
                            kGrbmStatus_GdsBusy.mask() | kGrbmStatus_SpiBusy.mask() | kGrbmStatus_IaBusy.mask() |
                            kGrbmStatus_IaBusyNoDma.mask();
  const uint32_t cp_busy = kGrbmStatus_CpBusy.mask() | kGrbmStatus_CpCoherencyBusy.mask();
  uint32_t bits = 0;
  if (status & gfx_busy) bits |= kGrbmSoftReset_SoftResetCp.mask() | kGrbmSoftReset_SoftResetGfx.mask();
  if (status & cp_busy) bits |= kGrbmSoftReset_SoftResetCp.mask();
  if (kGrbmStatus2_RlcBusy.take(read(kGrbmStatus2))) bits |= kGrbmSoftReset_SoftResetRlc.mask();
  return bits;
}

uint32_t AmdGfx9Gc::soft_reset(const GcConfig& config) {
  const uint32_t bits = soft_reset_bits();
  if (bits == 0) return 0;
  (void)rlc_stop(config);   // a serdes timeout is not fatal here (7.7 step 2)
  (void)cp_gfx_enable(false);   // bare metal: plain MMIO, nothing to fail
  (void)cp_compute_enable(false);
  driver::ITimeSource& clock = mmio_.time();
  update(kGrbmSoftReset, bits, bits);
  (void)read(kGrbmSoftReset);
  clock.delay_us(kCpSettleUs);
  update(kGrbmSoftReset, bits, 0);
  (void)read(kGrbmSoftReset);
  clock.delay_us(kCpSettleUs);
  return bits;
}

void AmdGfx9Gc::rlc_soft_reset() {
  const uint32_t bit = kGrbmSoftReset_SoftResetRlc.mask();
  update(kGrbmSoftReset, bit, bit);
  mmio_.time().delay_us(kCpSettleUs);
  update(kGrbmSoftReset, bit, 0);
  mmio_.time().delay_us(kCpSettleUs);
}

GcStatus AmdGfx9Gc::wait_gfxoff_exit(uint32_t raven_limit_ms) {
  uint32_t word = 0;
  reg::Field field = kPwrGfxoffStatus;
  uint32_t limit_ms = 0;
  if (raven_family(chip_)) {
    if (!pwr_word(reg::pwr::kPwrMiscCntlStatus, &word)) [[unlikely]] return GcStatus::kBadRegister;
    field = reg::pwr::kPwrMiscCntlStatus_PwrGfxoffStatus;
    limit_ms = raven_limit_ms;
  } else if (renoir_family(chip_)) {
    if (!smuio_word(kSmuioGfxMiscCntl, &word)) [[unlikely]] return GcStatus::kBadRegister;
    limit_ms = 500;
  } else {
    return GcStatus::kOk;   // the driver does not use GFXOFF here (15.5)
  }
  driver::ITimeSource& clock = mmio_.time();
  for (uint32_t waited = 0;; ++waited) {
    if (field.take(mmio_.read(word)) == kGfxoffStatusOn) return GcStatus::kOk;
    if (waited >= limit_ms) [[unlikely]] return GcStatus::kTimeout;
    clock.delay_us(1000);
  }
}

GcStatus AmdGfx9Gc::set_cp_interrupt(CpInterrupt source, uint32_t pipe, bool enable) {
  const bool graphics = pipe == kCpInterruptGraphics;
  if (graphics && !chip_info(chip_).graphics) [[unlikely]] return GcStatus::kBadArgument;
  if (!graphics && (pipe > 3 || source == CpInterrupt::kPrivilegedInstruction)) [[unlikely]] return GcStatus::kBadArgument;
  // CP_INT_CNTL_RING0 and CP_ME1_PIPEn_INT_CNTL share the bit positions of these five sources (Vega.KernelRegisters.md).
  static_assert(kCpIntCntlRing0_TimeStampIntEnable.shift == kCpMe1Pipe0IntCntl_TimeStampIntEnable.shift);
  static_assert(kCpIntCntlRing0_OpcodeErrorIntEnable.shift == kCpMe1Pipe0IntCntl_OpcodeErrorIntEnable.shift);
  static_assert(kCpIntCntlRing0_PrivRegIntEnable.shift == kCpMe1Pipe0IntCntl_PrivRegIntEnable.shift);
  static_assert(kCpIntCntlRing0_CpEccErrorIntEnable.shift == kCpMe1Pipe0IntCntl_CpEccErrorIntEnable.shift);
  reg::Field field = kCpIntCntlRing0_TimeStampIntEnable;
  switch (source) {
    case CpInterrupt::kEndOfPipe: field = kCpIntCntlRing0_TimeStampIntEnable; break;
    case CpInterrupt::kBadOpcode: field = kCpIntCntlRing0_OpcodeErrorIntEnable; break;
    case CpInterrupt::kPrivilegedRegister: field = kCpIntCntlRing0_PrivRegIntEnable; break;
    case CpInterrupt::kPrivilegedInstruction: field = kCpIntCntlRing0_PrivInstrIntEnable; break;
    case CpInterrupt::kEccError: field = kCpIntCntlRing0_CpEccErrorIntEnable; break;
  }
  constexpr reg::Reg kPipes[4] = {kCpMe1Pipe0IntCntl, kCpMe1Pipe1IntCntl, kCpMe1Pipe2IntCntl, kCpMe1Pipe3IntCntl};
  (void)update(graphics ? kCpIntCntlRing0 : kPipes[pipe], field.mask(), field.place(enable ? 1 : 0));
  return GcStatus::kOk;
}

GcStatus AmdGfx9Gc::enable_cp_fault_interrupts(bool enable) {
  if (!chip_info(chip_).graphics) return GcStatus::kOk;
  constexpr CpInterrupt kSources[] = {CpInterrupt::kPrivilegedRegister, CpInterrupt::kPrivilegedInstruction, CpInterrupt::kBadOpcode};
  for (CpInterrupt source : kSources) {
    const GcStatus status = set_cp_interrupt(source, kCpInterruptGraphics, enable);
    if (status != GcStatus::kOk) [[unlikely]] return status;
  }
  return GcStatus::kOk;
}

}  // namespace hardware::amd_gfx9
