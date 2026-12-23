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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7ErrorState.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Registers.hpp"

namespace hardware::intel_gen7 {

using intel_mem::MemStatus;

namespace {

constexpr uint32_t kAllOnes = 0xffffffffu;
constexpr Engine kEngines[] = {Engine::Render, Engine::Video, Engine::Blitter, Engine::VideoEnhance};
constexpr uint32_t kFaultAddresses[kFaultRegisters] = {kRenderFault, kVideoFault, kBlitterFault, kVideoEnhanceFault};
static_assert(reg::kErrorGen6 == 0x40a0 && reg::kDoneReg == 0x40b0 && reg::kEir == 0x20b0 && reg::kPgtblEr == 0x2024);

uint32_t hws_register(Engine engine) {
  switch (engine) {
    case Engine::Render: return kRenderHwsPga;
    case Engine::Video: return kVideoHwsPga;
    case Engine::Blitter: return kBlitterHwsPga;
    case Engine::VideoEnhance: return kVideoEnhanceHwsPga;
  }
  return kRenderHwsPga;
}

uint32_t fault_of(Engine engine) { return kFaultAddresses[static_cast<uint32_t>(engine)]; }

// Reads into a field; remembers the first access that failed.
class Reader {
 public:
  explicit Reader(IIntelGen7Mmio& mmio) : mmio_(mmio) {}
  void operator()(uint32_t offset, uint32_t* field) {
    if (!mmio_.read32(offset, field)) [[unlikely]] ok_ = false;
  }
  bool ok() const { return ok_; }

