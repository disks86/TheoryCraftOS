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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringHost.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoPush.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringKinds.hpp"

namespace hardware::nv_turing {

namespace mf = nv_memfifo;
using A = mf::NvMemFifoAperture;
using F = NvTuringFifoStatus;
using M = NvTuringMemStatus;
using Step = NvTuringHostStep;

namespace {

constexpr uint64_t kPage = 0x1000;
constexpr uint64_t kBar2VaStart = 0x10000;            // BAR2 addresses below are never handed out, so 0 means "not mapped"
constexpr uint64_t kKernelVaStart = 0x100000;
constexpr uint64_t kKernelVaBytes = uint64_t{1} << 40;   // GPFIFO and push addresses must stay below 2^40 (10.2, 10.4)
constexpr uint32_t kFenceWords = 32;                  // room the kernel's fence takes after a segment (10.10: at most 9 words)
constexpr uint64_t kIdleUs = 2'000'000;               // 6: 2 s
constexpr uint32_t kCeNonStallVector = 0x104424;      // GA10x: CE i's non-stall vector at + 0x80 i (bits 11:0), for INTR_NOTIFY

class Guard {
 public:
  explicit Guard(kernel::Mutex& m) : m_(m) { m_.lock(); }
  ~Guard() { m_.unlock(); }
  Guard(const Guard&) = delete;
  Guard& operator=(const Guard&) = delete;

