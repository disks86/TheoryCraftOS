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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpReset.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUncore.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemWellHold.hpp"

namespace hardware::intel_xelp {

using intel_mem::EngineClass;
using intel_mem::MemStatus;

namespace {

constexpr uint32_t kAllOnes = 0xFFFFFFFFu;
constexpr uint32_t masked_set(uint32_t bits) { return (bits << 16) | bits; }
constexpr uint32_t masked_clear(uint32_t bits) { return bits << 16; }

// RESET_CTL (5.2).
constexpr uint32_t kRequestReset = 1u << 0, kReadyToReset = 1u << 1, kCatastrophicError = 1u << 2;
constexpr uint64_t kPollIntervalUs = 1;

// A forced lock set in step 2 and cleared in step 4.
struct SfcLock {
  uint32_t lock_register = 0;
};
// At most one lock per decode box with SFC access and one per enhancement box (1.3: two boxes and one enhancement box).
constexpr uint32_t kMaxLocks = 4;

bool engine_present(const XeLpTopology& topology, const XeLpEngine& engine) {
  switch (engine.engine_class) {
    case EngineClass::Render:
    case EngineClass::Copy: return engine.instance == 0;
    case EngineClass::Video: return engine.instance < 8 && ((topology.video >> engine.instance) & 1u) != 0;
    case EngineClass::VideoEnhance: return engine.instance < 4 && ((topology.video_enhance >> engine.instance) & 1u) != 0;
    default: return false;
  }
}

// Step 1 for one engine, with the wells held. Ok when ready (or the catastrophic error was cleared); Timeout when neither happened in
// time; Dead for all-ones. `*requested` says whether the request bit was written (it is released in step 4 either way).
MemStatus request_reset(intel_mem::IntelMemUncore& uncore, const XeLpEngine& engine, XeLpResetReport& r, bool* requested) {
  const uint32_t ctl = engine.base + reg::eng::kResetCtl;
  const uint32_t domain = reset_domain(engine);
  driver::ITimeSource& time = uncore.time();
  uncore.raw_write32(ctl, masked_set(kRequestReset));
  *requested = true;
  uint32_t last = 0;
  const bool answered = driver::IRegisterSpace::poll(time, kResetReadyUs, kPollIntervalUs, [&] {
    last = uncore.raw_read32(ctl);
    return last == kAllOnes || (last & (kReadyToReset | kCatastrophicError)) != 0;
  });
  if (last == kAllOnes) [[unlikely]] return MemStatus::Dead;
  if (!answered) [[unlikely]] {
    r.not_ready |= domain;
    return MemStatus::Timeout;
  }
  if ((last & kReadyToReset) != 0) return MemStatus::Ok;
  // Catastrophic error: written to clear it, then waited for.
  r.catastrophic |= domain;
  uncore.raw_write32(ctl, masked_set(kCatastrophicError));
  const bool cleared = driver::IRegisterSpace::poll(time, kResetReadyUs, kPollIntervalUs, [&] {
    last = uncore.raw_read32(ctl);
    return last == kAllOnes || (last & kCatastrophicError) == 0;
  });
  if (last == kAllOnes) [[unlikely]] return MemStatus::Dead;
  if (!cleared) [[unlikely]] {
    r.not_ready |= domain;
    return MemStatus::Timeout;
  }
  return MemStatus::Ok;
}

void release_request(intel_mem::IntelMemUncore& uncore, const XeLpEngine& engine) {
  uncore.raw_write32(engine.base + reg::eng::kResetCtl, masked_clear(kRequestReset));
}

// Sets bit 0 of a forced-lock register (read-modify-write) and records it.
MemStatus force_lock(intel_mem::IntelMemUncore& uncore, uint32_t lock_register, SfcLock* locks, uint32_t* count) {
  const uint32_t value = uncore.raw_read32(lock_register);
  if (value == kAllOnes) [[unlikely]] return MemStatus::Dead;
  if (*count >= kMaxLocks) [[unlikely]] return MemStatus::NoSpace;
  uncore.raw_write32(lock_register, value | 1u);
  locks[(*count)++].lock_register = lock_register;
  return MemStatus::Ok;
}

bool wait_bit(intel_mem::IntelMemUncore& uncore, uint32_t offset, uint32_t bit, bool* dead) {
  uint32_t last = 0;
  const bool seen = driver::IRegisterSpace::poll(uncore.time(), kSfcLockAckUs, kPollIntervalUs, [&] {
    last = uncore.raw_read32(offset);
    return last == kAllOnes || (last & bit) != 0;
  });
  *dead = last == kAllOnes;
  return seen && !*dead;
}

// Step 2: the SFC part of the mask for one engine.
MemStatus lock_sfc(intel_mem::IntelMemUncore& uncore, const XeLpTopology& topology, const XeLpEngine& engine, SfcLock* locks, uint32_t* count,
                   uint32_t* sfc_bits) {
  bool dead = false;
  if (engine.engine_class == EngineClass::Video) {
    if (((topology.video_sfc >> engine.instance) & 1u) == 0) return MemStatus::Ok;
    const uint32_t sfc_bit = kGdrstSfc0 << XeLpTopology::sfc_of_video(engine.instance);
    const uint32_t status_register = engine.base + reg::eng::kVcsSfcLockStatus;
    const uint32_t status = uncore.raw_read32(status_register);
    if (status == kAllOnes) [[unlikely]] return MemStatus::Dead;
    if ((status & 1u) != 0) {
      // This box's MFX uses the SFC: forced lock, acknowledgement, still in use.
      if (MemStatus s = force_lock(uncore, engine.base + reg::eng::kVcsSfcForcedLock, locks, count); s != MemStatus::Ok) [[unlikely]] return s;
      const bool acked = wait_bit(uncore, status_register, 1u << 1, &dead);
      if (dead) [[unlikely]] return MemStatus::Dead;
      const uint32_t again = uncore.raw_read32(status_register);
      if (again == kAllOnes) [[unlikely]] return MemStatus::Dead;
      if (acked && (again & 1u) != 0) *sfc_bits |= sfc_bit;
      return MemStatus::Ok;
    }
    // Wa_14010733141: the HCP holds the SFC; the lock goes through the paired enhancement box.
    const uint32_t hcp = uncore.raw_read32(engine.base + reg::eng::kHcpSfcLockStatus);
    if (hcp == kAllOnes) [[unlikely]] return MemStatus::Dead;
    if ((hcp & 1u) == 0) return MemStatus::Ok;
    const uint32_t pair = engine.instance / 2;
    uint32_t vecs = 0;
    if (((topology.video_enhance >> pair) & 1u) == 0 ||
        !intel_mem::engine_base(uncore.device(), EngineClass::VideoEnhance, pair, &vecs)) {
      return MemStatus::Ok;   // (no enhancement box to lock through: the SFC is left out of the reset)
    }
    if (MemStatus s = force_lock(uncore, vecs + reg::eng::kVecsSfcForcedLock, locks, count); s != MemStatus::Ok) [[unlikely]] return s;
    const bool acked = wait_bit(uncore, vecs + reg::eng::kVecsSfcLockAck, 1u, &dead);
    if (dead) [[unlikely]] return MemStatus::Dead;
    if (!acked) return MemStatus::Ok;
    // The SFC reset only if the enhancement box still holds it after the acknowledgement.
    const uint32_t held = uncore.raw_read32(vecs + reg::eng::kVecsSfcUsage);
    if (held == kAllOnes) [[unlikely]] return MemStatus::Dead;
    if ((held & 1u) != 0) *sfc_bits |= sfc_bit;
    return MemStatus::Ok;
  }
  if (engine.engine_class == EngineClass::VideoEnhance) {
    if (((topology.video_enhance_sfc >> engine.instance) & 1u) == 0) return MemStatus::Ok;
    const uint32_t usage = uncore.raw_read32(engine.base + reg::eng::kVecsSfcUsage);
    if (usage == kAllOnes) [[unlikely]] return MemStatus::Dead;
    if ((usage & 1u) == 0) return MemStatus::Ok;
    if (MemStatus s = force_lock(uncore, engine.base + reg::eng::kVecsSfcForcedLock, locks, count); s != MemStatus::Ok) [[unlikely]] return s;
    (void)wait_bit(uncore, engine.base + reg::eng::kVecsSfcLockAck, 1u, &dead);
    if (dead) [[unlikely]] return MemStatus::Dead;
    *sfc_bits |= kGdrstSfc0 << XeLpTopology::sfc_of_video_enhance(engine.instance);
  }
  return MemStatus::Ok;
}

void unlock_sfc(intel_mem::IntelMemUncore& uncore, const SfcLock* locks, uint32_t count) {
  for (uint32_t i = 0; i < count; ++i) {
    const uint32_t value = uncore.raw_read32(locks[i].lock_register);
    if (value != kAllOnes) uncore.raw_write32(locks[i].lock_register, value & ~1u);
  }
}

// Step 3: the write-and-poll, twice (IP below 12.70), the second only after the first succeeded; then 50 us.
MemStatus gdrst(intel_mem::IntelMemUncore& uncore, uint32_t mask, XeLpResetReport& r) {
  driver::ITimeSource& time = uncore.time();
  r.gdrst_value = mask;
  for (uint32_t round = 0; round < 2; ++round) {
    uncore.raw_write32(reg::kGdrst, mask);
    ++r.gdrst_writes;
    uint32_t last = 0;
    const bool done = driver::IRegisterSpace::poll(time, kGdrstPollUs, kPollIntervalUs, [&] {
      last = uncore.raw_read32(reg::kGdrst);
      return last == kAllOnes || (last & mask) == 0;
    });
    if (last == kAllOnes) [[unlikely]] return MemStatus::Dead;
    if (!done) [[unlikely]] return MemStatus::Timeout;
  }
  time.delay_us(kGdrstSettleUs);
  return MemStatus::Ok;
}

// The stop of 15.4 for each engine; a stop that timed out is counted and the reset goes on (the reset is what stops a hung engine).
MemStatus stop_all(intel_mem::IntelMemUncore& uncore, ArrayView<const XeLpEngine> engines, XeLpResetReport& r) {
  for (const XeLpEngine& engine : engines) {
    const MemStatus s = stop_engine(uncore, engine, ArrayView<uint32_t>(), nullptr);
    if (s == MemStatus::Timeout) {
      r.stop_timeouts |= reset_domain(engine);
      continue;
    }
    if (s != MemStatus::Ok) [[unlikely]] return s;
  }
  return MemStatus::Ok;
}

// One full reset: the stop, then up to 3 attempts of step 1 for every engine and GDRST bit 0.
MemStatus full_once(intel_mem::IntelMemUncore& uncore, ArrayView<const XeLpEngine> engines, XeLpResetReport& r) {
  ++r.full_resets;
  if (MemStatus s = stop_all(uncore, engines, r); s != MemStatus::Ok) [[unlikely]] return s;
  intel_mem::IntelMemWellHold hold(uncore.forcewake());
  if (MemStatus s = hold.status(); s != MemStatus::Ok) [[unlikely]] return s;
  MemStatus status = MemStatus::Timeout;
  for (uint32_t attempt = 0; attempt < kFullResetAttempts; ++attempt) {
    ++r.attempts;
    r.not_ready = 0;
    uint32_t requested = 0;   // bit i: engines[i]'s request was written
    MemStatus step1 = MemStatus::Ok;
    for (uint32_t i = 0; i < engines.size(); ++i) {
      bool wrote = false;
      const MemStatus s = request_reset(uncore, engines[i], r, &wrote);
      requested |= static_cast<uint32_t>(wrote) << i;
      if (s == MemStatus::Dead) [[unlikely]] {
        step1 = s;
        break;
      }
      // (an engine that is not ready does not hold the full reset back: GDRST bit 0 resets it anyway)
    }
    status = step1 == MemStatus::Ok ? gdrst(uncore, kGdrstFull, r) : step1;
    for (uint32_t i = 0; i < engines.size(); ++i) {
      if ((requested >> i) & 1u) release_request(uncore, engines[i]);
    }
    if (status == MemStatus::Ok || status == MemStatus::Dead) break;
  }
  return status;
}

}  // namespace

uint32_t reset_domain(const XeLpEngine& engine) {
  switch (engine.engine_class) {
    case EngineClass::Render: return engine.instance == 0 ? 1u << 1 : 0u;
    case EngineClass::Copy: return engine.instance == 0 ? 1u << 2 : 0u;
    case EngineClass::Video: return engine.instance < 8 ? 1u << (5 + engine.instance) : 0u;
    case EngineClass::VideoEnhance: return engine.instance < 4 ? 1u << (13 + engine.instance) : 0u;
    default: return 0;
  }
}

MemStatus reset_engine(intel_mem::IntelMemUncore& uncore, const XeLpTopology& topology, const XeLpEngine& engine, ArrayView<uint32_t> preempt_dword,
                       XeLpResetReport* report) {
  XeLpResetReport local;
  XeLpResetReport& r = report ? *report : local;
  r = XeLpResetReport{};
  const uint32_t domain = reset_domain(engine);
  if (domain == 0 || engine.base == 0 || !engine_present(topology, engine)) [[unlikely]] return MemStatus::BadArgument;
  // The stop of 15.4 first.
  const MemStatus stopped = stop_engine(uncore, engine, preempt_dword, nullptr);
  if (stopped == MemStatus::Timeout) {
    r.stop_timeouts |= domain;
  } else if (stopped != MemStatus::Ok) [[unlikely]] {
    return stopped;
  }
  intel_mem::IntelMemWellHold hold(uncore.forcewake());
  if (MemStatus s = hold.status(); s != MemStatus::Ok) [[unlikely]] return s;
  // Step 1.
  bool requested = false;
  MemStatus status = request_reset(uncore, engine, r, &requested);
  // Step 2.
  SfcLock locks[kMaxLocks];
  uint32_t lock_count = 0, sfc_bits = 0;
  if (status == MemStatus::Ok) status = lock_sfc(uncore, topology, engine, locks, &lock_count, &sfc_bits);
  r.sfc_bits = sfc_bits;
  // Step 3.
  if (status == MemStatus::Ok) status = gdrst(uncore, domain | sfc_bits, r);
  // Step 4, on every path.
  unlock_sfc(uncore, locks, lock_count);
  if (requested) release_request(uncore, engine);
  return status;
}

MemStatus reset_full(intel_mem::IntelMemUncore& uncore, ArrayView<const XeLpEngine> engines, bool after_hang, XeLpResetReport* report) {
  XeLpResetReport local;
  XeLpResetReport& r = report ? *report : local;
  r = XeLpResetReport{};
  if (engines.empty() || engines.size() > 32) [[unlikely]] return MemStatus::BadArgument;
  for (const XeLpEngine& engine : engines) {
    if (reset_domain(engine) == 0 || engine.base == 0) [[unlikely]] return MemStatus::BadArgument;
  }
  MemStatus status = full_once(uncore, engines, r);
  if (!after_hang) return status;
  for (uint64_t sleep_us : kHangRetrySleepUs) {
    if (status == MemStatus::Ok || status == MemStatus::Dead || status == MemStatus::NoWake) break;
    uncore.time().delay_us(sleep_us);
    status = full_once(uncore, engines, r);
  }
  return status;
}

MemStatus recover_engine(intel_mem::IntelMemUncore& uncore, const XeLpTopology& topology, ArrayView<const XeLpEngine> engines, const XeLpEngine& hung,
                         ArrayView<uint32_t> preempt_dword, XeLpResetReport* report) {
  XeLpResetReport local;
  XeLpResetReport& r = report ? *report : local;
  const MemStatus s = reset_engine(uncore, topology, hung, preempt_dword, &r);
  if (s == MemStatus::Ok || s == MemStatus::Dead || s == MemStatus::BadArgument) return s;
  const MemStatus full = reset_full(uncore, engines, true, &r);
  r.escalated = true;
  return full;
}

// ---------------------------------------------------------------- faults

XeLpFault decode_fault(uint32_t ring_fault, uint32_t data0, uint32_t data1) {
  XeLpFault f;
  f.raw = ring_fault;
  f.valid = (ring_fault & 1u) != 0;
  f.type = static_cast<uint8_t>((ring_fault >> 1) & 0x3u);
  f.source = static_cast<uint8_t>((ring_fault >> 3) & 0xFFu);
  f.engine_id = static_cast<uint8_t>((ring_fault >> 12) & 0x1Fu);
  f.ggtt = (data1 & (1u << 4)) != 0;
  f.address = (uint64_t{data0} << 12) | (uint64_t{data1 & 0xFu} << 44);
  return f;
}

MemStatus read_fault(intel_mem::IntelMemUncore& uncore, XeLpFault* out) {
  if (out == nullptr) [[unlikely]] return MemStatus::BadArgument;
  uint32_t ring_fault = 0, data0 = 0, data1 = 0;
  if (!uncore.read32(reg::kRingFaultReg, &ring_fault)) [[unlikely]] return MemStatus::NoWake;
  if (ring_fault == kAllOnes) [[unlikely]] return MemStatus::Dead;
  if ((ring_fault & 1u) != 0) {
    if (!uncore.read32(reg::kFaultTlbData0, &data0) || !uncore.read32(reg::kFaultTlbData1, &data1)) [[unlikely]] return MemStatus::NoWake;
    if (data1 == kAllOnes) [[unlikely]] return MemStatus::Dead;
  }
  *out = decode_fault(ring_fault, data0, data1);
  return MemStatus::Ok;
}

MemStatus clear_fault(intel_mem::IntelMemUncore& uncore, const XeLpFault& fault, ArrayView<const XeLpEngine> engines) {
  if (!uncore.write32(reg::kRingFaultReg, fault.raw & ~1u)) [[unlikely]] return MemStatus::NoWake;
  for (const XeLpEngine& engine : engines) {
    if (engine.base == 0) [[unlikely]] return MemStatus::BadArgument;
    uint32_t eir = 0;
    if (!uncore.read32(engine.base + reg::eng::kEir, &eir)) [[unlikely]] return MemStatus::NoWake;
    if (eir == kAllOnes) [[unlikely]] return MemStatus::Dead;
    if (eir != 0 && !uncore.write32(engine.base + reg::eng::kEir, eir)) [[unlikely]] return MemStatus::NoWake;
  }
  return MemStatus::Ok;
}

}  // namespace hardware::intel_xelp
