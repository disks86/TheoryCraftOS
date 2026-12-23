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

#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklInterrupts.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPhyRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklRegisters.hpp"

namespace hardware::intel_display_skl {
namespace {

using P = Platform;
namespace pb = pipe_irq;

constexpr uint32_t kAllOnes = 0xFFFFFFFFu;
constexpr uint32_t kBxtGmbus = 1u << 1;
constexpr uint32_t kMiscPsr = 1u << 19, kMiscGse = 1u << 27, kMiscPmRsp = 1u << 3, kMiscPmTimeout = 1u << 27, kMiscRmTimeout = 1u << 29;
constexpr uint32_t kMiscDbufOverlap = 1u << 1;
constexpr uint32_t kEdpPsrIir = 0x64838;
constexpr uint32_t pipedmc_status(uint32_t pipe) { return 0x5F06Cu + 0x400u * pipe; }
constexpr uint32_t underrun_dbg1(uint32_t pipe) { return 0x70064u + 0x1000u * pipe; }
constexpr uint32_t underrun_dbg2(uint32_t pipe) { return 0x70068u + 0x1000u * pipe; }
constexpr uint32_t kUnderrunDbg2Frozen = 1u << 31;
// DSI transcoders: TRANS_DDI_FUNC_CTL / _CTL2 (the companion lists DSI 0 only; DSI 1 follows the 0x800 stride of the DSI blocks).
constexpr uint32_t dsi_trans_ddi_func_ctl(uint32_t dsi) { return 0x6B400u + 0x800u * dsi; }
constexpr uint32_t dsi_trans_ddi_func_ctl2(uint32_t dsi) { return 0x6B404u + 0x800u * dsi; }
constexpr uint32_t dsi_intr_ident(uint32_t port) { return 0x6B074u + 0x800u * port; }
constexpr uint32_t kDsiOpModeMask = 3u << 28, kDsiCmdModeTeGate = 1u << 28;

void atomic_or(uint32_t* word, uint32_t bits) {
  if (bits) __atomic_fetch_or(word, bits, __ATOMIC_RELAXED);
}
uint32_t take(uint32_t* word) { return __atomic_exchange_n(word, 0u, __ATOMIC_ACQUIRE); }

bool broxton_class(P p) { return p == P::Broxton || p == P::GeminiLake; }

// The Type-C hot-plug pins of the ports this part has.
uint32_t tc_pins_present(const DisplayInfo& info, PchType pch) {
  uint32_t pins = 0;
  for (uint8_t port = 0; port < kPortCount; ++port) {
    const uint8_t pin = hpd_pin_of_port(info, pch, port);
    pins |= pin != kHpdNone && pin >= kHpdTc1 ? 1u << pin : 0u;
  }
  return pins;
}

// PICA AUX-done bits (14+): [8 + t] for the Type-C ports present, [7:6] DDI B/A on 20+.
uint32_t pica_aux_bits(const DisplayInfo& info, PchType pch) {
  if (info.version < 14) return 0;
  const uint32_t tc = (tc_pins_present(info, pch) >> kHpdTc1) & 0xFu;
  return (tc << 8) | (info.version >= 20 ? (3u << 6) : 0u);
}

uint32_t pipe_imr_value(const DisplayInfo& info, uint8_t pipe, bool vblank, bool underrun, bool flip) {
  const uint32_t unmasked =
      pipe_irq_unmasked(info, pipe) | (vblank ? pb::kVblank : 0u) | (underrun ? pb::kFifoUnderrun : 0u) | (flip ? pb::kPlane1FlipDone : 0u);
  return ~unmasked;
}

}  // namespace

uint32_t pipe_fault_mask(const DisplayInfo& info, uint8_t pipe) {
  const uint8_t v = info.version;
  const uint32_t planes = pipe < 4 ? info.planes_per_pipe[pipe] : 0u;
  uint32_t mask = pb::kCursorFault | (0xFu << 7);   // cursor, planes 1-4
  if (v >= 20) return mask | (1u << 20) | pb::kPlaneAtsFault;
  if (v >= 11) {
    mask |= 1u << 20;   // plane 5
    if (v <= 12) mask |= (planes >= 6 ? 1u << 21 : 0u) | (planes >= 7 ? 1u << 22 : 0u);
  }
  if (v >= 12) mask |= pb::kPipeDmcFault;
  if (v == 14) mask |= pb::kPlaneAtsFault | pb::kPipeDmcAtsFault;
  return mask;
}

uint32_t pipe_irq_unmasked(const DisplayInfo& info, uint8_t pipe) {
  return pipe_fault_mask(info, pipe) | pb::kCrcDone | (info.version >= 12 ? pb::kDsbAll : 0u) | (info.version >= 20 ? pb::kPipeDmc : 0u);
}

uint32_t pipe_irq_enabled(const DisplayInfo& info, uint8_t pipe) {
  return pipe_irq_unmasked(info, pipe) | pb::kVblank | pb::kFifoUnderrun | pb::kPlane1FlipDone;
}

uint32_t de_port_aux_mask(const DisplayInfo& info) {
  const uint8_t v = info.version;
  if (v >= 20) return 0;
  if (v >= 14) return 3u;
  if (v >= 12) return 7u | (0x3Fu << 8);
  uint32_t mask = 1u | (7u << 25);
  if (v == 11) mask |= 3u << 28;
  return mask;
}

uint8_t de_port_aux_channel(const DisplayInfo& info, uint32_t bit) {
  if (!(de_port_aux_mask(info) & (1u << bit))) return 0xFF;
  if (info.version >= 12) return bit <= 2 ? uint8_t(bit) : uint8_t(3 + bit - 8);
  return bit == 0 ? uint8_t(0) : uint8_t(bit - 24);   // 25 B, 26 C, 27 D, 28 E, 29 F
}

uint32_t de_misc_mask(const DisplayInfo& info) {
  uint32_t mask = kMiscPsr;
  if (info.version <= 10) mask |= kMiscGse;
  if (info.version >= 14) mask |= kMiscPmRsp | kMiscPmTimeout | kMiscRmTimeout;
  if (info.version >= 20 && info.dbuf_overlap_detection) mask |= kMiscDbufOverlap;
  return mask;
}

uint32_t sde_gmbus_bit(PchType pch) {
  if (pch == PchType::Spt || pch == PchType::Cnp) return 1u << 17;
  return pch_at_least(pch, PchType::Icp) ? 1u << 23 : 0u;
}

IntelDisplaySklInterrupts::IntelDisplaySklInterrupts(driver::IRegisterSpace& registers, const DisplayInfo& info, PchType pch,
                                                     IntelDisplaySklHotplug& hotplug, IDisplayInterruptSink& sink, IGtInterrupts* gt)
    : r_(registers), info_(info), pch_(pch), hotplug_(hotplug), sink_(sink), gt_(gt) {}

// ------------------------------------------------------------------ masks

void IntelDisplaySklInterrupts::reset_group(const IrqGroup& g) {
  r_.write32(g.imr, kAllOnes);
  r_.write32(g.ier, 0);
  // Twice: one write may leave a second queued event.
  r_.write32(g.iir, kAllOnes);
  (void)r_.read32(g.iir);
  r_.write32(g.iir, kAllOnes);
  (void)r_.read32(g.iir);
}

void IntelDisplaySklInterrupts::init_group(const IrqGroup& g, uint32_t imr, uint32_t ier) {
  const uint32_t iir = r_.read32(g.iir);
  if (iir != 0) [[unlikely]] {
    ++unclean_iir_;
    r_.write32(g.iir, kAllOnes);
    (void)r_.read32(g.iir);
    r_.write32(g.iir, kAllOnes);
    (void)r_.read32(g.iir);
  }
  r_.write32(g.ier, ier);
  r_.write32(g.imr, imr);
  (void)r_.read32(g.imr);   // posts the writes
}

uint32_t IntelDisplaySklInterrupts::pipe_imr(uint8_t pipe) const {
  if (!info_.has_pipe(pipe)) return kAllOnes;
  return pipe_imr_value(info_, pipe, vblank_refs_[pipe] != 0, underrun_on_[pipe], flip_done_on_[pipe]);
}

void IntelDisplaySklInterrupts::write_pipe_imr_locked(uint8_t pipe) {
  if (pipe >= 4 || !((powered_ >> pipe) & 1u)) return;   // the group has no state while its well is off
  r_.write32(irq_de_pipe(pipe).imr, pipe_imr(pipe));
  (void)r_.read32(irq_de_pipe(pipe).imr);
}

uint32_t IntelDisplaySklInterrupts::de_port_unmask_locked() const {
  uint32_t unmask = de_port_aux_mask(info_) | cmtg_unmask_;
  if (broxton_class(info_.platform)) unmask |= kBxtGmbus | hpd_de_port_bits(info_, hotplug_.active_pins());
  if (info_.version >= 11 && info_.version <= 13 && config_.dsi_te) unmask |= kDsiTe0 | kDsiTe1;
  return unmask;
}

void IntelDisplaySklInterrupts::set_cmtg_vblank(uint8_t cmtg, bool unmasked) {
  if (cmtg > 1 || info_.version < 13) [[unlikely]] return;
  kernel::ScopedMutex lock(mutex_);
  const uint32_t bit = cmtg == 0 ? reg::kCmtgVblankA.mask() : reg::kCmtgVblankB.mask();
  const uint32_t next = unmasked ? (cmtg_unmask_ | bit) : (cmtg_unmask_ & ~bit);
  if (next == cmtg_unmask_) return;
  cmtg_unmask_ = next;
  r_.write32(kIrqDePort.imr, ~de_port_unmask_locked());
}

void IntelDisplaySklInterrupts::update_hotplug_masks_locked() {
  const uint32_t active = hotplug_.active_pins();
  if (broxton_class(info_.platform)) r_.write32(kIrqDePort.imr, ~de_port_unmask_locked());
  if (info_.version >= 11 && info_.version <= 13) r_.write32(kIrqDeHpd.imr, ~hpd_de_hpd_bits(info_, active));
  if (info_.version >= 14) r_.write32(kIrqPica.imr, ~(pica_aux_bits(info_, pch_) | hpd_pica_bits(info_, active)));
  if (pch_ != PchType::None) {
    const uint32_t unmask = sde_gmbus_bit(pch_) | (info_.version >= 14 ? kSdePicaCascade : 0u) | hpd_sde_bits(info_, pch_, active);
    r_.write32(kIrqSde.imr, ~unmask);
  }
}

void IntelDisplaySklInterrupts::reset(uint8_t powered_pipes) {
  kernel::ScopedMutex lock(mutex_);
  if (info_.version >= 11) {
    r_.write32(kGen11DisplayIntCtl, 0);
  } else {
    r_.write32(kGen8MasterIrq, 0);
  }
  for (uint8_t pipe = 0; pipe < 4; ++pipe) {
    if (info_.has_pipe(pipe) && ((powered_pipes >> pipe) & 1u)) reset_group(irq_de_pipe(pipe));
  }
  reset_group(kIrqDePort);
  reset_group(kIrqDeMisc);
  if (info_.version >= 11 && info_.version <= 13) reset_group(kIrqDeHpd);
  if (info_.version >= 14) reset_group(kIrqPica);
  if (pch_ != PchType::None) reset_group(kIrqSde);
  if (info_.version >= 11) reset_group(kIrqGuMisc);
  powered_ = uint8_t(powered_pipes & info_.pipe_mask);
}

void IntelDisplaySklInterrupts::postinstall(uint8_t powered_pipes, const InterruptConfig& config) {
  reset(powered_pipes);
  kernel::ScopedMutex lock(mutex_);
  config_ = config;
  // Step 2.
  for (uint8_t pipe = 0; pipe < 4; ++pipe) {
    if ((powered_ >> pipe) & 1u) init_group(irq_de_pipe(pipe), pipe_imr(pipe), pipe_irq_enabled(info_, pipe));
  }
  // Step 3.
  const uint32_t port_unmask = de_port_unmask_locked();
  uint32_t port_enable = de_port_aux_mask(info_);
  if (broxton_class(info_.platform)) port_enable |= kBxtGmbus | hpd_de_port_bits(info_, 7u);
  if (info_.version >= 11 && info_.version <= 13 && config.dsi_te) port_enable |= kDsiTe0 | kDsiTe1;
  init_group(kIrqDePort, ~port_unmask, port_enable);
  // Step 4.
  init_group(kIrqDeMisc, ~de_misc_mask(info_), de_misc_mask(info_));
  // Step 5: enabled for the ports that exist; the IMR is opened by the hot-plug setup.
  const uint32_t tc_pins = tc_pins_present(info_, pch_);
  if (info_.version >= 11 && info_.version <= 13) {
    init_group(kIrqDeHpd, ~hpd_de_hpd_bits(info_, hotplug_.active_pins()), hpd_de_hpd_bits(info_, tc_pins));
  }
  // Step 6.
  if (info_.version >= 14) {
    const uint32_t aux = pica_aux_bits(info_, pch_);
    init_group(kIrqPica, ~(aux | hpd_pica_bits(info_, hotplug_.active_pins())), aux | hpd_pica_bits(info_, tc_pins));
  }
  // Step 7.
  if (pch_ != PchType::None) {
    const uint32_t unmask = sde_gmbus_bit(pch_) | (info_.version >= 14 ? kSdePicaCascade : 0u) | hpd_sde_bits(info_, pch_, hotplug_.active_pins());
    init_group(kIrqSde, ~unmask, kAllOnes);
  }
  if (info_.version >= 11) init_group(kIrqGuMisc, ~kGuMiscGse, kGuMiscGse);
  // Step 8.
  if (info_.version >= 11) {
    r_.write32(kGen11DisplayIntCtl, kMasterEnable);
    if (info_.discrete) r_.write32(kDg1MstrTileIntr, kMasterEnable);
    r_.write32(kGen11GfxMstrIrq, kMasterEnable);
  } else {
    r_.write32(kGen8MasterIrq, kMasterEnable);
  }
}

void IntelDisplaySklInterrupts::pipe_power_on(uint8_t pipes) {
  kernel::ScopedMutex lock(mutex_);
  pipes &= info_.pipe_mask;
  powered_ |= pipes;
  for (uint8_t pipe = 0; pipe < 4; ++pipe) {
    if ((pipes >> pipe) & 1u) init_group(irq_de_pipe(pipe), pipe_imr(pipe), pipe_irq_enabled(info_, pipe));
  }
  if (pipes && info_.version >= 14 && info_.version <= 35) r_.clear_bits32(kClkgateDisDssdsc, kDssPipeGatingAll);   // Wa_22021048059
}

void IntelDisplaySklInterrupts::pipe_power_off(uint8_t pipes) {
  kernel::ScopedMutex lock(mutex_);
  pipes &= powered_;
  if (pipes && info_.version >= 14 && info_.version <= 35) r_.set_bits32(kClkgateDisDssdsc, kDssPipeGatingAll);   // Wa_22021048059
  for (uint8_t pipe = 0; pipe < 4; ++pipe) {
    if ((pipes >> pipe) & 1u) reset_group(irq_de_pipe(pipe));
  }
  powered_ &= uint8_t(~pipes);
}

void IntelDisplaySklInterrupts::vblank_get(uint8_t pipe) {
  if (pipe >= 4 || !info_.has_pipe(pipe)) [[unlikely]] return;
  kernel::ScopedMutex lock(mutex_);
  if (vblank_refs_[pipe]++ == 0) write_pipe_imr_locked(pipe);
}

void IntelDisplaySklInterrupts::vblank_put(uint8_t pipe) {
  if (pipe >= 4 || !info_.has_pipe(pipe)) [[unlikely]] return;
  kernel::ScopedMutex lock(mutex_);
  if (vblank_refs_[pipe] == 0) [[unlikely]] return;
  if (--vblank_refs_[pipe] == 0) write_pipe_imr_locked(pipe);
}

void IntelDisplaySklInterrupts::read_underrun_debug(uint8_t pipe, UnderrunDebug* out, bool report) {
  if (info_.version < 35) return;
  const uint32_t dbg1 = r_.read32(underrun_dbg1(pipe));
  if (dbg1) r_.write32(underrun_dbg1(pipe), dbg1);
  const uint32_t dbg2 = r_.read32(underrun_dbg2(pipe));
  if (dbg2 & kUnderrunDbg2Frozen) r_.write32(underrun_dbg2(pipe), kUnderrunDbg2Frozen);
  const uint32_t dcpr = r_.read32(kDcprStatus1);
  if (dcpr & kDcprPkgCBlocking) r_.write32(kDcprStatus1, kDcprPkgCBlocking);
  if (!report) return;
  out->present = true;
  out->dbg1 = dbg1;
  out->dbg2 = dbg2;
  out->package_c_blocking = (dcpr & kDcprPkgCBlocking) != 0;
}

void IntelDisplaySklInterrupts::set_underrun_reporting(uint8_t pipe, bool enabled) {
  if (pipe >= 4 || !info_.has_pipe(pipe)) [[unlikely]] return;
  kernel::ScopedMutex lock(mutex_);
  if (enabled && !underrun_on_[pipe] && ((powered_ >> pipe) & 1u)) read_underrun_debug(pipe, nullptr, false);   // 15.6 step 3
  underrun_on_[pipe] = enabled;
  write_pipe_imr_locked(pipe);
}

bool IntelDisplaySklInterrupts::underrun_reporting(uint8_t pipe) const { return pipe < 4 && underrun_on_[pipe]; }

void IntelDisplaySklInterrupts::set_flip_done(uint8_t pipe, bool enabled) {
  if (pipe >= 4 || !info_.has_pipe(pipe)) [[unlikely]] return;
  kernel::ScopedMutex lock(mutex_);
  flip_done_on_[pipe] = enabled;
  write_pipe_imr_locked(pipe);
}

void IntelDisplaySklInterrupts::enable_hotplug(uint32_t pins, uint32_t bxt_invert) {
  kernel::ScopedMutex lock(mutex_);
  hotplug_.enable_detection(pins, bxt_invert);
  hotplug_pins_ = pins;
  update_hotplug_masks_locked();
}

// ------------------------------------------------------------------ fast half

void IntelDisplaySklInterrupts::service_misc() {
  const uint32_t iir = r_.read32(kIrqDeMisc.iir);
  if (iir == 0) [[unlikely]] {
    __atomic_fetch_add(&spurious_, 1u, __ATOMIC_RELAXED);
    return;
  }
  r_.write32(kIrqDeMisc.iir, iir);
  if (info_.version >= 14 && (iir & kMiscRmTimeout)) __atomic_store_n(&pending_.rm_offset, r_.read32(kRmTimeoutCapture), __ATOMIC_RELAXED);
  if (iir & kMiscPsr) {
    if (info_.version >= 12) {
      for (uint8_t t = 0; t <= kTranscoderEdp; ++t) {
        const uint32_t offset = reg::TransPsrIir(t);
        if (!info_.has_transcoder(t) || offset == reg::kNoRegister) continue;
        const uint32_t psr = r_.read32(offset);
        if (psr == 0) continue;
        r_.write32(offset, psr);
        atomic_or(&pending_.psr[t], psr);
      }
    } else {
      const uint32_t psr = r_.read32(kEdpPsrIir);
      if (psr) {
        r_.write32(kEdpPsrIir, psr);
        atomic_or(&pending_.psr[kTranscoderEdp], psr);
      }
    }
  }
  atomic_or(&pending_.misc, iir);
}

void IntelDisplaySklInterrupts::service_hpd() {
  const uint32_t iir = r_.read32(kIrqDeHpd.iir);
  if (iir == 0) [[unlikely]] {
    __atomic_fetch_add(&spurious_, 1u, __ATOMIC_RELAXED);
    return;
  }
  r_.write32(kIrqDeHpd.iir, iir);
  const HpdPulses pulses = hotplug_.decode_tc(iir);
  atomic_or(&pending_.hpd_long, pulses.long_pins);
  atomic_or(&pending_.hpd_short, pulses.short_pins);
}

void IntelDisplaySklInterrupts::dsi_te(uint8_t dsi_port) {
  // Dual link (port sync on DSI 0): a TE on either port belongs to DSI transcoder 0.
  const bool dual = (r_.read32(dsi_trans_ddi_func_ctl2(0)) & reg::kPortSyncModeEnable.mask()) != 0;
  const uint32_t dsi = dual ? 0u : dsi_port;
  const uint32_t conf = r_.read32(phy::DsiTransFuncConf(kTranscoderDsi0 + dsi));
  if ((conf & kDsiOpModeMask) != kDsiCmdModeTeGate) return;   // not a TE-gated command mode transcoder
  const uint32_t input = reg::kTransDdiEdpInputMask.take(r_.read32(dsi_trans_ddi_func_ctl(dsi)));
  // [14:12]: 0 and 4 pipe A, 5 B, 6 C, 7 D.
  const uint8_t pipe = input == 0 || input == 4 ? uint8_t(0) : input >= 5 ? uint8_t(input - 4) : uint8_t(0xFF);
  if (pipe < 4) atomic_or(&pending_.te_pipes, 1u << pipe);
  const uint32_t ident = r_.read32(dsi_intr_ident(dsi));
  r_.write32(dsi_intr_ident(dsi), ident & kDsiTeEvent);
}

void IntelDisplaySklInterrupts::service_port() {
  const uint32_t iir = r_.read32(kIrqDePort.iir);
  if (iir == 0) [[unlikely]] {
    __atomic_fetch_add(&spurious_, 1u, __ATOMIC_RELAXED);
    return;
  }
  r_.write32(kIrqDePort.iir, iir);
  uint32_t aux = 0;
  const uint32_t aux_bits = iir & de_port_aux_mask(info_);
  for (uint32_t bit = 0; bit < 32; ++bit) {
    const uint8_t ch = ((aux_bits >> bit) & 1u) ? de_port_aux_channel(info_, bit) : uint8_t(0xFF);
    aux |= ch < 32 ? 1u << ch : 0u;
  }
  atomic_or(&pending_.aux, aux);
  if (broxton_class(info_.platform)) {
    if (iir & kBxtGmbus) atomic_or(&pending_.gmbus, 1);
    const HpdPulses pulses = hotplug_.decode_de_port(iir);
    atomic_or(&pending_.hpd_long, pulses.long_pins);
    atomic_or(&pending_.hpd_short, pulses.short_pins);
  }
  if (info_.version >= 11 && info_.version <= 13) {
    if (iir & kDsiTe0) dsi_te(0);
    if (iir & kDsiTe1) dsi_te(1);
  }
}

void IntelDisplaySklInterrupts::service_pipe(uint8_t pipe) {
  const IrqGroup g = irq_de_pipe(pipe);
  const uint32_t iir = r_.read32(g.iir);
  if (iir == 0) [[unlikely]] {
    __atomic_fetch_add(&spurious_, 1u, __ATOMIC_RELAXED);
    return;
  }
  r_.write32(g.iir, iir);
  if ((iir & pb::kPipeDmc) && info_.version >= 12) {
    if (info_.version >= 20) {
      const uint32_t dmc = r_.read32(reg::PipedmcInterrupt(pipe));
      if (dmc) r_.write32(reg::PipedmcInterrupt(pipe), dmc);
      atomic_or(&pending_.pipedmc[pipe], dmc);
    }
    const uint32_t vector = (r_.read32(pipedmc_status(pipe)) >> 8) & 0xFFu;
    __atomic_store_n(&pending_.pipedmc_vector[pipe], vector, __ATOMIC_RELAXED);
  }
  atomic_or(&pending_.pipe_iir[pipe], iir);
}

void IntelDisplaySklInterrupts::service_pch() {
  if (pch_ == PchType::None) return;
  uint32_t pica = 0;
  uint32_t sde = 0;
  if (info_.version >= 14) {
    const uint32_t ier = r_.read32(kIrqPica.ier);
    r_.write32(kIrqPica.ier, 0);
    pica = r_.read32(kIrqPica.iir);
    if (pica) r_.write32(kIrqPica.iir, pica);
    sde = r_.read32(kIrqSde.iir);
    if (sde) r_.write32(kIrqSde.iir, sde);
    r_.write32(kIrqPica.ier, ier);
  } else {
    sde = r_.read32(kIrqSde.iir);
    if (sde) r_.write32(kIrqSde.iir, sde);
  }
  if ((pica | sde) == 0) [[unlikely]] {
    __atomic_fetch_add(&spurious_, 1u, __ATOMIC_RELAXED);
    return;
  }
  // PICA first, then the south display.
  if (pica) {
    const HpdPulses pulses = hotplug_.decode_tc(pica);
    atomic_or(&pending_.hpd_long, pulses.long_pins);
    atomic_or(&pending_.hpd_short, pulses.short_pins);
    const uint32_t aux = ((pica >> 8) & 0xFu) << 3 | ((pica >> 6) & 3u);   // TC t -> channel 3 + t; DDI A/B -> 0/1
    atomic_or(&pending_.aux, aux);
  }
  const HpdPulses pulses = hotplug_.decode_sde(sde);
  atomic_or(&pending_.hpd_long, pulses.long_pins);
  atomic_or(&pending_.hpd_short, pulses.short_pins);
  if (sde & sde_gmbus_bit(pch_)) atomic_or(&pending_.gmbus, 1);
}

void IntelDisplaySklInterrupts::service_display(uint32_t level) {
  if (level & kDisplayMisc) service_misc();
  if (info_.version >= 11 && info_.version <= 13 && (level & kDisplayHpd)) service_hpd();
  if (level & kDisplayPort) service_port();
  for (uint8_t pipe = 0; pipe < 4; ++pipe) {
    if (info_.has_pipe(pipe) && ((level >> (16 + pipe)) & 1u)) service_pipe(pipe);
  }
  if (level & kDisplayPch) service_pch();
}

bool IntelDisplaySklInterrupts::handle() {
  if (info_.version <= 10) {
    r_.write32(kGen8MasterIrq, 0);
    const uint32_t level = r_.read32(kGen8MasterIrq);
    if (level == kAllOnes) [[unlikely]] return false;   // the device is gone
    if (level == 0) {
      r_.write32(kGen8MasterIrq, kMasterEnable);
      return false;
    }
    if (gt_) gt_->service(level);
    service_display(level);
    r_.write32(kGen8MasterIrq, kMasterEnable);
    return true;
  }
  uint32_t level = 0;
  uint32_t tile = 0;
  if (info_.discrete) {
    r_.write32(kDg1MstrTileIntr, 0);
    tile = r_.read32(kDg1MstrTileIntr);
    if (tile == kAllOnes) [[unlikely]] return false;
    if (tile == 0) {
      r_.write32(kDg1MstrTileIntr, kMasterEnable);
      return false;
    }
    r_.write32(kDg1MstrTileIntr, tile);
    // Tile 0 only: the display belongs to the root tile, and no part with a display has a second tile (14.1).
    level = r_.read32(kGen11GfxMstrIrq);
    r_.write32(kGen11GfxMstrIrq, level);
  } else {
    r_.write32(kGen11GfxMstrIrq, 0);
    level = r_.read32(kGen11GfxMstrIrq);
    if (level == kAllOnes) [[unlikely]] return false;
    if (level == 0) {
      r_.write32(kGen11GfxMstrIrq, kMasterEnable);
      return false;
    }
  }
  if (gt_) gt_->service(level);
  if (level & kGfxDisplay) {
    const uint32_t ctl = r_.read32(kGen11DisplayIntCtl);
    r_.write32(kGen11DisplayIntCtl, 0);
    service_display(ctl);
    r_.write32(kGen11DisplayIntCtl, kMasterEnable);
  }
  uint32_t gu = 0;
  if (level & kGfxGuMisc) {
    gu = r_.read32(kIrqGuMisc.iir);
    if (gu) r_.write32(kIrqGuMisc.iir, gu);
  }
  if (info_.discrete) {
    r_.write32(kDg1MstrTileIntr, kMasterEnable);
  } else {
    r_.write32(kGen11GfxMstrIrq, kMasterEnable);
  }
  // Acted on outside the masked window.
  if (gu & kGuMiscGse) atomic_or(&pending_.gse, 1);
  return true;
}

// ------------------------------------------------------------------ thread half

bool IntelDisplaySklInterrupts::process(uint64_t now_us) {
  bool any = false;
  for (uint8_t pipe = 0; pipe < 4; ++pipe) {
    const uint32_t iir = take(&pending_.pipe_iir[pipe]);
    const uint32_t dmc = take(&pending_.pipedmc[pipe]);
    const uint32_t vector = take(&pending_.pipedmc_vector[pipe]);
    if (iir == 0) continue;
    any = true;
    if (iir & pb::kVblank) sink_.vblank(pipe);
    if (iir & pb::kPlane1FlipDone) sink_.flip_done(pipe);
    if (info_.version >= 12) {
      for (uint8_t dsb = 0; dsb < 3; ++dsb) {
        if (iir & (pb::kDsb0 << dsb)) sink_.dsb_done(pipe, dsb);
      }
    }
    if (iir & (pb::kCrcDone | pb::kCrcError)) sink_.crc(pipe, (iir & pb::kCrcError) != 0);
    const uint32_t faults = iir & pipe_fault_mask(info_, pipe);
    if (faults) sink_.plane_fault(pipe, faults);
    if ((iir & pb::kPipeDmc) && info_.version >= 12) sink_.pipe_dmc(pipe, dmc, uint8_t(vector));
    if (iir & pb::kFifoUnderrun) {
      UnderrunDebug debug;
      bool report = false;
      {
        kernel::ScopedMutex lock(mutex_);
        if (underrun_on_[pipe]) {
          // 15.6 step 1: reporting off for this pipe until the next mode set.
          underrun_on_[pipe] = false;
          write_pipe_imr_locked(pipe);
          read_underrun_debug(pipe, &debug, true);
          report = true;
        }
      }
      if (report) sink_.fifo_underrun(pipe, debug);
    }
  }
  const uint32_t te = take(&pending_.te_pipes);
  for (uint8_t pipe = 0; pipe < 4; ++pipe) {
    if ((te >> pipe) & 1u) sink_.vblank(pipe);
  }
  const uint32_t aux = take(&pending_.aux);
  if (aux) sink_.aux_done(aux);
  if (take(&pending_.gmbus)) sink_.gmbus();
  const uint32_t misc = take(&pending_.misc);
  const bool gse = take(&pending_.gse) != 0 || (info_.version <= 10 && (misc & kMiscGse));
  if (gse) sink_.opregion_request();
  if (info_.version >= 14) {
    if (misc & kMiscPmRsp) sink_.pm_demand(false);
    if (misc & kMiscPmTimeout) sink_.pm_demand(true);
    if (misc & kMiscRmTimeout) sink_.register_timeout(take(&pending_.rm_offset));
  }
  if (info_.version >= 20 && (misc & kMiscDbufOverlap)) sink_.dbuf_overlap();
  for (uint8_t t = 0; t < 8; ++t) {
    const uint32_t psr = take(&pending_.psr[t]);
    if (psr) sink_.psr(t, psr);
  }
  any |= (te | aux | misc) != 0 || gse;
  HpdPulses pulses;
  pulses.long_pins = take(&pending_.hpd_long);
  pulses.short_pins = take(&pending_.hpd_short) & ~pulses.long_pins;
  uint32_t storm = 0, deliver = 0, again = 0;
  {
    kernel::ScopedMutex lock(mutex_);
    if (pulses.long_pins | pulses.short_pins) deliver = hotplug_.filter_storm(pulses, mst_pins_, now_us, &storm);
    again = hotplug_.reenable_due(now_us);
    if (storm | again) update_hotplug_masks_locked();
  }
  if (deliver | storm) {
    any = true;
    sink_.hotplug(pulses.long_pins & deliver, pulses.short_pins & deliver, storm);
  }
  return any;
}

}  // namespace hardware::intel_display_skl
