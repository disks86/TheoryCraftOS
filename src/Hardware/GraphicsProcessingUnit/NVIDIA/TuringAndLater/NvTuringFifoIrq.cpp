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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringFifoIrq.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoInterrupt.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoRecovery.hpp"

namespace hardware::nv_turing {

namespace mf = nv_memfifo;
using S = NvTuringFifoStatus;

namespace {

// nvmf_gf100_pfifo_intr's events during one fast-routine pass. On TU10x the fault unit has fault buffers (9.7, NvTuringFault) and no
// PFIFO MMU_FAULT bit, so mmu_fault and rebind_bar are never called; CTXSW_TIMEOUT's records are read after the pass (they carry the
// TSG); NON_STALL is taken from the report.
class PassEvents final : public mf::INvMemFifoPfifoEvents {
 public:
  explicit PassEvents(NvTuringFifoIrq& owner) : owner_(owner) {}
  void mmu_fault(const mf::NvMemFifoMmuFault&) override {}
  void rebind_bar(uint32_t) override {}
  void non_stall() override {}
  void ctxsw_timeout() override {}
  // No class this unit binds (10.5, 10.8) has software methods: a DEVICE trap is a PBDMA error, which pbdma_error() then reports.
  bool software_method(uint32_t, uint32_t, uint32_t, uint32_t, uint32_t) override { return false; }
  void pbdma_error(uint32_t pbdma, uint32_t channel, uint32_t intr0, uint32_t intr1, bool fatal) override {
    owner_.pbdma_error(pbdma, channel, intr0, intr1, fatal);
  }

