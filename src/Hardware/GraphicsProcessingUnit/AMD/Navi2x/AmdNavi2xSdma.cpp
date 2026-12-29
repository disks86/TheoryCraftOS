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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xSdma.hpp"

namespace hardware::amd_navi2x {

namespace s = reg::sdma;

namespace {
constexpr uint32_t kAllOnes = 0xFFFFFFFFu;
constexpr uint32_t kSoftResetPulseUs = 50;
constexpr uint32_t kPollStepsUs = 100000;   // 1 us steps, 100 ms
constexpr uint32_t kUtcl1RespMode = 3, kUtcl1RedoDelay = 9;
constexpr uint32_t kReadPolicyNoAllocate = 2, kWritePolicyBypass = 3;
constexpr uint32_t kQuantumMaxValue = 0xFFFF, kQuantumMaxUnit = 0xF;
constexpr uint32_t lo32(uint64_t v) { return static_cast<uint32_t>(v); }
constexpr uint32_t hi32(uint64_t v) { return static_cast<uint32_t>(v >> 32); }
constexpr bool power_of_two(uint64_t v) { return v != 0 && (v & (v - 1)) == 0; }
uint32_t log2_of(uint64_t v) { return 63u - static_cast<uint32_t>(__builtin_clzll(v)); }

uint32_t load(const uint32_t& word) { return __atomic_load_n(&word, __ATOMIC_ACQUIRE); }
void store(uint32_t& word, uint32_t value) { __atomic_store_n(&word, value, __ATOMIC_RELEASE); }
}  // namespace

const char* sdma_status_name(SdmaStatus status) {
  switch (status) {
    case SdmaStatus::kOk: return "ok";
    case SdmaStatus::kBadArgument: return "bad argument";
    case SdmaStatus::kNoInstance: return "no such SDMA instance";
    case SdmaStatus::kDeviceLost: return "device lost";
    case SdmaStatus::kTimeout: return "timed out";
    case SdmaStatus::kRingFull: return "ring full";
    case SdmaStatus::kWriterFailed: return "packet refused";
    case SdmaStatus::kPlatform: return "doorbell range refused";
    case SdmaStatus::kNotRunning: return "not running";
  }
  return "unknown";
}

uint32_t sdma_phase_quantum_value(uint32_t quantum) {
  uint32_t value = quantum;
  uint32_t unit = 0;
  while (value > kQuantumMaxValue && unit < kQuantumMaxUnit) {
    value >>= 1;
    ++unit;
  }
  if (value > kQuantumMaxValue) value = kQuantumMaxValue;
  return s::kSdma0Phase0Quantum_Value.place(value) | s::kSdma0Phase0Quantum_Unit.place(unit);
}

bool build_sdma_mqd(const SdmaMqdInput& in, ArrayView<uint32_t> mqd) {
  namespace m = sdma_packet::mqd;
  if (mqd.size() < m::kWords || (in.ring_gpu & 0xFF) != 0 || in.ring_bytes < 256 || in.ring_bytes > (1u << 26) ||
      !power_of_two(in.ring_bytes) || (in.rptr_gpu & 3) != 0 || (in.wptr_poll_gpu & 3) != 0 ||
      in.doorbell_slot >= (1u << s::kSdma0GfxDoorbellOffset_Offset.bits) || in.engine >= kSdmaMaxInstances) [[unlikely]] {
    return false;
  }
  mqd.subview(0, m::kWords).fill(0);
  mqd[m::kSdmaxRlcxRbCntl] = s::kSdma0Rlc0RbCntl_RbSize.place(log2_of(in.ring_bytes / 4)) |
                             s::kSdma0Rlc0RbCntl_RptrWritebackEnable.place(1) |
                             s::kSdma0Rlc0RbCntl_RptrWritebackTimer.place(kSdmaMqdRptrWritebackTimer) | s::kSdma0Rlc0RbCntl_RbPriv.place(1);
  mqd[m::kSdmaxRlcxRbBase] = lo32(in.ring_gpu >> 8);
  mqd[m::kSdmaxRlcxRbBaseHi] = lo32(in.ring_gpu >> 40);
  mqd[m::kSdmaxRlcxRbRptrAddrHi] = hi32(in.rptr_gpu);
  mqd[m::kSdmaxRlcxRbRptrAddrLo] = lo32(in.rptr_gpu) & ~3u;
  mqd[m::kSdmaxRlcxRbWptrPollAddrHi] = hi32(in.wptr_poll_gpu);
  mqd[m::kSdmaxRlcxRbWptrPollAddrLo] = lo32(in.wptr_poll_gpu) & ~3u;
  mqd[m::kSdmaxRlcxDoorbell] = s::kSdma0GfxDoorbell_Enable.place(1);
  mqd[m::kSdmaxRlcxDoorbellOffset] = s::kSdma0GfxDoorbellOffset_Offset.place(in.doorbell_slot);
  mqd[m::kSdmaEngineId] = in.engine;
  mqd[m::kSdmaQueueId] = in.queue;
  return true;
}

bool AmdNavi2xSdma::word(uint32_t instance, const reg::Reg& r, uint32_t* out) const {
  if (instance >= kSdmaMaxInstances || r.segment != 0) [[unlikely]] return false;
  return sdma_register_word(id_, instance, r.index, out);
}

uint32_t AmdNavi2xSdma::read(uint32_t instance, const reg::Reg& r) {
  uint32_t w = 0;
  if (!word(instance, r, &w)) [[unlikely]] return kAllOnes;
  return gfx_.mmio().read(w);
}

void AmdNavi2xSdma::write(uint32_t instance, const reg::Reg& r, uint32_t value) {
  uint32_t w = 0;
  if (!word(instance, r, &w)) [[unlikely]] return;
  gfx_.mmio().write(w, value);
}

void AmdNavi2xSdma::update(uint32_t instance, const reg::Reg& r, const reg::Field& f, uint32_t value) {
  uint32_t w = 0;
  if (!word(instance, r, &w)) [[unlikely]] return;
  gfx_.mmio().update(w, f.mask(), f.place(value));
}

bool AmdNavi2xSdma::ring_valid(const SdmaRingMemory& m) {
  const uint64_t words = m.ring.size();
  return words >= kSdmaRingMinWords && words <= kSdmaRingMaxWords && power_of_two(words) && (m.ring_gpu & 0xFF) == 0 &&
         m.rptr_slot.size() >= 2 && m.wptr_slot.size() >= 2 && (m.rptr_gpu & 3) == 0 && (m.wptr_gpu & 3) == 0;
}

void AmdNavi2xSdma::pulse_soft_reset(uint32_t instance) {
  const reg::Field bit{static_cast<uint8_t>(reg::gc::kGrbmSoftReset_SoftResetSdma0.shift + instance), 1};
  gfx_.update(reg::gc::kGrbmSoftReset, bit.mask(), bit.mask());
  (void)gfx_.read(reg::gc::kGrbmSoftReset);
  gfx_.mmio().time().delay_us(kSoftResetPulseUs);
  gfx_.update(reg::gc::kGrbmSoftReset, bit.mask(), 0);
  (void)gfx_.read(reg::gc::kGrbmSoftReset);
  gfx_.mmio().time().delay_us(kSoftResetPulseUs);
}

SdmaStatus AmdNavi2xSdma::start_ring(uint32_t i, const SdmaRingMemory& m, uint64_t pointer, const SdmaStartConfig& config) {
  (void)config;
  if (read(i, s::kSdma0GfxRbCntl) == kAllOnes) [[unlikely]] return SdmaStatus::kDeviceLost;
  // The slots first: the F32 polls the write pointer as soon as polling is on.
  store(m.wptr_slot[0], lo32(pointer));
  store(m.wptr_slot[1], hi32(pointer));
  store(m.rptr_slot[0], lo32(pointer));
  store(m.rptr_slot[1], hi32(pointer));
  // 1, 2.
  write(i, s::kSdma0SemWaitFailTimerCntl, 0);
  update(i, s::kSdma0GfxRbCntl, s::kSdma0GfxRbCntl_RbSize, log2_of(m.ring.size()));
  // 3. (A restart after a reset puts the read pointer at the write pointer: the ring resumes empty.)
  write(i, s::kSdma0GfxRbRptr, lo32(pointer));
  write(i, s::kSdma0GfxRbRptrHi, hi32(pointer));
  write(i, s::kSdma0GfxRbWptr, lo32(pointer));
  write(i, s::kSdma0GfxRbWptrHi, hi32(pointer));
  // 4.
  write(i, s::kSdma0GfxRbWptrPollAddrLo, lo32(m.wptr_gpu));
  write(i, s::kSdma0GfxRbWptrPollAddrHi, hi32(m.wptr_gpu));
  update(i, s::kSdma0GfxRbWptrPollCntl, s::kSdma0GfxRbWptrPollCntl_F32PollEnable, 1);
  // 5.
  write(i, s::kSdma0GfxRbRptrAddrHi, hi32(m.rptr_gpu));
  write(i, s::kSdma0GfxRbRptrAddrLo, lo32(m.rptr_gpu) & 0xFFFFFFFCu);
  update(i, s::kSdma0GfxRbCntl, s::kSdma0GfxRbCntl_RptrWritebackEnable, 1);
  // 6.
  write(i, s::kSdma0GfxRbBase, lo32(m.ring_gpu >> 8));
  write(i, s::kSdma0GfxRbBaseHi, lo32(m.ring_gpu >> 40));
  // 7.
  const uint32_t slot = sdma_doorbell_slot(i);
  write(i, s::kSdma0GfxMinorPtrUpdate, 1);
  write(i, s::kSdma0GfxRbWptr, lo32(pointer));
  write(i, s::kSdma0GfxRbWptrHi, hi32(pointer));
  update(i, s::kSdma0GfxDoorbell, s::kSdma0GfxDoorbell_Enable, 1);
  update(i, s::kSdma0GfxDoorbellOffset, s::kSdma0GfxDoorbellOffset_Offset, slot);
  const bool range = platform_.set_sdma_doorbell_range(i, slot, kSdmaDoorbellRangeSize);
  write(i, s::kSdma0GfxMinorPtrUpdate, 0);
  if (!range) [[unlikely]] return SdmaStatus::kPlatform;
  // 8.
  {
    uint32_t w = 0;
    if (!word(i, s::kSdma0Cntl, &w)) [[unlikely]] return SdmaStatus::kBadArgument;
    gfx_.mmio().update(w, s::kSdma0Cntl_UtcL1Enable.mask() | s::kSdma0Cntl_MidcmdPreemptEnable.mask(),
                       s::kSdma0Cntl_UtcL1Enable.mask() | s::kSdma0Cntl_MidcmdPreemptEnable.mask());
  }
  // 9.
  {
    uint32_t w = 0;
    if (!word(i, s::kSdma0Utcl1Cntl, &w)) [[unlikely]] return SdmaStatus::kBadArgument;
    gfx_.mmio().update(w, s::kSdma0Utcl1Cntl_RespMode.mask() | s::kSdma0Utcl1Cntl_RedoDelay.mask(),
                       s::kSdma0Utcl1Cntl_RespMode.place(kUtcl1RespMode) | s::kSdma0Utcl1Cntl_RedoDelay.place(kUtcl1RedoDelay));
  }
  // 10. LLC_NOALLOC keeps the engine's page-table and descriptor fetches out of the MALL.
  {
    const uint32_t page = read(i, s::kSdma0Utcl1Page);
    write(i, s::kSdma0Utcl1Page,
          (page & kSdmaUtcl1PageKeepMask) | s::kSdma0Utcl1Page_RdL2Policy.place(kReadPolicyNoAllocate) |
              s::kSdma0Utcl1Page_WrL2Policy.place(kWritePolicyBypass) | s::kSdma0Utcl1Page_LlcNoalloc.place(1));
  }
  // 11.
  update(i, s::kSdma0GfxRbCntl, s::kSdma0GfxRbCntl_RbEnable, 1);
  update(i, s::kSdma0GfxIbCntl, s::kSdma0GfxIbCntl_IbEnable, 1);
  return SdmaStatus::kOk;
}

SdmaStatus AmdNavi2xSdma::start(ArrayView<const SdmaRingMemory> rings, const SdmaStartConfig& config) {
  const uint32_t n = instances();
  if (n == 0) [[unlikely]] return SdmaStatus::kNoInstance;
  if (rings.size() < n) [[unlikely]] return SdmaStatus::kBadArgument;
  for (uint32_t i = 0; i < n; ++i) {
    if (!ring_valid(rings[i])) [[unlikely]] return SdmaStatus::kBadArgument;
  }
  if (gfx_.read(reg::gc::kGrbmSoftReset) == kAllOnes) [[unlikely]] return SdmaStatus::kDeviceLost;
  const uint32_t quantum = sdma_phase_quantum_value(config.phase_quantum);
  if (!config.virtual_function) {
    // 1. A soft-reset pulse per instance.
    for (uint32_t i = 0; i < n; ++i) pulse_soft_reset(i);
    // 2, 3. Un-halt, context switching and the phase quanta.
    for (uint32_t i = 0; i < n; ++i) {
      update(i, s::kSdma0F32Cntl, s::kSdma0F32Cntl_Halt, 0);
      update(i, s::kSdma0Cntl, s::kSdma0Cntl_AutoCtxswEnable, 1);
      if (config.phase_quantum != 0) {
        write(i, s::kSdma0Phase0Quantum, quantum);
        write(i, s::kSdma0Phase1Quantum, quantum);
        write(i, s::kSdma0Phase2Quantum, quantum);
      }
    }
  }
  // 4. The rings. A virtual function disables context switching and halts first, and enables both at the end of its instance.
  for (uint32_t i = 0; i < n; ++i) {
    InstanceState& st = state_[i];
    SdmaStatus status = SdmaStatus::kOk;
    {
      kernel::ScopedMutex guard(st.lock);
      if (config.virtual_function) {
        update(i, s::kSdma0Cntl, s::kSdma0Cntl_AutoCtxswEnable, 0);
        update(i, s::kSdma0F32Cntl, s::kSdma0F32Cntl_Halt, 1);
      }
      st.memory = rings[i];
      st.wptr_bytes = 0;
      status = start_ring(i, rings[i], 0, config);
      if (status == SdmaStatus::kOk && config.virtual_function) {
        update(i, s::kSdma0F32Cntl, s::kSdma0F32Cntl_Halt, 0);
        update(i, s::kSdma0Cntl, s::kSdma0Cntl_AutoCtxswEnable, 1);
      }
      // A half-programmed instance is marked running too, so that the rollback below turns its ring off and halts it.
      st.running = true;
    }
    if (status != SdmaStatus::kOk) [[unlikely]] {
      stop();   // nothing stays enabled: the instances started before this one and this one are stopped again
      // Steps 2 and 3 un-halted every instance on bare metal: the ones whose ring was not reached are halted again too.
      for (uint32_t k = i + 1; k < n && !config.virtual_function; ++k) {
        kernel::ScopedMutex later(state_[k].lock);
        update(k, s::kSdma0Cntl, s::kSdma0Cntl_AutoCtxswEnable, 0);
        update(k, s::kSdma0F32Cntl, s::kSdma0F32Cntl_Halt, 1);
      }
      return status;
    }
  }
  return SdmaStatus::kOk;
}

void AmdNavi2xSdma::stop() {
  for (uint32_t i = 0; i < instances(); ++i) {
    InstanceState& st = state_[i];
    kernel::ScopedMutex guard(st.lock);
    if (!st.running) continue;
    update(i, s::kSdma0GfxRbCntl, s::kSdma0GfxRbCntl_RbEnable, 0);
    update(i, s::kSdma0GfxIbCntl, s::kSdma0GfxIbCntl_IbEnable, 0);
    update(i, s::kSdma0Cntl, s::kSdma0Cntl_AutoCtxswEnable, 0);
    update(i, s::kSdma0F32Cntl, s::kSdma0F32Cntl_Halt, 1);
    st.running = false;
    if (st.gfxoff_held) {
      st.gfxoff_held = false;
      platform_.set_gfxoff_allowed(true);
    }
  }
}

uint64_t AmdNavi2xSdma::read_pointer(uint32_t instance) const {
  if (instance >= kSdmaMaxInstances) [[unlikely]] return 0;
  const SdmaRingMemory& m = state_[instance].memory;
  if (m.rptr_slot.size() < 2) [[unlikely]] return 0;
  return uint64_t{load(m.rptr_slot[0])} | uint64_t{load(m.rptr_slot[1])} << 32;
}

uint32_t AmdNavi2xSdma::free_words(uint32_t instance) const {
  const InstanceState& st = state_[instance];
  const uint64_t words = st.memory.ring.size();
  if (words == 0) [[unlikely]] return 0;
  const uint64_t mask = words - 1;
  const uint64_t used = ((st.wptr_bytes >> 2) - (read_pointer(instance) >> 2)) & mask;
  return static_cast<uint32_t>(words - used - 1);   // one word stays free so that a full ring never looks empty
}

SdmaStatus AmdNavi2xSdma::commit_locked(uint32_t instance, uint32_t words) {
  InstanceState& st = state_[instance];
  const uint64_t ring_bytes = st.memory.ring.size() * 4;
  st.wptr_bytes = (st.wptr_bytes + uint64_t{words} * 4) & (ring_bytes - 1);
  const uint64_t pointer = st.wptr_bytes;
  if (van_gogh_workaround() && !st.gfxoff_held) {
    // 10.3: a doorbell can be lost while the engine is power gated; keep GFXOFF off while the ring is in use.
    platform_.set_gfxoff_allowed(false);
    st.gfxoff_held = true;
  }
  store(st.memory.wptr_slot[0], lo32(pointer));
  store(st.memory.wptr_slot[1], hi32(pointer));
  doorbells_->write(uint64_t{sdma_doorbell_slot(instance)} * 4, 8, pointer);
  if (van_gogh_workaround()) {
    write(instance, s::kSdma0GfxRbWptr, lo32(pointer));
    write(instance, s::kSdma0GfxRbWptrHi, hi32(pointer));
  }
  return SdmaStatus::kOk;
}

void AmdNavi2xSdma::on_trap(uint32_t instance) {
  if (instance >= kSdmaMaxInstances) [[unlikely]] return;
  InstanceState& st = state_[instance];
  kernel::ScopedMutex guard(st.lock);
  if (!st.gfxoff_held || st.memory.ring.size() == 0) return;
  const uint64_t mask = st.memory.ring.size() * 4 - 1;
  if ((read_pointer(instance) & mask) != st.wptr_bytes) return;
  st.gfxoff_held = false;
  platform_.set_gfxoff_allowed(true);
}

bool AmdNavi2xSdma::set_trap_interrupt(uint32_t instance, bool enable) {
  if (instance >= instances()) [[unlikely]] return false;
  update(instance, s::kSdma0Cntl, s::kSdma0Cntl_TrapEnable, enable ? 1 : 0);
  return true;
}

bool AmdNavi2xSdma::poll_slot(ArrayView<uint32_t> slot, uint32_t expected) {
  for (uint32_t step = 0; step < kPollStepsUs; ++step) {
    if (load(slot[0]) == expected) return true;
    gfx_.mmio().time().delay_us(1);
  }
  return load(slot[0]) == expected;
}

SdmaStatus AmdNavi2xSdma::ring_test(uint32_t instance, ArrayView<uint32_t> slot, uint64_t slot_gpu) {
  if (slot.size() == 0 || (slot_gpu & 3) != 0) [[unlikely]] return SdmaStatus::kBadArgument;
  store(slot[0], kSdmaRingTestOld);
  const uint32_t value[1] = {kSdmaRingTestNew};
  const SdmaStatus status =
      submit(instance, [&](AmdNavi2xSdmaWriter& w) { w.write_linear(slot_gpu, ArrayView<const uint32_t>(value)); });
  if (status != SdmaStatus::kOk) [[unlikely]] return status;
  if (!poll_slot(slot, kSdmaRingTestNew)) [[unlikely]] return SdmaStatus::kTimeout;
  return SdmaStatus::kOk;
}

SdmaStatus AmdNavi2xSdma::preempt(uint32_t instance, ArrayView<uint32_t> fence_slot, uint64_t fence_gpu, uint32_t sequence) {
  if (fence_slot.size() == 0 || (fence_gpu & 3) != 0) [[unlikely]] return SdmaStatus::kBadArgument;
  const SdmaStatus status = submit(instance, [&](AmdNavi2xSdmaWriter& w) { w.fence32(fence_gpu, sequence); });
  if (status != SdmaStatus::kOk) [[unlikely]] return status;
  write(instance, s::kSdma0GfxPreempt, 1);
  const bool done = poll_slot(fence_slot, sequence);
  write(instance, s::kSdma0GfxPreempt, 0);
  return done ? SdmaStatus::kOk : SdmaStatus::kTimeout;
}

SdmaStatus AmdNavi2xSdma::reset_instance(uint32_t instance, const SdmaStartConfig& config) {
  if (instance >= instances()) [[unlikely]] return SdmaStatus::kNoInstance;
  InstanceState& st = state_[instance];
  kernel::ScopedMutex guard(st.lock);
  if (!st.running) [[unlikely]] return SdmaStatus::kNotRunning;
  if (read(instance, s::kSdma0Freeze) == kAllOnes) [[unlikely]] return SdmaStatus::kDeviceLost;
  update(instance, s::kSdma0GfxRbCntl, s::kSdma0GfxRbCntl_RbEnable, 0);
  update(instance, s::kSdma0GfxIbCntl, s::kSdma0GfxIbCntl_IbEnable, 0);
  update(instance, s::kSdma0Freeze, s::kSdma0Freeze_Freeze, 1);
  uint32_t freeze_word = 0;
  (void)word(instance, s::kSdma0Freeze, &freeze_word);
  if (!gfx_.mmio().wait(freeze_word, s::kSdma0Freeze_Frozen.mask(), s::kSdma0Freeze_Frozen.mask())) {
    // Navi1x.md 10.8: the fallback check of the engine's idle bits.
    if ((read(instance, s::kSdma0Status1Reg) & kSdmaStatus1IdleMask) != kSdmaStatus1IdleMask) [[unlikely]] {
      update(instance, s::kSdma0Freeze, s::kSdma0Freeze_Freeze, 0);
      st.running = false;
      return SdmaStatus::kTimeout;
    }
  }
  update(instance, s::kSdma0F32Cntl, s::kSdma0F32Cntl_Halt, 1);
  update(instance, s::kSdma0Cntl, s::kSdma0Cntl_UtcL1Enable, 0);
  pulse_soft_reset(instance);
  update(instance, s::kSdma0Freeze, s::kSdma0Freeze_Freeze, 0);
  // The start again: un-halt and context switching (bare metal), then the ring at the current write pointer.
  if (!config.virtual_function) {
    update(instance, s::kSdma0F32Cntl, s::kSdma0F32Cntl_Halt, 0);
    update(instance, s::kSdma0Cntl, s::kSdma0Cntl_AutoCtxswEnable, 1);
    if (config.phase_quantum != 0) {
      const uint32_t quantum = sdma_phase_quantum_value(config.phase_quantum);
      write(instance, s::kSdma0Phase0Quantum, quantum);
      write(instance, s::kSdma0Phase1Quantum, quantum);
      write(instance, s::kSdma0Phase2Quantum, quantum);
    }
  } else {
    update(instance, s::kSdma0Cntl, s::kSdma0Cntl_AutoCtxswEnable, 0);
  }
  const SdmaStatus status = start_ring(instance, st.memory, st.wptr_bytes, config);
  if (status != SdmaStatus::kOk) [[unlikely]] {
    st.running = false;
    return status;
  }
  if (config.virtual_function) {
    update(instance, s::kSdma0F32Cntl, s::kSdma0F32Cntl_Halt, 0);
    update(instance, s::kSdma0Cntl, s::kSdma0Cntl_AutoCtxswEnable, 1);
  }
  if (st.gfxoff_held) {
    // The ring resumes empty.
    st.gfxoff_held = false;
    platform_.set_gfxoff_allowed(true);
  }
  return SdmaStatus::kOk;
}

}  // namespace hardware::amd_navi2x