 private:
  IIntelGen7Mmio& mmio_;
  bool ok_ = true;
};

}  // namespace

uint32_t fault_register_count(const Gen7Variant& variant) { return variant.hsw() ? 4u : 3u; }
uint32_t fault_register(uint32_t index) { return index < kFaultRegisters ? kFaultAddresses[index] : 0u; }

MemStatus capture_error_state(IIntelGen7Mmio& mmio, const Gen7Variant& variant, Gen7ErrorState* out) {
  *out = Gen7ErrorState{};
  Reader rd(mmio);
  for (Engine e : kEngines) {
    if (!has_engine(variant, e)) continue;
    Gen7EngineError& r = out->engine[static_cast<uint32_t>(e)];
    const uint32_t b = engine_base(e);
    r.present = true;
    rd(b + reg::kRingPsmiCtl, &r.psmi_ctl);
    rd(fault_of(e), &r.fault);
    rd(b + reg::kRingEsr, &r.esr);
    rd(b + reg::kRingDmaFadd, &r.dma_fadd);
    rd(b + reg::kRingIpeir, &r.ipeir);
    rd(b + reg::kRingIpehr, &r.ipehr);
    rd(b + reg::kRingInstps, &r.instps);
    rd(b + reg::kRingBbaddr, &r.bbaddr);
    rd(b + reg::kRingBbstate, &r.bbstate);
    rd(b + reg::kRingInstdone, &r.instdone);
    if (e == Engine::Render) {
      rd(reg::kGen7ScInstdone, &r.sc_instdone);
      rd(reg::kGen7SamplerInstdone, &r.sampler_instdone);
      rd(reg::kGen7RowInstdone, &r.row_instdone);
    }
    rd(b + reg::kRingInstpm, &r.instpm);
    rd(b + reg::kRingActhd, &r.acthd);
    rd(b + reg::kRingStart, &r.start);
    rd(b + reg::kRingHead, &r.head);
    rd(b + reg::kRingTail, &r.tail);
    rd(b + reg::kRingCtl, &r.ctl);
    rd(b + reg::kRingMiMode, &r.mi_mode);
    rd(hws_register(e), &r.hws_pga);
    rd(b + reg::kRingModeGen7, &r.mode);
    rd(b + reg::kRingPpDirBase, &r.pp_dir_base);
    if (e == Engine::Render) rd(b + kRingCcid, &r.ccid);
  }
  rd(reg::kGtier, &out->gtier);
  rd(reg::kEir, &out->eir);
  rd(reg::kPgtblEr, &out->pgtbl_er);
  // Bay Trail: FORCEWAKE_VLV in the forcewake slot (section 14: the kernel's FORCEWAKE_MT there is an ordering accident).
  rd(variant.byt() ? reg::kForcewakeVlv : reg::kForcewakeMt, &out->forcewake);
  rd(reg::kErrorGen6, &out->error_gen6);
  rd(reg::kDoneReg, &out->done_reg);
  rd(reg::kGamEcochk, &out->gam_ecochk);
  rd(reg::kGacEcoBits, &out->gac_eco_bits);
  out->fence_count = facts(variant).fence_count;
  for (uint32_t n = 0; n < out->fence_count; ++n) {
    uint32_t lo = 0, hi = 0;
    rd(kFenceRegGen6 + 8 * n, &lo);
    rd(kFenceRegGen6 + 8 * n + 4, &hi);
    out->fence[n] = (uint64_t{hi} << 32) | lo;
  }
  out->fault_count = fault_register_count(variant);
  for (uint32_t i = 0; i < out->fault_count; ++i) {
    out->faults[i].address = kFaultAddresses[i];
    rd(kFaultAddresses[i], &out->faults[i].value);
  }
  if (!rd.ok()) [[unlikely]] return MemStatus::NoWake;
  if (out->gtier == kAllOnes && out->eir == kAllOnes) [[unlikely]] return MemStatus::Dead;
  return MemStatus::Ok;
}

MemStatus clear_error_registers(IIntelGen7Mmio& mmio, const Gen7Variant& variant, Gen7ErrorState* state) {
  if (!mmio.write32(reg::kPgtblEr, state->pgtbl_er)) [[unlikely]] return MemStatus::NoWake;
  for (Engine e : kEngines) {
    if (!has_engine(variant, e)) continue;
    if (!mmio.write32(engine_base(e) + reg::kRingIpeir, state->engine[static_cast<uint32_t>(e)].ipeir)) [[unlikely]] return MemStatus::NoWake;
  }
  // EIR: write back to clear; what stays set is masked in EMR so that it cannot raise interrupts forever.
  uint32_t eir = 0;
  if (!mmio.write32(reg::kEir, state->eir) || !mmio.read32(reg::kEir, &eir)) [[unlikely]] return MemStatus::NoWake;
  if (eir == kAllOnes) [[unlikely]] return MemStatus::Dead;
  state->eir_stuck = eir;
  if (eir != 0) {
    uint32_t emr = 0;
    if (!mmio.read32(kEmr, &emr) || !mmio.write32(kEmr, emr | eir)) [[unlikely]] {
      return MemStatus::NoWake;
    }
  }
  // Each fault register: written back with the valid bit cleared, then read (posting).
  for (uint32_t i = 0; i < fault_register_count(variant); ++i) {
    const uint32_t address = kFaultAddresses[i];
    const uint32_t value = state->faults[i].address == address ? state->faults[i].value : 0u;
    uint32_t back = 0;
    if (!mmio.write32(address, value & ~kFaultValid) || !mmio.read32(address, &back)) [[unlikely]] return MemStatus::NoWake;
  }
  return MemStatus::Ok;
}

bool Gen7ErrorLog::store(const Gen7ErrorState& state) {
  kernel::ScopedMutex lock(mutex_);
  if (has_) {
    ++dropped_;
    return false;
  }
  state_ = state;
  has_ = true;
  return true;
}

bool Gen7ErrorLog::read(Gen7ErrorState* out) const {
  kernel::ScopedMutex lock(mutex_);
  if (!has_) return false;
  *out = state_;
  return true;
}

void Gen7ErrorLog::clear() {
  kernel::ScopedMutex lock(mutex_);
  has_ = false;
  dropped_ = 0;
}

bool Gen7ErrorLog::has() const {
  kernel::ScopedMutex lock(mutex_);
  return has_;
}

uint32_t Gen7ErrorLog::dropped() const {
  kernel::ScopedMutex lock(mutex_);
  return dropped_;
}

}  // namespace hardware::intel_gen7
