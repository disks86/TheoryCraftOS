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

#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Mi300Sdma.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Sdma.hpp"

namespace hardware::amd_gfx9 {

namespace {

namespace s = reg::mi300::sdma;

constexpr uint32_t kAllOnes = 0xFFFFFFFFu;
constexpr Mi300Block kSdma = Mi300Block::kSdma;

constexpr bool power_of_two(uint64_t v) { return v != 0 && (v & (v - 1)) == 0; }
constexpr uint32_t log2_u64(uint64_t v) { return 63u - static_cast<uint32_t>(__builtin_clzll(v)); }

}  // namespace

uint32_t AmdGfx9Mi300Sdma::all_engines() const {
  const uint32_t n = mmio_.topology().sdma_count();
  return n >= 32 ? kAllOnes : (1u << n) - 1u;
}

Mi300Status AmdGfx9Mi300Sdma::check_queue(const Mi300SdmaQueue& q) const {
  // RB_SIZE is 5 bits of log2(dwords): at most 2^31 dwords; 256 bytes at least.
  const bool size_ok = power_of_two(q.ring_bytes) && q.ring_bytes >= kMi300SdmaMinRingBytes;
  const bool address_ok = (q.ring_address & 0xFF) == 0 && q.ring_address < kMi300SdmaAddressLimit;
  const bool slots_ok = (q.rptr_writeback & 3) == 0 && (q.wptr_poll & 3) == 0;
  if (!(size_ok & address_ok & slots_ok)) [[unlikely]] {
    return Mi300Status::kBadConfig;
  }
  return Mi300Status::kOk;
}

Mi300Status AmdGfx9Mi300Sdma::apply_golden() {
  if (mmio_.status() != Mi300Status::kOk) [[unlikely]] {
    return mmio_.status();
  }
  kernel::ScopedMutex guard(mutex_);
  const uint32_t mask = s::kSdmaGbAddrConfig_NumBanks.mask() | s::kSdmaGbAddrConfig_PipeInterleaveSize.mask();
  const uint32_t value = s::kSdmaGbAddrConfig_NumBanks.place(kMi300SdmaGoldenNumBanks);
  for (uint32_t e = 0; e < mmio_.topology().sdma_count(); ++e) {
    const uint32_t d = *physical(e);
    (void)mmio_.update(kSdma, d, s::kSdmaGbAddrConfig, mask, value);
    (void)mmio_.update(kSdma, d, s::kSdmaGbAddrConfigRead, mask, value);
  }
  return Mi300Status::kOk;
}

void AmdGfx9Mi300Sdma::context_switch(uint32_t d, bool enable, uint32_t time_slice) {
  // Vega.md 13.1 step 3: the phase quanta first, then AUTO_CTXSW_ENABLE, then the UTCL1 timeout.
  if (enable && time_slice != 0) {
    const uint32_t phase = sdma_phase_quantum(time_slice);
    mmio_.write(kSdma, d, s::kSdmaPhase0Quantum, phase);
    mmio_.write(kSdma, d, s::kSdmaPhase1Quantum, phase);
    mmio_.write(kSdma, d, s::kSdmaPhase2Quantum, phase);
  }
  (void)mmio_.update(kSdma, d, s::kSdmaCntl, s::kSdmaCntl_AutoCtxswEnable.mask(), s::kSdmaCntl_AutoCtxswEnable.place(enable ? 1 : 0));
  if (enable) {
    mmio_.write(kSdma, d, s::kSdmaUtcl1Timeout, kMi300SdmaUtcl1Timeout);
  }
}

void AmdGfx9Mi300Sdma::resume_queue(uint32_t logical, uint32_t d, const Mi300SdmaQueue& q, bool virtual_function) {
  // 7.5 steps 1-8.
  uint32_t cntl = mmio_.read(kSdma, d, s::kSdmaGfxRbCntl);
  cntl &= ~(s::kSdmaGfxRbCntl_RbEnable.mask() | s::kSdmaGfxRbCntl_RbSize.mask());
  cntl |= s::kSdmaGfxRbCntl_RbSize.place(log2_u64(q.ring_bytes / 4));
  mmio_.write(kSdma, d, s::kSdmaGfxRbCntl, cntl);
  mmio_.write(kSdma, d, s::kSdmaGfxRbRptrAddrHi, static_cast<uint32_t>(q.rptr_writeback >> 32));
  mmio_.write(kSdma, d, s::kSdmaGfxRbRptrAddrLo, static_cast<uint32_t>(q.rptr_writeback) & ~3u);
  cntl |= s::kSdmaGfxRbCntl_RptrWritebackEnable.mask();
  mmio_.write(kSdma, d, s::kSdmaGfxRbBase, static_cast<uint32_t>(q.ring_address >> 8));
  mmio_.write(kSdma, d, s::kSdmaGfxRbBaseHi, static_cast<uint32_t>(q.ring_address >> 40));
  mmio_.write(kSdma, d, s::kSdmaGfxMinorPtrUpdate, 1);
  mmio_.write(kSdma, d, s::kSdmaGfxRbRptr, 0);
  mmio_.write(kSdma, d, s::kSdmaGfxRbRptrHi, 0);
  mmio_.write(kSdma, d, s::kSdmaGfxRbWptr, 0);
  mmio_.write(kSdma, d, s::kSdmaGfxRbWptrHi, 0);
  const uint32_t dword = mi300_doorbell_dword(*mi300_doorbell_sdma(logical));
  (void)mmio_.update(kSdma, d, s::kSdmaGfxDoorbell, s::kSdmaGfxDoorbell_Enable.mask(),
                     s::kSdmaGfxDoorbell_Enable.place(q.use_doorbell ? 1 : 0));
  (void)mmio_.update(kSdma, d, s::kSdmaGfxDoorbellOffset, s::kSdmaGfxDoorbellOffset_Offset.mask(),
                     s::kSdmaGfxDoorbellOffset_Offset.place(dword));
  mmio_.write(kSdma, d, s::kSdmaGfxRbWptr, static_cast<uint32_t>(q.wptr_bytes));
  mmio_.write(kSdma, d, s::kSdmaGfxRbWptrHi, static_cast<uint32_t>(q.wptr_bytes >> 32));
  mmio_.write(kSdma, d, s::kSdmaGfxMinorPtrUpdate, 0);
  mmio_.write(kSdma, d, s::kSdmaGfxRbWptrPollAddrLo, static_cast<uint32_t>(q.wptr_poll));
  mmio_.write(kSdma, d, s::kSdmaGfxRbWptrPollAddrHi, static_cast<uint32_t>(q.wptr_poll >> 32));
  (void)mmio_.update(kSdma, d, s::kSdmaGfxRbWptrPollCntl, s::kSdmaGfxRbWptrPollCntl_F32PollEnable.mask(),
                     s::kSdmaGfxRbWptrPollCntl_F32PollEnable.place(virtual_function ? 1 : 0));
  cntl |= s::kSdmaGfxRbCntl_RbEnable.mask();
  mmio_.write(kSdma, d, s::kSdmaGfxRbCntl, cntl);
  (void)mmio_.update(kSdma, d, s::kSdmaGfxIbCntl, s::kSdmaGfxIbCntl_IbEnable.mask(), s::kSdmaGfxIbCntl_IbEnable.mask());
}

void AmdGfx9Mi300Sdma::stop_locked(uint32_t engine_mask, bool halt) {
  for (uint32_t e = 0; e < mmio_.topology().sdma_count(); ++e) {
    if ((engine_mask & (1u << e)) == 0) {
      continue;
    }
    const uint32_t d = *physical(e);
    (void)mmio_.update(kSdma, d, s::kSdmaGfxRbCntl, s::kSdmaGfxRbCntl_RbEnable.mask(), 0);
    (void)mmio_.update(kSdma, d, s::kSdmaGfxIbCntl, s::kSdmaGfxIbCntl_IbEnable.mask(), 0);
    (void)mmio_.update(kSdma, d, s::kSdmaCntl, s::kSdmaCntl_UtcL1Enable.mask(), 0);
    (void)mmio_.update(kSdma, d, s::kSdmaGfxDoorbell, s::kSdmaGfxDoorbell_Enable.mask(), 0);
    if (halt) {
      (void)mmio_.update(kSdma, d, s::kSdmaF32Cntl, s::kSdmaF32Cntl_Halt.mask(), s::kSdmaF32Cntl_Halt.mask());
    }
  }
}

Mi300Status AmdGfx9Mi300Sdma::start_locked(uint32_t engine_mask, ArrayView<const Mi300SdmaQueue> queues, const Mi300SdmaStart& o) {
  const uint32_t count = mmio_.topology().sdma_count();
  const bool direct = o.direct_load && !o.virtual_function;
  // Check everything first.
  if (engine_mask == 0 || (engine_mask & ~all_engines()) != 0 || (o.virtual_function && o.direct_load) ||
      (direct && !o.restore_after_reset && o.microcode.size() == 0)) [[unlikely]] {
    return Mi300Status::kBadConfig;
  }
  for (uint32_t e = 0; e < count; ++e) {
    if ((engine_mask & (1u << e)) == 0) {
      continue;
    }
    if (e >= queues.size()) [[unlikely]] {
      return Mi300Status::kBadConfig;
    }
    const Mi300Status q = check_queue(queues[e]);
    if (q != Mi300Status::kOk) [[unlikely]] {
      return q;
    }
  }
  // Step 1.
  for (uint32_t e = 0; e < count; ++e) {
    if ((engine_mask & (1u << e)) == 0) {
      continue;
    }
    const uint32_t d = *physical(e);
    if (o.virtual_function) {
      context_switch(d, false, 0);
      stop_locked(1u << e, true);
      continue;
    }
    if (direct && !o.restore_after_reset) {
      (void)mmio_.update(kSdma, d, s::kSdmaF32Cntl, s::kSdmaF32Cntl_Halt.mask(), s::kSdmaF32Cntl_Halt.mask());
      mmio_.write(kSdma, d, s::kSdmaUcodeAddr, 0);
      for (const uint32_t word : o.microcode) {
        mmio_.write(kSdma, d, s::kSdmaUcodeData, word);
      }
      mmio_.write(kSdma, d, s::kSdmaUcodeAddr, o.firmware_version);
    }
    if (direct) {
      (void)mmio_.update(kSdma, d, s::kSdmaF32Cntl, s::kSdmaF32Cntl_Halt.mask(), 0);
    }
    context_switch(d, true, o.time_slice);
  }
  // Step 2.
  for (uint32_t e = 0; e < count; ++e) {
    if ((engine_mask & (1u << e)) == 0) {
      continue;
    }
    const uint32_t d = *physical(e);
    mmio_.write(kSdma, d, s::kSdmaSemWaitFailTimerCntl, 0);
    resume_queue(e, d, queues[e], o.virtual_function);
    uint32_t enable = s::kSdmaCntl_UtcL1Enable.mask();
    if (o.gc != Mi300Gc::k950) {
      enable |= s::kSdmaCntl_CtxemptyIntEnable.mask();   // SDMA below 4.4.5
    }
    (void)mmio_.update(kSdma, d, s::kSdmaCntl, enable, enable);
    if (direct) {
      (void)mmio_.update(kSdma, d, s::kSdmaF32Cntl, s::kSdmaF32Cntl_Halt.mask(), 0);
    }
  }
  // Step 3: a VF now switches context and un-halts. Bare metal has no power-gating step on 4.4.2.
  if (o.virtual_function) {
    for (uint32_t e = 0; e < count; ++e) {
      if ((engine_mask & (1u << e)) == 0) {
        continue;
      }
      const uint32_t d = *physical(e);
      context_switch(d, true, o.time_slice);
      (void)mmio_.update(kSdma, d, s::kSdmaF32Cntl, s::kSdmaF32Cntl_Halt.mask(), 0);
    }
  }
  if (mmio_.read(kSdma, *physical(static_cast<uint32_t>(__builtin_ctz(engine_mask))), s::kSdmaGfxRbCntl) == kAllOnes) [[unlikely]] {
    return Mi300Status::kDeviceLost;
  }
  return Mi300Status::kOk;
}

Mi300Status AmdGfx9Mi300Sdma::start(uint32_t engine_mask, ArrayView<const Mi300SdmaQueue> queues, const Mi300SdmaStart& options) {
  if (mmio_.status() != Mi300Status::kOk) [[unlikely]] {
    return mmio_.status();
  }
  kernel::ScopedMutex guard(mutex_);
  return start_locked(engine_mask, queues, options);
}

Mi300Status AmdGfx9Mi300Sdma::stop(uint32_t engine_mask, bool virtual_function, bool gpu_reset) {
  if (mmio_.status() != Mi300Status::kOk) [[unlikely]] {
    return mmio_.status();
  }
  if (engine_mask == 0 || (engine_mask & ~all_engines()) != 0) [[unlikely]] {
    return Mi300Status::kBadConfig;
  }
  kernel::ScopedMutex guard(mutex_);
  // Bare metal during a GPU reset: the firmware must stay alive to answer the reset's FREEZE request.
  stop_locked(engine_mask, virtual_function || !gpu_reset);
  return Mi300Status::kOk;
}

Mi300Status AmdGfx9Mi300Sdma::reset_engine(uint32_t logical_engine, const Mi300SdmaQueue& queue, const Mi300SdmaStart& options) {
  if (mmio_.status() != Mi300Status::kOk) [[unlikely]] {
    return mmio_.status();
  }
  const Optional<uint8_t> d = physical(logical_engine);
  if (!d.has_value() || options.virtual_function) [[unlikely]] {
    return d.has_value() ? Mi300Status::kNotSupported : Mi300Status::kBadConfig;
  }
  if (check_queue(queue) != Mi300Status::kOk) [[unlikely]] {
    return Mi300Status::kBadConfig;
  }
  kernel::ScopedMutex guard(mutex_);
  // Steps 1-3.
  stop_locked(1u << logical_engine, true);
  if (!platform_.smu_message(kMi300SmuMsgResetSdma, 1u << *d)) [[unlikely]] {
    return Mi300Status::kFirmware;
  }
  mmio_.core().time().delay_us(kMi300SdmaResetSettleUs);
  const Mi300Status halted = mmio_.wait(kSdma, *d, s::kSdmaF32Cntl, s::kSdmaF32Cntl_Halt.mask(), 0);
  if (halted != Mi300Status::kOk) [[unlikely]] {
    return halted;
  }
  // Step 4: the start sequence for that engine, without microcode. queues[] is indexed by logical engine.
  Mi300SdmaStart restart = options;
  restart.restore_after_reset = true;
  Mi300SdmaQueue slots[kMi300MaxSdma];
  slots[logical_engine] = queue;
  return start_locked(1u << logical_engine, ArrayView<const Mi300SdmaQueue>(slots, logical_engine + 1), restart);
}

Mi300Status AmdGfx9Mi300Sdma::set_trap(bool enable) {
  if (mmio_.status() != Mi300Status::kOk) [[unlikely]] {
    return mmio_.status();
  }
  kernel::ScopedMutex guard(mutex_);
  for (uint32_t e = 0; e < mmio_.topology().sdma_count(); ++e) {
    (void)mmio_.update(kSdma, *physical(e), s::kSdmaCntl, s::kSdmaCntl_TrapEnable.mask(), s::kSdmaCntl_TrapEnable.place(enable ? 1 : 0));
  }
  return Mi300Status::kOk;
}

Mi300Status AmdGfx9Mi300Sdma::set_clock_gating(bool enable) {
  if (mmio_.status() != Mi300Status::kOk) [[unlikely]] {
    return mmio_.status();
  }
  kernel::ScopedMutex guard(mutex_);
  // Clearing SOFT_OVERRIDE0-5 lets the clocks gate; setting them holds the clocks on. Written only when it changes.
  for (uint32_t e = 0; e < mmio_.topology().sdma_count(); ++e) {
    const uint32_t d = *physical(e);
    const uint32_t old = mmio_.read(kSdma, d, s::kSdmaClkCtrl);
    const uint32_t value = enable ? (old & ~kMi300SdmaClkSoftOverrides) : (old | kMi300SdmaClkSoftOverrides);
    if (value != old) {
      mmio_.write(kSdma, d, s::kSdmaClkCtrl, value);
    }
  }
  return Mi300Status::kOk;
}

bool AmdGfx9Mi300Sdma::idle() {
  if (mmio_.status() != Mi300Status::kOk) [[unlikely]] {
    return false;
  }
  bool all = true;
  for (uint32_t e = 0; e < mmio_.topology().sdma_count(); ++e) {
    const uint32_t v = mmio_.read(kSdma, *physical(e), s::kSdmaStatusReg);
    all &= (v != kAllOnes) & ((v & s::kSdmaStatusReg_Idle.mask()) != 0);
  }
  return all;
}

}  // namespace hardware::amd_gfx9