 private:
  kernel::Mutex& m_;
};

constexpr uint64_t round_page(uint64_t bytes) { return (bytes + kPage - 1) & ~(kPage - 1); }

// The one place the host sees system memory as 32-bit words (the GPFIFO ring and the push buffer, which the GPU reads as words): a
// DmaBuffer is at least cache-line aligned and its size a multiple of the line, so the words are aligned and whole; the view lives as
// long as the buffer.
ArrayView<uint32_t> words_of(const driver::DmaBuffer& buffer) {
  return ArrayView<uint32_t>(reinterpret_cast<uint32_t*>(buffer.view().data()), buffer.size() / 4);
}

}  // namespace

const char* nv_turing_host_step_name(NvTuringHostStep step) {
  switch (step) {
    case Step::None: return "not started";
    case Step::Pmc: return "PMC enable (7.2 step 1)";
    case Step::Vram: return "VRAM (7.2 step 2)";
    case Step::Vpr: return "VPR scrub (7.2 step 2)";
    case Step::Instmem: return "instance memory";
    case Step::Fb: return "FB set-up (7.2 step 3)";
    case Step::Bar2: return "BAR2 (7.2 step 4)";
    case Step::Bar1: return "BAR1 (7.2 step 4)";
    case Step::Fault: return "fault buffer (7.2 step 5)";
    case Step::Fifo: return "PFIFO (7.2 step 6)";
    case Step::Runlists: return "runlists (7.2 step 6)";
    case Step::Interrupts: return "FIFO interrupts (7.2 step 9)";
    case Step::Done: return "running";
  }
  return "unknown";
}

NvTuringHost::NvTuringHost(allocators::IAllocator& allocator) : allocator_(allocator), instmem_(allocator) {}

NvTuringHostResult NvTuringHost::fail(Step step, const char* text) {
  teardown();
  NvTuringHostResult r;
  r.step = step;
  r.text = text;
  return r;
}

NvTuringHostResult NvTuringHost::start(const NvTuringHostSetup& setup) {
  if (running_) [[unlikely]] return fail(Step::None, "already running");
  if (setup.chip == nullptr || setup.bar0 == nullptr || setup.bar2 == nullptr || setup.time == nullptr || setup.allocator == nullptr ||
      setup.irq == nullptr || setup.engines == nullptr) [[unlikely]] {
    return fail(Step::None, "missing part of the set-up");
  }
  if (setup.chip->gsp_only()) [[unlikely]] return fail(Step::None, "the chip has no non-GSP path (1.4)");
  if (setup.bar2_bytes < 0x100000 || setup.bar1_bytes < 0x100000 || setup.bar2->length() < setup.bar2_bytes) [[unlikely]] {
    return fail(Step::None, "BAR1 or BAR2 is too small or not mapped");
  }
  chip_ = *setup.chip;
  bar0_ = setup.bar0;
  bar2_ = setup.bar2;
  time_ = setup.time;
  irq_ = setup.irq;
  bar1_bytes_ = setup.bar1_bytes;
  bar2_bytes_ = setup.bar2_bytes;
  driver::IRegisterSpace& bar0 = *bar0_;

  // 1.
  if (nv_turing_pmc_enable_all(chip_, bar0) != NvTuringBringUpStatus::Ok) [[unlikely]] return fail(Step::Pmc, "the GPU does not answer after PMC enable");
  // 2.
  const NvTuringBringUpStatus vram = nv_turing_detect_vram(chip_, bar0, &vram_);
  if (vram != NvTuringBringUpStatus::Ok) [[unlikely]] return fail(Step::Vram, nv_turing_bring_up_status_name(vram));
  const NvTuringVprStatus vpr = nv_turing_vpr_scrub(chip_, bar0, *time_, *setup.allocator, *setup.engines, setup.scrubber, &vpr_);
  if (vpr != NvTuringVprStatus::Ok) [[unlikely]] return fail(Step::Vpr, nv_turing_vpr_status_name(vpr));
  // 3.
  const M inst = instmem_.init(chip_, bar0, vram_);
  if (inst != M::Ok) [[unlikely]] return fail(Step::Instmem, nv_turing_mem_status_name(inst));
  if (!setup_fb()) [[unlikely]] return fail(Step::Fb, "no memory for the flush page or the debug buffers, or the registers refused them");
  // 4.
  if (const M bars = setup_bars(); bars != M::Ok) [[unlikely]] return fail(bar2_bound_ ? Step::Bar1 : Step::Bar2, nv_turing_mem_status_name(bars));
  // 5.
  if (!setup_fault()) [[unlikely]] return fail(Step::Fault, "the fault buffer could not be set up (9.7)");
  // 6.
  const F fifo = fifo_.init(chip_, bar0);
  if (fifo != F::Ok) [[unlikely]] return fail(Step::Fifo, nv_turing_fifo_status_name(fifo));
  if (!setup_runlists()) [[unlikely]] return fail(Step::Runlists, "no memory for the runlists, or the recovery table refused them");
  // 9.
  if (!setup_interrupts()) [[unlikely]] return fail(Step::Interrupts, "the interrupt path refused the FIFO interrupt");
  running_ = true;
  NvTuringHostResult r;
  r.step = Step::Done;
  r.text = "running";
  return r;
}

bool NvTuringHost::setup_fb() {
  // The flush page survives stop(): 0x100c10 keeps pointing at it until the GPU is reset (nothing in 7.2 takes it back), so it is given back
  // only with the host.
  if (!flush_page_.valid() && !flush_page_.allocate(allocator_, kPage, kPage, driver::DmaZone::Anywhere)) [[unlikely]] return false;
  NvTuringFbSetup fb;
  fb.flush_page = flush_page_.bus();
  fb.big_page_shift = 16;   // 9.1: 64 KiB, the only big page size programmed
  for (NvTuringVramObject& d : debug_) {
    const Optional<NvTuringVramObject> block = instmem_.allocate(fb.debug_bytes(), kPage, false);
    if (!block.has_value()) [[unlikely]] return false;
    d = block.value();
  }
  fb.debug_write = debug_[0].address;
  fb.debug_read = debug_[1].address;
  return nv_turing_fb_setup(chip_, *bar0_, fb) == NvTuringBringUpStatus::Ok;
}

NvTuringMemStatus NvTuringHost::bind_bar(uint32_t bar) {
  NvTuringBar b;
  b.bar = bar;
  const NvTuringVramObject& block = bar == 2 ? bar2_block_ : bar1_block_;
  b.block = block.shadow;
  b.block_address = block.address;
  b.space = bar == 2 ? &bar2_space_.value() : &bar1_space_.value();
  b.bar_bytes = bar == 2 ? bar2_bytes_ : bar1_bytes_;
  b.sync = &instmem_;
  return nv_turing_bar_bind(chip_, *bar0_, *time_, b);
}

NvTuringMemStatus NvTuringHost::setup_bars() {
  // 9.6 step 1: the address space (VRAM page tables) and the instance block, BAR2 first (7.2 step 4).
  const uint32_t order[] = {2, 1};
  for (const uint32_t bar : order) {
    Optional<mf::NvMemFifoAddressSpace>& space = bar == 2 ? bar2_space_ : bar1_space_;
    NvTuringVramObject& block = bar == 2 ? bar2_block_ : bar1_block_;
    space.emplace(allocator_, instmem_);
    if (const M s = nv_turing_space_init(chip_, space.value(), 0, bar == 2 ? bar2_bytes_ : bar1_bytes_); s != M::Ok) [[unlikely]] return s;
    const Optional<NvTuringVramObject> b = instmem_.allocate(kPage, kPage, true);
    if (!b.has_value()) [[unlikely]] return M::OutOfMemory;
    block = b.value();
    if (const M s = instmem_.table_error(); s != M::Ok) [[unlikely]] return s;
    if (const M s = bind_bar(bar); s != M::Ok) [[unlikely]] return s;
    (bar == 2 ? bar2_bound_ : bar1_bound_) = true;
  }
  if (!bar2_va_.reset(kBar2VaStart, bar2_bytes_ - kBar2VaStart)) [[unlikely]] return M::OutOfMemory;
  // The kernel's own address space for its channels (10.8 step 1 needs one per channel; the kernel's share one).
  kernel_space_.emplace(allocator_, instmem_);
  if (const M s = nv_turing_space_init(chip_, kernel_space_.value(), 0, kKernelVaBytes); s != M::Ok) [[unlikely]] return s;
  if (!kernel_va_.reset(kKernelVaStart, kKernelVaBytes - kKernelVaStart)) [[unlikely]] return M::OutOfMemory;
  return instmem_.table_error();
}

Optional<uint64_t> NvTuringHost::bar2_map(A aperture, uint64_t physical, uint64_t bytes) {
  const uint64_t rounded = round_page(bytes);
  const Optional<uint64_t> va = bar2_va_.allocate(rounded, kPage);
  if (!va.has_value()) [[unlikely]] return {};
  NvTuringMapping m;
  m.va = va.value();
  m.bytes = rounded;
  m.aperture = aperture;
  m.physical = physical;
  m.page_shift = 12;
  m.kind = kinds::kPitch;
  if (nv_turing_map(chip_, NvTuringMemoryConfig{}, bar2_space_.value(), m) != M::Ok || instmem_.table_error() != M::Ok ||
      nv_turing_bar_tlb_flush(chip_, *bar0_, *time_) != M::Ok) [[unlikely]] {
    (void)bar2_space_.value().unmap(m.va, rounded);
    (void)bar2_va_.release(m.va);
    return {};
  }
  return va;
}

void NvTuringHost::bar2_unmap(uint64_t va, uint64_t bytes) {
  if (va == 0 || !bar2_space_.has_value()) return;
  (void)bar2_space_.value().unmap(va, round_page(bytes));
  (void)nv_turing_bar_tlb_flush(chip_, *bar0_, *time_);
  (void)bar2_va_.release(va);
}

Optional<uint64_t> NvTuringHost::kernel_map(uint64_t bus, uint64_t bytes) {
  const uint64_t rounded = round_page(bytes);
  const Optional<uint64_t> va = kernel_va_.allocate(rounded, kPage);
  if (!va.has_value()) [[unlikely]] return {};
  NvTuringMapping m;
  m.va = va.value();
  m.bytes = rounded;
  m.aperture = A::SystemCoherent;   // snooped: the CPU's writes need no cache maintenance on x86, the GPU's reach the CPU's view
  m.physical = bus;
  m.page_shift = 12;
  m.kind = kinds::kPitch;
  const Optional<mf::NvMemFifoPdb> pdb = kernel_space_.value().pdb();
  if (!pdb.has_value() || nv_turing_map(chip_, NvTuringMemoryConfig{}, kernel_space_.value(), m) != M::Ok || instmem_.table_error() != M::Ok ||
      nv_turing_tlb_invalidate(chip_, *bar0_, *time_, A::Vram, pdb.value().address, NvTuringTlbReason::Map) != M::Ok) [[unlikely]] {
    (void)kernel_space_.value().unmap(m.va, rounded);
    (void)kernel_va_.release(m.va);
    return {};
  }
  return va;
}

void NvTuringHost::kernel_unmap(uint64_t va, uint64_t bytes) {
  if (va == 0 || !kernel_space_.has_value()) return;
  (void)kernel_space_.value().unmap(va, round_page(bytes));
  const Optional<mf::NvMemFifoPdb> pdb = kernel_space_.value().pdb();
  if (pdb.has_value()) (void)nv_turing_tlb_invalidate(chip_, *bar0_, *time_, A::Vram, pdb.value().address, NvTuringTlbReason::Unmap);
  (void)kernel_va_.release(va);
}

bool NvTuringHost::setup_fault() {
  uint32_t entries = 0;
  uint64_t bytes = 0;
  if (fault_.size(chip_, *bar0_, &entries, &bytes) != NvTuringFaultStatus::Ok) [[unlikely]] return false;
  // 9.7 step 1: nouveau puts the buffer in instance memory reached through BAR2; here it is system memory reached through BAR2, so the CPU
  // reads what the GPU wrote from its own view (the address written is still the BAR2 address, ADDR_MODE virtual).
  if (!fault_memory_.allocate(allocator_, round_page(bytes), kPage, driver::DmaZone::Anywhere)) [[unlikely]] return false;
  const Optional<uint64_t> va = bar2_map(A::SystemCoherent, fault_memory_.bus(), fault_memory_.size());
  if (!va.has_value()) [[unlikely]] return false;
  fault_va_ = va.value();
  if (fault_.enable(chip_, *bar0_, fault_memory_.view(), entries, fault_va_) != NvTuringFaultStatus::Ok) [[unlikely]] return false;
  if (!irq_->add(fault_.vector(), &NvTuringHost::fault_fast, &NvTuringHost::fault_work, this)) [[unlikely]] return false;
  fault_vector_added_ = true;
  return true;
}

bool NvTuringHost::setup_runlists() {
  NvTuringRunlist* table[kNvTuringMaxRunlists] = {};
  const ArrayView<const NvTuringRunlistInfo> infos = fifo_.runlists();
  for (uint64_t i = 0; i < infos.size(); ++i) {
    RunlistStore& store = runlists_[i];
    for (NvTuringVramObject& b : store.buffers) {
      const Optional<NvTuringVramObject> o = instmem_.allocate(kPage, kPage, true);
      if (!o.has_value()) [[unlikely]] return false;
      b = o.value();
    }
    const mf::NvMemFifoRunlist::Buffer first{store.buffers[0].shadow, store.buffers[0].address, A::Vram};
    const mf::NvMemFifoRunlist::Buffer second{store.buffers[1].shadow, store.buffers[1].address, A::Vram};
    if (store.runlist.init(fifo_, infos[i], first, second, ArrayView<NvTuringRunlistMember>(store.members, kNvTuringHostChannels),
                           ArrayView<mf::NvMemFifoRunlistItem>(store.scratch, 2 * kNvTuringHostChannels), &instmem_) != F::Ok) [[unlikely]] {
      return false;
    }
    store.ready = true;
    table[i] = &store.runlist;
  }
  return recovery_.init(ArrayView<NvTuringRunlist* const>(table, infos.size()), ArrayView<NvTuringChannelSlot>(slots_, kNvTuringHostChannels),
                        *bar0_, *time_, *this) == F::Ok;
}

bool NvTuringHost::setup_interrupts() {
  // 14.2 on Turing (the PMC tree), 14.3 on Ampere (each runlist's vector); both report to the recovery table.
  if (chip_.turing()) return fifo_irq_.attach(fifo_, *irq_, *bar0_, recovery_, &recovery_, nullptr) == F::Ok;
  return runlist_irq_.attach(fifo_, *irq_, *bar0_, recovery_, &recovery_) == F::Ok;
}

void NvTuringHost::stop() {
  if (running_) {
    for (NvTuringHostChannel& c : channels_) {
      if (c.used) (void)destroy_channel(&c);
    }
  }
  teardown();
}

void NvTuringHost::teardown() {
  running_ = false;
  // Interrupts first, so no routine runs into what is taken down below.
  fifo_irq_.detach();
  if (runlist_irq_.attached()) {
    (void)runlist_irq_.doorbells_off();
    runlist_irq_.detach();
  }
  if (fault_vector_added_) irq_->remove(fault_.vector());
  fault_vector_added_ = false;
  for (NvTuringHostChannel& c : channels_) {
    if (c.used) release_channel(c);
  }
  if (fault_.enabled() && bar0_ != nullptr) (void)fault_.disable(*bar0_);
  bar2_unmap(fault_va_, fault_memory_.size());
  fault_va_ = 0;
  fault_memory_.release();
  for (RunlistStore& store : runlists_) {
    for (NvTuringVramObject& b : store.buffers) {
      if (b.valid()) (void)instmem_.release(b);
      b = NvTuringVramObject{};
    }
    store.ready = false;
  }
  // 9.6 step 4: BAR1, then BAR2 (instance memory stays reachable through PRAMIN).
  if (bar1_bound_ && bar0_ != nullptr) (void)nv_turing_bar_unbind(chip_, *bar0_, *time_, 1);
  if (bar2_bound_ && bar0_ != nullptr) (void)nv_turing_bar_unbind(chip_, *bar0_, *time_, 2);
  bar1_bound_ = bar2_bound_ = false;
  kernel_space_.reset();
  bar1_space_.reset();
  bar2_space_.reset();
  NvTuringVramObject* const blocks[] = {&bar1_block_, &bar2_block_, &debug_[0], &debug_[1]};
  for (NvTuringVramObject* o : blocks) {
    if (o->valid()) (void)instmem_.release(*o);
    *o = NvTuringVramObject{};
  }
  instmem_.shutdown();
}

NvTuringFifoStatus NvTuringHost::suspend() {
  F first = F::Ok;
  if (running_) {
    for (NvTuringHostChannel& c : channels_) {
      if (!c.used || c.channel.killed() || c.channel.last_sequence() == 0) continue;
      const F s = c.channel.wait_fence(*time_, c.channel.last_sequence(), kIdleUs);
      if (s != F::Ok && first == F::Ok) first = s;
    }
  }
  stop();
  return first;
}

// ---- Kernel channels ----

void NvTuringHost::release_channel(NvTuringHostChannel& c) {
  kernel_unmap(c.gpfifo_va, c.gpfifo.size());
  kernel_unmap(c.push_va, c.push.size());
  kernel_unmap(c.fence_va, c.fence.size());
  bar2_unmap(c.userd_va, c.userd.bytes);
  bar2_unmap(c.method_va, c.method_buffer.bytes);
  c.gpfifo_va = c.push_va = c.fence_va = c.userd_va = c.method_va = 0;
  NvTuringVramObject* const objects[] = {&c.instance, &c.userd, &c.method_buffer};
  for (NvTuringVramObject* o : objects) {
    if (o->valid()) (void)instmem_.release(*o);
    *o = NvTuringVramObject{};
  }
  c.userd_window.reset();
  c.fence_space = NvTuringSysmemSpace();
  c.gpfifo.release();
  c.push.release();
  c.fence.release();
  c.push_tail = 0;
  c.killed_causes = 0;
  c.in_table = false;
  c.used = false;
}

NvTuringFifoStatus NvTuringHost::create_copy_channel(uint8_t instance, NvTuringHostChannel** out) {
  *out = nullptr;
  if (!running_) [[unlikely]] return F::BadArgument;
  Guard guard(recovery_.channel_lock());
  const NvTuringRunlistInfo* info = fifo_.runlist_of(NvTuringEngineKind::Copy, instance);
  if (info == nullptr || info->graphics) [[unlikely]] return F::Unsupported;
  const uint32_t index = static_cast<uint32_t>(info - fifo_.runlists().data());
  if (!runlists_[index].ready) [[unlikely]] return F::Unsupported;
  uint32_t slot = kNvTuringHostChannels;
  for (uint32_t i = 0; i < kNvTuringHostChannels && slot == kNvTuringHostChannels; ++i) slot = channels_[i].used ? slot : i;
  // Channel and TSG IDs: the slot number, unique across runlists (Turing's IDs are global, 5.3) and below every runlist's channel count.
  if (slot == kNvTuringHostChannels || slot >= info->channels) [[unlikely]] return F::NoRoom;
  NvTuringHostChannel& c = channels_[slot];
  c.used = true;
  c.runlist = index;
  auto undo = [this, &c](F status) {
    release_channel(c);
    return status;
  };

  // VRAM: the instance block (shadowed), USERD and the copy engine's method buffer (both through BAR2).
  const Optional<NvTuringVramObject> inst = instmem_.allocate(kPage, kPage, true);
  if (!inst.has_value()) [[unlikely]] return undo(F::Failed);
  c.instance = inst.value();
  const Optional<NvTuringVramObject> userd = instmem_.allocate(kPage, kPage, false);
  if (!userd.has_value()) [[unlikely]] return undo(F::Failed);
  c.userd = userd.value();
  const Optional<NvTuringVramObject> method = instmem_.allocate(kNvTuringCeMethodBufferBytes, kPage, false);
  if (!method.has_value()) [[unlikely]] return undo(F::Failed);
  c.method_buffer = method.value();
  const Optional<uint64_t> userd_va = bar2_map(A::Vram, c.userd.address, c.userd.bytes);
  if (!userd_va.has_value()) [[unlikely]] return undo(F::Failed);
  c.userd_va = userd_va.value();
  const Optional<uint64_t> method_va = bar2_map(A::Vram, c.method_buffer.address, c.method_buffer.bytes);
  if (!method_va.has_value()) [[unlikely]] return undo(F::Failed);
  c.method_va = method_va.value();
  c.userd_window.emplace(*bar2_, c.userd_va, 0x200);

  // System memory: the ring, the push buffer and the fence slot, in the kernel space.
  if (!c.gpfifo.allocate(allocator_, uint64_t{kNvTuringHostGpfifoEntries} * 8, kPage) || !c.push.allocate(allocator_, kNvTuringHostPushBytes, kPage) ||
      !c.fence.allocate(allocator_, kPage, kPage)) [[unlikely]] {
    return undo(F::Failed);
  }
  driver::DmaBuffer* const buffers[] = {&c.gpfifo, &c.push, &c.fence};
  uint64_t* const addresses[] = {&c.gpfifo_va, &c.push_va, &c.fence_va};
  for (uint32_t i = 0; i < 3; ++i) {
    const Optional<uint64_t> va = kernel_map(buffers[i]->bus(), buffers[i]->size());
    if (!va.has_value()) [[unlikely]] return undo(F::Failed);
    *addresses[i] = va.value();
  }
  c.fence_space = NvTuringSysmemSpace(c.fence.view());

  NvTuringChannelConfig config;
  config.id = slot;
  config.tsg = slot;
  config.kind = NvTuringChannelKind::Copy;
  config.privileged = true;
  config.subdevice_mask = 0xfff;
  config.runqueue = 0;
  config.nonstall_vector = chip_.turing() ? 0 : (bar0_->read32(kCeNonStallVector + 0x80u * instance) & 0xfffu);
  config.instance = c.instance.shadow;
  config.instance_address = c.instance.address;
  config.userd = &c.userd_window.value();
  config.userd_address = c.userd.address;
  config.gpfifo = words_of(c.gpfifo);
  config.gpfifo_va = c.gpfifo_va;
  config.gpfifo_entries = kNvTuringHostGpfifoEntries;
  config.space = &kernel_space_.value();
  config.fence = &c.fence_space;
  config.fence_offset = 0;
  config.fence_va = c.fence_va;
  config.ce_method_buffer = c.method_va;
  config.sync = &instmem_;
  const F created = c.channel.create(fifo_, runlists_[index].runlist, *bar0_, *time_, config);
  if (created != F::Ok) [[unlikely]] return undo(created);
  const F added = recovery_.add(c.channel);
  if (added != F::Ok) [[unlikely]] {
    (void)c.channel.destroy(*bar0_, *time_);
    return undo(added);
  }
  c.in_table = true;
  *out = &c;
  return F::Ok;
}

NvTuringFifoStatus NvTuringHost::destroy_channel(NvTuringHostChannel* channel) {
  if (channel == nullptr || channel < channels_ || channel >= channels_ + kNvTuringHostChannels || !channel->used) [[unlikely]] {
    return F::BadArgument;
  }
  Guard guard(recovery_.channel_lock());
  if (channel->in_table) (void)recovery_.remove(channel->channel);
  F result = F::Ok;
  if (channel->channel.live()) result = channel->channel.destroy(*bar0_, *time_);
  release_channel(*channel);
  return result;
}

NvTuringFifoStatus NvTuringHost::submit(NvTuringHostChannel& c, ArrayView<const uint32_t> words, uint32_t* sequence) {
  Guard guard(recovery_.channel_lock());
  if (!c.used || !c.channel.live()) [[unlikely]] return F::BadArgument;
  if (c.channel.killed()) [[unlikely]] return F::Killed;
  if (words.empty()) [[unlikely]] return F::BadArgument;
  const uint64_t capacity = c.push.size() / 4;
  if (words.size() > capacity - kFenceWords) [[unlikely]] return F::NoRoom;
  uint64_t at = c.push_tail / 4;
  if (at + words.size() + kFenceWords > capacity) {
    // 10.3: a push buffer region may be reused once a semaphore released after it has been seen; the last fence covers all of it.
    const F idle = c.channel.wait_fence(*time_, c.channel.last_sequence(), kIdleUs);
    if (idle != F::Ok) [[unlikely]] return idle == F::Timeout ? F::NoRoom : idle;
    at = 0;
  }
  ArrayView<uint32_t> ring = words_of(c.push);
  ring.subview(at, words.size()).copy_from(words);
  mf::NvMemFifoPushWriter fence(fifo_.memfifo_chip(), ring.subview(at + words.size(), kFenceWords));
  uint32_t seq = 0;
  const F emitted = c.channel.emit_fence(fence, &seq);
  if (emitted != F::Ok) [[unlikely]] return emitted;
  const uint64_t total = words.size() + fence.size();
  driver::dma_clean(c.push.view().subview(4 * at, 4 * total));
  const F submitted = c.channel.submit(*bar0_, *time_, c.push_va + 4 * at, static_cast<uint32_t>(total), false, false);
  if (submitted != F::Ok) [[unlikely]] return submitted;
  c.push_tail = 4 * (at + total);
  *sequence = seq;
  return F::Ok;
}

NvTuringFifoStatus NvTuringHost::wait(NvTuringHostChannel& c, uint32_t sequence, uint64_t timeout_us) {
  if (!c.used) [[unlikely]] return F::BadArgument;
  return c.channel.wait_fence(*time_, sequence, timeout_us);
}

uint32_t NvTuringHost::channels() const {
  uint32_t n = 0;
  for (const NvTuringHostChannel& c : channels_) n += c.used;
  return n;
}

NvTuringHostCounts NvTuringHost::counts() const {
  NvTuringHostCounts c;
  c.faults = __atomic_load_n(&faults_, __ATOMIC_RELAXED);
  c.ifb_faults = __atomic_load_n(&ifb_faults_, __ATOMIC_RELAXED);
  c.bar_rebinds = __atomic_load_n(&bar_rebinds_, __ATOMIC_RELAXED);
  c.channels_killed = __atomic_load_n(&channels_killed_, __ATOMIC_RELAXED);
  c.engines_to_reinit = __atomic_load_n(&engines_to_reinit_, __ATOMIC_RELAXED);
  return c;
}

// ---- Faults and recovery ----

void NvTuringHost::fault(const NvTuringFault& f) {
  __atomic_fetch_add(&faults_, 1, __ATOMIC_RELAXED);
  switch (f.action) {
    case NvTuringFaultAction::RebindBar1: __atomic_fetch_or(&rebind_, 1u, __ATOMIC_RELEASE); break;
    case NvTuringFaultAction::RebindBar2: __atomic_fetch_or(&rebind_, 2u, __ATOMIC_RELEASE); break;
    case NvTuringFaultAction::ReadIfb: __atomic_fetch_add(&ifb_faults_, 1, __ATOMIC_RELAXED); break;   // cleared by the 0x001718 read
    case NvTuringFaultAction::RecoverChannel: recovery_.fault(f); break;
  }
}

bool NvTuringHost::fault_fast(void* self, uint32_t) {
  NvTuringHost& host = *static_cast<NvTuringHost*>(self);
  (void)host.fault_.process(*host.bar0_, host, nullptr);
  return true;
}

void NvTuringHost::fault_work(void* self, uint32_t) {
  NvTuringHost& host = *static_cast<NvTuringHost*>(self);
  // 9.7 recovery: a BAR fault is fixed by binding the BAR again (its instance block still holds the space).
  const uint32_t rebind = __atomic_exchange_n(&host.rebind_, 0u, __ATOMIC_ACQ_REL);
  const uint32_t bars[] = {1, 2};
  for (const uint32_t bar : bars) {
    if ((rebind & bar) == 0) continue;
    if (host.bind_bar(bar) == M::Ok) __atomic_fetch_add(&host.bar_rebinds_, 1, __ATOMIC_RELAXED);
  }
  if (host.recovery_.has_pending()) (void)host.recovery_.run_pending();
}

void NvTuringHost::channel_killed(NvTuringChannel& channel, uint32_t causes) {
  for (NvTuringHostChannel& c : channels_) {
    if (c.used && &c.channel == &channel) c.killed_causes |= causes;
  }
  __atomic_fetch_add(&channels_killed_, 1, __ATOMIC_RELAXED);
}

void NvTuringHost::runlist_recovered(const NvTuringRunlistInfo&, uint32_t engines_reset, NvTuringFifoStatus) {
  // GR's re-initialisation after a reset (10.9 step 6) needs the FECS/GPCCS boot (B8); copy engines need none.
  __atomic_fetch_or(&engines_to_reinit_, uint64_t{engines_reset}, __ATOMIC_RELAXED);
}

}  // namespace hardware::nv_turing
