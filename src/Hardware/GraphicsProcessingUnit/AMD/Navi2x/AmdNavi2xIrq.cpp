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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xIrq.hpp"

namespace hardware::amd_navi2x {

namespace gc = reg::gc;
namespace core_reg = amd_core::reg;
using amd_core::IvEntry;

namespace {

constexpr core_reg::IhLayout make_layout(bool chicken) {
  core_reg::IhLayout layout = core_reg::kIhOsssys5;
  if (chicken) {
    layout.chicken = core_reg::Reg{0, kIhChickenGfx103Index};
  } else {
    layout.chicken = core_reg::Reg{};
    layout.chicken_mc_space_gpa_enable = core_reg::Field{};
  }
  return layout;
}
constexpr core_reg::IhLayout kLayoutGpaChicken = make_layout(true);
constexpr core_reg::IhLayout kLayoutPlain = make_layout(false);
static_assert(kLayoutGpaChicken.chicken.offset == 0x018D && kLayoutGpaChicken.chicken_mc_space_gpa_enable.shift == 4,
              "14.2 step 1: IH_CHICKEN.MC_SPACE_GPA_ENABLE [4] at 0x048B4");
static_assert(kLayoutPlain.cntl2.offset == 0x00C1 && kLayoutPlain.rb_cntl_ring2.offset == 0x0098,
              "14.2 steps 3, 4: IH_CNTL2 at 0x04584, IH_RB_CNTL_RING2 at 0x044E0");

}  // namespace

const core_reg::IhLayout* ih_layout(IpVersion oss) {
  if (!osssys_supported(oss)) [[unlikely]] return nullptr;
  return ih_needs_gpa_chicken(oss) ? &kLayoutGpaChicken : &kLayoutPlain;
}

amd_core::IhRingConfig ih_ring_config(uint8_t index, bool virtual_function) {
  amd_core::IhRingConfig config;
  config.index = index;
  config.bus_address = false;   // GPU-addressed: the PSP loads the firmware on every GFX10.3 chip (14.2 step 1)
  config.use_doorbell = true;
  config.doorbell_slot = amd_core::ih_ring_doorbell(kIhDoorbellNumber, index);
  config.virtual_function = virtual_function;
  return config;
}

// --- NBIO side --------------------------------------------------------------------------------------------------------------------

void AmdNavi2xIhPlatform::nbio_interrupt_control() {
  if (nbio23_ != nullptr) nbio23_->program_interrupt_control(dummy_page_);
  if (nbio72_ != nullptr) nbio72_->program_interrupt_control(dummy_page_);
}

void AmdNavi2xIhPlatform::nbio_ih_doorbell_range(uint32_t doorbell_slot, uint32_t size) {
  bool ok = false;
  if (nbio23_ != nullptr) ok = nbio23_->set_ih_doorbell_range(doorbell_slot, size != 0) == Nbio23Status::kOk;
  if (nbio72_ != nullptr) ok = nbio72_->set_ih_doorbell_range(doorbell_slot, size != 0) == NbioStatus::kOk;
  range_refused_ = !ok;
}

bool AmdNavi2xIhPlatform::enable_bus_mastering() { return pci_.set_bus_master(true) == amd_core::PciStatus::kOk; }

// --- IH -----------------------------------------------------------------------------------------------------------------------------

const char* ih_status_name(IhStatus status) {
  switch (status) {
    case IhStatus::kOk: return "ok";
    case IhStatus::kUnsupported: return "OSSSYS version not supported";
    case IhStatus::kNoRing0: return "no ring 0";
    case IhStatus::kBadRing: return "bad ring";
    case IhStatus::kMissingRegister: return "missing register";
    case IhStatus::kBusMaster: return "bus mastering refused";
    case IhStatus::kDoorbellRange: return "IH doorbell range refused";
  }
  return "unknown";
}

AmdNavi2xIh::AmdNavi2xIh(amd_core::AmdCoreMmio& mmio, const Navi2xIdentity& id)
    : mmio_(mmio), id_(id), layout_(ih_layout(id.oss)),
      core_(mmio, layout_ != nullptr ? *layout_ : kLayoutPlain, ArrayView<const uint32_t>(id_.oss_bases)) {}

IhStatus AmdNavi2xIh::init(AmdNavi2xIhPlatform& platform, amd_core::AmdCoreIhRing* ring0, amd_core::AmdCoreIhRing* ring1,
                           amd_core::AmdCoreIhRing* ring2, bool direct_firmware_load, bool msi) {
  if (layout_ == nullptr) [[unlikely]] return IhStatus::kUnsupported;
  amd_core::IhInitConfig config;
  config.ih_doorbell = kIhDoorbellNumber;
  config.msi = msi;
  config.direct_firmware_load = direct_firmware_load;
  config.dgpu = id_.info != nullptr && !id_.info->apu;
  config.retry_cam = false;   // OSSSYS 5.x has no retry CAM
  switch (core_.init(config, platform, ring0, ring1, ring2)) {
    case amd_core::IhInitError::kNone: break;
    case amd_core::IhInitError::kNoRing0: return IhStatus::kNoRing0;
    case amd_core::IhInitError::kBadRing: return IhStatus::kBadRing;
    case amd_core::IhInitError::kMissingRegister: return IhStatus::kMissingRegister;
    case amd_core::IhInitError::kBusMaster: return IhStatus::kBusMaster;
  }
  if (platform.range_refused()) [[unlikely]] {
    core_.disable();
    return IhStatus::kDoorbellRange;
  }
  // Step 4: on both secondary rings, whether or not they are used.
  const core_reg::Reg secondary[2] = {layout_->rb_cntl_ring1, layout_->rb_cntl_ring2};
  for (const core_reg::Reg r : secondary) {
    uint32_t word = 0;
    if (core_.word(r, &word)) mmio_.update(word, layout_->rb_cntl_rb_used_int_threshold.mask(), 0);
  }
  return IhStatus::kOk;
}

void AmdNavi2xIh::disable() { core_.disable(); }

void AmdNavi2xIh::set_clock_gating(bool enable) {
  uint32_t word = 0;
  if (!core_.word(core_reg::Reg{0, reg::oss::kIhClkCtrl.index}, &word)) [[unlikely]] return;
  const uint32_t value = mmio_.read(word);
  if (value == 0xFFFFFFFFu) [[unlikely]] return;
  const uint32_t wanted = enable ? (value & ~kIhClkSoftOverrides) : (value | kIhClkSoftOverrides);
  if (wanted != value) mmio_.write(word, wanted);
}

// --- 14.4 ---------------------------------------------------------------------------------------------------------------------------

Navi2xIrqClass classify_navi2x(const IvEntry& iv, uint32_t sdma_instances) {
  namespace n = navi2x_irq;
  Navi2xIrqClass c;
  c.source = iv.source;
  if (iv.client == n::kClientGrbmCp) {
    switch (iv.source) {
      case amd_core::ih_source::kCpEndOfPipe: c.kind = Navi2xIrq::kCpEndOfPipe; break;
      case amd_core::ih_source::kCpBadOpcode: c.kind = Navi2xIrq::kCpBadOpcode; break;
      case amd_core::ih_source::kCpPrivilegedRegister: c.kind = Navi2xIrq::kCpPrivilegedRegister; break;
      case amd_core::ih_source::kCpPrivilegedInstruction: c.kind = Navi2xIrq::kCpPrivilegedInstruction; break;
      case n::kCpGeneric0: c.kind = Navi2xIrq::kCpGeneric; break;
      case n::kCpGeneric2: c.kind = Navi2xIrq::kKiqFence; break;
      case n::kCpEcc: c.kind = Navi2xIrq::kCpEcc; break;
      case n::kCpFatal: c.kind = Navi2xIrq::kCpFatal; break;
      default: break;
    }
    return c;
  }
  if (iv.client == n::kClientIh && iv.source == amd_core::ih_source::kIhSelf) {
    c.kind = Navi2xIrq::kIhSelf;
    return c;
  }
  // 14.4: VMC is the MMHUB, UTCL2 the GFXHUB; bit 7 of src_data[1] marks a retry fault.
  if ((iv.client == n::kClientVmc || iv.client == n::kClientUtcl2) && iv.source == 0) {
    c.kind = Navi2xIrq::kVmFault;
    c.instance = iv.client == n::kClientVmc ? 1 : 0;
    c.retry = (iv.data[1] & 0x80u) != 0;
    return c;
  }
  if (iv.client == n::kClientDf && iv.source == 0) {
    c.kind = Navi2xIrq::kDfEcc;
    return c;
  }
  // SDMA: client to instance, then the source.
  static constexpr uint8_t kSdmaClients[4] = {n::kClientSdma0, n::kClientSdma1, n::kClientSdma2, n::kClientSdma3};
  for (uint8_t instance = 0; instance < 4 && instance < sdma_instances; ++instance) {
    if (iv.client != kSdmaClients[instance]) continue;
    if (iv.source < n::kSdmaFirstSource || iv.source > n::kSdmaLastSource) return c;
    c.instance = instance;
    if (iv.source == n::kSdmaTrap) {
      c.kind = Navi2xIrq::kSdmaTrap;
    } else if (iv.source == n::kSdmaPageFault || iv.source == n::kSdmaPageNull || iv.source == n::kSdmaXnack) {
      c.kind = Navi2xIrq::kSdmaPageFault;
    } else {
      c.kind = Navi2xIrq::kSdmaError;
    }
    return c;
  }
  return c;
}

void set_cp_fault_interrupts(AmdNavi2xGfx& gfx, bool enable) {
  const uint32_t gfx_bits = gc::kCpIntCntlRing0_PrivRegIntEnable.mask() | gc::kCpIntCntlRing0_PrivInstrIntEnable.mask() |
                            gc::kCpIntCntlRing0_OpcodeErrorIntEnable.mask();
  gfx.update(gc::kCpIntCntlRing0, gfx_bits, enable ? gfx_bits : 0);
  gfx.update(gc::kCpIntCntlRing1, gfx_bits, enable ? gfx_bits : 0);
  const uint32_t compute_bits = gc::kCpMe1Pipe0IntCntl_PrivRegIntEnable.mask() | gc::kCpMe1Pipe0IntCntl_OpcodeErrorIntEnable.mask();
  static constexpr reg::Reg kCompute[4] = {gc::kCpMe1Pipe0IntCntl, gc::kCpMe1Pipe1IntCntl, gc::kCpMe1Pipe2IntCntl, gc::kCpMe1Pipe3IntCntl};
  for (const reg::Reg& r : kCompute) {
    gfx.update(r, compute_bits, enable ? compute_bits : 0);
  }
}

bool set_cp_end_of_pipe_interrupt(AmdNavi2xGfx& gfx, uint32_t me, uint32_t pipe, bool enable) {
  static constexpr reg::Reg kGraphics[2] = {gc::kCpIntCntlRing0, gc::kCpIntCntlRing1};
  static constexpr reg::Reg kCompute[4] = {gc::kCpMe1Pipe0IntCntl, gc::kCpMe1Pipe1IntCntl, gc::kCpMe1Pipe2IntCntl, gc::kCpMe1Pipe3IntCntl};
  const uint32_t bit = gc::kCpIntCntlRing0_TimeStampIntEnable.mask();
  if (me == 0 && pipe < 2) {
    gfx.update(kGraphics[pipe], bit, enable ? bit : 0);
    return true;
  }
  if (me == 1 && pipe < 4) {
    gfx.update(kCompute[pipe], gc::kCpMe1Pipe0IntCntl_TimeStampIntEnable.mask(), enable ? gc::kCpMe1Pipe0IntCntl_TimeStampIntEnable.mask() : 0);
    return true;
  }
  return false;
}

}  // namespace hardware::amd_navi2x
