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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringRunlistIrq.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoInterrupt.hpp"

namespace hardware::nv_turing {

namespace mf = nv_memfifo;
using S = NvTuringFifoStatus;

namespace {

constexpr uint32_t kTree = 0;                   // 14.3: everything is routed to tree 0; tree 1 is unused
constexpr uint32_t kDoorbellConfig = 0x300;     // + block: bit 31 enables the runlist's doorbells
constexpr uint32_t kDoorbellEnable = 1u << 31;
constexpr uint32_t kRunlistPreempt = 0x098;     // + block: PREEMPT (10.6)

// The PBDMA events of one fast-routine pass, recorded into the runlist's mailbox. nvmf_ga100_runlist_intr raises only software_method,
// pbdma_error and ctxsw_timeout: MMU faults come through the fault buffers (NvTuringFault, 10.10), BAR faults are not reported by a
// runlist, and the non-stall interrupt has vectors of its own (14.1), so those three are never called from here.
class PassEvents final : public mf::INvMemFifoPfifoEvents {
 public:
  PassEvents(const mf::NvMemFifoRunlistBlock& block, uint32_t index, driver::IRegisterSpace& bar0, const INvTuringChannelLookup* lookup,
             uint32_t* reasons, uint32_t* fatal_channel, uint32_t* intr0, uint32_t* intr1, uint32_t* errors)
      : block_(block),
        index_(index),
        bar0_(bar0),
        lookup_(lookup),
        reasons_(reasons),
        fatal_channel_(fatal_channel),
        intr0_(intr0),
        intr1_(intr1),
        errors_(errors) {}

  void mmu_fault(const mf::NvMemFifoMmuFault&) override {}
  void rebind_bar(uint32_t) override {}
  void non_stall() override {}
  // The CTXSW timeout records come back in the report (they carry the TSG); nothing is needed at the event itself.
  void ctxsw_timeout() override {}
  // No class this unit binds (4) has software methods: a method for software is a PBDMA error, which pbdma_error() then reports.
  bool software_method(uint32_t, uint32_t, uint32_t, uint32_t, uint32_t) override { return false; }

  void pbdma_error(uint32_t pbdma, uint32_t channel, uint32_t intr0, uint32_t intr1, bool fatal) override {
    // The global PBDMA ID back to the block's PBDMA 0 or 1.
    uint32_t slot = 2;
    for (uint32_t i = 0; i < 2; ++i) {
      if (block_.pbdma[i].valid && block_.pbdma[i].id == pbdma) slot = i;
    }
    if (slot >= 2) [[unlikely]] return;   // pbdma_one only reports PBDMAs of the block
    __atomic_store_n(&intr0_[slot], intr0, __ATOMIC_RELAXED);
    __atomic_store_n(&intr1_[slot], intr1, __ATOMIC_RELAXED);
    // 14.2: CTXNOTVALID (INTR_1 bit 31) kills the channel too (nouveau). Step 2 of NVIDIA's sequence, before MemoryAndFifo clears the
    // interrupt: the TSG's preempt through the runlist's PREEMPT (+0x098 = 0x01000000 | TSG), when the lookup knows the TSG; the
    // context valid bits of step 3 are MemoryAndFifo's.
    const bool ctxnotvalid = (intr1 & kNvTuringPbdmaCtxNotValid) != 0;
    if (ctxnotvalid && lookup_ != nullptr) {
      const Optional<uint32_t> tsg = lookup_->tsg_of(index_, channel);
      if (tsg.has_value()) bar0_.write32(block_.base + kRunlistPreempt, kNvTuringPreemptTsg | (tsg.value() & 0xfff));
    }
    if (fatal || ctxnotvalid) {
      __atomic_store_n(&fatal_channel_[slot], channel + 1, __ATOMIC_RELAXED);
      __atomic_fetch_or(reasons_, kNvTuringRlFatalPbdma, __ATOMIC_RELEASE);
    } else {
      __atomic_fetch_add(errors_, 1u, __ATOMIC_RELAXED);
      __atomic_fetch_or(reasons_, kNvTuringRlPbdmaError, __ATOMIC_RELEASE);
    }
  }

