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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Gt.hpp"

#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Registers.hpp"

namespace hardware::intel_gen7 {

using intel_mem::MemStatus;

namespace {

constexpr uint32_t kAllOnes = 0xffffffffu;
constexpr uint32_t masked_enable(uint32_t bits) { return (bits << 16) | bits; }
constexpr uint32_t masked_disable(uint32_t bits) { return bits << 16; }

// has_engine() for any value, including one outside the enum.
bool known_engine(const Gen7Variant& variant, Engine engine) {
  return static_cast<uint32_t>(engine) < kEngineCount && has_engine(variant, engine);
}

constexpr Engine kEngines[kEngineCount] = {Engine::Render, Engine::Video, Engine::Blitter, Engine::VideoEnhance};

}  // namespace

uint32_t status_page_register(Engine engine) {
  constexpr uint32_t kRegisters[kEngineCount] = {kRenderHwsPga, kVideoHwsPga, kBlitterHwsPga, kVideoEnhanceHwsPga};
  return kRegisters[static_cast<uint32_t>(engine) % kEngineCount];
}

MemStatus IntelGen7Rings::wait_bits(uint32_t offset, uint32_t mask, uint32_t value, uint64_t timeout_us) {
  MemStatus status = MemStatus::Ok;
  const bool done = driver::IRegisterSpace::poll(time_, timeout_us, kPollIntervalUs, [&] {
    uint32_t v = 0;
    if (!mmio_.read32(offset, &v)) [[unlikely]] {
      status = MemStatus::NoWake;
      return true;
    }
    if (v == kAllOnes) [[unlikely]] {
      status = MemStatus::Dead;
      return true;
    }
    return (v & mask) == value;
  });
  if (status != MemStatus::Ok) [[unlikely]] return status;
  return done ? MemStatus::Ok : MemStatus::Timeout;
}

MemStatus IntelGen7Rings::stop(Engine engine, StopOutcome* out) { return reset_.stop_ring(engine, kStopTimeoutUs, out); }

MemStatus IntelGen7Rings::bring_up(Engine engine, const Gen7RingSetup& s) {
  if (!known_engine(variant_, engine)) [[unlikely]] return MemStatus::BadArgument;
  const bool size_ok = s.ring_size >= kRingMinBytes && s.ring_size <= kRingMaxBytes && (s.ring_size & 0xfffu) == 0;
  const bool aligned = ((s.status_page | s.ring) & 0xfffu) == 0 && (s.pp_dir & 0xffffu) == 0;
  const bool offsets_ok = s.head < s.ring_size && s.tail < s.ring_size && ((s.head | s.tail) & 7u) == 0;
  if (!size_ok || !aligned || !offsets_ok) [[unlikely]] return MemStatus::BadArgument;
  const MemStatus st = run(engine, s);
  if (st != MemStatus::Ok) [[unlikely]] {
    // Leave the ring off: the engine must not fetch from a half-programmed ring.
    (void)mmio_.write32(engine_base(engine) + reg::kRingCtl, 0);
  }
  return st;
}

MemStatus IntelGen7Rings::run(Engine engine, const Gen7RingSetup& s) {
  const uint32_t base = engine_base(engine);
  // Step 1.
  StopOutcome stopped;
  const MemStatus stop_status = reset_.stop_ring(engine, kStopTimeoutUs, &stopped);
  if (stop_status != MemStatus::Ok) [[unlikely]] return stop_status;
  // Step 2: the status page address, read back.
  const uint32_t hws = status_page_register(engine);
  uint32_t readback = 0;
  if (!mmio_.write32(hws, s.status_page) || !mmio_.read32(hws, &readback)) [[unlikely]] return MemStatus::NoWake;
  if (readback == kAllOnes) [[unlikely]] return MemStatus::Dead;
  if (readback != s.status_page) [[unlikely]] return MemStatus::Timeout;
  // Step 3.
  if (!mmio_.write32(base + reg::kRingHwstam, 0xffffffffu)) [[unlikely]] return MemStatus::NoWake;
  // Step 4: the TLB flush, only when the ring is idle.
  uint32_t mode = 0;
  if (!mmio_.read32(base + reg::kRingMiMode, &mode)) [[unlikely]] return MemStatus::NoWake;
  if (mode == kAllOnes) [[unlikely]] return MemStatus::Dead;
  if ((mode & kMiModeIdle) != 0) {
    if (!mmio_.write32(base + reg::kRingInstpm, masked_enable(kInstpmTlbInvalidate | kInstpmSyncFlush))) [[unlikely]] {
      return MemStatus::NoWake;
    }
    const MemStatus flushed = wait_bits(base + reg::kRingInstpm, kInstpmSyncFlush, 0, kTlbFlushTimeoutUs);
    if (flushed != MemStatus::Ok) [[unlikely]] return flushed;
  }
  // Step 5.
  uint32_t head = 0;
  if (!mmio_.read32(base + reg::kRingHead, &head)) [[unlikely]] return MemStatus::NoWake;
  if (!mmio_.write32(base + reg::kRingStart, s.ring)) [[unlikely]] return MemStatus::NoWake;
  // Step 6: the address space.
  const RegisterOpList ops = ppgtt_engine_ops(base, s.pp_dir);
  const MemStatus loaded = apply(mmio_, ops);
  if (loaded != MemStatus::Ok) [[unlikely]] return loaded;
  // Step 7: HEAD, written until it reads back (some Haswell machines drop the first write), then TAIL = HEAD.
  MemStatus head_status = MemStatus::Ok;
  const bool head_ok = driver::IRegisterSpace::poll(time_, kHeadWriteTimeoutUs, kPollIntervalUs, [&] {
    uint32_t v = 0;
    if (!mmio_.write32(base + reg::kRingHead, s.head) || !mmio_.read32(base + reg::kRingHead, &v)) [[unlikely]] {
      head_status = MemStatus::NoWake;
      return true;
    }
    return (v & kRingHeadOffsetMask) == s.head;
  });
  if (head_status != MemStatus::Ok) [[unlikely]] return head_status;
  if (!head_ok) [[unlikely]] return MemStatus::Timeout;
  uint32_t tail = 0;
  if (!mmio_.write32(base + reg::kRingTail, s.head) || !mmio_.read32(base + reg::kRingTail, &tail)) [[unlikely]] return MemStatus::NoWake;
  if ((tail & kRingHeadOffsetMask) != s.head) [[unlikely]] return MemStatus::Timeout;
  // Steps 8 and 9.
  if (!mmio_.write32(base + reg::kRingCtl, (s.ring_size - 4096) | kRingCtlValid)) [[unlikely]] return MemStatus::NoWake;
  const MemStatus valid = wait_bits(base + reg::kRingCtl, kRingCtlValid, kRingCtlValid, kRingValidTimeoutUs);
  if (valid != MemStatus::Ok) [[unlikely]] return valid;
  // Step 10.
  if (!mmio_.write32(base + reg::kRingMiMode, masked_disable(kMiModeStopRing))) [[unlikely]] return MemStatus::NoWake;
  // Step 11.
  if (s.tail != s.head && !mmio_.write32(base + reg::kRingTail, s.tail)) [[unlikely]] return MemStatus::NoWake;
  return MemStatus::Ok;
}

Gen7RingSetup IntelGen7GtHooks::setup_for(Engine engine, uint32_t head) const {
  Gen7RingSetup s;
  const uint32_t i = static_cast<uint32_t>(engine);
  s.status_page = memory_.status_page[i];
  s.ring = memory_.ring[i];
  s.ring_size = memory_.ring_size;
  s.pp_dir = ppgtt_.pp_dir();
  s.head = head;
  s.tail = head;
  return s;
}

MemStatus IntelGen7GtHooks::load_firmware(bool) { return MemStatus::Ok; }   // section 8: no GuC or HuC on Gen7

MemStatus IntelGen7GtHooks::reinit_gt() {
  // Steps 6, 7 and the register part of 8.
  MemStatus st = apply(mmio_, clock_gating_ops(variant_));
  if (st != MemStatus::Ok) [[unlikely]] return st;
  st = apply(mmio_, gt_setup_ops(variant_, options_));
  if (st != MemStatus::Ok) [[unlikely]] return st;
  return apply(mmio_, ppgtt_global_ops(variant_));
}

MemStatus IntelGen7GtHooks::start_engines(bool resume) {
  MemStatus st = reinit_gt();
  if (st != MemStatus::Ok) [[unlikely]] return st;
  // Step 8: the aliasing PPGTT, made once.
  if (!ppgtt_.ready()) {
    st = ppgtt_.initialize();
    if (st != MemStatus::Ok) [[unlikely]] return st;
    made_ppgtt_ = true;
  }
  // Step 9.
  for (Engine e : kEngines) {
    if (!has_engine(variant_, e)) continue;
    st = rings_.bring_up(e, setup_for(e, 0));
    if (st != MemStatus::Ok) [[unlikely]] {
      stop_engines();
      if (made_ppgtt_ && !resume) {
        ppgtt_.shutdown();
        made_ppgtt_ = false;
      }
      return st;
    }
    started_ |= engine_bit(e);
  }
  return MemStatus::Ok;
}

MemStatus IntelGen7GtHooks::apply_workarounds(bool resume) {
  // The rest of step 9: the engine workarounds (render engine registers).
  const MemStatus st = apply(mmio_, engine_workaround_ops(variant_));
  if (st != MemStatus::Ok || !resume) return st;
  // On resume create_golden_contexts() is not called (the default context survives in memory): step 10 is done here.
  return resume_interrupts();
}

MemStatus IntelGen7GtHooks::create_golden_contexts() {
  // Step 10, then step 11.
  MemStatus st = stages_.enable_interrupts();
  if (st != MemStatus::Ok) [[unlikely]] return st;
  interrupts_ = true;
  st = stages_.create_default_context();
  if (st != MemStatus::Ok) [[unlikely]] {
    stages_.disable_interrupts();
    interrupts_ = false;
  }
  return st;
}

MemStatus IntelGen7GtHooks::resume_interrupts() {
  const MemStatus st = stages_.enable_interrupts();
  interrupts_ = st == MemStatus::Ok;
  return st;
}

MemStatus IntelGen7GtHooks::restart_engine(Engine engine, uint32_t head) {
  if (!known_engine(variant_, engine) || !ppgtt_.ready()) [[unlikely]] return MemStatus::BadArgument;
  started_ &= ~engine_bit(engine);
  const MemStatus st = rings_.bring_up(engine, setup_for(engine, head));
  if (st != MemStatus::Ok) [[unlikely]] return st;
  started_ |= engine_bit(engine);
  return engine == Engine::Render ? apply(mmio_, engine_workaround_ops(variant_)) : MemStatus::Ok;
}

void IntelGen7GtHooks::stop_engines() {
  if (interrupts_) {
    stages_.disable_interrupts();
    interrupts_ = false;
  }
  for (uint32_t n = kEngineCount; n-- > 0;) {
    const Engine e = kEngines[n];
    if ((started_ & engine_bit(e)) == 0) continue;
    StopOutcome out;
    (void)rings_.stop(e, &out);   // (a ring that does not stop is left to the next reset)
    started_ &= ~engine_bit(e);
  }
}

}  // namespace hardware::intel_gen7