 private:
  NvTuringFifoIrq& owner_;
};

constexpr uint32_t kPbdmaPending = 0x0025a0;   // INTR_PBDMA_ID

void or_bits(uint32_t& word, uint32_t bits) { __atomic_fetch_or(&word, bits, __ATOMIC_RELEASE); }
void put(uint32_t& word, uint32_t value) { __atomic_store_n(&word, value, __ATOMIC_RELAXED); }
uint32_t take(uint32_t& word) { return __atomic_exchange_n(&word, 0u, __ATOMIC_ACQUIRE); }

}  // namespace

NvTuringFifoStatus NvTuringFifoIrq::attach(const NvTuringFifo& fifo, NvTuringIrq& irq, driver::IRegisterSpace& bar0, INvTuringFifoEvents& events,
                                           const INvTuringChannelLookup* lookup, INvTuringNonStall* non_stall) {
  if (irq_ != nullptr || !fifo.ready()) [[unlikely]] return S::BadArgument;
  const mf::NvMemFifoChip& chip = fifo.memfifo_chip();
  if (!fifo.chip().turing() || chip.gsp_only || chip.per_runlist_blocks) [[unlikely]] return S::Unsupported;
  const ArrayView<const NvTuringRunlistInfo> list = fifo.runlists();
  chip_ = chip;
  bar0_ = &bar0;
  events_ = &events;
  lookup_ = lookup;
  non_stall_sink_ = non_stall;
  channels_ = list.size() != 0 ? list[0].channels : 0;   // CFG1, shared by every Turing runlist
  for (uint32_t& t : ctxsw_tsg_) put(t, 0);
  for (uint32_t& c : kill_channel_) put(c, 0);
  put(reasons_, 0);
  // Published by NvTuringIrq::add_pmc with a release store after these writes.
  irq_ = &irq;
  if (!irq.use_pmc(fifo.chip()) || !irq.add_pmc(kNvTuringPmcFifoBit, &fast_entry, &work_entry, this)) [[unlikely]] {
    // add_pmc may have published the slot and then failed to enable the bit: take it out again.
    if (irq.pmc_registered(kNvTuringPmcFifoBit)) irq.remove_pmc(kNvTuringPmcFifoBit);
    irq_ = nullptr;
    return S::Failed;
  }
  return S::Ok;
}

void NvTuringFifoIrq::detach() {
  if (irq_ == nullptr) return;
  irq_->remove_pmc(kNvTuringPmcFifoBit);   // returns once no fast routine or work of the bit is running
  irq_ = nullptr;
}

bool NvTuringFifoIrq::put_record(uint32_t* slot, uint32_t value) {
  const uint32_t before = __atomic_exchange_n(slot, value + 1, __ATOMIC_RELAXED);
  return before != 0 && before != value + 1;
}

void NvTuringFifoIrq::pbdma_error(uint32_t pbdma, uint32_t channel, uint32_t intr0, uint32_t intr1, bool fatal) {
  if (pbdma >= kNvTuringFifoPbdmas) [[unlikely]] return;
  put(last_intr0_, intr0);
  put(last_intr1_, intr1);
  const bool ctxnotvalid = (intr1 & kNvTuringPbdmaCtxNotValid) != 0;
  if (!fatal && !ctxnotvalid) {
    __atomic_fetch_add(&pbdma_errors_, 1u, __ATOMIC_RELAXED);
    or_bits(reasons_, kNvTuringFifoPbdmaError);
    return;
  }
  if (ctxnotvalid && channel < channels_) {
    // 14.2 step 2, before MemoryAndFifo writes INTR_1 back: the channel off the scheduler and its TSG's preempt started, or the
    // interrupt fires again when it is cleared. The rest of the TSG is disabled by the recovery (10.9) in the work.
    bar0_->write32(kNvTuringPccsrChannel + 8 * channel, kNvTuringPccsrEnableClr);
    if (lookup_ != nullptr) {
      const Optional<uint32_t> tsg = lookup_->tsg_of(kNvTuringFifoNone, channel);
      if (tsg.has_value()) bar0_->write32(kNvTuringPfifoPreempt, kNvTuringPreemptTsg | (tsg.value() & 0xfff));
    }
    or_bits(ctxnotvalid_, 1u << pbdma);
  }
  if (put_record(&kill_channel_[pbdma], channel)) [[unlikely]] {
    or_bits(kill_lost_, 1u << pbdma);
    or_bits(reasons_, kNvTuringFifoLost);
  }
  or_bits(reasons_, fatal ? kNvTuringFifoFatalPbdma : kNvTuringFifoCtxNotValid);
  if (fatal && ctxnotvalid) or_bits(reasons_, kNvTuringFifoCtxNotValid);
}

bool NvTuringFifoIrq::fast(uint32_t bit) {
  if (bit != kNvTuringPmcFifoBit) [[unlikely]] return false;
  PassEvents events(*this);
  mf::NvMemFifoGf100Report report;
  if (!mf::nvmf_gf100_pfifo_intr(chip_, *bar0_, events, &report)) [[unlikely]] return false;
  if (report.device_gone) [[unlikely]] {
    or_bits(reasons_, kNvTuringFifoDeviceGone);
    // The PMC bit stays set while the device reads all-ones: the routine owns it all the same, and the work reports the loss.
    return true;
  }
  __atomic_fetch_add(&interrupts_, 1u, __ATOMIC_RELAXED);
  // 5.3: INTR_PBDMA_ID bits are written back once their PBDMA is handled (MemoryAndFifo reads them and handles each PBDMA).
  if (report.pbdmas != 0) bar0_->write32(kPbdmaPending, report.pbdmas);
  uint32_t reasons = 0;
  if (report.ctxsw_timeout) {
    // 14.2: the engine mask 0x002a30, each engine's 0x003200 + 4e, the mask written back (which clears INTR_0 bit 1 at its source).
    mf::NvMemFifoCtxswTimeout records[kNvTuringFifoEngines];
    const Optional<uint32_t> n = mf::nvmf_tu102_ctxsw_timeouts(chip_, *bar0_, ArrayView<mf::NvMemFifoCtxswTimeout>(records, kNvTuringFifoEngines));
    for (uint32_t k = 0; n.has_value() && k < n.value(); ++k) {
      const mf::NvMemFifoCtxswTimeout& t = records[k];
      // Bits 31:30 set: not a real timeout (the switch finished meanwhile); skipped.
      if (!t.recover || t.engine >= kNvTuringFifoEngines) continue;
      if (put_record(&ctxsw_tsg_[t.engine], t.tsg)) [[unlikely]] {
        or_bits(ctxsw_lost_, 1u << t.engine);
        reasons |= kNvTuringFifoLost;
      }
      reasons |= kNvTuringFifoCtxswTimeout;
    }
  }
  if (report.bind_error) {
    put(bind_code_, report.bind_code);
    reasons |= kNvTuringFifoBindError;
  }
  if (report.sched_error) {
    put(sched_code_, report.sched_code);
    reasons |= kNvTuringFifoSchedError;
  }
  if (report.chsw_error) {
    put(chsw_status_, report.chsw_status);
    reasons |= kNvTuringFifoChswError;
  }
  if (report.runlist_events != 0) {
    or_bits(runlist_events_, report.runlist_events);
    reasons |= kNvTuringFifoRunlistEvent;
  }
  if (report.non_stall) {
    __atomic_fetch_add(&non_stall_, 1u, __ATOMIC_RELAXED);
    put(non_stall_pending_, 1);
    reasons |= kNvTuringFifoNonStall;
  }
  if (report.masked != 0) [[unlikely]] {
    or_bits(masked_, report.masked);
    reasons |= kNvTuringFifoMasked;
  }
  if (reasons != 0) or_bits(reasons_, reasons);
  // The PMC bit was this unit's even when INTR_0 & INTR_EN_0 was empty (a source cleared meanwhile): the routine answers for it.
  return true;
}

void NvTuringFifoIrq::work(uint32_t bit) {
  if (bit != kNvTuringPmcFifoBit || events_ == nullptr) [[unlikely]] return;
  // Reasons first, then the records (see the header).
  const uint32_t reasons = take(reasons_);
  if (reasons == 0) return;
  NvTuringFifoFault fault;
  fault.reasons = reasons;
  for (uint32_t e = 0; e < kNvTuringFifoEngines; ++e) {
    const uint32_t tsg = take(ctxsw_tsg_[e]);
    fault.ctxsw_tsg[e] = tsg == 0 ? kNvTuringFifoNone : tsg - 1;
  }
  for (uint32_t p = 0; p < kNvTuringFifoPbdmas; ++p) {
    const uint32_t channel = take(kill_channel_[p]);
    fault.kill_channel[p] = channel == 0 ? kNvTuringFifoNone : channel - 1;
  }
  fault.ctxsw_lost = take(ctxsw_lost_);
  fault.kill_lost = take(kill_lost_);
  fault.ctxnotvalid = take(ctxnotvalid_);
  fault.last_intr0 = take(last_intr0_);
  fault.last_intr1 = take(last_intr1_);
  fault.pbdma_errors = take(pbdma_errors_);
  fault.bind_code = take(bind_code_);
  fault.sched_code = take(sched_code_);
  fault.chsw_status = take(chsw_status_);
  fault.runlist_events = take(runlist_events_);
  fault.masked = take(masked_);
  if (take(non_stall_pending_) != 0 && non_stall_sink_ != nullptr) non_stall_sink_->non_stall();
  events_->fifo_fault(fault);
}

}  // namespace hardware::nv_turing
