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

#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemReset.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUncore.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemWellHold.hpp"

namespace hardware::intel_mem {

namespace {

constexpr uint32_t kAllOnes = 0xFFFFFFFFu;
constexpr uint32_t masked_set(uint32_t bits) { return (bits << 16) | bits; }
constexpr uint32_t masked_clear(uint32_t bits) { return bits << 16; }
constexpr uint32_t kStopRing = 1u << 8, kModeIdle = 1u << 9;
constexpr uint32_t kMsgIdleFwMask = 0x1Fu << 9;
constexpr uint64_t kPollUs = 10;

constexpr EngineClass kClasses[] = {EngineClass::Render, EngineClass::Video, EngineClass::VideoEnhance, EngineClass::Copy,
                                    EngineClass::Compute, EngineClass::Other};

// Calls `fn(engine_class, instance)` for every engine of a set.
template <class Fn>
void for_each_engine(const EngineSet& engines, Fn&& fn) {
  for (EngineClass c : kClasses) {
    const uint16_t present = engines.of(c);
    for (uint32_t instance = 0; instance < 16; ++instance) {
      if ((present >> instance) & 1u) fn(c, instance);
    }
  }
}

EngineSet single(EngineClass c, uint32_t instance) {
  EngineSet e;
  const uint16_t bit = static_cast<uint16_t>(1u << instance);
  switch (c) {
    case EngineClass::Render: e.render = bit; break;
    case EngineClass::Video: e.video = bit; break;
    case EngineClass::VideoEnhance: e.video_enhance = bit; break;
    case EngineClass::Copy: e.copy = bit; break;
    case EngineClass::Compute: e.compute = bit; break;
    case EngineClass::Other: e.gsc = true; break;
  }
  return e;
}

bool subset(const EngineSet& a, const EngineSet& b) {
  return (a.render & ~b.render) == 0 && (a.video & ~b.video) == 0 && (a.video_enhance & ~b.video_enhance) == 0 &&
         (a.copy & ~b.copy) == 0 && (a.compute & ~b.compute) == 0 && (!a.gsc || b.gsc);
}

}  // namespace

IntelMemReset::IntelMemReset(IntelMemUncore& uncore, const ResetConfig& config) : uncore_(uncore), config_(config) {}

uint32_t IntelMemReset::domain_bit(EngineClass engine_class, uint32_t instance) const {
  const uint32_t v = uncore_.device().graphics_version;
  if (v < 600) return 0;
  if (v < 1100) {
    switch (engine_class) {
      case EngineClass::Render: return instance == 0 ? 1u << 1 : 0u;
      case EngineClass::Video: return instance == 0 ? 1u << 2 : (instance == 1 && v >= 800 && v < 1000) ? 1u << 7 : 0u;
      case EngineClass::Copy: return instance == 0 ? 1u << 3 : 0u;
      case EngineClass::VideoEnhance: return instance == 0 ? 1u << 4 : 0u;
      default: return 0;
    }
  }
  switch (engine_class) {
    case EngineClass::Render:
    case EngineClass::Compute: return 1u << 1;   // the render domain also resets every compute engine
    case EngineClass::Copy: return instance == 0 ? 1u << 2 : instance <= 8 ? 1u << (23 + instance) : 0u;
    case EngineClass::Video: return instance < 8 ? 1u << (5 + instance) : 0u;
    case EngineClass::VideoEnhance: return instance < 4 ? 1u << (13 + instance) : 0u;
    case EngineClass::Other: return instance == 0 ? 1u << 21 : 0u;
  }
  return 0;
}

uint32_t IntelMemReset::domain_bits(const EngineSet& engines, bool skip_gsc) const {
  uint32_t bits = 0;
  for_each_engine(engines, [&](EngineClass c, uint32_t instance) {
    if (!(skip_gsc && c == EngineClass::Other)) bits |= domain_bit(c, instance);
  });
  return bits;
}

bool IntelMemReset::needs_message_wait() const {
  const uint32_t v = uncore_.device().graphics_version;
  return v >= 1100 && v < 1270;
}

uint32_t IntelMemReset::msg_idle_register(EngineClass engine_class, uint32_t instance) const {
  switch (engine_class) {
    case EngineClass::Render: return reg::kMsgIdleCs;
    case EngineClass::Video:
      if (instance == 0) return reg::kMsgIdleVcs0;
      if (instance == 1) return reg::kMsgIdleVcs1;
      return instance < 8 ? reg::kMsgIdleVcs2 + 4 * (instance - 2) : 0u;
    case EngineClass::VideoEnhance:
      if (instance == 0) return reg::kMsgIdleVecs0;
      return instance < 4 ? reg::kMsgIdleVecs1 + 4 * (instance - 1) : 0u;
    case EngineClass::Copy:
      if (instance == 0) return reg::kMsgIdleBcs;
      return instance <= 8 ? 0x8680 + 4 * (instance - 1) : 0u;   // MSG_IDLE_BCS1 to BCS8 (Registers companion)
    case EngineClass::Other: return 0xa62c;                      // MSG_IDLE_GSCCS0
    case EngineClass::Compute: return 0;                         // (the companion lists none)
  }
  return 0;
}

bool IntelMemReset::vcs_has_sfc(uint32_t instance, uint32_t fuse, uint32_t* sfc_bit) const {
  const uint32_t v = uncore_.device().graphics_version;
  const uint16_t present = config_.engines.video;
  if (v < 1100 || instance >= 8 || ((present >> instance) & 1u) == 0) return false;
  const uint32_t sfc = instance / 2;
  if (v >= 1255 && ((fuse >> (24 + sfc)) & 1u) == 0) return false;
  bool reaches = false;
  if (v < 1200) {
    const uint32_t logical = static_cast<uint32_t>(__builtin_popcount(present & ((1u << instance) - 1)));
    reaches = (logical & 1u) == 0;
  } else {
    reaches = (instance & 1u) == 0 || ((present >> (instance - 1)) & 1u) == 0;
  }
  if (!reaches) return false;
  *sfc_bit = 1u << (17 + sfc);
  return true;
}

bool IntelMemReset::vecs_has_sfc(uint32_t instance, uint32_t fuse, uint32_t* sfc_bit) const {
  const uint32_t v = uncore_.device().graphics_version;
  if (v < 1100 || instance >= 4 || ((config_.engines.video_enhance >> instance) & 1u) == 0) return false;
  if (v >= 1255 && ((fuse >> (24 + instance)) & 1u) == 0) return false;
  *sfc_bit = 1u << (17 + instance);
  return true;
}

// ---------------------------------------------------------------- pre-gen 6

bool IntelMemReset::config_poll(uint8_t mask, uint8_t expected) {
  driver::IRegisterSpace& cfg = *config_.device_config;
  return driver::IRegisterSpace::poll(uncore_.time(), kConfigTimeoutUs, kPollUs, [&] { return (cfg.read8(kConfigReset) & mask) == expected; });
}

MemStatus IntelMemReset::reset_config_byte() {
  if (config_.device_config == nullptr) [[unlikely]] return MemStatus::BadArgument;
  driver::IRegisterSpace& cfg = *config_.device_config;
  driver::ITimeSource& time = uncore_.time();
  const Platform p = uncore_.device().platform;
  ++report_.attempts;
  if (p == Platform::G33 || p == Platform::Pineview) {
    cfg.write8(kConfigReset, 1);
    if (!config_poll(0x1, 0)) [[unlikely]] return MemStatus::Timeout;
    return MemStatus::Ok;
  }
  // 915, 945, 965G/GM: request, wait for the status bit, release, wait for it to drop.
  cfg.write8(kConfigReset, 1);
  time.delay_us(kConfigSettleUs);
  const bool asserted = config_poll(0x2, 0x2);
  cfg.write8(kConfigReset, 0);
  time.delay_us(kConfigSettleUs);
  if (!asserted) [[unlikely]] return MemStatus::Timeout;
  if (!config_poll(0x2, 0)) [[unlikely]] return MemStatus::Timeout;
  return MemStatus::Ok;
}

MemStatus IntelMemReset::reset_g4x() {
  if (config_.device_config == nullptr) [[unlikely]] return MemStatus::BadArgument;
  driver::IRegisterSpace& cfg = *config_.device_config;
  const uint32_t gate = uncore_.raw_read32(kVdecClkGateD);
  if (gate == kAllOnes) [[unlikely]] return MemStatus::Dead;
  uncore_.raw_write32(kVdecClkGateD, gate | kVcpUnitClockGate);
  (void)uncore_.raw_read32(kVdecClkGateD);   // (read back, as 15.3 asks)
  ++report_.attempts;
  MemStatus status = MemStatus::Ok;
  cfg.write8(kConfigReset, static_cast<uint8_t>((3u << 2) | 1u));   // media
  if (!config_poll(0x1, 0)) [[unlikely]] status = MemStatus::Timeout;
  if (status == MemStatus::Ok) {
    cfg.write8(kConfigReset, static_cast<uint8_t>((1u << 2) | 1u));   // render
    if (!config_poll(0x1, 0)) [[unlikely]] status = MemStatus::Timeout;
  }
  cfg.write8(kConfigReset, 0);
  uncore_.raw_write32(kVdecClkGateD, gate);
  return status;
}

MemStatus IntelMemReset::reset_ironlake() {
  IntelMemUncore& u = uncore_;
  if (u.raw_read32(kIlkGdsr) == kAllOnes) [[unlikely]] return MemStatus::Dead;
  ++report_.attempts;
  auto domain = [&](uint32_t value) {
    u.raw_write32(kIlkGdsr, value);
    return driver::IRegisterSpace::poll(u.time(), kIlkTimeoutUs, kPollUs, [&] { return (u.raw_read32(kIlkGdsr) & 1u) == 0; });
  };
  MemStatus status = MemStatus::Ok;
  if (!domain((1u << 1) | 1u)) [[unlikely]] status = MemStatus::Timeout;   // render
  if (status == MemStatus::Ok && !domain((3u << 1) | 1u)) [[unlikely]] status = MemStatus::Timeout;   // media
  u.raw_write32(kIlkGdsr, 0);
  return status;
}

// ---------------------------------------------------------------- gen 6 and later

MemStatus IntelMemReset::gdrst(uint32_t bits) {
  IntelMemUncore& u = uncore_;
  const uint32_t v = u.device().graphics_version;
  const uint64_t timeout = config_.xe_flavour ? kGdrstXeTimeoutUs : kGdrstI915TimeoutUs;
  const uint32_t rounds = (!config_.xe_flavour && v < 1270) ? 2u : 1u;
  report_.gdrst_value = bits;
  ++report_.attempts;
  for (uint32_t round = 0; round < rounds; ++round) {
    if (!u.write32(kGdrst, bits)) [[unlikely]] return MemStatus::NoWake;
    uint32_t last = 0;
    const bool done = driver::IRegisterSpace::poll(u.time(), timeout, kPollUs, [&] {
      if (!u.read32(kGdrst, &last)) return false;
      return (last & bits) == 0;
    });
    if (last == kAllOnes) [[unlikely]] return MemStatus::Dead;
    if (!done) [[unlikely]] return MemStatus::Timeout;
  }
  u.time().delay_us(kGdrstSettleUs);
  return MemStatus::Ok;
}

MemStatus IntelMemReset::stop_engines(const EngineSet& engines) {
  IntelMemUncore& u = uncore_;
  const bool message_wait = needs_message_wait();
  MemStatus status = MemStatus::Ok;
  for_each_engine(engines, [&](EngineClass c, uint32_t instance) {
    uint32_t base = 0;
    if (status != MemStatus::Ok || !engine_base(u.device(), c, instance, &base)) return;
    if (!u.write32(base + reg::kRingMiModeEngine, masked_set(kStopRing))) [[unlikely]] {
      status = MemStatus::NoWake;
      return;
    }
    auto idle = [&] {
      uint32_t mode = 0;
      return u.read32(base + reg::kRingMiModeEngine, &mode) && mode != kAllOnes && (mode & kModeIdle) != 0;
    };
    // 1 ms of busy polling, then a slower wait; a streamer that never idles is counted and the reset goes on (it is what stops it).
    if (!driver::IRegisterSpace::poll(u.time(), kStopBusyUs, 1, idle) && !driver::IRegisterSpace::poll(u.time(), kStopSlowUs, 100, idle)) {
      ++report_.stop_timeouts;
    }
    if (!message_wait) return;
    // Wa_22011802037: no prefetch, and no forcewake message pending for the engine.
    if (!u.write32(base + reg::kRingModeGen7Engine, masked_set(kPrefetchDisable))) [[unlikely]] {
      status = MemStatus::NoWake;
      return;
    }
    const uint32_t msg = msg_idle_register(c, instance);
    if (msg == 0) return;
    const bool quiet = driver::IRegisterSpace::poll(u.time(), kMessageIdleTimeoutUs, kPollUs, [&] {
      uint32_t value = 0;
      if (!u.read32(msg, &value) || value == kAllOnes) return false;
      return (value & (value >> 16) & kMsgIdleFwMask) == 0;
    });
    if (!quiet) ++report_.message_timeouts;
  });
  return status;
}

MemStatus IntelMemReset::prepare(const EngineSet& engines, Prepared* out) {
  IntelMemUncore& u = uncore_;
  *out = Prepared{};
  MemStatus status = MemStatus::Ok;
  for_each_engine(engines, [&](EngineClass c, uint32_t instance) {
    uint32_t base = 0;
    if (status != MemStatus::Ok || !engine_base(u.device(), c, instance, &base)) return;
    const uint32_t ctl_reg = base + reg::kRingResetCtlEngine;
    const uint32_t bit = domain_bit(c, instance);
    uint32_t ctl = 0;
    if (!u.read32(ctl_reg, &ctl)) [[unlikely]] {
      status = MemStatus::NoWake;
      return;
    }
    if (ctl == kAllOnes) [[unlikely]] {
      status = MemStatus::Dead;
      return;
    }
    auto wait_bits = [&](uint32_t mask, uint32_t expected) {
      return driver::IRegisterSpace::poll(u.time(), kReadyTimeoutUs, kPollUs, [&] {
        uint32_t value = 0;
        return u.read32(ctl_reg, &value) && value != kAllOnes && (value & mask) == expected;
      });
    };
    if (ctl & kCatastrophicError) {
      // Cleared by writing it; such an engine needs no readiness handshake.
      if (!u.write32(ctl_reg, masked_set(kCatastrophicError)) || !wait_bits(kCatastrophicError, 0)) out->not_ready |= bit;
      return;
    }
    if (ctl & kReadyForReset) return;
    if (!u.write32(ctl_reg, masked_set(kResetRequest))) [[unlikely]] {
      status = MemStatus::NoWake;
      return;
    }
    out->requested |= bit;
    if (!wait_bits(kReadyForReset, kReadyForReset)) out->not_ready |= bit;
  });
  return status;
}

void IntelMemReset::release(const EngineSet& engines, uint32_t requested) {
  IntelMemUncore& u = uncore_;
  for_each_engine(engines, [&](EngineClass c, uint32_t instance) {
    uint32_t base = 0;
    if ((requested & domain_bit(c, instance)) == 0 || !engine_base(u.device(), c, instance, &base)) return;
    (void)u.write32(base + reg::kRingResetCtlEngine, masked_clear(kResetRequest));
  });
}

MemStatus IntelMemReset::lock_one(uint32_t usage_reg, uint32_t usage_bit, uint32_t lock_reg, uint32_t ack_reg, uint32_t ack_bit, bool other_engine,
                                  uint32_t reset_bit, SfcLock* locks, uint32_t* count, uint32_t* bits) {
  IntelMemUncore& u = uncore_;
  uint32_t lock = 0;
  if (!u.read32(lock_reg, &lock)) [[unlikely]] return MemStatus::NoWake;
  if (lock == kAllOnes) [[unlikely]] return MemStatus::Dead;
  if (*count == kMaxSfcLocks) [[unlikely]] return MemStatus::NoSpace;
  if (!u.write32(lock_reg, lock | 1u)) [[unlikely]] return MemStatus::NoWake;
  locks[(*count)++] = {lock_reg, reset_bit};
  const bool acked = driver::IRegisterSpace::poll(u.time(), kSfcAckTimeoutUs, kPollUs, [&] {
    uint32_t value = 0;
    return u.read32(ack_reg, &value) && value != kAllOnes && (value & ack_bit) != 0;
  });
  uint32_t usage = 0;
  if (!u.read32(usage_reg, &usage)) [[unlikely]] return MemStatus::NoWake;
  const bool in_use = (usage & usage_bit) != 0;
  if (!other_engine && !in_use) return MemStatus::Ok;   // released meanwhile: leave the SFC alone
  if (other_engine && in_use) return MemStatus::Ok;     // the paired engine uses it itself: leave it alone
  if (!acked) [[unlikely]] return MemStatus::Timeout;
  *bits |= reset_bit;
  report_.sfc_locked |= reset_bit;
  return MemStatus::Ok;
}

MemStatus IntelMemReset::lock_sfcs(const EngineSet& engines, SfcLock* locks, uint32_t* count, uint32_t* bits) {
  IntelMemUncore& u = uncore_;
  const IntelMemDevice& d = u.device();
  *count = 0;
  *bits = 0;
  if (d.graphics_version < 1100) return MemStatus::Ok;
  uint32_t fuse = 0;
  if (d.graphics_version >= 1255 && !u.read32(kPavpFuse1, &fuse)) [[unlikely]] return MemStatus::NoWake;
  MemStatus status = MemStatus::Ok;
  for (uint32_t instance = 0; instance < 8 && status == MemStatus::Ok; ++instance) {
    uint32_t sfc_bit = 0, base = 0;
    if (((engines.video >> instance) & 1u) == 0 || !vcs_has_sfc(instance, fuse, &sfc_bit) || !engine_base(d, EngineClass::Video, instance, &base)) {
      continue;
    }
    uint32_t usage = 0;
    if (!u.read32(base + reg::kGen11VcsSfcLockStatusEngine, &usage)) [[unlikely]] return MemStatus::NoWake;
    if (usage & 1u) {
      status = lock_one(base + reg::kGen11VcsSfcLockStatusEngine, 1u, base + reg::kGen11VcsSfcForcedLockEngine, base + reg::kGen11VcsSfcLockStatusEngine,
                        1u << 1, false, sfc_bit, locks, count, bits);
      continue;
    }
    // Wa_14010733141 (gen 12 decode engines): the SFC may be held through the HCP half, via the paired video enhance engine.
    if (d.graphics_version < 1200 || d.graphics_version >= 1300) continue;
    uint32_t hcp = 0;
    if (!u.read32(base + reg::kGen12HcpSfcLockStatusEngine, &hcp)) [[unlikely]] return MemStatus::NoWake;
    uint32_t vecs = 0;
    if ((hcp & 1u) == 0 || !engine_base(d, EngineClass::VideoEnhance, instance / 2, &vecs)) continue;
    status = lock_one(vecs + reg::kGen11VecsSfcUsageEngine, 1u, vecs + reg::kGen11VecsSfcForcedLockEngine, vecs + reg::kGen11VecsSfcLockAckEngine, 1u,
                      true, sfc_bit, locks, count, bits);
  }
  for (uint32_t instance = 0; instance < 4 && status == MemStatus::Ok; ++instance) {
    uint32_t sfc_bit = 0, base = 0;
    if (((engines.video_enhance >> instance) & 1u) == 0 || !vecs_has_sfc(instance, fuse, &sfc_bit) ||
        !engine_base(d, EngineClass::VideoEnhance, instance, &base)) {
      continue;
    }
    uint32_t usage = 0;
    if (!u.read32(base + reg::kGen11VecsSfcUsageEngine, &usage)) [[unlikely]] return MemStatus::NoWake;
    if ((usage & 1u) == 0) continue;
    status = lock_one(base + reg::kGen11VecsSfcUsageEngine, 1u, base + reg::kGen11VecsSfcForcedLockEngine, base + reg::kGen11VecsSfcLockAckEngine, 1u,
                      false, sfc_bit, locks, count, bits);
  }
  return status;
}

void IntelMemReset::unlock_sfcs(const SfcLock* locks, uint32_t count) {
  for (uint32_t i = 0; i < count; ++i) {
    uint32_t value = 0;
    if (uncore_.read32(locks[i].lock_reg, &value) && value != kAllOnes) (void)uncore_.write32(locks[i].lock_reg, value & ~1u);
  }
}

MemStatus IntelMemReset::engine_reset_locked(const EngineSet& engines, bool require_ready) {
  SfcLock locks[kMaxSfcLocks];
  uint32_t lock_count = 0, sfc_bits = 0;
  MemStatus status = lock_sfcs(engines, locks, &lock_count, &sfc_bits);
  if (status != MemStatus::Ok) [[unlikely]] {
    unlock_sfcs(locks, lock_count);
    return status;
  }
  Prepared prepared;
  status = prepare(engines, &prepared);
  report_.not_ready = prepared.not_ready;
  if (status == MemStatus::Ok && prepared.not_ready != 0 && require_ready) [[unlikely]] status = MemStatus::Timeout;
  if (status == MemStatus::Ok) status = gdrst(domain_bits(engines, false) | sfc_bits);
  release(engines, prepared.requested);
  unlock_sfcs(locks, lock_count);
  return status;
}

MemStatus IntelMemReset::gsc_prepare() {
  IntelMemUncore& u = uncore_;
  uint32_t gs1 = 0, csr = 0;
  if (!u.read32(kHeciGs1, &gs1) || !u.read32(kHeciCsr, &csr)) [[unlikely]] return MemStatus::NoWake;
  if (gs1 == kAllOnes || csr == kAllOnes) [[unlikely]] return MemStatus::Dead;
  if (!u.write32(kHeciGs1, gs1 | kHeciGs1Reset)) [[unlikely]] return MemStatus::NoWake;
  if (!u.write32(kHeciCsr, (csr | kHeciCsrIg) & ~kHeciCsrReset)) [[unlikely]] return MemStatus::NoWake;
  u.time().delay_us(kGscSettleUs);
  return MemStatus::Ok;
}

void IntelMemReset::gsc_finish() {
  uint32_t gs1 = 0;
  if (uncore_.read32(kHeciGs1, &gs1) && gs1 != kAllOnes) (void)uncore_.write32(kHeciGs1, gs1 & ~kHeciGs1Reset);
}

MemStatus IntelMemReset::reset_gen6_full(bool gsc_idle) {
  IntelMemUncore& u = uncore_;
  const IntelMemDevice& d = u.device();
  if (d.graphics_version < 800) return gdrst(1u);
  MemStatus status = stop_engines(config_.engines);
  if (status != MemStatus::Ok) [[unlikely]] return status;
  // Wa_22011100796 (DG2): every engine domain on its own first, errors ignored.
  if (d.platform == Platform::Dg2) {
    for_each_engine(config_.engines, [&](EngineClass c, uint32_t instance) { (void)engine_reset_locked(single(c, instance), false); });
  }
  const bool media_gsc = has_media_gt(d) && u.media_gt() && config_.engines.gsc;
  const bool skip_gsc = media_gsc && gsc_idle;
  bool handshake = false;
  if (media_gsc && !gsc_idle) {
    if ((status = gsc_prepare()) != MemStatus::Ok) [[unlikely]] return status;
    handshake = true;
  }
  const uint32_t bits = skip_gsc ? domain_bits(config_.engines, true) : 1u;
  status = MemStatus::Timeout;
  for (uint32_t attempt = 0; attempt < kFullResetAttempts; ++attempt) {
    Prepared prepared;
    const MemStatus p = prepare(config_.engines, &prepared);
    report_.not_ready = prepared.not_ready;
    if (p != MemStatus::Ok) [[unlikely]] {
      release(config_.engines, prepared.requested);
      status = p;
      break;
    }
    if (attempt == 0 && prepared.not_ready != 0) {   // (the first attempt is skipped; the later ones reset regardless)
      release(config_.engines, prepared.requested);
      continue;
    }
    status = gdrst(bits);
    release(config_.engines, prepared.requested);
    if (status == MemStatus::Ok || status == MemStatus::Dead || status == MemStatus::NoWake) break;
  }
  if (handshake) gsc_finish();
  return status;
}

MemStatus IntelMemReset::reset_full(bool gsc_idle) {
  kernel::ScopedMutex lock(mutex_);
  report_ = ResetReport{};
  const IntelMemDevice& d = uncore_.device();
  const uint32_t v = d.graphics_version;
  if (v < 300) [[unlikely]] return MemStatus::Unsupported;   // gen 2: no documented reset (section 19)
  if (d.platform == Platform::G4x) return reset_g4x();
  if (v < 500) return reset_config_byte();
  if (v < 600) return reset_ironlake();
  IntelMemWellHold hold(uncore_.forcewake());
  if (hold.status() != MemStatus::Ok) [[unlikely]] return hold.status();
  return reset_gen6_full(gsc_idle);
}

MemStatus IntelMemReset::reset_engines(const EngineSet& engines) {
  kernel::ScopedMutex lock(mutex_);
  report_ = ResetReport{};
  if (uncore_.device().graphics_version < 800) [[unlikely]] return MemStatus::Unsupported;
  if (!subset(engines, config_.engines) || domain_bits(engines, false) == 0) [[unlikely]] return MemStatus::BadArgument;
  IntelMemWellHold hold(uncore_.forcewake());
  if (hold.status() != MemStatus::Ok) [[unlikely]] return hold.status();
  const MemStatus status = stop_engines(engines);
  if (status != MemStatus::Ok) [[unlikely]] return status;
  return engine_reset_locked(engines, true);
}

// ---------------------------------------------------------------- hang detection

IntelMemHangCheck::IntelMemHangCheck(IntelMemUncore& uncore, EngineClass engine_class, uint32_t instance) : uncore_(uncore) {
  valid_ = engine_base(uncore.device(), engine_class, instance, &base_);
}

HangRecovery IntelMemHangCheck::recovery() const {
  return uncore_.device().graphics_version >= 800 ? HangRecovery::EngineReset : HangRecovery::DeviceReset;
}

MemStatus IntelMemHangCheck::sample(uint64_t* acthd, uint32_t* instdone) {
  const uint32_t v = uncore_.device().graphics_version;
  uint32_t low = 0, high = 0, done = 0;
  const uint32_t acthd_reg = v >= 400 ? base_ + reg::kRingActhdEngine : base_ + 0xc8;   // gen 2, 3: ACTHD(base) of the companion
  if (!uncore_.read32(acthd_reg, &low) || !uncore_.read32(base_ + reg::kRingInstdoneEngine, &done)) [[unlikely]] return MemStatus::NoWake;
  if (v >= 800 && !uncore_.read32(base_ + reg::kRingActhdUdwEngine, &high)) [[unlikely]] return MemStatus::NoWake;
  if (low == 0xFFFFFFFFu && done == 0xFFFFFFFFu) [[unlikely]] return MemStatus::Dead;
  *acthd = uint64_t{low} | (uint64_t{high} << 32);
  *instdone = done;
  return MemStatus::Ok;
}

MemStatus IntelMemHangCheck::check(uint32_t completed, bool pending, uint64_t deadline_us, HangVerdict* verdict) {
  if (!valid_) [[unlikely]] return MemStatus::BadArgument;
  const bool advanced = completed_seen_ && completed != completed_;
  completed_ = completed;
  completed_seen_ = true;
  if (!pending) {
    sampled_ = false;
    *verdict = HangVerdict::Idle;
    return MemStatus::Ok;
  }
  uint64_t acthd = 0;
  uint32_t instdone = 0;
  const MemStatus s = sample(&acthd, &instdone);
  if (s != MemStatus::Ok) [[unlikely]] return s;
  const uint64_t now = uncore_.time().now_us();
  const bool overdue = now >= deadline_us;
  const bool same = sampled_ && acthd == acthd_ && instdone == instdone_;
  const bool had_sample = sampled_;
  acthd_ = acthd;
  instdone_ = instdone;
  sampled_ = true;
  if (!overdue || advanced) *verdict = HangVerdict::Progressing;
  else if (!had_sample) *verdict = HangVerdict::Suspect;
  else *verdict = same ? HangVerdict::Hung : HangVerdict::Progressing;
  return MemStatus::Ok;
}

bool IntelMemHangCheck::heartbeat_due(uint32_t completed, bool pending, uint64_t interval_us) {
  const uint64_t now = uncore_.time().now_us();
  const bool progressed = !hb_seen_ || completed != hb_completed_;
  hb_completed_ = completed;
  hb_seen_ = true;
  if (!pending || progressed) {
    last_progress_us_ = now;
    return false;
  }
  if (now - last_progress_us_ < interval_us) return false;
  last_progress_us_ = now;   // (one heartbeat per interval)
  return true;
}

}  // namespace hardware::intel_mem
