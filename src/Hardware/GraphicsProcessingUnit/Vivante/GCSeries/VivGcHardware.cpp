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

#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcHardware.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcRegisters.hpp"

namespace hardware::viv_gc {

namespace {

constexpr uint64_t kWindowGranule = 128ull << 20;   // the command area address is rounded down to 128 MiB
constexpr uint64_t k2GiB = 2ull << 30;

// PM_MODULE_CONTROLS bit 15: set by the kernel on older revisions; no source names it.
constexpr uint32_t kModuleControlsBit15 = 1u << 15;

// PM_PULSE_EATER single bits (section 7 step 6; only the values the drivers write are known).
constexpr uint32_t kPulseBit16 = 1u << 16, kPulseBit17 = 1u << 17, kPulseBit23 = 1u << 23;

constexpr uint32_t fscale_for(uint32_t freq_scale) { return 1u << (VivGcHardware::kMaxFreqScale - freq_scale); }

}  // namespace

LinearWindow choose_linear_window(const VivGcIdentity& id, uint64_t command_area_physical) {
  const uint64_t base = command_area_physical & ~(kWindowGranule - 1);
  LinearWindow window;
  if (!id.pipe_3d() || id.has(kMinor0_Mc20) || id.mmu == MmuVersion::V2) {
    window.memory_base = base >= k2GiB ? k2GiB : base;
  } else if (base + kWindowGranule >= k2GiB) {
    // Memory controller 1.0: the tile-status client ignores the window offset, so the TS and the PE would see different memory.
    window.memory_base = k2GiB;
    window.disable_fast_clear = true;
  }
  return window;
}

uint32_t VivGcHardware::read_fe(uint32_t offset) {
  if (offset >= reg::kFeDmaStatus && offset <= reg::kFeAutoFlush) (void)registers_.read32(offset);
  return registers_.read32(offset);
}

void VivGcHardware::write_pm(uint32_t offset, uint32_t value) {
  const uint32_t at = offset + identity_.pm_offset();
  registers_.write32(at, value);
  (void)registers_.read32(at);   // posted: the write must reach the core before the next step
}

bool VivGcHardware::idle() { return (read(reg::kHiIdleState) & identity_.idle_mask) == identity_.idle_mask; }

bool VivGcHardware::wait_idle(uint64_t timeout_us, uint64_t interval_us) {
  return driver::IRegisterSpace::poll(time_, timeout_us, interval_us, [&] { return idle(); });
}

bool VivGcHardware::soft_reset(uint32_t freq_scale) {
  if (freq_scale > kMaxFreqScale) [[unlikely]] return false;
  const bool secure = identity_.security == SecurityMode::KernelSecure;
  const uint32_t idle_both = reg::kHiClockControl_Idle3d.mask() | reg::kHiClockControl_Idle2d.mask();
  const uint64_t start = time_.now_us();
  reset_attempts_ = 0;
  for (;;) {
    ++reset_attempts_;
    // 1. Module clock gating off.
    write_pm(reg::kPmPowerControls, 0);
    // 2. Pulse eater: the base value with bit 17, then with DISABLE as well.
    const uint32_t pulse = kPulseEaterBase | kPulseBit17;
    write_pm(reg::kPmPulseEater, pulse);
    write_pm(reg::kPmPulseEater, pulse | reg::kPmPulseEater_Disable.mask());
    // 3. The clock divider, latched.
    uint32_t control = reg::kHiClockControl_FscaleVal.place(fscale_for(freq_scale));
    write(reg::kHiClockControl, control | reg::kHiClockControl_FscaleCmdLoad.mask());
    write(reg::kHiClockControl, control);
    // 4. Isolate the GPU.
    control |= reg::kHiClockControl_IsolateGpu.mask();
    write(reg::kHiClockControl, control);
    // 5. The reset itself.
    if (secure) {
      write(reg::kMmuv2AhbControl, reg::kMmuv2AhbControl_Reset.mask());
    } else {
      control |= reg::kHiClockControl_SoftReset.mask();
      write(reg::kHiClockControl, control);
    }
    // 6. Hold.
    time_.delay_us(kResetHoldUs);
    // 7. Release the reset, then the isolation.
    control &= ~reg::kHiClockControl_SoftReset.mask();
    write(reg::kHiClockControl, control);
    control &= ~reg::kHiClockControl_IsolateGpu.mask();
    write(reg::kHiClockControl, control);

    bool ok = idle();                                                                     // 8.
    if (ok) {
      control = read(reg::kHiClockControl);                                               // 9.
      ok = (control & idle_both) == idle_both;
    }
    if (ok && identity_.mmu == MmuVersion::V2) {                                          // 10.
      const uint32_t mmu = read(secure ? reg::kMmuv2SecControl : reg::kMmuv2Control);
      ok = (mmu & reg::kMmuv2Control_Enable.mask()) == 0;
    }
    if (ok) {
      // 11. Debug and profiling registers readable.
      control &= ~reg::kHiClockControl_DisableDebugRegisters.mask();
      write(reg::kHiClockControl, control);
      return true;
    }
    if (time_.now_us() - start >= kResetTimeoutUs) [[unlikely]] return false;
  }
}

bool VivGcHardware::set_internal_clock(uint32_t freq_scale) {
  if (freq_scale > kMaxFreqScale) [[unlikely]] return false;
  uint32_t control = read(reg::kHiClockControl);
  control = (control & ~reg::kHiClockControl_FscaleVal.mask()) | reg::kHiClockControl_FscaleVal.place(fscale_for(freq_scale));
  write(reg::kHiClockControl, control | reg::kHiClockControl_FscaleCmdLoad.mask());
  write(reg::kHiClockControl, control & ~reg::kHiClockControl_FscaleCmdLoad.mask());
  return true;
}

uint32_t VivGcHardware::fe_wait_cycles(uint64_t core_rate, uint32_t freq_scale) {
  const uint32_t shift = freq_scale > kMaxFreqScale ? 15 - kMaxFreqScale : 15 - freq_scale;
  const uint64_t cycles = core_rate >> shift;
  return cycles < 200 ? 200u : cycles > 0xFFFF ? 0xFFFFu : static_cast<uint32_t>(cycles);
}

uint32_t VivGcHardware::module_gating_disables() const {
  const VivGcIdentity& id = identity_;
  uint32_t bits = reg::kPmModuleControls_DisableModuleClockGatingRaHz.mask() | reg::kPmModuleControls_DisableModuleClockGatingRaEz.mask();
  if (id.model >= kModelGc400 && id.model != kModelGc420 && !id.has(kMinor3_BugFixes12)) bits |= reg::kPmModuleControls_DisableModuleClockGatingPa.mask();
  if (id.revision < 0x5000 && id.has(kMinor0_Hz) && !id.has(kMinor1_DisablePeGating)) bits |= reg::kPmModuleControls_DisableModuleClockGatingPe.mask();
  if (id.revision < 0x5422) bits |= kModuleControlsBit15;
  if (id.is(0x4000, 0x5222) || id.is(0x2000, 0x5108) || id.is(0x7000, 0x6202) || id.is(0x7000, 0x6203))
    bits |= reg::kPmModuleControls_DisableModuleClockGatingTx.mask();
  if (id.is(0x7000, 0x6202))
    bits |= reg::kPmModuleControls_DisableModuleClockGatingSe.mask() | reg::kPmModuleControls_DisableModuleClockGatingRa.mask();
  if (id.is(0x8000, 0x7200) || id.is(0x8000, 0x8002) || id.is(0x9200, 0x6304)) bits |= reg::kPmModuleControls_DisableModuleClockGatingShEu.mask();
  return bits;
}

uint32_t VivGcHardware::pulse_eater_value() {
  const VivGcIdentity& id = identity_;
  uint32_t pulse = kPulseEaterBase;
  if (id.is(0x4000, 0x5208) || id.is(0x4000, 0x5222)) pulse |= kPulseBit23;
  if (id.is(0x1000, 0x5039) || id.is(0x1000, 0x5040)) pulse = (pulse & ~kPulseBit16) | kPulseBit17;
  if (id.revision > 0x5420 && id.pipe_3d()) pulse = read_pm(reg::kPmPulseEater) | reg::kPmPulseEater_InternalDfs.mask();
  return pulse;
}

void VivGcHardware::initialize() {
  const VivGcIdentity& id = identity_;
  // 1. GC320 r5007/r5220: fewer outstanding memory reads.
  if (id.model == kModelGc320 && id.time != 0x2062400 && (id.revision == 0x5007 || id.revision == 0x5220)) {
    const uint32_t debug = read(reg::kMcDebugMemory);
    write(reg::kMcDebugMemory, (debug & ~0xFFu) | (id.revision == 0x5007 ? 0x0Cu : 0x08u));
  }
  // 2. Module-level clock gating, with the per-module exceptions.
  uint32_t power = read_pm(reg::kPmPowerControls) | reg::kPmPowerControls_EnableModuleClockGating.mask();
  if (id.revision == 0x4301 || id.revision == 0x4302) power |= reg::kPmPowerControls_DisableStallModuleClockGating.mask();
  write_pm(reg::kPmPowerControls, power);
  write_pm(reg::kPmModuleControls, read_pm(reg::kPmModuleControls) | module_gating_disables());
  // 3. AXI cache attributes "cacheable, no allocate" (an i.MX6 locks up without).
  write(reg::kHiAxiConfig, reg::kHiAxiConfig_Awcache.place(2) | reg::kHiAxiConfig_Arcache.place(2));
  // 4. GC2000 r5108 bus configuration.
  if (id.is(kModelGc2000, 0x5108)) {
    const uint32_t bus = read(reg::kMcBusConfig);
    const uint32_t mask = reg::kMcBusConfig_FeBusConfig.mask() | reg::kMcBusConfig_TxBusConfig.mask();
    write(reg::kMcBusConfig, (bus & ~mask) | reg::kMcBusConfig_FeBusConfig.place(1) | reg::kMcBusConfig_TxBusConfig.place(0));
  }
  // 5. Kernel-secure mode: non-secure accesses allowed.
  if (id.security == SecurityMode::KernelSecure) write(reg::kMmuv2AhbControl, read(reg::kMmuv2AhbControl) | reg::kMmuv2AhbControl_NonsecAccess.mask());
  // 6. Pulse eater.
  write_pm(reg::kPmPulseEater, pulse_eater_value());
  // 7. Every interrupt enabled.
  write(reg::kHiIntrEnbl, 0xFFFFFFFFu);
}

bool VivGcHardware::start_fe(uint32_t address, uint32_t prefetch_words64) {
  if (prefetch_words64 == 0 || prefetch_words64 > 0xFFFF) [[unlikely]] return false;
  const uint32_t control = reg::kFeCommandControl_Enable.mask() | reg::kFeCommandControl_Prefetch.place(prefetch_words64);
  write(reg::kFeCommandAddress, address);
  write(reg::kFeCommandControl, control);
  if (identity_.security == SecurityMode::KernelSecure)
    write(reg::kMmuv2SecCommandControl, reg::kMmuv2SecCommandControl_Enable.mask() | reg::kMmuv2SecCommandControl_Prefetch.place(prefetch_words64));
  return true;
}

void VivGcHardware::write_linear_window(uint32_t memory_base) {
  write(reg::kMcMemoryBaseAddrRa, memory_base);
  write(reg::kMcMemoryBaseAddrFe, memory_base);
  write(reg::kMcMemoryBaseAddrTx, memory_base);
  write(reg::kMcMemoryBaseAddrPez, memory_base);
  write(reg::kMcMemoryBaseAddrPe, memory_base);
}

}  // namespace hardware::viv_gc
