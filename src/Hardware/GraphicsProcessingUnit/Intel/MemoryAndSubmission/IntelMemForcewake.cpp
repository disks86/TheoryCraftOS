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

#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemForcewake.hpp"

namespace hardware::intel_mem {

namespace {

constexpr uint32_t kAllOnes = 0xFFFFFFFFu;

bool needs_thread_status_wait(ForcewakeScheme scheme) {
  // 6.2 step 5: Sandy Bridge, Ivy Bridge, Haswell, Broadwell only (Valleyview and Cherryview have their own wells and no such wait).
  return scheme == ForcewakeScheme::SandyBridge || scheme == ForcewakeScheme::IvyBridge || scheme == ForcewakeScheme::Haswell;
}

bool has_fallback(ForcewakeScheme scheme) {
  return scheme == ForcewakeScheme::Gen9 || scheme == ForcewakeScheme::Gen11 || scheme == ForcewakeScheme::MeteorLake;
}

}  // namespace

const char* forcewake_status_name(ForcewakeStatus status) {
  switch (status) {
    case ForcewakeStatus::Ok: return "ok";
    case ForcewakeStatus::Timeout: return "forcewake acknowledge timed out";
    case ForcewakeStatus::Dead: return "registers read all-ones";
    case ForcewakeStatus::NoDomain: return "no such power well";
  }
  return "unknown";
}

IntelMemForcewake::IntelMemForcewake(driver::IRegisterSpace& bar0, driver::ITimeSource& time, const Config& config)
    : bar0_(bar0), time_(time), device_(config.device), scheme_(forcewake_scheme(config.device)), media_gt_(config.media_gt) {
  using namespace fwtable;
  switch (scheme_) {
    case ForcewakeScheme::None: case ForcewakeScheme::IronlakeDummy: present_ = 0; break;
    case ForcewakeScheme::SandyBridge: case ForcewakeScheme::IvyBridge: case ForcewakeScheme::Haswell: present_ = kRender; break;
    case ForcewakeScheme::Valleyview: present_ = kRender | kMedia; break;
    case ForcewakeScheme::Gen9: present_ = kGt | kRender | kMedia; break;
    case ForcewakeScheme::Gen11:
    case ForcewakeScheme::MeteorLake: {
      DomainMask media = 0;
      for (uint32_t n = 0; n < 8; ++n) media |= (config.engines.video >> n) & 1u ? vdbox(n) : DomainMask{0};
      for (uint32_t n = 0; n < 4; ++n) media |= (config.engines.video_enhance >> n) & 1u ? vebox(n) : DomainMask{0};
      if (scheme_ == ForcewakeScheme::Gen11) present_ = static_cast<DomainMask>(kGt | kRender | media);
      else present_ = media_gt_ ? static_cast<DomainMask>(kGt | media | kGsc) : static_cast<DomainMask>(kGt | kRender);
      break;
    }
  }
}

bool IntelMemForcewake::registers_of(Domain domain, ForcewakeRegisters* out) const {
  if ((present_ & domain_bit(domain)) == 0) [[unlikely]] return false;
  const uint32_t d = static_cast<uint32_t>(domain);
  ForcewakeRegisters r;
  switch (scheme_) {
    case ForcewakeScheme::SandyBridge: r = {kSnbRequest, kSnbAck}; break;
    case ForcewakeScheme::IvyBridge: r = ivb_fell_back_ ? ForcewakeRegisters{kSnbRequest, kSnbAck} : ForcewakeRegisters{kMtRequest, kIvbMtAck}; break;
    case ForcewakeScheme::Haswell: r = {kMtRequest, 0x130044}; break;
    case ForcewakeScheme::Valleyview: r = domain == Domain::Render ? ForcewakeRegisters{0x1300b0, 0x1300b4} : ForcewakeRegisters{0x1300b8, 0x1300bc}; break;
    case ForcewakeScheme::Gen9:
      if (domain == Domain::Gt) r = {0xa188, 0x130044};
      else if (domain == Domain::Render) r = {0xa278, 0xd84};
      else r = {0xa270, 0xd88};
      break;
    case ForcewakeScheme::Gen11:
    case ForcewakeScheme::MeteorLake:
      if (domain == Domain::Gt) r = {0xa188, scheme_ == ForcewakeScheme::MeteorLake ? 0xdfcu : 0x130044u};
      else if (domain == Domain::Render) r = {0xa278, 0xd84};
      else if (domain == Domain::Gsc) r = {0xa618, 0xdf8};
      else if (d >= static_cast<uint32_t>(Domain::Vebox0)) {
        const uint32_t n = d - static_cast<uint32_t>(Domain::Vebox0);
        r = {0xa560 + 4 * n, 0xd70 + 4 * n};
      } else {
        const uint32_t n = d - static_cast<uint32_t>(Domain::Vdbox0);
        r = {0xa540 + 4 * n, 0xd50 + 4 * n};
      }
      break;
    default: return false;
  }
  r.request += gt_offset();
  r.ack += gt_offset();
  *out = r;
  return true;
}

IntelMemForcewake::WaitResult IntelMemForcewake::wait_ack(uint32_t ack, uint32_t bit, bool set, uint64_t timeout_us) {
  bool dead = false;
  const bool ok = driver::IRegisterSpace::poll(time_, timeout_us, kAckPollUs, [&] {
    const uint32_t value = bar0_.read32(ack);
    if (value == kAllOnes) {
      dead = true;
      return true;   // (ends the wait: nothing will change)
    }
    return ((value & bit) != 0) == set;
  });
  if (dead) [[unlikely]] return WaitResult::Dead;
  return ok ? WaitResult::Ok : WaitResult::Timeout;
}

// The fallback procedure of 6.2 step 4: pulse the fallback bit until the kernel acknowledge bit has reached the wanted value.
bool IntelMemForcewake::fallback_locked(const ForcewakeRegisters& r, bool want_set) {
  for (uint32_t pass = 1; pass <= kFallbackPasses; ++pass) {
    if (wait_ack(r.ack, kFallbackAck, false, kAckTimeoutUs) == WaitResult::Dead) [[unlikely]] return false;
    bar0_.write32(r.request, kFallbackSet);
    time_.delay_us(10u * pass);
    if (wait_ack(r.ack, kFallbackAck, true, kAckTimeoutUs) == WaitResult::Dead) [[unlikely]] return false;
    const uint32_t ack = bar0_.read32(r.ack);
    const bool reached = ack != kAllOnes && ((ack & kKernelAck) != 0) == want_set;
    bar0_.write32(r.request, kFallbackClear);
    if (reached) return true;
  }
  return false;
}

ForcewakeStatus IntelMemForcewake::wake_locked(Domain domain) {
  ForcewakeRegisters r;
  if (!registers_of(domain, &r)) [[unlikely]] return ForcewakeStatus::NoDomain;
  const bool fallback = has_fallback(scheme_);
  // 1. A previous release may still be in flight: wait for the kernel acknowledge bit to clear. A timeout here is not fatal (the request
  //    below is what matters); from gen 9 the fallback is run for it.
  WaitResult result = wait_ack(r.ack, kKernelAck, false, kAckTimeoutUs);
  if (result == WaitResult::Dead) [[unlikely]] return ForcewakeStatus::Dead;
  if (result == WaitResult::Timeout && fallback) [[unlikely]] {
    ++fallback_wakes_;
    (void)fallback_locked(r, false);   // (then one more wait, as for step 3)
    if (wait_ack(r.ack, kKernelAck, false, kAckTimeoutUs) == WaitResult::Dead) [[unlikely]] return ForcewakeStatus::Dead;
  }
  // 2, 3. Request and wait for the acknowledge.
  bar0_.write32(r.request, kRequestSet);
  result = wait_ack(r.ack, kKernelAck, true, kAckTimeoutUs);
  if (result == WaitResult::Timeout && fallback) [[unlikely]] {
    // 4. The gen 9 fallback, then one more wait.
    ++fallback_wakes_;
    (void)fallback_locked(r, true);   // (whatever it reports, 6.2 ends with one more wait for the kernel bit)
    result = wait_ack(r.ack, kKernelAck, true, kAckTimeoutUs);
  }
  if (result != WaitResult::Ok) [[unlikely]] {
    ++failed_wakes_;
    bar0_.write32(r.request, kRequestClear);   // withdraw the request: nothing stays asked for
    return result == WaitResult::Dead ? ForcewakeStatus::Dead : ForcewakeStatus::Timeout;
  }
  // 5. Sandy Bridge to Broadwell: the acknowledge can come before the GT thread is ready.
  if (needs_thread_status_wait(scheme_)) {
    uint32_t last = 0;
    if (!bar0_.poll32(kGtThreadStatus, 0x7, 0, time_, kThreadStatusTimeoutUs, kAckPollUs, &last)) [[unlikely]] {
      ++failed_wakes_;
      bar0_.write32(r.request, kRequestClear);
      return last == kAllOnes ? ForcewakeStatus::Dead : ForcewakeStatus::Timeout;
    }
  }
  awake_ |= domain_bit(domain);
  return ForcewakeStatus::Ok;
}

void IntelMemForcewake::sleep_locked(Domain domain) {
  ForcewakeRegisters r;
  if (registers_of(domain, &r)) bar0_.write32(r.request, kRequestClear);   // (the i915 form: the next wake's step 1 waits for the clear)
  awake_ = static_cast<DomainMask>(awake_ & ~domain_bit(domain));
  hold_until_[static_cast<uint32_t>(domain)] = 0;
}

void IntelMemForcewake::release_idle_locked(uint64_t now) {
  for (uint32_t d = 0; d < kDomainCount; ++d) {
    const DomainMask bit = static_cast<DomainMask>(1u << d);
    if ((awake_ & bit) != 0 && users_[d] == 0 && now >= hold_until_[d]) sleep_locked(static_cast<Domain>(d));
  }
}

ForcewakeStatus IntelMemForcewake::reset() {
  kernel::ScopedMutex lock(mutex_);
  for (uint32_t d = 0; d < kDomainCount; ++d) {
    users_[d] = 0;
    hold_until_[d] = 0;
  }
  awake_ = 0;
  if (present_ == 0) return ForcewakeStatus::Ok;
  ivb_fell_back_ = false;   // (Ivy Bridge: the probe below decides again; the clear goes to FORCEWAKE_MT)
  if (scheme_ == ForcewakeScheme::SandyBridge) {
    bar0_.write32(kSnbRequest, 0);   // the plain write of 6.2
  } else {
    const uint32_t clear = device_.graphics_version >= 1200 ? kResetGen12 : kResetGen6;
    for (uint32_t d = 0; d < kDomainCount; ++d) {
      ForcewakeRegisters r;
      if (registers_of(static_cast<Domain>(d), &r)) bar0_.write32(r.request, clear);
    }
  }
  if (scheme_ == ForcewakeScheme::IvyBridge) {
    // The ECOBUS probe: is the multi-threaded scheme enabled by the firmware?
    bar0_.write32(kSnbRequest, 0);
    (void)bar0_.read32(kEcobus);   // posting read
    const ForcewakeStatus woke = wake_locked(Domain::Render);
    const uint32_t ecobus = bar0_.read32(kEcobus);
    if (woke == ForcewakeStatus::Ok) sleep_locked(Domain::Render);
    if (woke == ForcewakeStatus::Dead || ecobus == kAllOnes) [[unlikely]] return ForcewakeStatus::Dead;
    if (woke != ForcewakeStatus::Ok || (ecobus & kEcobusMtEnable) == 0) ivb_fell_back_ = true;
    return ForcewakeStatus::Ok;
  }
  // A device that does not answer reads all-ones everywhere.
  for (uint32_t d = 0; d < kDomainCount; ++d) {
    ForcewakeRegisters r;
    if (registers_of(static_cast<Domain>(d), &r)) {
      if (bar0_.read32(r.ack) == kAllOnes) [[unlikely]] return ForcewakeStatus::Dead;
      break;
    }
  }
  return ForcewakeStatus::Ok;
}

ForcewakeStatus IntelMemForcewake::get(DomainMask mask) {
  kernel::ScopedMutex lock(mutex_);
  release_idle_locked(time_.now_us());
  if (mask != 0 && present_ != 0 && (mask & present_) == 0) [[unlikely]] return ForcewakeStatus::NoDomain;
  const DomainMask wanted = static_cast<DomainMask>(mask & present_);
  DomainMask taken = 0;
  for (uint32_t d = 0; d < kDomainCount; ++d) {
    const DomainMask bit = static_cast<DomainMask>(1u << d);
    if ((wanted & bit) == 0) continue;
    if ((awake_ & bit) == 0) {
      const ForcewakeStatus status = wake_locked(static_cast<Domain>(d));
      if (status != ForcewakeStatus::Ok) [[unlikely]] {
        // Undo this call's references: the wells woken by it get the usual hold and are let go later.
        const uint64_t now = time_.now_us();
        for (uint32_t e = 0; e < kDomainCount; ++e) {
          if ((taken >> e) & 1u) {
            if (--users_[e] == 0) hold_until_[e] = now + kHoldUs;
          }
        }
        return status;
      }
    }
    ++users_[d];
    taken |= bit;
  }
  return ForcewakeStatus::Ok;
}

void IntelMemForcewake::put(DomainMask mask) {
  kernel::ScopedMutex lock(mutex_);
  const uint64_t now = time_.now_us();
  const DomainMask held = static_cast<DomainMask>(mask & present_);
  for (uint32_t d = 0; d < kDomainCount; ++d) {
    if (((held >> d) & 1u) == 0 || users_[d] == 0) continue;
    if (--users_[d] == 0) hold_until_[d] = now + kHoldUs;
  }
  release_idle_locked(now);
}

void IntelMemForcewake::put_now(DomainMask mask) {
  kernel::ScopedMutex lock(mutex_);
  const DomainMask held = static_cast<DomainMask>(mask & present_);
  for (uint32_t d = 0; d < kDomainCount; ++d) {
    if (((held >> d) & 1u) == 0 || users_[d] == 0) continue;
    if (--users_[d] == 0 && ((awake_ >> d) & 1u)) sleep_locked(static_cast<Domain>(d));
  }
}

void IntelMemForcewake::release_idle() {
  kernel::ScopedMutex lock(mutex_);
  release_idle_locked(time_.now_us());
}

DomainMask IntelMemForcewake::awake() const {
  kernel::ScopedMutex lock(mutex_);
  return awake_;
}

uint32_t IntelMemForcewake::users(Domain domain) const {
  kernel::ScopedMutex lock(mutex_);
  const uint32_t d = static_cast<uint32_t>(domain);
  return d < kDomainCount ? users_[d] : 0;
}

}  // namespace hardware::intel_mem
