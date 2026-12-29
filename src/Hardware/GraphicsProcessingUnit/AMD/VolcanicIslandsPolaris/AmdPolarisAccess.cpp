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
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisAccess.hpp"

namespace hardware::amd_polaris {
namespace {

amd_fw::ResolvedMailbox smc_mailbox(const ChipInfo& info) {
  // 6.5 (discrete): SMC_MESSAGE_0, SMC_RESP_0, SMC_MSG_ARG_0. APUs: the SMU 8 registers the FirmwarePspSmu unit names for the chip.
  amd_fw::ResolvedMailbox mailbox;
  uint32_t message = reg::kSmcMessage0, response = reg::kSmcResp0, argument = reg::kSmcMsgArg0;
  amd_fw::SmuTraits traits;
  if (info.apu && amd_fw::smu_traits(info.fw_chip, amd_fw::IpVersion{}, true, &traits) && traits.mailbox.absolute) {
    message = traits.mailbox.message;
    response = traits.mailbox.response;
    argument = traits.mailbox.arguments[0];
  }
  mailbox.message = reg::mm(message);
  mailbox.response = reg::mm(response);
  mailbox.arguments[0] = reg::mm(argument);
  mailbox.argument_count = 1;
  return mailbox;
}

constexpr uint32_t kNoncuIdleMask = reg::kRlcSerdesNoncuMasterBusy_SeMasterBusy.mask() | reg::kRlcSerdesNoncuMasterBusy_GcMasterBusy.mask() |
                                    reg::kRlcSerdesNoncuMasterBusy_Tc0MasterBusy.mask() | reg::kRlcSerdesNoncuMasterBusy_Tc1MasterBusy.mask();

void add(GoldenList& list, ArrayView<const tables::GoldenEntry> table) {
  if (list.count < 4) list.tables[list.count++] = table;
}

}  // namespace

const char* indirect_space_name(IndirectSpace space) {
  switch (space) {
    case IndirectSpace::Smc: return "SMC";
    case IndirectSpace::Pcie: return "PCIE";
    case IndirectSpace::UvdContext: return "UVD context";
    case IndirectSpace::Didt: return "DIDT";
    case IndirectSpace::GcCac: return "GC CAC";
    case IndirectSpace::McIoDebug: return "MC IO debug";
    case IndirectSpace::Count: break;
  }
  return "?";
}

AmdPolarisAccess::AmdPolarisAccess(driver::IRegisterSpace& bar, driver::ITimeSource& time, const ChipInfo& info)
    : bar_(bar), time_(time), info_(info),
      mailbox_(bar, time, smc_mailbox(info), info.apu ? amd_fw::LegacyKind::Smu8 : amd_fw::LegacyKind::Smu7) {}

bool AmdPolarisAccess::wait(uint32_t index, uint32_t mask, uint32_t wanted, uint32_t* last) {
  return bar_.poll32(reg::mm(index), mask, wanted, time_, kUsecTimeout, 1, last);
}

AmdPolarisAccess::Pair AmdPolarisAccess::pair(IndirectSpace space) const {
  switch (space) {
    case IndirectSpace::Smc:
      return info_.apu ? Pair{reg::kMp0pubIndIndex, reg::kMp0pubIndData, 0xFFFFFFFFu, false}
                       : Pair{reg::kSmcIndIndex11, reg::kSmcIndData11, 0xFFFFFFFFu, false};
    case IndirectSpace::Pcie: return Pair{reg::kPcieIndex, reg::kPcieData, 0xFFFFFFFFu, true};
    case IndirectSpace::UvdContext: return Pair{reg::kUvdCtxIndex, reg::kUvdCtxData, reg::kUvdCtxIndex_Index.mask(), false};
    case IndirectSpace::Didt: return Pair{reg::kDidtIndIndex, reg::kDidtIndData, 0xFFFFFFFFu, false};
    case IndirectSpace::GcCac: return Pair{reg::kGcCacIndIndex, reg::kGcCacIndData, 0xFFFFFFFFu, false};
    case IndirectSpace::McIoDebug: return Pair{reg::kMcSeqIoDebugIndex, reg::kMcSeqIoDebugData, 0xFFFFFFFFu, false};
    case IndirectSpace::Count: break;
  }
  return Pair{reg::kSmcIndIndex11, reg::kSmcIndData11, 0xFFFFFFFFu, false};
}

kernel::Mutex& AmdPolarisAccess::pair_mutex(IndirectSpace space) {
  const uint32_t index = static_cast<uint32_t>(space);
  return pair_mutex_[index < kIndirectSpaceCount ? index : 0];
}

uint32_t AmdPolarisAccess::pair_read_locked(const Pair& p, uint32_t address) {
  write(p.index, address & p.index_mask);
  if (p.readback) (void)read(p.index);
  return read(p.data);
}

void AmdPolarisAccess::pair_write_locked(const Pair& p, uint32_t address, uint32_t value) {
  write(p.index, address & p.index_mask);
  if (p.readback) (void)read(p.index);
  write(p.data, value);
  if (p.readback) (void)read(p.data);
}

uint32_t AmdPolarisAccess::indirect_read(IndirectSpace space, uint32_t address) {
  kernel::ScopedMutex guard(pair_mutex(space));
  return pair_read_locked(pair(space), address);
}

void AmdPolarisAccess::indirect_write(IndirectSpace space, uint32_t address, uint32_t value) {
  kernel::ScopedMutex guard(pair_mutex(space));
  pair_write_locked(pair(space), address, value);
}

uint32_t AmdPolarisAccess::indirect_update(IndirectSpace space, uint32_t address, uint32_t mask, uint32_t value) {
  kernel::ScopedMutex guard(pair_mutex(space));
  const Pair p = pair(space);
  const uint32_t old = pair_read_locked(p, address);
  pair_write_locked(p, address, (old & ~mask) | (value & mask));
  return old;
}

bool AmdPolarisAccess::wait_smc(uint32_t address, uint32_t mask, uint32_t wanted, uint32_t* last) {
  return driver::IRegisterSpace::poll(time_, kUsecTimeout, 1, [&] {
    const uint32_t value = smc_read(address);
    if (last) *last = value;
    return (value & mask) == wanted;
  });
}

bool AmdPolarisAccess::smc_write_auto_increment(uint32_t address, ArrayView<const uint32_t> words) {
  if (info_.apu) [[unlikely]] return false;
  kernel::ScopedMutex guard(pair_mutex(IndirectSpace::Smc));
  const uint32_t auto_increment = reg::kSmcIndAccessCntl_AutoIncrementInd11.mask();
  write(reg::kSmcIndIndex11, address);
  update(reg::kSmcIndAccessCntl, auto_increment, auto_increment);
  for (const uint32_t word : words) write(reg::kSmcIndData11, word);
  update(reg::kSmcIndAccessCntl, auto_increment, 0);
  return true;
}

bool AmdPolarisAccess::read_rom(ByteView out) {
  if (info_.apu || (out.size() & 3) != 0) [[unlikely]] return false;
  kernel::ScopedMutex guard(pair_mutex(IndirectSpace::Smc));
  const Pair smc = pair(IndirectSpace::Smc);
  pair_write_locked(smc, reg::kRomIndex, 0);
  write(smc.index, reg::kRomData);
  for (uint64_t offset = 0; offset < out.size(); offset += 4) {
    const uint32_t word = read(smc.data);
    out[offset] = static_cast<uint8_t>(word);
    out[offset + 1] = static_cast<uint8_t>(word >> 8);
    out[offset + 2] = static_cast<uint8_t>(word >> 16);
    out[offset + 3] = static_cast<uint8_t>(word >> 24);
  }
  return true;
}

void AmdPolarisAccess::rlc_scratch_write(uint32_t address, ArrayView<const uint32_t> words) {
  write(reg::kRlcGpmScratchAddr, address);
  for (const uint32_t word : words) write(reg::kRlcGpmScratchData, word);
}

void AmdPolarisAccess::rlc_srm_aram_write(uint32_t address, ArrayView<const uint32_t> words) {
  write(reg::kRlcSrmAramAddr, address);
  for (const uint32_t word : words) write(reg::kRlcSrmAramData, word);
}

uint32_t AmdPolarisAccess::sq_index(uint32_t index, uint32_t simd, uint32_t wave, uint32_t thread, bool auto_increment, bool force_read) {
  return reg::kSqIndIndex_Index.place(index) | reg::kSqIndIndex_SimdId.place(simd) | reg::kSqIndIndex_WaveId.place(wave) |
         reg::kSqIndIndex_ThreadId.place(thread) | reg::kSqIndIndex_AutoIncr.place(auto_increment ? 1u : 0u) |
         reg::kSqIndIndex_ForceRead.place(force_read ? 1u : 0u);
}

uint32_t AmdPolarisAccess::sq_read(uint32_t se, uint32_t sh, uint32_t cu, uint32_t simd, uint32_t wave, uint32_t index) {
  GrbmSelection selection(*this, se, sh, cu);
  write(reg::kSqIndIndex, sq_index(index, simd, wave, 0, false, true));
  return read(reg::kSqIndData);
}

void AmdPolarisAccess::sq_read_block(uint32_t se, uint32_t sh, uint32_t cu, uint32_t simd, uint32_t wave, uint32_t index, ArrayView<uint32_t> out) {
  GrbmSelection selection(*this, se, sh, cu);
  write(reg::kSqIndIndex, sq_index(index, simd, wave, 0, true, true));
  for (uint32_t& word : out) word = read(reg::kSqIndData);
}

void AmdPolarisAccess::sq_read_many(uint32_t se, uint32_t sh, uint32_t cu, uint32_t simd, uint32_t wave, ArrayView<const uint32_t> indices,
                                    ArrayView<uint32_t> out) {
  const uint64_t count = indices.size() < out.size() ? indices.size() : out.size();
  GrbmSelection selection(*this, se, sh, cu);
  for (uint64_t i = 0; i < count; ++i) {
    write(reg::kSqIndIndex, sq_index(indices[i], simd, wave, 0, false, true));
    out[i] = read(reg::kSqIndData);
  }
}

uint32_t AmdPolarisAccess::grbm_index_value(uint32_t se, uint32_t sh, uint32_t instance) {
  uint32_t value = 0;
  value |= instance == kAll ? reg::kGrbmGfxIndex_InstanceBroadcastWrites.mask() : reg::kGrbmGfxIndex_InstanceIndex.place(instance);
  value |= sh == kAll ? reg::kGrbmGfxIndex_ShBroadcastWrites.mask() : reg::kGrbmGfxIndex_ShIndex.place(sh);
  value |= se == kAll ? reg::kGrbmGfxIndex_SeBroadcastWrites.mask() : reg::kGrbmGfxIndex_SeIndex.place(se);
  return value;
}

AmdPolarisAccess::GrbmSelection::GrbmSelection(AmdPolarisAccess& access, uint32_t se, uint32_t sh, uint32_t instance) : access_(access) {
  access_.grbm_mutex_.lock();
  access_.write_grbm_locked(grbm_index_value(se, sh, instance));
}

AmdPolarisAccess::GrbmSelection::~GrbmSelection() {
  access_.write_grbm_locked(kGrbmBroadcast);
  access_.grbm_mutex_.unlock();
}

void AmdPolarisAccess::GrbmSelection::select(uint32_t se, uint32_t sh, uint32_t instance) {
  access_.write_grbm_locked(grbm_index_value(se, sh, instance));
}

uint32_t AmdPolarisAccess::srbm_value(uint32_t me, uint32_t pipe, uint32_t queue, uint32_t vmid) {
  return reg::kSrbmGfxCntl_Pipeid.place(pipe) | reg::kSrbmGfxCntl_Meid.place(me) | reg::kSrbmGfxCntl_Vmid.place(vmid) |
         reg::kSrbmGfxCntl_Queueid.place(queue);
}

AmdPolarisAccess::SrbmSelection::SrbmSelection(AmdPolarisAccess& access, uint32_t me, uint32_t pipe, uint32_t queue, uint32_t vmid)
    : access_(access) {
  access_.srbm_mutex_.lock();
  access_.write(reg::kSrbmGfxCntl, srbm_value(me, pipe, queue, vmid));
}

AmdPolarisAccess::SrbmSelection::~SrbmSelection() {
  access_.write(reg::kSrbmGfxCntl, 0);
  access_.srbm_mutex_.unlock();
}

void AmdPolarisAccess::SrbmSelection::select(uint32_t me, uint32_t pipe, uint32_t queue, uint32_t vmid) {
  access_.write(reg::kSrbmGfxCntl, srbm_value(me, pipe, queue, vmid));
}

SafeModeResult AmdPolarisAccess::enter_safe_mode(bool features_enabled) {
  kernel::ScopedMutex guard(safe_mode_mutex_);
  const uint32_t rlc_cntl = read(reg::kRlcCntl);
  if (!features_enabled || !reg::kRlcCntl_RlcEnableF32.take(rlc_cntl)) return SafeModeResult::NotNeeded;
  // Step 1: the value written is RLC_CNTL's content with CMD and MESSAGE = 1 (what the reference driver writes).
  const uint32_t command_bits = reg::kRlcSafeMode_Cmd.mask() | reg::kRlcSafeMode_Message.mask();
  write(reg::kRlcSafeMode, (rlc_cntl & ~command_bits) | reg::kRlcSafeMode_Cmd.mask() | reg::kRlcSafeMode_Message.place(1));
  safe_mode_ = true;   // the request is out: exit_safe_mode() must take it back even if a wait below fails
  const uint32_t status = reg::kRlcGpmStat_GfxClockStatus.mask() | reg::kRlcGpmStat_GfxPowerStatus.mask();
  if (!wait(reg::kRlcGpmStat, status, status)) [[unlikely]] return SafeModeResult::ClockOrPowerTimeout;
  if (!wait(reg::kRlcSafeMode, reg::kRlcSafeMode_Cmd.mask(), 0)) [[unlikely]] return SafeModeResult::AckTimeout;
  return SafeModeResult::Entered;
}

bool AmdPolarisAccess::exit_safe_mode() {
  kernel::ScopedMutex guard(safe_mode_mutex_);
  if (!safe_mode_) return true;
  safe_mode_ = false;
  const uint32_t rlc_cntl = read(reg::kRlcCntl);
  const uint32_t command_bits = reg::kRlcSafeMode_Cmd.mask() | reg::kRlcSafeMode_Message.mask();
  write(reg::kRlcSafeMode, (rlc_cntl & ~command_bits) | reg::kRlcSafeMode_Cmd.mask());
  return wait(reg::kRlcSafeMode, reg::kRlcSafeMode_Cmd.mask(), 0);
}

bool AmdPolarisAccess::serdes_wait_idle(uint32_t shader_engines, uint32_t sh_per_se) {
  {
    GrbmSelection selection(*this, 0, 0);
    for (uint32_t se = 0; se < shader_engines; ++se) {
      for (uint32_t sh = 0; sh < sh_per_se; ++sh) {
        selection.select(se, sh);
        if (!wait(reg::kRlcSerdesCuMasterBusy, 0xFFFFFFFFu, 0)) [[unlikely]] return false;
      }
    }
  }
  return wait(reg::kRlcSerdesNoncuMasterBusy, kNoncuIdleMask, 0);
}

void AmdPolarisAccess::serdes_command(BpmRegister bpm, uint32_t command) {
  {
    kernel::ScopedMutex guard(grbm_mutex_);
    write_grbm_locked(kGrbmBroadcast);
  }
  write(reg::kRlcSerdesWrCuMasterMask, 0xFFFFFFFFu);
  write(reg::kRlcSerdesWrNoncuMasterMask, 0xFFFFFFFFu);
  uint32_t clear = reg::kRlcSerdesWrCtrl_WriteCommand.mask() | reg::kRlcSerdesWrCtrl_ReadCommand.mask() | reg::kRlcSerdesWrCtrl_P1Select.mask() |
                   reg::kRlcSerdesWrCtrl_P2Select.mask() | reg::kRlcSerdesWrCtrl_RddataReset.mask() | reg::kRlcSerdesWrCtrl_PowerDown.mask() |
                   reg::kRlcSerdesWrCtrl_PowerUp.mask() | reg::kRlcSerdesWrCtrl_ShortFormat.mask() | reg::kRlcSerdesWrCtrl_SrbmOverride.mask();
  // Stoney keeps the old BPM_DATA and REG_ADDR bits (6.4): they are only ORed into.
  if (info_.chip != Chip::Stoney) clear |= reg::kRlcSerdesWrCtrl_BpmData.mask() | reg::kRlcSerdesWrCtrl_RegAddr.mask();
  const uint32_t value = (read(reg::kRlcSerdesWrCtrl) & ~clear) | reg::kRlcSerdesWrCtrl_RsvdBpmAddr.mask() |
                         reg::kRlcSerdesWrCtrl_BpmData.place(command) | reg::kRlcSerdesWrCtrl_RegAddr.place(static_cast<uint32_t>(bpm)) |
                         reg::kRlcSerdesWrCtrl_BpmAddr.place(0xFF);
  write(reg::kRlcSerdesWrCtrl, value);
}

void AmdPolarisAccess::apply_golden(ArrayView<const tables::GoldenEntry> table) {
  kernel::ScopedMutex guard(grbm_mutex_);
  for (const tables::GoldenEntry& entry : table) {
    if (entry.mask == 0xFFFFFFFFu) {
      write(entry.reg, entry.value);
    } else {
      write(entry.reg, (read(entry.reg) & ~entry.mask) | entry.value);
    }
  }
}

amd_fw::SmuStatus AmdPolarisAccess::smc_message(uint16_t message, uint32_t argument, bool has_argument, uint32_t* result) {
  return mailbox_.send(message, argument, has_argument, result);
}

// ------------------------------------------------------------------------------------------------------------------ golden lists

GoldenList common_golden(Chip chip) {
  GoldenList list;
  switch (chip) {
    case Chip::Topaz: add(list, tables::vi::kIcelandMgcgCgcgInit); break;
    case Chip::Fiji: add(list, tables::vi::kFijiMgcgCgcgInit); break;
    case Chip::Tonga: add(list, tables::vi::kTongaMgcgCgcgInit); break;
    case Chip::Carrizo: add(list, tables::vi::kCzMgcgCgcgInit); break;
    case Chip::Stoney: add(list, tables::vi::kStoneyMgcgCgcgInit); break;
    case Chip::Polaris10: case Chip::Polaris11: case Chip::Polaris12: case Chip::VegaM: case Chip::Count: break;
  }
  return list;
}

GoldenList gmc_golden(Chip chip) {
  GoldenList list;
  switch (chip) {
    case Chip::Topaz:
      add(list, kTopazGmcMgcgCgcgInit);
      add(list, kTopazGmcGoldenSettingsA11);
      break;
    case Chip::Fiji:
      add(list, tables::gmc::kFijiMgcgCgcgInit);
      add(list, tables::gmc::kGoldenSettingsFijiA10);
      break;
    case Chip::Tonga:
      add(list, tables::gmc::kTongaMgcgCgcgInit);
      add(list, tables::gmc::kGoldenSettingsTongaA11);
      break;
    case Chip::Polaris11: case Chip::Polaris12: case Chip::VegaM: add(list, tables::gmc::kGoldenSettingsPolaris11A11); break;
    case Chip::Polaris10: add(list, tables::gmc::kGoldenSettingsPolaris10A11); break;
    case Chip::Carrizo: add(list, tables::gmc::kCzMgcgCgcgInit); break;
    case Chip::Stoney:
      add(list, tables::gmc::kStoneyMgcgCgcgInit);
      add(list, tables::gmc::kGoldenSettingsStoneyCommon);
      break;
    case Chip::Count: break;
  }
  return list;
}

GoldenList gfx_golden(Chip chip, bool sriov) {
  GoldenList list;
  if (sriov && chip == Chip::Fiji) {
    add(list, tables::xgpu::kXgpuFijiMgcgCgcgInit);
    add(list, tables::xgpu::kXgpuFijiGoldenSettingsA10);
    add(list, tables::xgpu::kXgpuFijiGoldenCommonAll);
    return list;
  }
  if (sriov && chip == Chip::Tonga) {
    add(list, tables::xgpu::kXgpuTongaMgcgCgcgInit);
    add(list, tables::xgpu::kXgpuTongaGoldenSettingsA11);
    add(list, tables::xgpu::kXgpuTongaGoldenCommonAll);
    return list;
  }
  switch (chip) {
    case Chip::Topaz:
      add(list, tables::gfx::kIcelandMgcgCgcgInit);
      add(list, tables::gfx::kGoldenSettingsIcelandA11);
      add(list, tables::gfx::kIcelandGoldenCommonAll);
      break;
    case Chip::Fiji:
      add(list, tables::gfx::kFijiMgcgCgcgInit);
      add(list, tables::gfx::kGoldenSettingsFijiA10);
      add(list, tables::gfx::kFijiGoldenCommonAll);
      break;
    case Chip::Tonga:
      add(list, tables::gfx::kTongaMgcgCgcgInit);
      add(list, tables::gfx::kGoldenSettingsTongaA11);
      add(list, tables::gfx::kTongaGoldenCommonAll);
      break;
    case Chip::VegaM:
      add(list, tables::gfx::kGoldenSettingsVegamA11);
      add(list, tables::gfx::kVegamGoldenCommonAll);
      break;
    case Chip::Polaris11: case Chip::Polaris12:
      add(list, tables::gfx::kGoldenSettingsPolaris11A11);
      add(list, tables::gfx::kPolaris11GoldenCommonAll);
      break;
    case Chip::Polaris10:
      add(list, tables::gfx::kGoldenSettingsPolaris10A11);
      add(list, tables::gfx::kPolaris10GoldenCommonAll);
      break;
    case Chip::Carrizo:
      add(list, tables::gfx::kCzMgcgCgcgInit);
      add(list, tables::gfx::kCzGoldenSettingsA11);
      add(list, tables::gfx::kCzGoldenCommonAll);
      break;
    case Chip::Stoney:
      add(list, tables::gfx::kStoneyMgcgCgcgInit);
      add(list, tables::gfx::kStoneyGoldenSettingsA11);
      add(list, tables::gfx::kStoneyGoldenCommonAll);
      break;
    case Chip::Count: break;
  }
  return list;
}

GoldenList sdma_golden(Chip chip) {
  GoldenList list;
  switch (chip) {
    case Chip::Topaz:
      add(list, tables::sdma24::kIcelandMgcgCgcgInit);
      add(list, tables::sdma24::kGoldenSettingsIcelandA11);
      break;
    case Chip::Fiji:
      add(list, tables::sdma::kFijiMgcgCgcgInit);
      add(list, tables::sdma::kGoldenSettingsFijiA10);
      break;
    case Chip::Tonga:
      add(list, tables::sdma::kTongaMgcgCgcgInit);
      add(list, tables::sdma::kGoldenSettingsTongaA11);
      break;
    case Chip::Polaris11: case Chip::Polaris12: case Chip::VegaM: add(list, tables::sdma::kGoldenSettingsPolaris11A11); break;
    case Chip::Polaris10: add(list, tables::sdma::kGoldenSettingsPolaris10A11); break;
    case Chip::Carrizo:
      add(list, tables::sdma::kCzMgcgCgcgInit);
      add(list, tables::sdma::kCzGoldenSettingsA11);
      break;
    case Chip::Stoney:
      add(list, tables::sdma::kStoneyMgcgCgcgInit);
      add(list, tables::sdma::kStoneyGoldenSettingsA11);
      break;
    case Chip::Count: break;
  }
  return list;
}

void apply_golden(AmdPolarisAccess& access, const GoldenList& list) {
  for (uint32_t i = 0; i < list.count && i < 4; ++i) access.apply_golden(list.tables[i]);
}

void apply_gfx_golden(AmdPolarisAccess& access, bool sriov) {
  apply_golden(access, gfx_golden(access.info().chip, sriov));
  if (access.info().chip == Chip::Polaris10) {
    access.smc_update(reg::kCgAclkCntl, reg::kCgAclkCntl_AclkDivider.mask(), reg::kCgAclkCntl_AclkDivider.place(kPolaris10AclkDivider));
  }
}

}  // namespace hardware::amd_polaris
