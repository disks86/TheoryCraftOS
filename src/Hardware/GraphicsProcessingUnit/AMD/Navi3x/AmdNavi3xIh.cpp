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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xIh.hpp"

namespace hardware::amd_navi3x {
namespace {

namespace o60 = reg::osssys_6_0_0;
namespace o61 = reg::osssys_6_1_0;
namespace n43 = reg::nbio_4_3_0;
using CoreReg = amd_core::reg::Reg;

constexpr CoreReg core(reg::Reg r) { return CoreReg{r.segment, r.index}; }

// The AmdgpuCore IH layout of one OSSSYS header, every member from the generated tables. `O` is the header's namespace; the retry-CAM
// registers exist on 6.0 only, so they come in as arguments.
template <class RbCntl, class RbBase, class RbBaseHi, class RbRptr, class RbWptr, class WptrAddrLo, class WptrAddrHi, class DoorbellRptr,
          class RbCntl1, class RbBase1, class RbBaseHi1, class RbRptr1, class RbWptr1, class DoorbellRptr1, class Storm, class Flood, class Msi,
          class CfgIndex, class CfgData, class Cntl2, class Chicken>
constexpr amd_core::reg::IhLayout make_layout(const char* name, CoreReg retry_cam, driver::RegisterField retry_cam_offset,
                                              driver::RegisterField retry_cam_enable, CoreReg cam_cntl, driver::RegisterField cam_size,
                                              driver::RegisterField cam_enable) {
  return amd_core::reg::IhLayout{
      name,
      core(RbCntl::kRegister), RbCntl::kRbEnable, RbCntl::kRbSize, RbCntl::kWptrWritebackEnable, RbCntl::kRbFullDrainEnable,
      RbCntl::kRbUsedIntThreshold, RbCntl::kWptrOverflowEnable, RbCntl::kEnableIntr, RbCntl::kMcSnoop, RbCntl::kRptrRearm, RbCntl::kMcRo,
      RbCntl::kMcVmid, RbCntl::kMcSpace, RbCntl::kWptrOverflowClear,
      core(RbBase::kRegister), core(RbBaseHi::kRegister), core(RbRptr::kRegister), core(RbWptr::kRegister), RbWptr::kRbOverflow,
      RbWptr::kOffset, core(WptrAddrLo::kRegister), core(WptrAddrHi::kRegister),
      core(DoorbellRptr::kRegister), DoorbellRptr::kOffset, DoorbellRptr::kEnable,
      core(RbCntl1::kRegister), core(RbBase1::kRegister), core(RbBaseHi1::kRegister), core(RbRptr1::kRegister), core(RbWptr1::kRegister),
      core(DoorbellRptr1::kRegister),
      CoreReg{}, CoreReg{}, CoreReg{}, CoreReg{}, CoreReg{}, CoreReg{},   // no ring 2 registers: the soft ring is driver memory (14.1)
      retry_cam, retry_cam_offset, retry_cam_enable, cam_cntl, cam_size, cam_enable,
      core(Storm::kRegister), Storm::kClient18IsStormClient,
      core(Flood::kRegister), Flood::kFloodCntlEnable,
      core(Msi::kRegister), Msi::kDelay,
      core(CfgIndex::kRegister), CfgIndex::kIndex,
      core(CfgData::kRegister), CfgData::kClientId, CfgData::kSourceId, CfgData::kSourceIdMatchEnable,
      core(Cntl2::kRegister), Cntl2::kSelfIvForceWptrUpdateTimeout, Cntl2::kSelfIvForceWptrUpdateEnable,
      core(Chicken::kRegister), Chicken::kMcSpaceGpaEnable,
  };
}

constexpr amd_core::reg::IhLayout kLayout60 =
    make_layout<o60::IhRbCntl, o60::IhRbBase, o60::IhRbBaseHi, o60::IhRbRptr, o60::IhRbWptr, o60::IhRbWptrAddrLo, o60::IhRbWptrAddrHi,
                o60::IhDoorbellRptr, o60::IhRbCntlRing1, o60::IhRbBaseRing1, o60::IhRbBaseHiRing1, o60::IhRbRptrRing1, o60::IhRbWptrRing1,
                o60::IhDoorbellRptrRing1, o60::IhStormClientListCntl, o60::IhIntFloodCntl, o60::IhMsiStormCtrl, o60::IhRing1ClientCfgIndex,
                o60::IhRing1ClientCfgData, o60::IhCntl2, o60::IhChicken>(
        "navi3x_osssys_6_0", core(o60::IhDoorbellRetryCam::kRegister), o60::IhDoorbellRetryCam::kOffset, o60::IhDoorbellRetryCam::kEnable,
        core(o60::IhRetryIntCamCntl::kRegister), o60::IhRetryIntCamCntl::kCamSize, o60::IhRetryIntCamCntl::kEnable);

constexpr amd_core::reg::IhLayout kLayout61 =
    make_layout<o61::IhRbCntl, o61::IhRbBase, o61::IhRbBaseHi, o61::IhRbRptr, o61::IhRbWptr, o61::IhRbWptrAddrLo, o61::IhRbWptrAddrHi,
                o61::IhDoorbellRptr, o61::IhRbCntlRing1, o61::IhRbBaseRing1, o61::IhRbBaseHiRing1, o61::IhRbRptrRing1, o61::IhRbWptrRing1,
                o61::IhDoorbellRptrRing1, o61::IhStormClientListCntl, o61::IhIntFloodCntl, o61::IhMsiStormCtrl, o61::IhRing1ClientCfgIndex,
                o61::IhRing1ClientCfgData, o61::IhCntl2, o61::IhChicken>(
        "navi3x_osssys_6_1", CoreReg{}, driver::RegisterField{}, driver::RegisterField{}, CoreReg{}, driver::RegisterField{},
        driver::RegisterField{});

// The layout AmdCoreIh is built with when the version has none (every register absent; init() refuses before it is used).
constexpr amd_core::reg::IhLayout kNoLayout{};

constexpr uint64_t kDummyPageLimit = uint64_t{1} << 40;

// The gating registers of 14.3, per header.
struct GatingRegs {
  reg::Reg clk_ctrl, mem_power;
};
GatingRegs gating_regs(IpVersion osssys) {
  if (osssys.minor == 0) return {o60::IhClkCtrl::kRegister, o60::IhMemPowerCtrl::kRegister};
  return {o61::IhClkCtrl::kRegister, o61::IhMemPowerCtrl::kRegister};
}

}  // namespace

const amd_core::reg::IhLayout* ih_layout(IpVersion osssys) {
  if (osssys.major != 6) [[unlikely]] return nullptr;
  if (osssys.minor == 0) return &kLayout60;
  if (osssys.minor == 1) return &kLayout61;
  return nullptr;
}

bool ih_pulses_overflow_clear(IpVersion osssys) { return osssys.major == 6 && osssys.minor == 0; }

IhRingPlan ih_ring_plan(const ChipInfo& chip, IpVersion osssys, bool psp_load, bool msi) {
  IhRingPlan p;
  p.has_ring1 = !chip.apu;
  p.ring0_config.index = 0;
  p.ring0_config.bus_address = !psp_load;
  p.ring0_config.use_doorbell = true;
  p.ring0_config.doorbell_slot = doorbell::slot(doorbell::kIhRing0);
  p.ring1_config.index = 1;
  p.ring1_config.bus_address = !psp_load;
  p.ring1_config.use_doorbell = true;
  p.ring1_config.doorbell_slot = doorbell::slot(doorbell::kIhRing1);
  p.init.ih_doorbell = doorbell::kIhRing0;
  p.init.msi = msi;
  p.init.direct_firmware_load = !psp_load;
  p.init.dgpu = !chip.apu;
  p.init.retry_cam = !chip.apu && osssys.major == 6 && osssys.minor == 0;
  return p;
}

const char* ih_status_name(IhStatus status) {
  switch (status) {
    case IhStatus::kOk: return "ok";
    case IhStatus::kUnsupported: return "unsupported";
    case IhStatus::kBadConfig: return "bad configuration";
    case IhStatus::kNbio: return "NBIO write failed";
    case IhStatus::kController: return "IH controller refused the rings";
    case IhStatus::kBusMaster: return "bus mastering failed";
  }
  return "unknown";
}

AmdNavi3xIh::AmdNavi3xIh(amd_core::AmdCoreMmio& mmio, AmdNavi3xNbio& nbio, const ChipInfo& chip, IpVersion osssys,
                         ArrayView<const uint32_t> bases, IIhBusMaster& bus)
    : mmio_(mmio),
      nbio_(nbio),
      chip_(chip),
      osssys_(osssys),
      bases_(bases),
      bus_(bus),
      layout_(ih_layout(osssys)),
      controller_(mmio, layout_ != nullptr ? *layout_ : kNoLayout, bases),
      controller_valid_(layout_ != nullptr) {}

bool AmdNavi3xIh::word(reg::Reg r, uint32_t* out) const {
  if (r.segment >= bases_.size()) [[unlikely]] return false;
  const uint64_t w = uint64_t{bases_[r.segment]} + r.index;
  if (w > 0xFFFFFFFFu) [[unlikely]] return false;
  *out = static_cast<uint32_t>(w);
  return true;
}

void AmdNavi3xIh::nbio_interrupt_control() {
  // Both registers were resolved by init() before the controller ran.
  const NbioRegisters& r = nbio_.registers();
  (void)nbio_.write(r.interrupt_cntl2, static_cast<uint32_t>(setup_.dummy_page_bus >> 8));
  const uint32_t mask = n43::BifBx0InterruptCntl::kIhDummyRdOverride.mask() | n43::BifBx0InterruptCntl::kIhReqNonsnoopEn.mask();
  (void)nbio_.update(r.interrupt_cntl, mask, 0);
}

void AmdNavi3xIh::nbio_ih_doorbell_range(uint32_t doorbell_slot, uint32_t /*size: the NBIO model decides it (14.3 step 5)*/) {
  ih_slot_ = doorbell_slot;
  range_status_ = nbio_.route_ih(doorbell_slot, true);
}

bool AmdNavi3xIh::enable_bus_mastering() { return bus_.enable_bus_mastering(); }

IhStatus AmdNavi3xIh::init(const IhSetup& setup, amd_core::AmdCoreIhRing& ring0, amd_core::AmdCoreIhRing* ring1) {
  if (!controller_valid_) [[unlikely]] return IhStatus::kUnsupported;
  const NbioRegisters& nr = nbio_.registers();
  uint32_t dummy = 0;
  if (!present(nr.interrupt_cntl) || !present(nr.interrupt_cntl2) || !nbio_.word(nr.interrupt_cntl, &dummy) ||
      !nbio_.word(nr.interrupt_cntl2, &dummy)) [[unlikely]] {
    return IhStatus::kUnsupported;
  }
  if ((setup.dummy_page_bus & 0xFF) != 0 || setup.dummy_page_bus >= kDummyPageLimit) [[unlikely]] return IhStatus::kBadConfig;
  const IhRingPlan plan = ih_ring_plan(chip_, osssys_, setup.psp_load, setup.msi);
  const auto matches = [](const amd_core::AmdCoreIhRing& ring, const amd_core::IhRingConfig& c, uint32_t bytes) {
    return ring.index() == c.index && ring.bus_address() == c.bus_address && ring.uses_doorbell() == c.use_doorbell &&
           ring.doorbell_slot() == c.doorbell_slot && ring.bytes() == bytes;
  };
  if (!matches(ring0, plan.ring0_config, plan.ring0_bytes) || (ring1 != nullptr) != plan.has_ring1 ||
      (ring1 != nullptr && !matches(*ring1, plan.ring1_config, plan.ring1_bytes))) [[unlikely]] {
    return IhStatus::kBadConfig;
  }
  plan_ = plan;
  setup_ = setup;
  ring0_ = &ring0;
  ring1_ = ring1;
  range_status_ = NbioStatus::kOk;
  const amd_core::IhInitError e = controller_.init(plan.init, *this, &ring0, ring1, nullptr);
  if (e == amd_core::IhInitError::kBusMaster) [[unlikely]] {
    controller_.disable();
    (void)nbio_.route_ih(ih_slot_, false);
    return IhStatus::kBusMaster;
  }
  if (e != amd_core::IhInitError::kNone) [[unlikely]] return IhStatus::kController;
  if (range_status_ != NbioStatus::kOk) [[unlikely]] {
    // The rings run but their doorbell writes would not reach the IH: take everything down again.
    disable();
    return IhStatus::kNbio;
  }
  return IhStatus::kOk;
}

void AmdNavi3xIh::disable() {
  if (!controller_valid_) [[unlikely]] return;
  controller_.disable();
  // 14.6: the pointers (and the write-back copies) to 0 once the rings are off.
  const amd_core::reg::IhLayout& l = *layout_;
  const CoreReg pointers[4] = {l.rb_rptr, l.rb_wptr, l.rb_rptr_ring1, l.rb_wptr_ring1};
  for (uint32_t i = 0; i < 4; ++i) {
    uint32_t w = 0;
    if ((i < 2 || ring1_ != nullptr) && controller_.word(pointers[i], &w)) mmio_.write(w, 0);
  }
  if (ring0_ != nullptr) ring0_->reset_pointers();
  if (ring1_ != nullptr) ring1_->reset_pointers();
  if (ring0_ != nullptr) (void)nbio_.route_ih(ih_slot_, false);
}

IhStatus AmdNavi3xIh::resume() {
  if (ring0_ == nullptr) [[unlikely]] return IhStatus::kBadConfig;
  return init(setup_, *ring0_, ring1_);
}

IhStatus AmdNavi3xIh::set_clock_gating(bool gate) {
  if (!controller_valid_) [[unlikely]] return IhStatus::kUnsupported;
  uint32_t w = 0;
  if (!word(gating_regs(osssys_).clk_ctrl, &w)) [[unlikely]] return IhStatus::kBadConfig;
  using C = o60::IhClkCtrl;   // the same fields in 6.0 and 6.1
  static_assert(C::kDbusMuxClkSoftOverride.shift == o61::IhClkCtrl::kDbusMuxClkSoftOverride.shift &&
                C::kRegClkSoftOverride.shift == o61::IhClkCtrl::kRegClkSoftOverride.shift);
  const uint32_t mask = C::kDbusMuxClkSoftOverride.mask() | C::kOsssysShareClkSoftOverride.mask() | C::kLimitSmnClkSoftOverride.mask() |
                        C::kDynClkSoftOverride.mask() | C::kRegClkSoftOverride.mask();
  const uint32_t old = mmio_.read(w);
  const uint32_t value = (old & ~mask) | (gate ? 0u : mask);
  if (value != old) mmio_.write(w, value);
  return IhStatus::kOk;
}

IhStatus AmdNavi3xIh::enable_sram_power_gating() {
  if (!controller_valid_) [[unlikely]] return IhStatus::kUnsupported;
  uint32_t w = 0;
  if (!word(gating_regs(osssys_).mem_power, &w)) [[unlikely]] return IhStatus::kBadConfig;
  using M = o60::IhMemPowerCtrl;
  static_assert(M::kIhRetryIntCamMemPowerDsEn.shift == o61::IhMemPowerCtrl::kIhRetryIntCamMemPowerDsEn.shift);
  const uint32_t enables = M::kIhBufferMemPowerCtrlEn.mask() | M::kIhRetryIntCamMemPowerCtrlEn.mask();
  const uint32_t sleep_bits = M::kIhBufferMemPowerLsEn.mask() | M::kIhBufferMemPowerDsEn.mask() | M::kIhBufferMemPowerSdEn.mask() |
                              M::kIhRetryIntCamMemPowerLsEn.mask() | M::kIhRetryIntCamMemPowerDsEn.mask() | M::kIhRetryIntCamMemPowerSdEn.mask();
  const uint32_t deep_sleep = M::kIhBufferMemPowerDsEn.mask() | M::kIhRetryIntCamMemPowerDsEn.mask();
  uint32_t value = mmio_.read(w) & ~enables;
  mmio_.write(w, value);
  value = (value & ~sleep_bits) | deep_sleep;
  mmio_.write(w, value);
  mmio_.write(w, value | enables);
  return IhStatus::kOk;
}

IhStatus AmdNavi3xIh::disable_sram_power_gating() {
  if (!controller_valid_) [[unlikely]] return IhStatus::kUnsupported;
  uint32_t w = 0;
  if (!word(gating_regs(osssys_).mem_power, &w)) [[unlikely]] return IhStatus::kBadConfig;
  using M = o60::IhMemPowerCtrl;
  static_assert(M::kIhBufferMemPowerCtrlEn.shift == o61::IhMemPowerCtrl::kIhBufferMemPowerCtrlEn.shift &&
                M::kIhRetryIntCamMemPowerCtrlEn.shift == o61::IhMemPowerCtrl::kIhRetryIntCamMemPowerCtrlEn.shift);
  const uint32_t enables = M::kIhBufferMemPowerCtrlEn.mask() | M::kIhRetryIntCamMemPowerCtrlEn.mask();
  const uint32_t old = mmio_.read(w);
  if ((old & enables) != 0) mmio_.write(w, old & ~enables);
  return IhStatus::kOk;
}

void AmdNavi3xIh::release() {
  disable();
  ring0_ = nullptr;
  ring1_ = nullptr;
}

}  // namespace hardware::amd_navi3x
