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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiFifo.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoMmu.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoRunlist.hpp"

namespace hardware::nv_fermi {
namespace nvmf = hardware::nv_memfifo;
namespace {

using A = nvmf::NvMemFifoAperture;
using W = nvmf::NvMemFifoWait;

// PFIFO (5.3).
constexpr uint32_t kIntr = 0x002100;
constexpr uint32_t kIntrEnable = 0x002140;
constexpr uint32_t kRunlistBase = 0x002270;
constexpr uint32_t kRunlistSubmit = 0x002274;
constexpr uint32_t kRunlistStatus = 0x00227c;
constexpr uint32_t kRunlistPending = 1u << 20;
constexpr uint32_t kBindError = 0x00252c;
constexpr uint32_t kSchedError = 0x00254c;
constexpr uint32_t kChswError = 0x00256c;
constexpr uint32_t kLbError = 0x00258c;
constexpr uint32_t kFaultPending = 0x00259c;
constexpr uint32_t kPbdmaPending = 0x0025a0;
constexpr uint32_t kEnginePending = 0x0025a4;
constexpr uint32_t kEngineIntr = 0x0025a8;
constexpr uint32_t kEngineIntrEnable = 0x002628;
constexpr uint32_t kFaultState = 0x00262c;
constexpr uint32_t kRunlistBlock = 0x002630;
constexpr uint32_t kEngineStatus = 0x002640;
constexpr uint32_t kRunlistIntr = 0x002a00;
constexpr uint32_t kRunlistUpdateDone = 1u << 28;
constexpr uint32_t kFaultTrigger = 0x002a30;
constexpr uint32_t kFaultForced = 0x00000100u;

// PFIFO interrupt bits (14.3).
constexpr uint32_t kBitBind = 1u << 0, kBitPio = 1u << 4, kBitSched = 1u << 8, kBitChsw = 1u << 16, kBitFbFlush = 1u << 23,
                   kBitLb = 1u << 24, kBitDropped = 1u << 27, kBitMmu = 1u << 28, kBitPbdma = 1u << 29, kBitRunlist = 1u << 30,
                   kBitEngine = 1u << 31;
constexpr uint32_t kKnownBits = kBitBind | kBitPio | kBitSched | kBitChsw | kBitFbFlush | kBitLb | kBitDropped | kBitMmu | kBitPbdma |
                                kBitRunlist | kBitEngine;
constexpr uint32_t kSchedCtxswTimeout = 0x0a;

// Engine status (10.8).
constexpr uint32_t kStatusBusy = 1u << 28;
constexpr uint32_t kStatusSwitchPending = (1u << 14) | (1u << 12);
constexpr uint32_t kStatusChannel = 0x7f;

// PBDMA (10.7).
constexpr uint32_t kPbdmaBase = 0x040000;
constexpr uint32_t kPbdmaStride = 0x2000;
constexpr uint32_t kPbdmaMethod = 0x0c0;
constexpr uint32_t kPbdmaData = 0x0c4;
constexpr uint32_t kPbdmaIntr = 0x108;
constexpr uint32_t kPbdmaIntrEnable = 0x10c;
constexpr uint32_t kPbdmaChannel = 0x120;

// The software object (10.9).
constexpr uint32_t kPeephole = 0x001718;
constexpr uint32_t kVblankAddressHigh = 0x06000c;
constexpr uint32_t kVblankAddressLow = 0x060010;
constexpr uint32_t kVblankValue = 0x060014;
constexpr uint32_t kMpPerfmonControl = 0x419e00;
constexpr uint32_t kMpWarpTrapEnable = 0x419e44;
constexpr uint32_t kMp419eac = 0x419eac;
constexpr uint32_t kHeads = 4;

constexpr uint32_t kRunlistHalfBytes = 0x1000;
constexpr uint64_t kVaStart = 0x100000;          // the first MiB of every channel space stays unmapped (a null pointer faults)
constexpr uint32_t kNonStallInterrupt = 0x0020;   // host method (10.6), sent as an immediate with data 0
constexpr uint32_t kFenceTailWords = 6;          // SEMAPHOREA-D (header + 4) and NON_STALL_INTERRUPT (immediate)
constexpr uint64_t k40Bits = uint64_t{1} << 40;
constexpr uint64_t kFifoPollUs = 100;            // the long waits of this file (10 s runlist, 2 s for room) poll every 100 us

constexpr bool power_of_two(uint64_t v) { return v != 0 && (v & (v - 1)) == 0; }

constexpr NvFermiFifoEngineInfo kEngines[kNvfFifoEngines] = {
    {"PGRAPH", 0x00, 0, NvFermiUnit::Pgraph, nvmf::NvMemFifoContextEngine::Gr, 0},
    {"MSPDEC", 0x14, 1, NvFermiUnit::Mspdec, nvmf::NvMemFifoContextEngine::Mspdec, 0},
    {"MSPPP", 0x11, 1, NvFermiUnit::Msppp, nvmf::NvMemFifoContextEngine::Msppp, 0},
    {"MSVLD", 0x10, 1, NvFermiUnit::Msvld, nvmf::NvMemFifoContextEngine::Msvld, 0},
    {"CE0", 0x15, 2, NvFermiUnit::Ce0, nvmf::NvMemFifoContextEngine::Ce, 0},
    {"CE1", 0x16, 1, NvFermiUnit::Ce1, nvmf::NvMemFifoContextEngine::Ce, 1},
};

}  // namespace

// ---- Tables ----

const NvFermiFifoEngineInfo& nvf_fifo_engine(NvFermiEngine engine) {
  const uint32_t index = static_cast<uint32_t>(engine);
  return kEngines[index < kNvfFifoEngines ? index : 0];
}

Optional<NvFermiEngine> nvf_fifo_engine_of_fault(uint32_t fault_id) {
  for (uint32_t e = 0; e < kNvfFifoEngines; ++e) {
    if (kEngines[e].fault_id == fault_id) return static_cast<NvFermiEngine>(e);
  }
  return {};
}

bool nvf_fifo_engine_present(const NvFermiChip& chip, NvFermiEngine engine) {
  switch (engine) {
    case NvFermiEngine::Ce0: return chip.has_copy_engine(0);
    case NvFermiEngine::Ce1: return chip.has_copy_engine(1);
    default: return static_cast<uint32_t>(engine) < kNvfFifoEngines;
  }
}

const char* nvf_mmu_fault_unit_name(uint32_t unit) {
  switch (unit) {
    case 0x00: return "PGRAPH";
    case 0x03: return "PEEPHOLE";
    case 0x04: return "BAR1";
    case 0x05: return "BAR3";
    case 0x07: return "PFIFO";
    case 0x10: return "PMSVLD";
    case 0x11: return "PMSPPP";
    case 0x13: return "PCOUNTER";
    case 0x14: return "PMSPDEC";
    case 0x15: return "PCE0";
    case 0x16: return "PCE1";
    case 0x17: return "PMU";
    default: return "UNKNOWN";
  }
}

const char* nvf_mmu_fault_reason_name(uint32_t reason) {
  switch (reason) {
    case 0x00: return "PT_NOT_PRESENT";
    case 0x01: return "PT_TOO_SHORT";
    case 0x02: return "PAGE_NOT_PRESENT";
    case 0x03: return "VM_LIMIT_EXCEEDED";
    case 0x04: return "NO_CHANNEL";
    case 0x05: return "PAGE_SYSTEM_ONLY";
    case 0x06: return "PAGE_READ_ONLY";
    case 0x0a: return "COMPRESSED_SYSRAM";
    case 0x0c: return "INVALID_STORAGE_TYPE";
    default: return "UNKNOWN";
  }
}

const char* nvf_mmu_fault_client_name(bool hub, uint32_t client) {
  if (hub) {
    switch (client) {
      case 0x01: return "PCOPY0";
      case 0x02: return "PCOPY1";
      case 0x04: return "DISPATCH";
      case 0x05: return "CTXCTL";
      case 0x06: return "PFIFO";
      case 0x07: return "BAR_READ";
      case 0x08: return "BAR_WRITE";
      case 0x0b: return "PVP";
      case 0x0c: return "PMSPPP";
      case 0x0d: return "PMSVLD";
      case 0x11: return "PCOUNTER";
      case 0x12: return "PMU";
      case 0x14: return "CCACHE";
      case 0x15: return "CCACHE_POST";
      default: return "UNKNOWN";
    }
  }
  switch (client) {
    case 0x01: return "TEX";
    case 0x0c: return "ESETUP";
    case 0x0e: return "CTXCTL";
    case 0x0f: return "PROP";
    default: return "UNKNOWN";
  }
}

const char* nvf_pfifo_intr_name(uint32_t bit) {
  switch (bit) {
    case 0: return "BIND_ERROR";
    case 4: return "PIO_ERROR";
    case 8: return "SCHED_ERROR";
    case 16: return "CHSW_ERROR";
    case 23: return "FB_FLUSH_TIMEOUT";
    case 24: return "LB_ERROR";
    case 27: return "DROPPED_MMU_FAULT";
    case 28: return "MMU_FAULT";
    case 29: return "PBDMA";
    case 30: return "RUNLIST";
    case 31: return "ENGINE";
    default: return nullptr;
  }
}

const char* nvf_bind_error_name(uint32_t code) {
  switch (code) {
    case 0x01: return "CHANNEL_IN_USE";
    case 0x02: return "NO_POLL";
    case 0x03: return "CHANNEL_ACTIVE";
    case 0x04: return "CHANNEL_PENDING";
    case 0x05: return "NO_ENGINE";
    case 0x06: return "INVALID_TARGET";
    case 0x0b: return "CHANNEL_RUNNABLE";
    default: return nullptr;
  }
}

const char* nvf_sched_error_name(uint32_t code) {
  switch (code) {
    case 0x01: return "INACTIVE_CHANNEL";
    case 0x0a: return "CTXSW_TIMEOUT";
    default: return nullptr;
  }
}

// ---- NvFermiFifo ----

NvFermiFifo::NvFermiFifo(allocators::IAllocator& allocator, const NvFermiChip& chip, driver::IRegisterSpace& bar0,
                         driver::IRegisterSpace& bar1, driver::ITimeSource& time, NvFermiMemory& memory, INvFermiEngineRecovery& recovery)
    : allocator_(allocator), chip_(chip), bar0_(bar0), bar1_(bar1), time_(time), memory_(memory), recovery_(recovery) {
  if (!nvf_memfifo_chip(chip_, &mchip_)) [[unlikely]] mchip_ = nvmf::NvMemFifoChip{};
}

ArrayView<uint32_t> NvFermiFifo::words_of(const driver::DmaBuffer& buffer) const {
  // DmaBuffer blocks are at least cache-line aligned and a whole number of cache lines long: the cast cannot fail.
  return buffer.view().cast<uint32_t>();
}

driver::RegisterWindow NvFermiFifo::userd(uint32_t id) { return driver::RegisterWindow(bar1_, userd_bar1_ + uint64_t{id} * kNvfUserdBytes, kNvfUserdBytes); }

nvmf::NvMemFifoChannelRef NvFermiFifo::ref(uint32_t id) const {
  nvmf::NvMemFifoChannelRef r;
  r.id = id;
  r.instance = channels_[id] ? channels_[id]->block.vram : 0;
  r.aperture = A::Vram;
  return r;
}

NvFermiFifo::Channel* NvFermiFifo::live(uint32_t id) {
  if (id >= kNvfChannels || states_[id] != NvFermiChannelState::Live || !channels_[id]) [[unlikely]] return nullptr;
  return channels_[id].get();
}

NvFermiStatus NvFermiFifo::start(const NvFermiFifoConfig& config) {
  if (ready_) [[unlikely]] return NvFermiStatus::BadArgument;
  if (!mchip_.known() || !memory_.ready()) [[unlikely]] return NvFermiStatus::NotFermi;
  if ((config.userd_bar1 & 0xfff) != 0) [[unlikely]] return NvFermiStatus::BadArgument;
  constexpr uint64_t kUserdArray = uint64_t{kNvfChannels} * kNvfUserdBytes;

  nvmf::NvMemFifoVramRequest request;
  request.bytes = kUserdArray;
  request.page_bytes = 0x1000;
  const Optional<nvmf::NvMemFifoVramBlock> userd = memory_.allocate_vram(request);
  if (!userd.has_value()) [[unlikely]] return NvFermiStatus::NoSpace;
  userd_vram_ = userd.value().address;
  userd_allocated_ = true;
  userd_bar1_ = config.userd_bar1;

  NvFermiMapping mapping;
  mapping.va = config.userd_bar1;
  mapping.bytes = kUserdArray;
  mapping.aperture = A::Vram;
  mapping.physical = userd_vram_;
  mapping.page_shift = 12;
  mapping.kind = 0;
  NvFermiStatus status = memory_.map(memory_.bar1(), mapping, &userd_mapped_info_);
  if (status != NvFermiStatus::Ok) [[unlikely]] {
    stop();
    return status;
  }
  userd_mapped_ = true;

  if (!runlist_.allocate(allocator_, 2 * kRunlistHalfBytes, 0x1000) || !fences_.allocate(allocator_, kNvfChannels * kNvfFenceSlotBytes, 0x1000) ||
      runlist_.bus() >= k40Bits || fences_.bus() >= k40Bits) [[unlikely]] {
    stop();
    return NvFermiStatus::NoSpace;
  }
  runlist_current_ = 1;

  status = nvf_status_of(nvmf::nvmf_gf100_fifo_init(mchip_, bar0_, config.userd_bar1, &pbdmas_));
  if (status != NvFermiStatus::Ok) [[unlikely]] {
    stop();
    return status;
  }
  ready_ = true;
  return NvFermiStatus::Ok;
}

void NvFermiFifo::stop() {
  bool any_live = false;
  for (uint32_t id = 0; id < kNvfChannels; ++id) {
    if (states_[id] == NvFermiChannelState::Free) continue;
    if (states_[id] == NvFermiChannelState::Live) {
      (void)nvmf::nvmf_channel_disable(mchip_, bar0_, ref(id));
      any_live = true;
    }
    states_[id] = NvFermiChannelState::Dead;
  }
  if (ready_) {
    bar0_.write32(kIntrEnable, 0);
    if (any_live) (void)commit_runlist();   // every channel is dead now: the runlist becomes empty
  }
  for (uint32_t id = 0; id < kNvfChannels; ++id) {
    if (states_[id] == NvFermiChannelState::Free) continue;
    (void)nvmf::nvmf_channel_unbind(mchip_, bar0_, ref(id));
    fail_fences(*channels_[id]);
    release_channel(id);
  }
  if (userd_mapped_) {
    (void)memory_.unmap(memory_.bar1(), userd_bar1_, uint64_t{kNvfChannels} * kNvfUserdBytes, userd_mapped_info_);
    userd_mapped_ = false;
  }
  if (userd_allocated_) {
    (void)memory_.release_vram(userd_vram_);
    userd_allocated_ = false;
  }
  runlist_.release();
  fences_.release();
  for (uint32_t& word : kill_) word = 0;
  reset_engines_ = 0;
  forced_engines_ = 0;
  pbdmas_ = nvmf::NvMemFifoPbdmas{};
  ready_ = false;
}

// ---- Runlist (10.8) ----

NvFermiStatus NvFermiFifo::write_runlist(uint32_t* count) {
  const uint32_t next = runlist_current_ ^ 1;
  const ByteView half = runlist_.view().subview(uint64_t{next} * kRunlistHalfBytes, kRunlistHalfBytes);
  uint32_t n = 0;
  for (uint32_t id = 0; id < kNvfChannels; ++id) {
    if (states_[id] != NvFermiChannelState::Live) continue;
    nvmf::NvMemFifoRunlistItem item;
    item.id = id;
    if (!nvmf::nvmf_runlist_entry(mchip_, item, half.subview(uint64_t{n} * 8, 8))) [[unlikely]] return NvFermiStatus::BadArgument;
    ++n;
  }
  runlist_.clean();
  const uint64_t address = runlist_.bus() + uint64_t{next} * kRunlistHalfBytes;
  bar0_.write32(kRunlistBase, (3u << 28) | static_cast<uint32_t>(address >> 12));   // target 3: non-coherent system memory
  bar0_.write32(kRunlistSubmit, 0x01f00000u | n);
  runlist_current_ = next;
  *count = n;
  return NvFermiStatus::Ok;
}

NvFermiStatus NvFermiFifo::wait_runlist() {
  return bar0_.poll32(kRunlistStatus, kRunlistPending, 0, time_, kNvfRunlistWaitUs, kFifoPollUs) ? NvFermiStatus::Ok
                                                                                                         : NvFermiStatus::Timeout;
}

NvFermiStatus NvFermiFifo::commit_runlist() {
  if (!runlist_.view().data()) [[unlikely]] return NvFermiStatus::BadArgument;
  uint32_t count = 0;
  const NvFermiStatus status = write_runlist(&count);
  if (status != NvFermiStatus::Ok) [[unlikely]] return status;
  return wait_runlist();
}

void NvFermiFifo::block_engines(uint32_t engines) { (void)bar0_.update32(kRunlistBlock, engines, engines); }
void NvFermiFifo::unblock_engines(uint32_t engines) { (void)bar0_.update32(kRunlistBlock, engines, 0); }

NvFermiStatus NvFermiFifo::preempt(uint32_t id) {
  if (id >= kNvfChannels || states_[id] == NvFermiChannelState::Free) [[unlikely]] return NvFermiStatus::BadArgument;
  return nvf_status_of(nvmf::nvmf_channel_preempt(mchip_, bar0_, time_, ref(id), false, 0));
}

uint32_t NvFermiFifo::engine_status(NvFermiEngine engine) { return bar0_.read32(kEngineStatus + 4 * static_cast<uint32_t>(engine)); }

// ---- Channels (10.3, 10.4) ----

NvFermiStatus NvFermiFifo::map_buffer(Channel& channel, const driver::DmaBuffer& buffer, uint64_t* va, NvFermiMapped* mapped) {
  if (buffer.bus() >= k40Bits || buffer.size() > k40Bits - buffer.bus()) [[unlikely]] return NvFermiStatus::BadArgument;
  const Optional<uint64_t> at = channel.va.allocate(buffer.size(), 0x1000);
  if (!at.has_value()) [[unlikely]] return NvFermiStatus::NoSpace;
  NvFermiMapping mapping;
  mapping.va = at.value();
  mapping.bytes = buffer.size();
  mapping.aperture = A::SystemCoherent;
  mapping.physical = buffer.bus();
  mapping.page_shift = 12;
  mapping.kind = 0;
  const NvFermiStatus status = memory_.map(channel.vm, mapping, mapped);
  if (status != NvFermiStatus::Ok) [[unlikely]] {
    (void)channel.va.release(at.value());
    return status;
  }
  *va = at.value();
  return NvFermiStatus::Ok;
}

NvFermiStatus NvFermiFifo::build_channel(Channel& ch, uint32_t id, const NvFermiChannelConfig& config) {
  const Optional<NvFermiInstanceBlock> block = memory_.instance().allocate(NvFermiMemory::kBlockBytes, NvFermiMemory::kBlockBytes, true);
  if (!block.has_value()) [[unlikely]] return NvFermiStatus::NoSpace;
  ch.block = block.value();
  NvFermiStatus status = memory_.create_vm(ch.vm, config.vm_bytes);
  if (status != NvFermiStatus::Ok) [[unlikely]] return status;
  if (!ch.va.reset(kVaStart, config.vm_bytes - kVaStart)) [[unlikely]] return NvFermiStatus::NoSpace;

  if (!ch.gpfifo.allocate(allocator_, uint64_t{config.gpfifo_entries} * 8, 0x1000) ||
      !ch.push.allocate(allocator_, config.push_bytes, 0x1000)) [[unlikely]] {
    return NvFermiStatus::NoSpace;
  }
  status = map_buffer(ch, ch.gpfifo, &ch.gpfifo_va, &ch.gpfifo_mapped);
  if (status != NvFermiStatus::Ok) [[unlikely]] return status;
  ch.gpfifo_mapped_ok = true;
  status = map_buffer(ch, ch.push, &ch.push_va, &ch.push_mapped);
  if (status != NvFermiStatus::Ok) [[unlikely]] return status;
  ch.push_mapped_ok = true;
  status = map_buffer(ch, fences_, &ch.fence_va, &ch.fence_mapped);
  if (status != NvFermiStatus::Ok) [[unlikely]] return status;
  ch.fence_mapped_ok = true;
  ch.gpfifo_entries = config.gpfifo_entries;
  ch.push_words = config.push_bytes / 4;
  ch.software = config.software_object;

  // RAMFC (10.3) with this channel's USERD slot (10.4), then the page directory words 0x200-0x20c.
  nvmf::NvMemFifoRamfc ramfc;
  ramfc.gpfifo.address = ch.gpfifo_va;
  ramfc.gpfifo.entries = config.gpfifo_entries;
  ramfc.userd = userd_vram_ + uint64_t{id} * kNvfUserdBytes;
  ramfc.userd_aperture = A::Vram;
  const Optional<nvmf::NvMemFifoPdb> pdb = ch.vm.space.pdb();
  if (!pdb.has_value() || !nvmf::nvmf_ramfc(mchip_, ch.block.view, ramfc) || !nvmf::nvmf_bind_instance_pdb(mchip_, ch.block.view, pdb.value()))
      [[unlikely]] {
    return NvFermiStatus::BadArgument;
  }
  // The host clears the USERD words when the channel is created (10.4).
  driver::RegisterWindow slot = userd(id);
  for (uint32_t offset = nvmf::kNvmfUserdPut; offset <= nvmf::kNvmfUserdGetHi; offset += 4) slot.write32(offset, 0);
  slot.write32(nvmf::kNvmfUserdGpGet, 0);
  slot.write32(nvmf::kNvmfUserdGpPut, 0);
  // The block went through BAR2 and USERD through BAR1: both must reach VRAM before PFIFO reads them.
  status = nvf_bar_write_flush(bar0_, time_);
  if (status != NvFermiStatus::Ok) [[unlikely]] return status;

  ch.ring = nvmf::NvMemFifoGpfifoRing(mchip_, words_of(ch.gpfifo), config.gpfifo_entries);
  if (!ch.ring.init()) [[unlikely]] return NvFermiStatus::BadArgument;
  return NvFermiStatus::Ok;
}

void NvFermiFifo::release_channel(uint32_t id) {
  Channel* ch = channels_[id].get();
  if (ch) {
    if (ch->fence_mapped_ok) (void)memory_.unmap(ch->vm, ch->fence_va, fences_.size(), ch->fence_mapped);
    if (ch->push_mapped_ok) (void)memory_.unmap(ch->vm, ch->push_va, ch->push.size(), ch->push_mapped);
    if (ch->gpfifo_mapped_ok) (void)memory_.unmap(ch->vm, ch->gpfifo_va, ch->gpfifo.size(), ch->gpfifo_mapped);
    ch->vm.space.shutdown();
    if (ch->block.view.data()) (void)memory_.instance().release(ch->block.vram);
  }
  channels_[id] = UniquePointer<Channel>();
  states_[id] = NvFermiChannelState::Free;
  kill_[id / 32] &= ~(1u << (id % 32));
}

NvFermiStatus NvFermiFifo::create_channel(const NvFermiChannelConfig& config, uint32_t* id) {
  if (!ready_) [[unlikely]] return NvFermiStatus::BadArgument;
  if (config.gpfifo_entries < 16 || config.gpfifo_entries > kNvfMaxGpfifoEntries || !power_of_two(config.gpfifo_entries) ||
      config.push_bytes < 0x1000 || (config.push_bytes & 0xfff) != 0 || config.vm_bytes <= 2 * kVaStart || config.vm_bytes > k40Bits ||
      (config.vm_bytes & 0xfff) != 0) [[unlikely]] {
    return NvFermiStatus::BadArgument;
  }
  uint32_t chosen = kNvfChannels;
  for (uint32_t c = 0; c < kNvfChannels; ++c) {
    if (states_[c] == NvFermiChannelState::Free) {
      chosen = c;
      break;
    }
  }
  if (chosen == kNvfChannels) [[unlikely]] return NvFermiStatus::NoSpace;
  channels_[chosen] = UniquePointer<Channel>::make(allocator_, allocator_, memory_.instance_tables(), mchip_);
  if (!channels_[chosen]) [[unlikely]] return NvFermiStatus::NoSpace;
  NvFermiStatus status = build_channel(*channels_[chosen], chosen, config);
  if (status != NvFermiStatus::Ok) [[unlikely]] {
    release_channel(chosen);
    return status;
  }
  // Bind, enable and schedule (10.8).
  status = nvf_status_of(nvmf::nvmf_channel_bind(mchip_, bar0_, ref(chosen)));
  if (status == NvFermiStatus::Ok) status = nvf_status_of(nvmf::nvmf_channel_enable(mchip_, bar0_, ref(chosen)));
  if (status != NvFermiStatus::Ok) [[unlikely]] {
    (void)nvmf::nvmf_channel_unbind(mchip_, bar0_, ref(chosen));
    release_channel(chosen);
    return status;
  }
  states_[chosen] = NvFermiChannelState::Live;
  status = commit_runlist();
  if (status != NvFermiStatus::Ok) [[unlikely]] {
    (void)nvmf::nvmf_channel_disable(mchip_, bar0_, ref(chosen));
    states_[chosen] = NvFermiChannelState::Dead;
    (void)commit_runlist();
    (void)nvmf::nvmf_channel_unbind(mchip_, bar0_, ref(chosen));
    release_channel(chosen);
    return status;
  }
  *id = chosen;
  return NvFermiStatus::Ok;
}

NvFermiStatus NvFermiFifo::destroy_channel(uint32_t id) {
  if (id >= kNvfChannels || states_[id] == NvFermiChannelState::Free) [[unlikely]] return NvFermiStatus::BadArgument;
  NvFermiStatus result = NvFermiStatus::Ok;
  if (states_[id] == NvFermiChannelState::Live) {
    (void)nvmf::nvmf_channel_disable(mchip_, bar0_, ref(id));
    result = preempt(id);
    states_[id] = NvFermiChannelState::Dead;
    const NvFermiStatus runlist = commit_runlist();
    if (result == NvFermiStatus::Ok) result = runlist;
  }
  (void)nvmf::nvmf_channel_unbind(mchip_, bar0_, ref(id));
  fail_fences(*channels_[id]);
  release_channel(id);
  return result;
}

NvFermiChannelState NvFermiFifo::channel_state(uint32_t id) const { return id < kNvfChannels ? states_[id] : NvFermiChannelState::Free; }

NvFermiVm* NvFermiFifo::channel_vm(uint32_t id) {
  if (id >= kNvfChannels || !channels_[id]) [[unlikely]] return nullptr;
  return &channels_[id]->vm;
}

uint64_t NvFermiFifo::channel_instance(uint32_t id) const { return id < kNvfChannels && channels_[id] ? channels_[id]->block.vram : 0; }

driver::FenceTimeline* NvFermiFifo::timeline(uint32_t id) {
  if (id >= kNvfChannels || !channels_[id]) [[unlikely]] return nullptr;
  return &channels_[id]->timeline;
}

Optional<uint64_t> NvFermiFifo::allocate_va(uint32_t id, uint64_t bytes, uint64_t alignment) {
  Channel* ch = live(id);
  if (!ch || bytes == 0 || !power_of_two(alignment) || alignment < 0x1000) [[unlikely]] return {};
  return ch->va.allocate(bytes, alignment);
}

bool NvFermiFifo::release_va(uint32_t id, uint64_t va) {
  if (id >= kNvfChannels || !channels_[id]) [[unlikely]] return false;
  return channels_[id]->va.release(va);
}

NvFermiStatus NvFermiFifo::bind_engine_context(uint32_t id, NvFermiEngine engine, uint64_t va) {
  Channel* ch = live(id);
  if (!ch || !nvf_fifo_engine_present(chip_, engine) || (va & 0xfff) != 0 || va >= k40Bits) [[unlikely]] return NvFermiStatus::BadArgument;
  const NvFermiFifoEngineInfo& info = nvf_fifo_engine(engine);
  const NvFermiStatus status = nvf_status_of(nvmf::nvmf_engine_context_bind(mchip_, ch->block.view, info.context, info.context_instance, va));
  if (status != NvFermiStatus::Ok) [[unlikely]] return status;
  ch->contexts |= 1u << static_cast<uint32_t>(engine);
  return nvf_bar_write_flush(bar0_, time_);
}

NvFermiStatus NvFermiFifo::unbind_engine_context(uint32_t id, NvFermiEngine engine) {
  if (id >= kNvfChannels || !channels_[id] || !nvf_fifo_engine_present(chip_, engine)) [[unlikely]] return NvFermiStatus::BadArgument;
  Channel& ch = *channels_[id];
  const NvFermiFifoEngineInfo& info = nvf_fifo_engine(engine);
  const NvFermiStatus status = nvf_status_of(nvmf::nvmf_engine_context_unbind(mchip_, ch.block.view, info.context, info.context_instance));
  if (status != NvFermiStatus::Ok) [[unlikely]] return status;
  ch.contexts &= ~(1u << static_cast<uint32_t>(engine));
  return nvf_bar_write_flush(bar0_, time_);
}

// ---- Submission and fences (10.5, 10.10) ----

void NvFermiFifo::retire(Channel& ch) {
  while (ch.inflight_count != 0) {
    const InFlight& oldest = ch.inflight[ch.inflight_head];
    if (!ch.timeline.finished(oldest.fence)) break;
    ch.inflight_head = (ch.inflight_head + 1) % kNvfMaxGpfifoEntries;
    --ch.inflight_count;
  }
  if (ch.inflight_count == 0) ch.push_head = 0;
}

void NvFermiFifo::fail_fences(Channel& ch) {
  // Every job not yet finished is signalled failed, one by one, so that a waiter on any of them sees Failed (Fence.hpp keeps the last
  // 32 failures; older ones are reported through the channel state as well).
  const uint64_t last = ch.timeline.last_created();
  for (uint64_t f = ch.timeline.last_signalled() + 1; f <= last; ++f) ch.timeline.signal(f, true);
  ch.inflight_head = ch.inflight_count = 0;
  ch.push_head = 0;
  ch.vblank_head = -1;
}

NvFermiStatus NvFermiFifo::reserve_push(Channel& ch, uint32_t words, uint32_t* start) {
  if (words == 0 || words > ch.push_words) [[unlikely]] return NvFermiStatus::NoSpace;
  const uint64_t begin = time_.now_us();
  for (;;) {
    retire(ch);
    if (ch.inflight_count < kNvfMaxGpfifoEntries) {
      if (ch.inflight_count == 0) {
        *start = 0;
        return NvFermiStatus::Ok;
      }
      const uint32_t tail = ch.inflight[ch.inflight_head].push_start;
      const uint32_t head = ch.push_head;
      if (head >= tail) {
        if (words <= ch.push_words - head) {
          *start = head;
          return NvFermiStatus::Ok;
        }
        if (words < tail) {   // wrap: the words after head stay unused until the GPU passes them
          *start = 0;
          return NvFermiStatus::Ok;
        }
      } else if (words < tail - head) {
        *start = head;
        return NvFermiStatus::Ok;
      }
    }
    if (time_.now_us() - begin >= kNvfWaitUs) [[unlikely]] return NvFermiStatus::Timeout;
    time_.delay_us(kFifoPollUs);
    update_fences();
  }
}

NvFermiStatus NvFermiFifo::submit(uint32_t id, const NvFermiSubmission& submission, uint64_t* fence) {
  Channel* ch = live(id);
  if (!ch) [[unlikely]] return NvFermiStatus::BadArgument;
  // Every user entry must be one the class carries before anything is written.
  for (const nvmf::NvMemFifoGpEntry& entry : submission.user) {
    uint32_t w0 = 0, w1 = 0;
    if (nvmf::nvmf_encode_gp_entry(mchip_, entry, &w0, &w1) != nvmf::NvMemFifoGpError::None) [[unlikely]] return NvFermiStatus::BadArgument;
  }
  if (submission.kernel.size() > ch->push_words - kFenceTailWords) [[unlikely]] return NvFermiStatus::NoSpace;
  const uint64_t entries = submission.user.size() + 1;
  if (entries > ch->gpfifo_entries - 1) [[unlikely]] return NvFermiStatus::BadArgument;
  driver::RegisterWindow slot = userd(id);
  NvFermiStatus status = nvf_status_of(ch->ring.reserve(slot, time_, static_cast<uint32_t>(entries)));
  if (status != NvFermiStatus::Ok) [[unlikely]] return status;
  const uint32_t words = static_cast<uint32_t>(submission.kernel.size()) + kFenceTailWords;
  uint32_t start = 0;
  status = reserve_push(*ch, words, &start);
  if (status != NvFermiStatus::Ok) [[unlikely]] return status;

  // Nothing can fail from here on: the fence number is taken only now.
  const uint64_t number = ch->timeline.create();
  const ArrayView<uint32_t> push = words_of(ch->push).subview(start, words);
  (void)push.first(submission.kernel.size()).copy_from(submission.kernel);
  nvmf::NvMemFifoPushWriter writer(mchip_, push.subview(submission.kernel.size()));
  const uint64_t slot_va = ch->fence_va + uint64_t{id} * kNvfFenceSlotBytes;
  const bool tail_ok = writer.semaphore(0, slot_va, static_cast<uint32_t>(number), kNvfSemaphoreRelease) &&
                       writer.immediate(0, kNonStallInterrupt, 0) &&
                       writer.size() == kFenceTailWords;
  nvmf::NvMemFifoGpEntry kernel_entry;
  kernel_entry.address = ch->push_va + uint64_t{start} * 4;
  kernel_entry.length_words = words;
  bool pushed = tail_ok;
  for (const nvmf::NvMemFifoGpEntry& entry : submission.user) pushed = pushed && ch->ring.push(entry) == nvmf::NvMemFifoGpError::None;
  pushed = pushed && ch->ring.push(kernel_entry) == nvmf::NvMemFifoGpError::None;
  if (!pushed) [[unlikely]] {
    // Cannot happen with the checks above (the sizes are fixed and the room reserved); a broken invariant kills the channel rather
    // than leaving a fence that would never signal.
    queue(id, 0);
    ch->timeline.signal(number, true);
    return NvFermiStatus::DeviceError;
  }
  ch->push.clean();
  ch->gpfifo.clean();
  InFlight& record = ch->inflight[(ch->inflight_head + ch->inflight_count) % kNvfMaxGpfifoEntries];
  record.fence = number;
  record.push_start = start;
  record.push_words = words;
  ++ch->inflight_count;
  ch->push_head = start + words;
  (void)ch->ring.kick(slot, nullptr, {});
  *fence = number;
  return NvFermiStatus::Ok;
}

NvFermiStatus NvFermiFifo::wait_on(uint32_t id, uint32_t other, uint64_t fence) {
  Channel* ch = live(id);
  if (!ch || other >= kNvfChannels || !channels_[other] || fence == 0) [[unlikely]] return NvFermiStatus::BadArgument;
  uint32_t words[5] = {};
  nvmf::NvMemFifoPushWriter writer(mchip_, ArrayView<uint32_t>(words));
  if (!writer.semaphore(0, ch->fence_va + uint64_t{other} * kNvfFenceSlotBytes, static_cast<uint32_t>(fence), kNvfSemaphoreAcquireGeq) ||
      writer.size() != 5) [[unlikely]] {
    return NvFermiStatus::BadArgument;
  }
  NvFermiSubmission submission;
  submission.kernel = ArrayView<const uint32_t>(words);
  uint64_t own = 0;
  return submit(id, submission, &own);
}

void NvFermiFifo::update_fences() {
  if (!fences_.view().data()) [[unlikely]] return;
  fences_.invalidate();
  const ArrayView<uint32_t> slots = words_of(fences_);
  for (uint32_t id = 0; id < kNvfChannels; ++id) {
    if (states_[id] != NvFermiChannelState::Live) continue;
    Channel& ch = *channels_[id];
    const uint32_t payload = __atomic_load_n(&slots[uint64_t{id} * (kNvfFenceSlotBytes / 4)], __ATOMIC_ACQUIRE);
    const uint64_t last = ch.timeline.last_signalled();
    uint64_t value = nvf_fence_extend(last, payload);
    const uint64_t created = ch.timeline.last_created();
    if (value > created) value = created;   // a garbage payload cannot finish jobs that were never sent
    if (value > last) ch.timeline.signal(value);
    retire(ch);
  }
}

driver::FenceStatus NvFermiFifo::wait_fence(uint32_t id, uint64_t fence, uint64_t timeout_us, void (*pump)(void*), void* context) {
  if (id >= kNvfChannels || !channels_[id] || fence == 0 || fence > channels_[id]->timeline.last_created()) [[unlikely]] {
    return driver::FenceStatus::Failed;
  }
  const uint64_t begin = time_.now_us();
  for (;;) {
    update_fences();
    const driver::FenceStatus status = channels_[id]->timeline.wait(fence, 0);
    if (status != driver::FenceStatus::TimedOut) return status;
    if (states_[id] != NvFermiChannelState::Live) [[unlikely]] return driver::FenceStatus::Failed;
    if (time_.now_us() - begin >= timeout_us) return driver::FenceStatus::TimedOut;
    if (pump) pump(context);
    if (!channels_[id]) [[unlikely]] return driver::FenceStatus::Failed;   // the pump destroyed it
    time_.delay_us(kFifoPollUs);
  }
}

void NvFermiFifo::set_non_stall(bool enabled) {
  if (!ready_) [[unlikely]] return;
  (void)bar0_.update32(kIntrEnable, kBitEngine, enabled ? kBitEngine : 0u);
}

// ---- Software object (10.9) ----

bool NvFermiFifo::software_method(uint32_t id, uint32_t method, uint32_t data) {
  Channel* ch = live(id);
  if (!ch || !ch->software) return false;
  switch (method) {
    case 0x0400:
      ch->vblank_address = (ch->vblank_address & 0xffffffffull) | (uint64_t{data & 0xff} << 32);
      return true;
    case 0x0404:
      ch->vblank_address = (ch->vblank_address & ~0xffffffffull) | data;
      return true;
    case 0x0408:
      ch->vblank_value = data;
      return true;
    case 0x040c:
      if (data >= kHeads || !vblank_requests_ || !vblank_requests_->request_vblank(data)) return false;
      ch->vblank_head = static_cast<int32_t>(data);
      return true;
    case 0x0600:
      bar0_.write32(kMpPerfmonControl, data);
      return true;
    case 0x0644:
      if ((data & ~0x001ffffeu) != 0) return false;
      bar0_.write32(kMpWarpTrapEnable, data);
      return true;
    case 0x06ac:
      bar0_.write32(kMp419eac, data);
      return true;
    default:
      return false;
  }
}

void NvFermiFifo::vblank(uint32_t head) {
  for (uint32_t id = 0; id < kNvfChannels; ++id) {
    Channel* ch = live(id);
    if (!ch || ch->vblank_head != static_cast<int32_t>(head)) continue;
    ch->vblank_head = -1;
    bar0_.write32(kPeephole, 0x80000000u | static_cast<uint32_t>(ch->block.vram >> 12));
    if (nvf_bar_write_flush(bar0_, time_) != NvFermiStatus::Ok) [[unlikely]] {
      queue(id, 0);   // the release cannot be made safely: the channel's waiter would hang, so it is recovered instead
      continue;
    }
    bar0_.write32(kVblankAddressHigh, static_cast<uint32_t>(ch->vblank_address >> 32));
    bar0_.write32(kVblankAddressLow, static_cast<uint32_t>(ch->vblank_address));
    bar0_.write32(kVblankValue, ch->vblank_value);
  }
}

// ---- Interrupts (14.3, 10.7, 14.5) ----

Optional<uint32_t> NvFermiFifo::channel_of_instance(uint64_t instance) const {
  if (instance == 0) return {};
  for (uint32_t id = 0; id < kNvfChannels; ++id) {
    if (states_[id] != NvFermiChannelState::Free && channels_[id] && channels_[id]->block.vram == instance) return id;
  }
  return {};
}

void NvFermiFifo::queue(uint32_t id, uint32_t engines) {
  reset_engines_ |= engines;
  if (id < kNvfChannels && states_[id] == NvFermiChannelState::Live) kill_[id / 32] |= 1u << (id % 32);
}

void NvFermiFifo::queue_recovery(uint32_t id, uint32_t engines) { queue(id, engines & ((1u << kNvfFifoEngines) - 1)); }

bool NvFermiFifo::recovery_pending() const {
  uint32_t any = reset_engines_;
  for (uint32_t word : kill_) any |= word;
  return any != 0;
}

void NvFermiFifo::pbdma_interrupt(uint32_t p, NvFermiFifoReport& report) {
  const uint32_t base = kPbdmaBase + p * kPbdmaStride;
  const uint32_t status = bar0_.read32(base + kPbdmaIntr) & bar0_.read32(base + kPbdmaIntrEnable);
  const uint32_t address = bar0_.read32(base + kPbdmaMethod);
  const uint32_t data = bar0_.read32(base + kPbdmaData);
  const uint32_t channel = bar0_.read32(base + kPbdmaChannel) & kStatusChannel;
  const uint32_t method = address & 0x3ffc;
  uint32_t show = status;
  if ((status & kNvfPbdmaEmptySubchannel) && software_method(channel, method, data)) {
    show &= ~kNvfPbdmaEmptySubchannel;
    ++report.software_methods;
  }
  if (show != 0) [[unlikely]] {
    const bool fatal = (show & kNvfPbdmaFatal) != 0;
    if (report.pbdma_error_count < NvFermiFifoReport::kPbdmaErrors) {
      NvFermiPbdmaError& e = report.pbdma_errors[report.pbdma_error_count];
      e.pbdma = p;
      e.channel = channel;
      e.status = show;
      e.method = method;
      e.subchannel = (address >> 16) & 7;
      e.data = data;
      e.fatal = fatal;
    }
    ++report.pbdma_error_count;
    if (fatal) queue(channel, 0);
  }
  if (status != 0) {
    bar0_.write32(base + kPbdmaMethod, kNvfPbdmaMethodClear);
    bar0_.write32(base + kPbdmaIntr, status);
  }
}

void NvFermiFifo::mmu_fault_unit(uint32_t unit, NvFermiFifoReport& report) {
  nvmf::NvMemFifoMmuFault fault;
  if (!nvmf::nvmf_read_fault_unit(mchip_, bar0_, unit, &fault)) [[unlikely]] return;
  fault.engine_name = nvf_mmu_fault_unit_name(unit);
  fault.reason_name = nvf_mmu_fault_reason_name(fault.reason);
  fault.client_name = nvf_mmu_fault_client_name(fault.hub, fault.client);
  fault.access_name = fault.access ? "WRITE" : "READ";
  if (report.fault_count < NvFermiFifoReport::kFaults) {
    report.faults[report.fault_count++] = fault;
  } else {
    ++report.faults_dropped;
  }
  const Optional<NvFermiEngine> engine = nvf_fifo_engine_of_fault(unit);
  if (engine.has_value()) {
    const uint32_t e = static_cast<uint32_t>(engine.value());
    const uint32_t trigger = kFaultTrigger + 4 * e;
    const uint32_t value = bar0_.read32(trigger);
    if (value != 0xffffffffu && (value & kFaultForced) != 0) {
      // The fault the context-switch timeout forced (10.11): clear the trigger, and once none is outstanding, SCHED_ERROR again.
      bar0_.write32(trigger, value & ~kFaultForced);
      forced_engines_ &= ~(1u << e);
      if (forced_engines_ == 0) (void)bar0_.update32(kIntrEnable, kBitSched, kBitSched);
    }
    Optional<uint32_t> channel = channel_of_instance(fault.instance);
    if (!channel.has_value()) channel = engine_status(engine.value()) & kStatusChannel;
    queue(channel.value(), 1u << e);
    return;
  }
  switch (unit) {
    case kNvfFaultBar1: (void)memory_.rebind_bar1(); return;
    case kNvfFaultBar3: (void)memory_.rebind_bar2(); return;
    case kNvfFaultPeephole: memory_.touch_peephole(); return;
    default: break;
  }
  const Optional<uint32_t> channel = channel_of_instance(fault.instance);
  if (channel.has_value()) queue(channel.value(), 0);
}

void NvFermiFifo::ctxsw_timeout(NvFermiFifoReport& report) {
  uint32_t engines = 0;
  for (uint32_t e = 0; e < kNvfFifoEngines; ++e) {
    if (!nvf_fifo_engine_present(chip_, static_cast<NvFermiEngine>(e))) continue;
    const uint32_t status = engine_status(static_cast<NvFermiEngine>(e));
    if (status != 0xffffffffu && (status & kStatusBusy) && (status & kStatusSwitchPending)) engines |= 1u << e;
  }
  if (engines == 0) {
    bar0_.write32(kIntr, kBitSched);
    return;
  }
  // 10.11: SCHED off, acknowledge it, then force a fault on each stuck engine.
  (void)bar0_.update32(kIntrEnable, kBitSched, 0);
  bar0_.write32(kIntr, kBitSched);
  for (uint32_t bits = engines; bits != 0; bits &= bits - 1) {
    const uint32_t e = static_cast<uint32_t>(__builtin_ctz(bits));
    bar0_.write32(kFaultTrigger + 4 * e, kFaultForced | kEngines[e].fault_id);
  }
  forced_engines_ |= engines;
  report.forced_engines = engines;
}

void NvFermiFifo::engine_interrupt(NvFermiFifoReport& report) {
  const uint32_t engines = bar0_.read32(kEnginePending);
  for (uint32_t bits = engines; bits != 0; bits &= bits - 1) {
    const uint32_t e = static_cast<uint32_t>(__builtin_ctz(bits));
    const uint32_t value = bar0_.read32(kEngineIntr + 4 * e);
    bar0_.write32(kEngineIntr + 4 * e, value);
    const uint32_t enable = bar0_.read32(kEngineIntrEnable);
    uint32_t errors = 0;
    for (uint32_t field = 0; field < 8; ++field) {
      const uint32_t nibble = (value >> (4 * field)) & 0xf & enable;
      report.non_stall |= (nibble & 1) != 0;
      errors |= nibble & ~1u;
    }
    if (errors != 0) [[unlikely]] {
      bar0_.write32(kEngineIntrEnable, enable & ~errors);
      report.engine_errors |= errors;
    }
  }
}

NvFermiFifoReport NvFermiFifo::interrupt() {
  NvFermiFifoReport r;
  const uint32_t intr = bar0_.read32(kIntr);
  if (intr == 0xffffffffu) [[unlikely]] {
    r.device_gone = true;
    return r;
  }
  r.status = intr & bar0_.read32(kIntrEnable);
  const uint32_t s = r.status;
  if (s & kBitBind) {
    r.bind_error = true;
    r.bind_code = bar0_.read32(kBindError) & 0xff;
    bar0_.write32(kIntr, kBitBind);
  }
  if (s & kBitPio) {
    r.pio_error = true;
    bar0_.write32(kIntr, kBitPio);
  }
  if (s & kBitSched) {
    r.sched_error = true;
    r.sched_code = bar0_.read32(kSchedError) & 0xff;
    if (r.sched_code == kSchedCtxswTimeout) {
      ctxsw_timeout(r);   // acknowledges the bit itself, in the order of 10.11
    } else {
      bar0_.write32(kIntr, kBitSched);
    }
  }
  if (s & kBitChsw) {
    r.chsw_error = true;
    r.chsw_detail = bar0_.read32(kChswError);
    bar0_.write32(kIntr, kBitChsw);
  }
  if (s & kBitFbFlush) {
    r.fb_flush_timeout = true;
    bar0_.write32(kIntr, kBitFbFlush);
  }
  if (s & kBitLb) {
    r.lb_error = true;
    r.lb_source = bar0_.read32(kLbError);
    bar0_.write32(kIntr, kBitLb);
  }
  if (s & kBitDropped) {
    r.dropped_fault = true;
    bar0_.write32(kIntr, kBitDropped);
  }
  if (s & kBitMmu) {
    r.fault_units = bar0_.read32(kFaultPending);
    for (uint32_t bits = r.fault_units; bits != 0; bits &= bits - 1) {
      const uint32_t unit = static_cast<uint32_t>(__builtin_ctz(bits));
      mmu_fault_unit(unit, r);
      bar0_.write32(kFaultPending, 1u << unit);
    }
  }
  if (s & kBitPbdma) {
    r.pbdmas = bar0_.read32(kPbdmaPending);
    for (uint32_t bits = r.pbdmas; bits != 0; bits &= bits - 1) {
      const uint32_t p = static_cast<uint32_t>(__builtin_ctz(bits));
      pbdma_interrupt(p, r);
      bar0_.write32(kPbdmaPending, 1u << p);
    }
  }
  if (s & kBitRunlist) {
    r.runlist_events = bar0_.read32(kRunlistIntr);
    r.runlist_errors = r.runlist_events & ~kRunlistUpdateDone;
    bar0_.write32(kRunlistIntr, r.runlist_events);
  }
  if (s & kBitEngine) engine_interrupt(r);
  r.masked = s & ~kKnownBits;
  if (r.masked != 0) [[unlikely]] {
    (void)bar0_.update32(kIntrEnable, r.masked, 0);
    bar0_.write32(kIntr, r.masked);
  }
  r.handled = s & kKnownBits;
  if (r.non_stall) update_fences();
  for (uint32_t word : kill_) r.recoveries_queued += static_cast<uint32_t>(__builtin_popcount(word));
  return r;
}

// ---- Recovery (10.11) ----

uint32_t NvFermiFifo::engines_holding(uint32_t id) {
  uint32_t engines = 0;
  for (uint32_t e = 0; e < kNvfFifoEngines; ++e) {
    if (!nvf_fifo_engine_present(chip_, static_cast<NvFermiEngine>(e))) continue;
    const uint32_t status = engine_status(static_cast<NvFermiEngine>(e));
    if (status != 0xffffffffu && (status & kStatusChannel) == id) engines |= 1u << e;
  }
  return engines;
}

NvFermiRecoveryReport NvFermiFifo::recover() {
  NvFermiRecoveryReport r;
  uint32_t engines = reset_engines_;
  uint32_t killed[kNvfChannels / 32] = {};
  for (uint32_t id = 0; id < kNvfChannels; ++id) {
    if ((kill_[id / 32] & (1u << (id % 32))) == 0 || states_[id] != NvFermiChannelState::Live) continue;
    killed[id / 32] |= 1u << (id % 32);
    engines |= engines_holding(id);   // read before the preempt moves the context out
  }
  for (uint32_t& word : kill_) word = 0;
  reset_engines_ = 0;
  uint32_t any = engines;
  for (uint32_t word : killed) any |= word;
  if (any == 0 || !ready_) return r;

  // 1. Stop scheduling the engines involved.
  block_engines(engines);
  // 2. Disable and preempt each channel; it leaves the runlist below.
  for (uint32_t id = 0; id < kNvfChannels; ++id) {
    if ((killed[id / 32] & (1u << (id % 32))) == 0) continue;
    (void)nvmf::nvmf_channel_disable(mchip_, bar0_, ref(id));
    if (preempt(id) != NvFermiStatus::Ok) [[unlikely]] r.preempt_timed_out = true;   // the engine reset below clears a hung engine
    states_[id] = NvFermiChannelState::Dead;
    ++r.channels_killed;
  }
  // 3. Reset the engines: the PMC pulse, then the engine's own initialisation.
  for (uint32_t bits = engines; bits != 0; bits &= bits - 1) {
    const uint32_t e = static_cast<uint32_t>(__builtin_ctz(bits));
    nvf_pmc_reset(bar0_, nvf_unit_enable_bit(kEngines[e].unit));
    if (recovery_.reinit_engine(static_cast<NvFermiEngine>(e))) {
      r.engines_reset |= 1u << e;
    } else {
      r.engines_failed |= 1u << e;
    }
  }
  // 4. The new runlist, the fault state cleared, unblock, then wait for the update.
  uint32_t count = 0;
  r.runlist = write_runlist(&count);
  const uint32_t fault_state = bar0_.read32(kFaultState);
  bar0_.write32(kFaultState, fault_state);
  unblock_engines(engines);
  if (r.runlist == NvFermiStatus::Ok) r.runlist = wait_runlist();
  for (uint32_t id = 0; id < kNvfChannels; ++id) {
    if ((killed[id / 32] & (1u << (id % 32))) != 0) fail_fences(*channels_[id]);
  }
  return r;
}

}  // namespace hardware::nv_fermi
