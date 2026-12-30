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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiEngineSet.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiFb.hpp"

namespace hardware::nv_fermi {

namespace {

constexpr uint64_t kPage = 0x1000;
constexpr uint64_t kBootAlign = 0x100;   // 8.1: the self-bootstrapping image is 256-byte aligned in VRAM

constexpr NvFermiEngine kFifoEngine[kNvfEngineFalcons] = {NvFermiEngine::Ce0, NvFermiEngine::Ce1, NvFermiEngine::Msvld,
                                                          NvFermiEngine::Mspdec, NvFermiEngine::Msppp};

}  // namespace

NvFermiEngine nvf_fifo_engine_of_falcon(NvFermiFalconId id) { return kFifoEngine[static_cast<uint32_t>(id) % kNvfEngineFalcons]; }

Optional<NvFermiFalconId> nvf_falcon_of_fifo_engine(NvFermiEngine engine) {
  for (uint32_t i = 0; i < kNvfEngineFalcons; ++i) {
    if (kFifoEngine[i] == engine) return static_cast<NvFermiFalconId>(i);
  }
  return Optional<NvFermiFalconId>();   // PGRAPH: not a falcon of this set
}

NvFermiEngineSet::NvFermiEngineSet(allocators::IAllocator& allocator, const NvFermiChip& chip, const NvFermiEngineFuses& fuses,
                                   driver::IRegisterSpace& bar0, driver::ITimeSource& time, NvFermiMemory& memory, NvFermiFifo& fifo)
    : allocator_(allocator), chip_(chip), fuses_(fuses), bar0_(bar0), time_(time), memory_(memory), fifo_(fifo) {}

void NvFermiEngineSet::start(const NvFermiEngineSetConfig& config) {
  for (uint32_t i = 0; i < kNvfEngineFalcons; ++i) {
    const NvFermiFalconId id = static_cast<NvFermiFalconId>(i);
    missing_[i].clear();
    if (engines_[i]) continue;   // (already up: start() twice)
    if (!nvf_falcon_present(chip_, fuses_, id)) {
      status_[i] = NvFermiStatus::Unsupported;   // not on this die (1.4) or fused off (7.2)
      continue;
    }
    NvFermiStatus status;
    if (nvf_falcon_is_video(id)) {
      status = config.firmware != nullptr ? start_video(id, *config.firmware) : NvFermiStatus::NoFirmware;
    } else {
      status = config.copy.code.empty() ? NvFermiStatus::NoFirmware : start_copy(id, config.copy);
    }
    status_[i] = status;
    if (status == NvFermiStatus::Ok) up_ |= nvf_falcon_bit(id);
  }
}

NvFermiStatus NvFermiEngineSet::start_copy(NvFermiFalconId id, const NvFermiCopyImages& images) {
  const uint32_t i = index(id);
  engines_[i] = UniquePointer<Engine>::make(allocator_, allocator_, bar0_, time_, chip_, id);
  if (!engines_[i]) [[unlikely]] return NvFermiStatus::NoSpace;
  // Both copy engines run the same image (13.1); each keeps its own copy for its restart.
  if (!engines_[i]->code.append(images.code) || !engines_[i]->data.append(images.data)) [[unlikely]] {
    release_engine(id);
    return NvFermiStatus::NoSpace;
  }
  const NvFermiStatus status = boot(id);
  if (status != NvFermiStatus::Ok) [[unlikely]] release_engine(id);
  return status;
}

NvFermiStatus NvFermiEngineSet::start_video(NvFermiFalconId id, driver::IFirmwareSource& source) {
  const uint32_t i = index(id);
  engines_[i] = UniquePointer<Engine>::make(allocator_, allocator_, bar0_, time_, chip_, id);
  if (!engines_[i]) [[unlikely]] return NvFermiStatus::NoSpace;
  Engine& e = *engines_[i];
  bool self_bootstrap = false;
  NvFermiStatus status = nvf_video_read_firmware(&source, chip_, id, e.code, e.data, &self_bootstrap, &missing_[i]);
  if (status != NvFermiStatus::Ok) {
    release_engine(id);   // NoFirmware: the ordinary case without NVIDIA's images; 13.3: the engine is not advertised
    return status;
  }
  if (self_bootstrap) {
    // 8.1: the image in VRAM, 256-byte aligned; its first page is DMAed in and loads the rest itself, so all of it stays there while the
    // engine runs (and for the restart of 10.11). The CPU writes through BAR2, so the BAR flush comes before the DMA.
    const uint64_t bytes = e.code.size();
    if (bytes == 0 || bytes > memory_.instance().bytes()) [[unlikely]] {
      release_engine(id);
      return bytes == 0 ? NvFermiStatus::BadArgument : NvFermiStatus::NoSpace;
    }
    const uint64_t rounded = (bytes + kBootAlign - 1) & ~(kBootAlign - 1);
    const Optional<NvFermiInstanceBlock> block = memory_.instance().allocate(rounded, kBootAlign, false);
    if (!block.has_value()) [[unlikely]] {
      release_engine(id);
      return NvFermiStatus::NoSpace;
    }
    const ByteView view = block.value().view;
    boot_block_[i] = block.value().vram;
    (void)view.first(bytes).copy_from(e.code.view());   // (view holds `rounded` >= bytes)
    view.subview(bytes, rounded - bytes).fill(0);
    status = nvf_bar_write_flush(bar0_, time_);
    if (status != NvFermiStatus::Ok) [[unlikely]] {
      release_engine(id);
      return status;
    }
  }
  status = boot(id);
  if (status != NvFermiStatus::Ok) [[unlikely]] release_engine(id);
  return status;
}

NvFermiStatus NvFermiEngineSet::boot(NvFermiFalconId id) {
  const uint32_t i = index(id);
  Engine& e = *engines_[i];
  return boot_block_[i] != 0 ? e.falcon.start_self_bootstrap(boot_block_[i]) : e.falcon.start(e.code.view(), e.data.view());
}

void NvFermiEngineSet::release_engine(NvFermiFalconId id) {
  const uint32_t i = index(id);
  if (boot_block_[i] != 0) (void)memory_.instance().release(boot_block_[i]);
  boot_block_[i] = 0;
  engines_[i].reset();
  up_ &= static_cast<uint8_t>(~nvf_falcon_bit(id));
}

void NvFermiEngineSet::take_down(NvFermiFalconId id, NvFermiStatus why) {
  const uint32_t i = index(id);
  if (engines_[i]) engines_[i]->falcon.stop();
  release_engine(id);
  status_[i] = why;
}

void NvFermiEngineSet::stop() {
  for (uint32_t id = 0; id < kNvfChannels; ++id) forget(id);
  for (uint32_t i = 0; i < kNvfEngineFalcons; ++i) {
    if (!engines_[i]) continue;
    engines_[i]->falcon.stop();   // 8.1 shutdown
    release_engine(static_cast<NvFermiFalconId>(i));
  }
  up_ = 0;
}

uint32_t NvFermiEngineSet::interrupt_mask() const {
  uint32_t mask = 0;
  for (uint32_t i = 0; i < kNvfEngineFalcons; ++i) {
    if ((up_ & (1u << i)) != 0) mask |= nvf_falcon_info(static_cast<NvFermiFalconId>(i)).pmc_interrupt;
  }
  return mask;
}

// ---- Contexts (13.3) ----

NvFermiStatus NvFermiEngineSet::attach_one(uint32_t id, NvFermiFalconId falcon, uint64_t* vram, uint64_t* va) {
  NvFermiVm* vm = fifo_.channel_vm(id);
  if (vm == nullptr) [[unlikely]] return NvFermiStatus::BadArgument;
  // A zeroed object in instance memory (the firmware saves its state into the first 256 bytes), its own 4 KiB page.
  const Optional<NvFermiInstanceBlock> block = memory_.instance().allocate(kNvfEngineContextBytes, kPage, true);
  if (!block.has_value()) [[unlikely]] return NvFermiStatus::NoSpace;
  const Optional<uint64_t> at = fifo_.allocate_va(id, kNvfEngineContextBytes, kPage);
  if (!at.has_value()) [[unlikely]] {
    (void)memory_.instance().release(block.value().vram);
    return NvFermiStatus::NoSpace;
  }
  NvFermiMapping mapping;
  mapping.va = at.value();
  mapping.bytes = kNvfEngineContextBytes;
  mapping.aperture = nv_memfifo::NvMemFifoAperture::Vram;
  mapping.physical = block.value().vram;
  mapping.page_shift = 12;   // 13.3: 4 KiB pages
  mapping.kind = 0;          // pitch, uncompressed
  mapping.privileged = true; // only the engine's firmware touches it (as the PGRAPH image: user methods keep away)
  NvFermiMapped mapped;
  NvFermiStatus status = memory_.map(*vm, mapping, &mapped);
  if (status == NvFermiStatus::Ok) {
    // RAMFC = VA | 4, low word then high word, then the BAR flush (which also pushes the zeroed object to VRAM).
    status = fifo_.bind_engine_context(id, nvf_fifo_engine_of_falcon(falcon), at.value());
    if (status != NvFermiStatus::Ok) [[unlikely]] (void)memory_.unmap(*vm, at.value(), kNvfEngineContextBytes, mapped);
  }
  if (status != NvFermiStatus::Ok) [[unlikely]] {
    (void)fifo_.release_va(id, at.value());
    (void)memory_.instance().release(block.value().vram);
    return status;
  }
  *vram = block.value().vram;
  *va = at.value();
  return NvFermiStatus::Ok;
}

NvFermiStatus NvFermiEngineSet::attach(uint32_t id, uint8_t engines) {
  if (engines == 0) return NvFermiStatus::Ok;
  if ((engines & ~(kNvfFalconCopyBits | kNvfFalconVideoBits)) != 0 || id >= kNvfChannels) [[unlikely]] return NvFermiStatus::BadArgument;
  if ((engines & ~up_) != 0) [[unlikely]] return NvFermiStatus::Unsupported;
  if (fifo_.channel_state(id) != NvFermiChannelState::Live || (channels_[id].engines & engines) != 0) [[unlikely]] {
    return NvFermiStatus::BadArgument;
  }
  ChannelContexts& c = channels_[id];
  uint8_t made = 0;
  NvFermiStatus status = NvFermiStatus::Ok;
  for (uint32_t i = 0; i < kNvfEngineFalcons && status == NvFermiStatus::Ok; ++i) {
    if ((engines & (1u << i)) == 0) continue;
    status = attach_one(id, static_cast<NvFermiFalconId>(i), &c.vram[i], &c.va[i]);
    if (status == NvFermiStatus::Ok) made |= static_cast<uint8_t>(1u << i);
  }
  if (status != NvFermiStatus::Ok) [[unlikely]] {
    // Undo this call's contexts: the RAMFC pointer cleared, the mapping, the VA and the object given back.
    NvFermiVm* vm = fifo_.channel_vm(id);
    for (uint32_t i = 0; i < kNvfEngineFalcons; ++i) {
      if ((made & (1u << i)) == 0) continue;
      (void)fifo_.unbind_engine_context(id, nvf_fifo_engine_of_falcon(static_cast<NvFermiFalconId>(i)));
      if (vm != nullptr) (void)memory_.unmap(*vm, c.va[i], kNvfEngineContextBytes, NvFermiMapped{});
      (void)fifo_.release_va(id, c.va[i]);
      (void)memory_.instance().release(c.vram[i]);
      c.vram[i] = c.va[i] = 0;
    }
    return status;
  }
  c.engines |= made;
  live_contexts_ += static_cast<uint32_t>(__builtin_popcount(made));
  return NvFermiStatus::Ok;
}

void NvFermiEngineSet::forget(uint32_t id) {
  if (id >= kNvfChannels || channels_[id].engines == 0) return;
  ChannelContexts& c = channels_[id];
  for (uint32_t i = 0; i < kNvfEngineFalcons; ++i) {
    if ((c.engines & (1u << i)) == 0) continue;
    (void)memory_.instance().release(c.vram[i]);
    --live_contexts_;
  }
  c = ChannelContexts{};
}

uint64_t NvFermiEngineSet::context_vram(uint32_t id, NvFermiFalconId falcon) const {
  const uint32_t i = index(falcon);
  return id < kNvfChannels && (channels_[id].engines & (1u << i)) != 0 ? channels_[id].vram[i] : 0;
}

uint64_t NvFermiEngineSet::context_va(uint32_t id, NvFermiFalconId falcon) const {
  const uint32_t i = index(falcon);
  return id < kNvfChannels && (channels_[id].engines & (1u << i)) != 0 ? channels_[id].va[i] : 0;
}

// ---- Interrupts (14.2) and recovery (10.11) ----

NvFermiEngineInterrupt NvFermiEngineSet::interrupt(NvFermiFalconId id) {
  NvFermiEngineInterrupt r;
  r.id = id;
  const uint32_t i = index(id);
  if (!engines_[i]) return r;   // (not armed while down)
  const NvFermiFalconInfo& info = nvf_falcon_info(id);
  if (bar0_.read32(info.base + reg::kFalconIntrStatus) == 0xffffffffu) [[unlikely]] {
    r.device_lost = true;   // the deferred work finds the GPU gone through PMC as well
    return r;
  }
  if (!nvf_falcon_is_video(id)) {
    (void)nvf_ce_interrupt(bar0_, info.instance, &r.ce);   // (instance is 0 or 1)
    r.pending = r.ce.pending;
    r.halted = r.ce.halt;
    r.error = r.ce.error;
    if (r.ce.channel_error) {
      // 8.5 / 10.11: the faulting channel is killed with this engine reset.
      const Optional<uint32_t> channel = fifo_.channel_of_instance(r.ce.channel_instance);
      if (channel.has_value()) {
        fifo_.queue_recovery(channel.value(), 1u << static_cast<uint32_t>(nvf_fifo_engine_of_falcon(id)));
        r.channel_queued = true;
        r.channel = channel.value();
      }
    }
  } else {
    // The video firmware defines its bits (8.5); only the halt has a meaning the host acts on.
    r.pending = nvf_falcon_pending(bar0_, info.base);
    r.halted = (r.pending & kNvfFalconHalt) != 0;
    if (r.pending != 0) bar0_.write32(info.base + reg::kFalconIntrAck, r.pending);
  }
  if (r.halted) take_down(id, NvFermiStatus::DeviceError);   // nothing serves the engine's channels any more
  return r;
}

bool NvFermiEngineSet::reinit(NvFermiFalconId id) {
  const uint32_t i = index(id);
  if (!engines_[i]) return false;
  // The PMC pulse cleared the falcon; the loader's own state is reset and the kept images go in again.
  engines_[i]->falcon.stop();
  ++restarts_;
  const NvFermiStatus status = boot(id);
  if (status != NvFermiStatus::Ok) [[unlikely]] {
    take_down(id, status);
    return false;
  }
  return true;
}

}  // namespace hardware::nv_fermi
