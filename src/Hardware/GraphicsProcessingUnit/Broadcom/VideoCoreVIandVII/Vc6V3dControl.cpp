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

#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreVIandVII/Vc6V3dControl.hpp"

namespace hardware::vc6_v3d {

void write_invariant_state(driver::IRegisterSpace& core, uint32_t version) {
  if (version < 41) core.write32(reg::kCoreMisccfg, reg::kCoreMisccfg_Ovrtmuout.mask());
  core.write32(reg::kCoreL2tflsta, 0);
  core.write32(reg::kCoreL2tflend, 0xFFFFFFFFu);
}

uint32_t core_interrupt_sources(uint32_t version) {
  return core_bit(reg::kCoreIntOutomem, version) | core_bit(reg::kCoreIntFldone, version) | core_bit(reg::kCoreIntFrdone, version) |
         core_bit(reg::kCoreIntCsddone, version) | core_bit(reg::kCoreIntGmpv, version);
}

uint32_t hub_interrupt_sources(uint32_t version) {
  const uint32_t gmpv = version >= 71 ? reg::kHubIntGmpv : 0;
  return reg::kHubIntMmuWrv | reg::kHubIntMmuPti | reg::kHubIntMmuCap | reg::kHubIntTfuc | gmpv;
}

void enable_interrupts(driver::IRegisterSpace& hub, driver::IRegisterSpace& core, uint32_t version) {
  const uint32_t core_sources = core_interrupt_sources(version);
  core.write32(reg::kCoreIntClr, 0xFFFFFFFFu);
  core.write32(reg::kCoreIntMskSet, ~core_sources);
  core.write32(reg::kCoreIntMskClr, core_sources);
  const uint32_t hub_sources = hub_interrupt_sources(version);
  hub.write32(reg::kHubIntClr, 0xFFFFFFFFu);
  hub.write32(reg::kHubIntMskSet, ~hub_sources);
  hub.write32(reg::kHubIntMskClr, hub_sources);
}

void mask_interrupts(driver::IRegisterSpace& hub, driver::IRegisterSpace& core) {
  core.write32(reg::kCoreIntMskSet, 0xFFFFFFFFu);
  core.write32(reg::kCoreIntClr, 0xFFFFFFFFu);
  hub.write32(reg::kHubIntMskSet, 0xFFFFFFFFu);
  hub.write32(reg::kHubIntClr, 0xFFFFFFFFu);
}

// --- caches

const char* cache_status_name(CacheStatus status) {
  switch (status) {
    case CacheStatus::Ok: return "ok";
    case CacheStatus::FlushBusyTimeout: return "an L2T flush did not finish";
    case CacheStatus::WriteCombinerTimeout: return "the TMU write combiner flush did not finish";
    case CacheStatus::CleanTimeout: return "the L2T clean did not finish";
    case CacheStatus::GcaTimeout: return "the GCA did not shut down";
  }
  return "?";
}

namespace {
constexpr uint32_t kL2tFlush = reg::kCoreL2tcactl_L2tfls.mask();
constexpr uint32_t kL2tModeFlush = reg::kCoreL2tcactl_L2tflm.place(0);
constexpr uint32_t kL2tModeClean = reg::kCoreL2tcactl_L2tflm.place(2);
constexpr uint32_t kTmuWriteCombiner = reg::kCoreL2tcactl_Tmuwcf.mask();
constexpr uint32_t kSliceCaches = reg::kCoreSlcactl_Icc.mask() | reg::kCoreSlcactl_Ucc.mask() | reg::kCoreSlcactl_Tdccs.mask() | reg::kCoreSlcactl_Tvccs.mask();
static_assert(kSliceCaches == 0x0F0F0F0F);
}  // namespace

void Vc6V3dCaches::invalidate() {
  kernel::ScopedMutex guard(lock_);
  if (version_ < 41 && gca_) gca_->set_bits32(reg::kGcaCacheCtrl, reg::kGcaCacheCtrl_Flush.mask());
  core_.write32(reg::kCoreL2tcactl, kL2tFlush | kL2tModeFlush);   // no wait: L2T accesses stall until the flush ends
  core_.write32(reg::kCoreSlcactl, kSliceCaches);
}

CacheStatus Vc6V3dCaches::clean() {
  kernel::ScopedMutex guard(lock_);
  if (version_ < 71) {
    if (!core_.poll32(reg::kCoreL2tcactl, kL2tFlush, 0, time_, kSequenceTimeoutUs, kSequencePollUs)) [[unlikely]] return CacheStatus::FlushBusyTimeout;
  }
  core_.write32(reg::kCoreL2tcactl, kTmuWriteCombiner);
  if (!core_.poll32(reg::kCoreL2tcactl, kTmuWriteCombiner, 0, time_, kSequenceTimeoutUs, kSequencePollUs)) [[unlikely]] return CacheStatus::WriteCombinerTimeout;
  core_.write32(reg::kCoreL2tcactl, kL2tFlush | kL2tModeClean);
  if (!core_.poll32(reg::kCoreL2tcactl, kL2tFlush, 0, time_, kSequenceTimeoutUs, kSequencePollUs)) [[unlikely]] return CacheStatus::CleanTimeout;
  return CacheStatus::Ok;
}

// --- SMS

const char* sms_status_name(SmsStatus status) {
  switch (status) {
    case SmsStatus::Ok: return "ok";
    case SmsStatus::PowerOnTimeout: return "SMS power-on timed out";
    case SmsStatus::ResetTimeout: return "SMS reset timed out";
    case SmsStatus::PowerOffTimeout: return "SMS power-off timed out";
  }
  return "?";
}

SmsStatus sms_power_on(driver::IRegisterSpace& sms, driver::ITimeSource& time) {
  sms.write32(reg::kSmsTeeCs, reg::kSmsCs_ClearPowerOff.mask());
  if (!sms.poll32(reg::kSmsTeeCs, reg::kSmsCs_State.mask(), reg::kSmsCs_State.place(reg::kSmsStateIdle), time, kSequenceTimeoutUs, kSequencePollUs)) [[unlikely]] {
    return SmsStatus::PowerOnTimeout;
  }
  return sms_reset(sms, time);
}

SmsStatus sms_reset(driver::IRegisterSpace& sms, driver::ITimeSource& time) {
  sms.write32(reg::kSmsReeCs, reg::kSmsCs_State.place(reg::kSmsStateResetRequest));
  const bool settled = driver::IRegisterSpace::poll(time, kSequenceTimeoutUs, kSequencePollUs, [&] {
    const uint32_t state = reg::kSmsCs_State.take(sms.read32(reg::kSmsReeCs));
    return state != reg::kSmsStateIsolatingForReset && state != reg::kSmsStateResetting;
  });
  if (!settled) [[unlikely]] return SmsStatus::ResetTimeout;
  return SmsStatus::Ok;
}

SmsStatus sms_power_off(driver::IRegisterSpace& sms, driver::ITimeSource& time) {
  sms.write32(reg::kSmsTeeCs, reg::kSmsCs_PowerOff.mask());
  if (!sms.poll32(reg::kSmsTeeCs, reg::kSmsCs_State.mask(), reg::kSmsCs_State.place(reg::kSmsStatePoweredOff), time, kSequenceTimeoutUs, kSequencePollUs)) [[unlikely]] {
    return SmsStatus::PowerOffTimeout;
  }
  return SmsStatus::Ok;
}

// --- bridge

BridgeStatus bridge_reset(driver::IRegisterSpace& bridge, driver::IRegisterSpace& hub) {
  const uint32_t major = reg::kBridgeRevision_Major.take(bridge.read32(reg::kBridgeRevision));
  if (major == 2) {
    bridge.write32(reg::kBridgeSwInit0, reg::kBridgeSwInit0_V3dClk108SwInit.mask());
    bridge.write32(reg::kBridgeSwInit0, 0);
    hub.write32(reg::kHubAxicfg, reg::kHubAxicfg_MaxLen.place(0xF));   // GFXH-1383: the reset may have written to offset 0
    return BridgeStatus::Ok;
  }
  if (major == 7) {
    bridge.write32(reg::kBridgeSwInit1, reg::kBridgeSwInit1_V3dClk108SwInit.mask());
    bridge.write32(reg::kBridgeSwInit1, 0);
    return BridgeStatus::Ok;
  }
  return BridgeStatus::UnknownRevision;
}

// --- GMP and GCA

namespace {
driver::IRegisterSpace& gmp_window(driver::IRegisterSpace& hub, driver::IRegisterSpace& core, uint32_t version) { return version >= 71 ? hub : core; }
}  // namespace

bool gmp_stop(driver::IRegisterSpace& hub, driver::IRegisterSpace& core, driver::ITimeSource& time, uint32_t version) {
  driver::IRegisterSpace& gmp = gmp_window(hub, core, version);
  gmp.write32(reg::kGmpCfg.at(version), reg::kGmpCfg_StopReq.mask());
  constexpr uint32_t kBusy = reg::kGmpStatus_RdCount.mask() | reg::kGmpStatus_WrCount.mask() | reg::kGmpStatus_CfgBusy.mask();
  return gmp.poll32(reg::kGmpStatus.at(version), kBusy, 0, time, kSequenceTimeoutUs, kSequencePollUs);
}

void gmp_release(driver::IRegisterSpace& hub, driver::IRegisterSpace& core, uint32_t version) {
  driver::IRegisterSpace& gmp = gmp_window(hub, core, version);
  gmp.clear_bits32(reg::kGmpCfg.at(version), reg::kGmpCfg_StopReq.mask());
}

bool gca_safe_shutdown(driver::IRegisterSpace& gca, driver::ITimeSource& time) {
  gca.write32(reg::kGcaSafeShutdown, reg::kGcaSafeShutdown_En.mask());
  return gca.poll32(reg::kGcaSafeShutdownAck, 3, 3, time, kSequenceTimeoutUs, kSequencePollUs);
}

}  // namespace hardware::vc6_v3d
