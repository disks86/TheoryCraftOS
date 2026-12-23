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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen11IceLake/IntelIclReset.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUncore.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemWellHold.hpp"

namespace hardware::intel_icl {

using intel_mem::MemStatus;

namespace {
constexpr uint32_t kAllOnes = 0xFFFFFFFFu;
}  // namespace

uint32_t IntelIclReset::domain_bit(IclEngine engine) {
  const IclEngineInfo& info = engine_info(engine);
  switch (info.engine_class) {
    case intel_mem::EngineClass::Render: return kGdrstRender;
    case intel_mem::EngineClass::Copy: return kGdrstBlitter;
    case intel_mem::EngineClass::Video: return gdrst_vdbox(info.instance);
    case intel_mem::EngineClass::VideoEnhance: return gdrst_vebox(info.instance);
    default: return 0;
  }
}

bool IntelIclReset::sfc_bit(IclEngine engine, uint32_t* bit) const {
  if (!topology_.has(engine)) return false;
  const IclEngineInfo& info = engine_info(engine);
  if (info.engine_class == intel_mem::EngineClass::Video) {
    if (((topology_.vdbox_sfc_mask >> info.instance) & 1u) == 0) return false;
    *bit = gdrst_sfc(info.instance / 2u);
    return true;
  }
  if (info.engine_class == intel_mem::EngineClass::VideoEnhance) {
    *bit = gdrst_sfc(info.instance);
    return true;
  }
  return false;
}

bool IntelIclReset::wait(uint32_t offset, uint32_t mask, uint32_t expected, uint64_t timeout_us, uint32_t* last) {
  *last = 0;
  return driver::IRegisterSpace::poll(uncore_.time(), timeout_us, kBusyPollUs, [&] {
    if (!uncore_.read32(offset, last)) return false;
    return *last != kAllOnes && (*last & mask) == expected;
  });
}

MemStatus IntelIclReset::stop(IclEngine engine) {
  const uint32_t mode = engine_info(engine).base + ring::kMiMode;
  if (!uncore_.write32(mode, kMiModeStopRing)) [[unlikely]] return MemStatus::NoWake;
  uint32_t last = 0;
  if (!wait(mode, kMiModeIdle, kMiModeIdle, kStopTimeoutUs, &last)) {
    if (last == kAllOnes) [[unlikely]] return MemStatus::Dead;
    ++report_.stop_timeouts;   // 15.5 step 1: proceed even if it does not idle
  }
  return MemStatus::Ok;
}

MemStatus IntelIclReset::ready(IclEngine engine) {
  const uint32_t ctl = engine_info(engine).base + ring::kResetCtl;
  const uint32_t bit = domain_bit(engine);
  uint32_t value = 0;
  if (!uncore_.read32(ctl, &value)) [[unlikely]] return MemStatus::NoWake;
  if (value == kAllOnes) [[unlikely]] return MemStatus::Dead;
  uint32_t last = 0;
  if (value & kResetCtlCatastrophic) {
    report_.catastrophic |= bit;
    if (!uncore_.write32(ctl, kResetCtlCatClear)) [[unlikely]] return MemStatus::NoWake;
    if (!wait(ctl, kResetCtlCatastrophic, 0, kReadyTimeoutUs, &last)) report_.not_ready |= bit;
    return MemStatus::Ok;
  }
  if (value & kResetCtlReady) return MemStatus::Ok;
  if (!uncore_.write32(ctl, kResetCtlRequest)) [[unlikely]] return MemStatus::NoWake;
  if (!wait(ctl, kResetCtlReady, kResetCtlReady, kReadyTimeoutUs, &last)) report_.not_ready |= bit;   // logged; the reset goes on
  return MemStatus::Ok;
}

MemStatus IntelIclReset::lock_sfc(IclEngine engine, uint32_t* locked, uint32_t* bits) {
  *locked = 0;
  *bits = 0;
  uint32_t reset_bit = 0;
  if (!sfc_bit(engine, &reset_bit)) return MemStatus::Ok;
  const IclEngineInfo& info = engine_info(engine);
  const bool vdbox = info.engine_class == intel_mem::EngineClass::Video;
  const uint32_t usage_reg = info.base + (vdbox ? ring::kGen11VcsSfcLockStatus : ring::kGen11VecsSfcUsage);
  const uint32_t lock_reg = info.base + (vdbox ? ring::kGen11VcsSfcForcedLock : ring::kGen11VecsSfcForcedLock);
  const uint32_t ack_reg = info.base + (vdbox ? ring::kGen11VcsSfcLockStatus : ring::kGen11VecsSfcLockAck);
  const uint32_t usage_bit = 1u << 0;
  const uint32_t ack_bit = vdbox ? (1u << 1) : (1u << 0);
  uint32_t usage = 0;
  if (!uncore_.read32(usage_reg, &usage)) [[unlikely]] return MemStatus::NoWake;
  if (usage == kAllOnes) [[unlikely]] return MemStatus::Dead;
  if ((usage & usage_bit) == 0) return MemStatus::Ok;   // the SFC is not in use by this engine
  uint32_t lock = 0;
  if (!uncore_.read32(lock_reg, &lock)) [[unlikely]] return MemStatus::NoWake;
  if (lock == kAllOnes) [[unlikely]] return MemStatus::Dead;
  if (!uncore_.write32(lock_reg, lock | 1u)) [[unlikely]] return MemStatus::NoWake;
  *locked = lock_reg;
  uint32_t last = 0;
  const bool acked = wait(ack_reg, ack_bit, ack_bit, kSfcAckTimeoutUs, &last);
  if (!uncore_.read32(usage_reg, &usage)) [[unlikely]] return MemStatus::NoWake;
  if (usage == kAllOnes) [[unlikely]] return MemStatus::Dead;
  if ((usage & usage_bit) == 0) {
    report_.sfc_released = true;   // released meanwhile: the engine is reset alone
    return MemStatus::Ok;
  }
  if (!acked) [[unlikely]] return MemStatus::Timeout;
  *bits = reset_bit;
  report_.sfc_bits |= reset_bit;
  return MemStatus::Ok;
}

void IntelIclReset::release(IclEngine engine, uint32_t locked) {
  if (locked != 0) {
    uint32_t value = 0;
    if (uncore_.read32(locked, &value) && value != kAllOnes) (void)uncore_.write32(locked, value & ~1u);
  }
  (void)uncore_.write32(engine_info(engine).base + ring::kResetCtl, kResetCtlRelease);
}

MemStatus IntelIclReset::gdrst(uint32_t bits, uint32_t rounds) {
  report_.gdrst_value = bits;
  for (uint32_t round = 0; round < rounds; ++round) {
    if (!uncore_.write32(kGdrst, bits)) [[unlikely]] return MemStatus::NoWake;
    ++report_.gdrst_writes;
    uint32_t last = 0;
    if (!wait(kGdrst, bits, 0, kGdrstTimeoutUs, &last)) [[unlikely]] return last == kAllOnes ? MemStatus::Dead : MemStatus::Timeout;
  }
  return MemStatus::Ok;
}

MemStatus IntelIclReset::reset_engine(IclEngine engine) {
  if (!topology_.has(engine)) [[unlikely]] return MemStatus::Unsupported;
  kernel::ScopedMutex lock(mutex_);
  report_ = IclResetReport{};
  intel_mem::IntelMemWellHold hold(uncore_.forcewake());
  if (MemStatus st = hold.status(); st != MemStatus::Ok) [[unlikely]] return st;
  MemStatus st = stop(engine);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  st = ready(engine);
  if (st != MemStatus::Ok) [[unlikely]] {
    release(engine, 0);
    return st;
  }
  uint32_t locked = 0, sfc = 0;
  st = lock_sfc(engine, &locked, &sfc);
  if (st == MemStatus::Ok) st = gdrst(domain_bit(engine) | sfc, 2);
  if (st == MemStatus::Ok) uncore_.time().delay_us(kSettleUs);
  release(engine, locked);
  return st;
}

MemStatus IntelIclReset::reset_full() {
  kernel::ScopedMutex lock(mutex_);
  report_ = IclResetReport{};
  intel_mem::IntelMemWellHold hold(uncore_.forcewake());
  if (MemStatus st = hold.status(); st != MemStatus::Ok) [[unlikely]] return st;
  uint32_t prepared = 0;   // IclEngine bits that went through steps 1 and 2
  MemStatus st = MemStatus::Ok;
  for (uint32_t i = 0; i < kIclEngineCount && st == MemStatus::Ok; ++i) {
    const IclEngine engine = static_cast<IclEngine>(i);
    if (!topology_.has(engine)) continue;
    st = stop(engine);
    if (st == MemStatus::Ok) {
      prepared |= engine_bit(engine);
      st = ready(engine);
    }
  }
  if (st == MemStatus::Ok) st = gdrst(kGdrstFull, 1);
  if (st != MemStatus::Ok) [[unlikely]] {
    // Nothing was reset: withdraw the requests so that the engines continue (ICL PRM: bit 0 written back to 0).
    for (uint32_t i = 0; i < kIclEngineCount; ++i)
      if (prepared & (1u << i)) {
        release(static_cast<IclEngine>(i), 0);
        (void)uncore_.write32(engine_info(static_cast<IclEngine>(i)).base + ring::kMiMode, kMiModeRestart);
      }
  }
  return st;
}

}  // namespace hardware::intel_icl
