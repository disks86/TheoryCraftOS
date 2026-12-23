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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA4xx/AdrenoA4xxInit.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA4xx/AdrenoA4xxMicrocode.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA4xx/AdrenoA4xxRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsInit.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsWriter.hpp"
#include "ObjectContainer/List.hpp"

namespace hardware::adreno_a4xx {

using adreno_cs::Generation;

namespace {

void write(driver::IRegisterSpace& registers, uint32_t dword, uint32_t value) { registers.write32(reg::byte(dword), value); }

// One row of the clock-gating table: a register (or the first of four instances) and its value.
struct GatingRow {
  uint32_t (*instance)(uint32_t);   // per-instance register, or nullptr
  uint32_t single;                  // the register when `instance` is null
  uint32_t value;
};

}  // namespace

const char* init_error_name(InitError error) {
  static constexpr const char* kNames[] = {"none", "no chip", "protect list does not fit", "ring not attached", "out of memory",
                                           "firmware upload failed", "stream did not fit the ring", "CP not idle after CP_ME_INIT",
                                           "SP/TP power rail did not come up", "VBIF did not halt"};
  const uint8_t index = static_cast<uint8_t>(error);
  return index < sizeof(kNames) / sizeof(kNames[0]) ? kNames[index] : "unknown";
}

// --- VBIF ---

void program_vbif(driver::IRegisterSpace& registers, const ChipInfo& chip) {
  switch (chip.vbif) {
    case VbifTable::A405:
      write(registers, reg::kVbifRoundRobinQosArb, 3);
      return;
    case VbifTable::A420:
      write(registers, reg::kVbifAbitSort, 0x0001001F);
      write(registers, reg::kVbifAbitSortConf, 0x000000A4);
      write(registers, reg::kVbifGateOffWrreqEn, 1);
      write(registers, reg::kVbifInRdLimConf0, 0x18181818);
      write(registers, reg::kVbifInRdLimConf1, 0x18);
      write(registers, reg::kVbifInWrLimConf0, 0x18181818);
      write(registers, reg::kVbifInWrLimConf1, 0x18);
      write(registers, reg::kVbifRoundRobinQosArb, 3);
      return;
    case VbifTable::A430:
      write(registers, reg::kVbifGateOffWrreqEn, 1);
      write(registers, reg::kVbifInRdLimConf0, 0x18181818);
      write(registers, reg::kVbifInRdLimConf1, 0x18);
      write(registers, reg::kVbifInWrLimConf0, 0x18181818);
      write(registers, reg::kVbifInWrLimConf1, 0x18);
      write(registers, reg::kVbifRoundRobinQosArb, 3);
      return;
  }
}

// --- Clock gating (15), in the order of the document's table; the per-instance rows write instances 0..3 ---

void program_clock_gating(driver::IRegisterSpace& registers, const ChipInfo& chip) {
  const GatingRow per_instance[] = {
      {reg::kRbbmClockCtlTp, 0, 0x02222202},  {reg::kRbbmClockCtl2Tp, 0, 0x00002222}, {reg::kRbbmClockHystTp, 0, 0x0E739CE7},
      {reg::kRbbmClockDelayTp, 0, 0x00111111}, {reg::kRbbmClockCtlSp, 0, 0x22222222}, {reg::kRbbmClockCtl2Sp, 0, 0x00222222},
      {reg::kRbbmClockHystSp, 0, 0x00000104}, {reg::kRbbmClockDelaySp, 0, 0x00000081}, {reg::kRbbmClockCtlRb, 0, 0x22222222},
      {reg::kRbbmClockCtl2Rb, 0, chip.rb_l1_gating_off ? 0x00002020u : 0x00022020u},
  };
  for (const GatingRow& row : per_instance)
    for (uint32_t i = 0; i < 4; ++i) write(registers, row.instance(i), row.value);
  if (chip.has_ccu) {
    for (uint32_t i = 0; i < 4; ++i) write(registers, reg::kRbbmClockCtlMarbCcu(i), 0x00000922);
    for (uint32_t i = 0; i < 4; ++i) write(registers, reg::kRbbmClockHystRbMarbCcu(i), 0);
    for (uint32_t i = 0; i < 4; ++i) write(registers, reg::kRbbmClockDelayRbMarbCcuL1(i), 1);
  }
  const GatingRow global[] = {
      {nullptr, reg::kRbbmClockModeGpc, 0x02222222},          {nullptr, reg::kRbbmClockHystGpc, 0x04100104},
      {nullptr, reg::kRbbmClockDelayGpc, 0x00022222},         {nullptr, reg::kRbbmClockCtlUche, 0x22222222},
      {nullptr, reg::kRbbmClockCtl2Uche, 0x02222222},         {nullptr, reg::kRbbmClockCtl3Uche, 0},
      {nullptr, reg::kRbbmClockCtl4Uche, 0},                  {nullptr, reg::kRbbmClockHystUche, 0x00004444},
      {nullptr, reg::kRbbmClockDelayUche, 0x00001112},        {nullptr, reg::kRbbmClockCtlComDcom, 0x00000022},
      {nullptr, reg::kRbbmClockHystComDcom, 0x0000010F},      {nullptr, reg::kRbbmClockDelayComDcom, 0x00000022},
      {nullptr, reg::kRbbmClockCtlTseRasRbbm, 0x00222222},    {nullptr, reg::kRbbmClockHystTseRasRbbm, 0x00004104},
      {nullptr, reg::kRbbmClockDelayTseRasRbbm, 0x00000222},  {nullptr, reg::kRbbmClockCtlHlsq, 0},
      {nullptr, reg::kRbbmClockHystHlsq, 0},                  {nullptr, reg::kRbbmClockDelayHlsq, 0x00220000},
      {nullptr, reg::kRbbmClockCtl, chip.top_clock_gating_off ? 0u : 0xAAAAAAAAu},
      {nullptr, reg::kRbbmClockCtl2, 0},
  };
  for (const GatingRow& row : global) write(registers, row.single, row.value);
}

// --- Protection ---

Optional<uint32_t> protect_entry(uint32_t dword, uint32_t log2_count) {
  if (log2_count > 31) [[unlikely]] return Optional<uint32_t>();
  const uint64_t count = uint64_t{1} << log2_count;
  const uint64_t byte_address = uint64_t{dword} << 2;
  if (byte_address > 0xFFFFFu || (dword & (count - 1)) != 0) [[unlikely]] return Optional<uint32_t>();
  return Optional<uint32_t>(0x60000000u | (log2_count << 24) | static_cast<uint32_t>(byte_address));
}

bool build_protect_list(const ChipInfo& chip, IommuKind iommu, ProtectList* out) {
  struct Range {
    uint32_t dword, log2;
  };
  Range ranges[kMaxProtectSlots + 4];
  uint32_t n = 0;
  // 1. RBBM. (2. SECVID only in secure mode, which the unit never enters.) 3. CP. 4. RB, HLSQ, VPC.
  static constexpr Range kCommon[] = {{0x0004, 2}, {0x0008, 3}, {0x0010, 4}, {0x0020, 5}, {0x0040, 6}, {0x0080, 4},
                                      {0x0200, 7}, {0x0580, 4}, {0x0cc0, 0}, {0x0e00, 0}, {0x0e60, 1}};
  for (const Range& r : kCommon) ranges[n++] = r;
  // 5. The ranges the SoC's XPU rejects.
  if (chip.xpu_protect) {
    ranges[n++] = {0x2c00, 10};
    ranges[n++] = {0x3300, 8};
    ranges[n++] = {0x3400, 10};
  }
  // 6. The IOMMU's registers.
  if (iommu == IommuKind::SmmuV1) ranges[n++] = {0x4000, 14};
  if (iommu == IommuKind::Mmu500) ranges[n++] = {0x48000 / 4, 10};
  if (n > chip.protect_slots || n > kMaxProtectSlots) [[unlikely]] return false;
  ProtectList list;
  for (uint32_t i = 0; i < n; ++i) {
    const Optional<uint32_t> entry = protect_entry(ranges[i].dword, ranges[i].log2);
    if (!entry) [[unlikely]] return false;
    list.entries[i] = *entry;
  }
  list.count = n;
  *out = list;
  return true;
}

bool program_protect(driver::IRegisterSpace& registers, const ChipInfo& chip, const ProtectList& list) {
  if (list.count > chip.protect_slots || list.count > kMaxProtectSlots) [[unlikely]] return false;
  write(registers, reg::kCpProtectCtrl, kProtectCtrlOn);
  for (uint32_t i = 0; i < list.count; ++i) write(registers, protect_slot_register(i), list.entries[i]);
  return true;
}

// --- Steps 1 to 17 ---

InitError init_hardware(driver::IRegisterSpace& registers, const InitParams& params) {
  if (!params.chip) [[unlikely]] return InitError::NoChip;
  const ChipInfo& chip = *params.chip;
  ProtectList protect;
  if (!build_protect_list(chip, params.iommu, &protect)) [[unlikely]] return InitError::Protect;
  // 1.
  program_vbif(registers, chip);
  // 2.
  write(registers, reg::kRbbmGpuBusyMasked, kGpuBusyMaskAll);
  // 3.
  write(registers, reg::kRbbmSpHystCnt, kSpHysteresis);
  write(registers, reg::kRbbmWaitIdleClocksCtl, kWaitIdleClocks);
  if (chip.idle_clocks_ctl2) write(registers, reg::kRbbmWaitIdleClocksCtl2, kWaitIdleClocks2);
  // 4.
  write(registers, reg::kRbbmAhbCtl0, kAhbCtl0);
  write(registers, reg::kRbbmAhbCtl1, kAhbCtl1);
  // 5.
  write(registers, reg::kRbbmRbbmCtl, kRbbmCtlPowerCounters);
  // 6.
  write(registers, reg::kRbbmInterfaceHangIntCtl, kInterfaceHangDetect);
  // 7.
  write(registers, reg::kRbGmemBaseAddr, params.gmem_base >> 14);
  // 8.
  write(registers, reg::kRbbmPerfctrCtl, 1);
  write(registers, reg::kCpPerfctrCpSel0, 0);   // CP_ALWAYS_COUNT
  // 9. (every part, as the vendor kernel does; mainline writes it on A430 only)
  write(registers, reg::kUcheCacheWaysVfd, kUcheWaysVfd);
  // 10.
  write(registers, reg::kUcheTrapBaseLo, kUcheTrapBase);
  write(registers, reg::kUcheTrapBaseHi, kUcheTrapBase);
  // 11.
  write(registers, reg::kCpDebug, cp_debug_value(chip, params.bootstrap));
  // 12.
  if (chip.regfile_sleep) {
    write(registers, reg::kRbbmSpRegfileSleepCntl0, kRegfileSleep);
    write(registers, reg::kRbbmSpRegfileSleepCntl1, kRegfileSleep);
  }
  // 13.
  program_clock_gating(registers, chip);
  // 14.
  if (chip.hlsq_early_cycle) (void)registers.update32(reg::byte(reg::kRbbmClockDelayHlsq), reg::kCgcHlsqEarlyCyc.mask(), reg::kCgcHlsqEarlyCyc.place(kHlsqEarlyCycles));
  // 15.
  if (!program_protect(registers, chip, protect)) [[unlikely]] return InitError::Protect;
  // 16.
  write(registers, reg::kRbbmInt0Mask, params.interrupt_mask);
  // 17.
  if (chip.peak_power_detection) program_peak_power(registers);
  // SP/TP hardware power collapse (15), when asked for on a part with the rail; written last, after the rest of the start state.
  if (params.sptp_hardware_collapse && chip.sptp_power_rail) write(registers, reg::kCpPowerCollapseCntl, kPowerCollapseEnable);
  return InitError::None;
}

uint32_t cp_debug_value(const ChipInfo& chip, bool bootstrap) {
  uint32_t debug = kCpDebugMiu128;
  if (chip.cp_debug_skip_ib2) debug |= kCpDebugSkipIb2Disable;
  if (bootstrap && chip.bootstrap_chicken_bit) debug |= kCpDebugBootstrapChicken;
  return debug;
}

bool sptp_idle(driver::IRegisterSpace& registers, const ChipInfo& chip) {
  if (!chip.sptp_power_rail) return true;
  if ((registers.read32(reg::byte(reg::kCpPowerCollapseCntl)) & kPowerCollapseEnabledBit) == 0) return true;
  return (registers.read32(reg::byte(reg::kRbbmPowerStatus)) & kPowerStatusSpTpOn) == 0;
}

void program_peak_power(driver::IRegisterSpace& registers) {
  write(registers, reg::kRbbmPpdEpochInterThHighClearThr, 0x003F0101);
  write(registers, reg::kRbbmPpdEpochInterThLow, 0x00000101);
  write(registers, reg::kRbbmPpdV2SpPwrWeights, 0x00085014);
  write(registers, reg::kRbbmPpdV2SpRbEpochTh, 0x00000B46);
  write(registers, reg::kRbbmPpdV2TpConfig, 0xE4525111);
  write(registers, reg::kRbbmPpdRampV2Control, 0x0000000B);
  write(registers, reg::kRbbmPpdCtrl, kPpdEnable);
}

void peak_power_level_change(driver::IRegisterSpace& registers, const ChipInfo& chip, bool turbo) {
  if (!chip.peak_power_detection) return;
  write(registers, reg::kRbbmPpdCtrl, turbo ? kPpdTurboReset : kPpdNonTurboReset);
  write(registers, reg::kRbbmPpdCtrl, turbo ? kPpdTurbo : kPpdEnable);
}

// --- SP/TP rail ---

bool sptp_power_up(driver::IRegisterSpace& registers, const ChipInfo& chip, driver::ITimeSource& time) {
  if (!chip.sptp_power_rail) return true;
  write(registers, reg::kRbbmPowerCntlIp, kPowerCntlIpOn);
  return registers.poll32(reg::byte(reg::kRbbmPowerStatus), kPowerStatusSpTpOn, kPowerStatusSpTpOn, time, kSpTpTimeoutUs, kSpTpPollUs);
}

void sptp_collapse(driver::IRegisterSpace& registers, const ChipInfo& chip) {
  if (!chip.sptp_power_rail) return;
  write(registers, reg::kRbbmPowerCntlIp, kPowerCntlIpCollapse);
}

// --- Recovery helpers ---

bool halt_vbif(driver::IRegisterSpace& registers, driver::ITimeSource& time) {
  write(registers, reg::kVbifXinHaltCtrl0, kVbifXinClients);
  const bool drained = registers.poll32(reg::byte(reg::kVbifXinHaltCtrl1), kVbifXinClients, kVbifXinClients, time, kVbifHaltTimeoutUs, 100);
  write(registers, reg::kVbifXinHaltCtrl0, 0);
  return drained;
}

void soft_reset(driver::IRegisterSpace& registers) {
  write(registers, reg::kRbbmSwResetCmd, 1);
  (void)registers.read32(reg::byte(reg::kRbbmSwResetCmd));
  write(registers, reg::kRbbmSwResetCmd, 0);
}

// --- CP start ---

bool RbbmIdleTest::idle() { return (registers_.read32(reg::byte(reg::kRbbmStatus)) & kRbbmStatusGpuBusy) == 0; }

namespace {

// Section 8 cold start, steps 2-7: the loaders, the CP started, the bootstrap packet with its WPTR trailer, the idle wait and CP_DEBUG bit 14 cleared.
InitError bootstrap_microcode(driver::IRegisterSpace& registers, allocators::IAllocator& allocator, const CpStartParams& p, adreno_cs::IRptrReader& rptr,
                              adreno_cs::WptrDoorbell& doorbell, RbbmIdleTest& idle, driver::ITimeSource& time) {
  // 2, 3.
  if (!upload_bootstrap_loaders(registers, *p.pm4, *p.pfp)) [[unlikely]] return InitError::Firmware;
  // 4.
  write(registers, reg::kCpMeCntl, 0);
  // 5, 6: the packet and the RMW are published; the CP_INTERRUPT after them is written but left for the RMW to publish.
  List<uint32_t> head(allocator);
  adreno_cs::StreamWriter writer(Generation::A4xx, head);
  write_bootstrap_packet(writer, allocator, *p.pm4, *p.pfp);
  write_wptr_step(writer);
  List<uint32_t> tail(allocator);
  adreno_cs::StreamWriter trailer(Generation::A4xx, tail);
  write_trailer_interrupt(trailer);
  if (!writer.ok() || !trailer.ok()) [[unlikely]] {
    const bool oom = writer.error() == adreno_cs::WriterError::OutOfMemory || trailer.error() == adreno_cs::WriterError::OutOfMemory;
    return oom ? InitError::OutOfMemory : InitError::Firmware;
  }
  if (head.view().size() + tail.view().size() > p.ring->size_dwords() - 1) [[unlikely]] return InitError::Firmware;
  if (p.ring->write_stream(Generation::A4xx, head.view(), rptr, time) != adreno_cs::RingStatus::Ok) [[unlikely]] return InitError::Stream;
  const uint32_t published = p.ring->write_position();
  if (p.ring->write_stream(Generation::A4xx, tail.view(), rptr, time) != adreno_cs::RingStatus::Ok) [[unlikely]] return InitError::Stream;
  // Everything reaches memory first (the CP moves WPTR over the interrupt itself), then WPTR goes only to the end of the RMW.
  const uint32_t end = p.ring->commit();
  if (doorbell.ring(published) != adreno_cs::WptrStatus::Written) [[unlikely]] return InitError::Stream;
  // 7.
  if (adreno_cs::wait_idle(rptr, end, idle, time) != adreno_cs::IdleStatus::Idle) [[unlikely]] return InitError::NotIdle;
  if (p.chip->bootstrap_chicken_bit) write(registers, reg::kCpDebug, cp_debug_value(*p.chip, false));
  return InitError::None;
}

}  // namespace

InitError start_cp(driver::IRegisterSpace& registers, allocators::IAllocator& allocator, const CpStartParams& p, driver::ITimeSource& time) {
  if (!p.ring || !p.memptrs || !p.ring->ready() || !p.memptrs->valid()) [[unlikely]] return InitError::Ring;
  if (!p.pm4 || !p.pfp || p.pm4->loaded_dwords() == 0 || p.pfp->loaded_dwords() == 0) [[unlikely]] return InitError::Firmware;
  if (p.ring->gpu_address() > 0xFFFFFFFFull || p.ring->size_dwords() * 4 != kRingBytes) [[unlikely]] return InitError::Ring;
  // 18.
  p.ring->reset();
  p.memptrs->set_rptr(0);
  if (adreno_cs::fence_before(p.last_fence_issued, p.memptrs->fence())) p.memptrs->set_fence(p.last_fence_issued);
  p.memptrs->clean();
  // 19, 20.
  write(registers, reg::kCpRbCntl, kRbCntl);
  write(registers, reg::kCpRbBase, static_cast<uint32_t>(p.ring->gpu_address()));
  adreno_cs::MmioRptrReader rptr(registers, reg::kCpRbRptr);
  adreno_cs::WptrDoorbell doorbell(registers, Generation::A4xx, time);
  RbbmIdleTest idle(registers);
  switch (p.load) {
    case MicrocodeLoad::Registers:
      // 21, 22: ME (PM4) then PFP, each from address 0 with every dword but the header.
      if (adreno_cs::upload_through_ports(registers, Generation::A4xx, *p.pm4, *p.pfp) != adreno_cs::LoadError::None) [[unlikely]] return InitError::Firmware;
      // 23.
      write(registers, reg::kCpMeCntl, 0);
      break;
    case MicrocodeLoad::Warm:
      // Only the jump tables (8): the instruction RAMs kept their contents over the soft reset.
      if (!upload_jump_tables(registers, *p.pm4, *p.pfp)) [[unlikely]] return InitError::Firmware;
      write(registers, reg::kCpMeCntl, 0);
      break;
    case MicrocodeLoad::Bootstrap: {
      if (!p.chip) [[unlikely]] return InitError::NoChip;
      const InitError error = bootstrap_microcode(registers, allocator, p, rptr, doorbell, idle, time);
      if (error != InitError::None) [[unlikely]] {
        write(registers, reg::kCpMeCntl, adreno_cs::kMeCntlHalt);
        return error;
      }
      break;
    }
  }
  // 24.
  List<uint32_t> stream(allocator);
  adreno_cs::StreamWriter writer(Generation::A4xx, stream);
  adreno_cs::MeInitParams me_init;
  me_init.a3xx_error_checking = p.error_checking;
  adreno_cs::write_me_init(writer, me_init);
  InitError error = InitError::None;
  if (!writer.ok()) [[unlikely]] {
    error = writer.error() == adreno_cs::WriterError::OutOfMemory ? InitError::OutOfMemory : InitError::Stream;
  } else {
    if (p.ring->write_stream(Generation::A4xx, stream.view(), rptr, time) != adreno_cs::RingStatus::Ok) [[unlikely]] {
      error = InitError::Stream;
    } else if (doorbell.ring(p.ring->commit()) != adreno_cs::WptrStatus::Written) [[unlikely]] {
      error = InitError::Stream;
    } else if (adreno_cs::wait_idle(rptr, p.ring->committed(), idle, time) != adreno_cs::IdleStatus::Idle) [[unlikely]] {
      error = InitError::NotIdle;
    }
  }
  if (error != InitError::None) [[unlikely]] write(registers, reg::kCpMeCntl, adreno_cs::kMeCntlHalt);
  return error;
}

}  // namespace hardware::adreno_a4xx