 private:
  const mf::NvMemFifoRunlistBlock& block_;
  uint32_t index_;
  driver::IRegisterSpace& bar0_;
  const INvTuringChannelLookup* lookup_;
  uint32_t* reasons_;
  uint32_t* fatal_channel_;
  uint32_t* intr0_;
  uint32_t* intr1_;
  uint32_t* errors_;
};

}  // namespace

NvTuringFifoStatus NvTuringRunlistIrq::attach(const NvTuringFifo& fifo, NvTuringIrq& irq, driver::IRegisterSpace& bar0,
                                              INvTuringRunlistEvents& events, const INvTuringChannelLookup* lookup) {
  if (irq_ != nullptr || !fifo.ready()) [[unlikely]] return S::BadArgument;
  const mf::NvMemFifoChip& chip = fifo.memfifo_chip();
  if (!chip.per_runlist_blocks || chip.gsp_only) [[unlikely]] return S::Unsupported;
  const ArrayView<const NvTuringRunlistInfo> list = fifo.runlists();
  if (list.size() > kNvTuringMaxRunlists) [[unlikely]] return S::BadArgument;
  for (const NvTuringRunlistInfo& info : list) {
    if (info.vector[kTree] >= kNvTuringIntrVectors || info.block == 0) [[unlikely]] return S::BadArgument;
  }

  chip_ = chip;
  bar0_ = &bar0;
  events_ = &events;
  lookup_ = lookup;
  count_ = 0;
  vector_count_ = 0;
  for (const NvTuringRunlistInfo& info : list) {
    Runlist& r = runlists_[count_];
    r = Runlist{};
    r.info = info;
    r.index = count_;
    r.vector = info.vector[kTree];
    r.block.base = info.block;
    r.block.channels = info.channels;
    r.block.channel_ram = info.channel_ram;
    r.block.doorbell_id = info.doorbell_id;
    r.block.pbdma[0] = info.pbdma[0];
    r.block.pbdma[1] = info.pbdma[1];
    r.block.vector[0] = info.vector[0];
    r.block.vector[1] = info.vector[1];
    ++count_;
  }
  // The configuration is complete before the first routine can see it: NvTuringIrq::add publishes the slot with a sequentially
  // consistent store after these plain writes.
  irq_ = &irq;
  for (uint32_t i = 0; i < count_; ++i) {
    const uint32_t vector = runlists_[i].vector;
    bool seen = false;
    for (uint32_t v = 0; v < vector_count_; ++v) seen |= vectors_[v] == vector;
    if (seen) continue;
    if (!irq.add(vector, &fast_entry, &work_entry, this)) [[unlikely]] {
      remove_vectors();
      irq_ = nullptr;
      count_ = 0;
      return S::Failed;
    }
    vectors_[vector_count_++] = vector;
  }
  return S::Ok;
}

void NvTuringRunlistIrq::remove_vectors() {
  for (uint32_t v = 0; v < vector_count_; ++v) irq_->remove(vectors_[v]);
  vector_count_ = 0;
}

void NvTuringRunlistIrq::detach() {
  if (irq_ == nullptr) return;
  remove_vectors();   // returns once no fast routine or work of these vectors is running
  irq_ = nullptr;
  count_ = 0;
}

NvTuringFifoStatus NvTuringRunlistIrq::doorbells_off() {
  if (bar0_ == nullptr || count_ == 0) [[unlikely]] return S::BadArgument;
  for (uint32_t i = 0; i < count_; ++i) {
    const uint32_t address = runlists_[i].block.base + kDoorbellConfig;
    const uint32_t value = bar0_->read32(address);
    if (value == 0xffffffffu) [[unlikely]] return S::Dead;
    if (value & kDoorbellEnable) bar0_->write32(address, value & ~kDoorbellEnable);
  }
  return S::Ok;
}

uint64_t NvTuringRunlistIrq::interrupts(uint32_t runlist) const {
  if (runlist >= count_) [[unlikely]] return 0;
  return __atomic_load_n(&runlists_[runlist].interrupts, __ATOMIC_RELAXED);
}

bool NvTuringRunlistIrq::fast(uint32_t vector) {
  bool known = false;
  for (uint32_t i = 0; i < count_; ++i) {
    Runlist& r = runlists_[i];
    if (r.vector != vector) continue;
    known = true;
    service(r);
  }
  return known;
}

void NvTuringRunlistIrq::service(Runlist& r) {
  PassEvents events(r.block, r.index, *bar0_, lookup_, &r.reasons, r.fatal_channel, r.pbdma_intr0, r.pbdma_intr1, &r.pbdma_errors);
  mf::NvMemFifoGa100Report report;
  if (!mf::nvmf_ga100_runlist_intr(chip_, *bar0_, r.block, kTree, events, &report)) [[unlikely]] return;
  if (report.device_gone) [[unlikely]] {
    __atomic_fetch_or(&r.reasons, kNvTuringRlDeviceGone, __ATOMIC_RELEASE);
    return;
  }
  if (report.status == 0) return;   // another runlist on the same vector raised it
  __atomic_fetch_add(&r.interrupts, 1u, __ATOMIC_RELAXED);
  uint32_t reasons = 0;
  for (uint32_t k = 0; k < report.ctxsw_count; ++k) {
    const mf::NvMemFifoCtxswTimeout& t = report.ctxsw[k];
    // A record whose status is not "awaiting acknowledgement" is ignored (14.2): the context switch finished meanwhile.
    if (!t.recover || t.engine >= 3) continue;
    __atomic_store_n(&r.ctxsw_tsg[t.engine], t.tsg + 1, __ATOMIC_RELAXED);
    reasons |= kNvTuringRlCtxswTimeout;
  }
  if (report.bad_tsg) {
    __atomic_store_n(&r.bad_tsg_code, report.bad_tsg_code, __ATOMIC_RELAXED);
    reasons |= kNvTuringRlBadTsg;
  }
  reasons |= report.tsg_preempt_complete ? kNvTuringRlTsgPreemptComplete : 0u;
  reasons |= report.runlist_preempt_complete ? kNvTuringRlRunlistPreemptComplete : 0u;
  if (report.masked != 0) [[unlikely]] {
    __atomic_fetch_or(&r.masked, report.masked, __ATOMIC_RELAXED);
    reasons |= kNvTuringRlMasked;
  }
  if (reasons != 0) __atomic_fetch_or(&r.reasons, reasons, __ATOMIC_RELEASE);
}

void NvTuringRunlistIrq::work(uint32_t vector) {
  for (uint32_t i = 0; i < count_; ++i) {
    Runlist& r = runlists_[i];
    if (r.vector != vector) continue;
    // Reasons first, then the records (see the header): a later record comes with a reason of its own.
    const uint32_t reasons = __atomic_exchange_n(&r.reasons, 0u, __ATOMIC_ACQUIRE);
    if (reasons == 0) continue;
    NvTuringRunlistFault fault;
    fault.runlist = r.index;
    fault.reasons = reasons;
    for (uint32_t e = 0; e < 3; ++e) {
      const uint32_t tsg = __atomic_exchange_n(&r.ctxsw_tsg[e], 0u, __ATOMIC_RELAXED);
      fault.ctxsw_tsg[e] = tsg == 0 ? kNvTuringRlNone : tsg - 1;
    }
    for (uint32_t p = 0; p < 2; ++p) {
      const uint32_t channel = __atomic_exchange_n(&r.fatal_channel[p], 0u, __ATOMIC_RELAXED);
      fault.fatal_channel[p] = channel == 0 ? kNvTuringRlNone : channel - 1;
      fault.pbdma_intr0[p] = __atomic_exchange_n(&r.pbdma_intr0[p], 0u, __ATOMIC_RELAXED);
      fault.pbdma_intr1[p] = __atomic_exchange_n(&r.pbdma_intr1[p], 0u, __ATOMIC_RELAXED);
    }
    fault.bad_tsg_code = __atomic_exchange_n(&r.bad_tsg_code, 0u, __ATOMIC_RELAXED);
    fault.pbdma_errors = __atomic_exchange_n(&r.pbdma_errors, 0u, __ATOMIC_RELAXED);
    fault.masked = __atomic_exchange_n(&r.masked, 0u, __ATOMIC_RELAXED);
    events_->runlist_fault(r.info, fault);
  }
}

}  // namespace hardware::nv_turing
