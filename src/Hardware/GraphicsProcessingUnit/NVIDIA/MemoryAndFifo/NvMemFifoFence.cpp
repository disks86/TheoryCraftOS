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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoFence.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoBits.hpp"

namespace hardware::nv_memfifo {

namespace {

using G = NvMemFifoGeneration;
using Result = NvMemFifoFenceResult;

constexpr uint32_t kSetContextDmaSemaphore = 0x0060;   // 10.8: the semaphore DMA object (G84: the VM DMA object)
constexpr uint32_t kClassGb100 = 0xc96f;               // Blackwell: SEM_EXECUTE keeps ACQUIRE/RELEASE only
constexpr uint64_t kPollUs = 10;
// The longest group appended here: SET_CONTEXT_DMA_SEMAPHORE (2) + SEMAPHOREA-D (5) + NON_STALL_INTERRUPT (2), or two DMA-object
// semaphores (10), or SEM_EXECUTE (6) + MEM_OP (5) + NON_STALL_INTERRUPT (2).
constexpr uint32_t kScratchWords = 16;

// Appends what `fill` writes as one group: a dry run into a scratch buffer tells a bad argument (the class refuses the command) from a
// pushbuffer that is too full, and only then is the group written for real. A failed writer is not written to.
template <typename Fill>
Result append_whole(const NvMemFifoChip& chip, NvMemFifoPushWriter& push, Fill&& fill) {
  if (push.failed()) [[unlikely]] return Result::BadArgument;
  uint32_t scratch[kScratchWords] = {};
  NvMemFifoPushWriter dry(chip, ArrayView<uint32_t>(scratch));
  if (!fill(dry)) [[unlikely]] return Result::BadArgument;
  if (dry.size() > push.remaining()) [[unlikely]] return Result::NoRoom;
  const uint64_t start = push.size();
  if (!fill(push)) [[unlikely]] {
    (void)push.rewind(start);
    return Result::BadArgument;
  }
  return Result::Ok;
}

}  // namespace

const char* nvmf_fence_result_name(NvMemFifoFenceResult result) {
  switch (result) {
    case Result::Ok: return "ok";
    case Result::NoRoom: return "no room";
    case Result::BadArgument: return "bad argument";
    case Result::Unsupported: return "unsupported";
  }
  return "?";
}

NvMemFifoFenceScheme nvmf_fence_scheme(const NvMemFifoChip& chip) {
  NvMemFifoFenceScheme s;
  switch (chip.generation) {
    case G::Unknown: break;
    case G::Nv04:
      s.emit = NvMemFifoFenceEmit::SoftwareMethod;
      s.read = NvMemFifoFenceRead::SoftwareObject;
      break;
    case G::Nv10:
      s.emit = NvMemFifoFenceEmit::Reference;
      s.read = NvMemFifoFenceRead::Userd;
      break;
    case G::Nv17:
    case G::Nv40:
    case G::Nv50:
      s.emit = NvMemFifoFenceEmit::Reference;
      s.read = NvMemFifoFenceRead::Userd;
      s.sync = NvMemFifoFenceSync::DmaSemaphore;
      break;
    case G::G84:
      s.emit = NvMemFifoFenceEmit::Semaphore;
      s.read = NvMemFifoFenceRead::Slot;
      s.sync = NvMemFifoFenceSync::SemaphoreGeq;
      s.non_stall_interrupt = true;
      break;
    case G::Fermi:
    case G::Kepler:
    case G::Maxwell:
    case G::Pascal:
      s.emit = NvMemFifoFenceEmit::LongSemaphore;
      s.read = NvMemFifoFenceRead::Slot;
      s.sync = NvMemFifoFenceSync::SemaphoreGeq;
      s.non_stall_interrupt = true;
      break;
    case G::Volta:
    case G::Turing:
    case G::Ampere:
    case G::Hopper:
    case G::Blackwell:
      s.emit = NvMemFifoFenceEmit::SemExecute;
      s.read = NvMemFifoFenceRead::Slot;
      // Blackwell's class has no ACQ_CIRC_GEQ (10.8); an equality acquire would hang once the slot moved past the value, so there is no
      // GPU-side wait there (status file, open gaps).
      s.sync = chip.channel_class >= kClassGb100 ? NvMemFifoFenceSync::None : NvMemFifoFenceSync::SemExecuteCircGeq;
      s.non_stall_interrupt = true;
      s.membar = true;
      break;
  }
  return s;
}

NvMemFifoAperture nvmf_fence_buffer_aperture(const NvMemFifoChip& chip) {
  return chip.tegra ? NvMemFifoAperture::SystemCoherent : NvMemFifoAperture::Vram;
}

Optional<uint64_t> nvmf_fence_buffer_bytes(uint32_t total_channels) {
  if (total_channels == 0) [[unlikely]] return {};
  return uint64_t{total_channels} * kNvmfFenceSlotBytes;
}

Optional<uint64_t> nvmf_fence_slot_offset(uint32_t total_channels, uint32_t channel_base, uint32_t channel) {
  const uint64_t index = uint64_t{channel_base} + channel;
  if (index >= total_channels) [[unlikely]] return {};
  return index * kNvmfFenceSlotBytes;
}

// ---- Emitting ----

NvMemFifoFenceResult nvmf_fence_channel_init(const NvMemFifoChip& chip, NvMemFifoPushWriter& push, const NvMemFifoFenceChannel&) {
  const NvMemFifoFenceScheme s = nvmf_fence_scheme(chip);
  if (s.emit == NvMemFifoFenceEmit::None) [[unlikely]] return Result::Unsupported;
  if (s.emit != NvMemFifoFenceEmit::SoftwareMethod) return Result::Ok;
  return append_whole(chip, push, [](NvMemFifoPushWriter& w) { return w.set_object(kNvmfFenceSoftwareSubchannel, kNvmfFenceSoftwareHandle); });
}

NvMemFifoFenceResult nvmf_fence_emit(const NvMemFifoChip& chip, NvMemFifoPushWriter& push, const NvMemFifoFenceChannel& ch, uint32_t sequence) {
  const NvMemFifoFenceScheme s = nvmf_fence_scheme(chip);
  const uint32_t subc = ch.subchannel;
  switch (s.emit) {
    case NvMemFifoFenceEmit::None: break;
    case NvMemFifoFenceEmit::SoftwareMethod:
      return append_whole(chip, push, [&](NvMemFifoPushWriter& w) {
        return w.method(kNvmfFenceSoftwareSubchannel, kNvmfFenceSoftwareMethod, sequence);
      });
    case NvMemFifoFenceEmit::Reference:
      return append_whole(chip, push, [&](NvMemFifoPushWriter& w) { return w.set_reference(subc, sequence); });
    case NvMemFifoFenceEmit::Semaphore: {
      uint32_t release = 0;
      if (!nvmf_semaphored_value(chip, NvMemFifoSemaphoreOp::Release, false, false, false, &release)) [[unlikely]] return Result::BadArgument;
      const uint32_t dma[1] = {ch.vm_dma_handle};
      return append_whole(chip, push, [&](NvMemFifoPushWriter& w) {
        return w.increasing(subc, kSetContextDmaSemaphore, ArrayView<const uint32_t>(dma)) && w.semaphore(subc, ch.slot_va, sequence, release) &&
               w.non_stall_interrupt(subc);
      });
    }
    case NvMemFifoFenceEmit::LongSemaphore: {
      // RELEASE, wait for idle (bit 20 = 0 in this interface), 16-byte release: payload, 0, PTIMER.
      uint32_t release = 0;
      if (!nvmf_semaphored_value(chip, NvMemFifoSemaphoreOp::Release, false, true, false, &release)) [[unlikely]] return Result::BadArgument;
      return append_whole(chip, push, [&](NvMemFifoPushWriter& w) {
        return w.semaphore(subc, ch.slot_va, sequence, release) && w.non_stall_interrupt(subc);
      });
    }
    case NvMemFifoFenceEmit::SemExecute: {
      NvMemFifoSemExecute op;
      op.op = NvMemFifoSemExecuteOp::Release;
      op.release_wait_for_idle = true;   // bit 20 = 1: wait for idle in this interface
      op.payload_64 = false;
      uint32_t release = 0;
      if (!nvmf_sem_execute_value(chip, op, &release)) [[unlikely]] return Result::BadArgument;
      return append_whole(chip, push, [&](NvMemFifoPushWriter& w) {
        return w.sem_execute(subc, ch.slot_va, sequence, release) && w.mem_op_membar(subc, ch.system_membar) && w.non_stall_interrupt(subc);
      });
    }
  }
  return Result::Unsupported;
}

NvMemFifoFenceResult nvmf_fence_sync(const NvMemFifoChip& chip, NvMemFifoPushWriter& push, const NvMemFifoFenceChannel& ch, uint64_t other_slot_va,
                                     uint32_t sequence) {
  const NvMemFifoFenceScheme s = nvmf_fence_scheme(chip);
  const uint32_t subc = ch.subchannel;
  switch (s.sync) {
    case NvMemFifoFenceSync::None:
    case NvMemFifoFenceSync::DmaSemaphore: break;
    case NvMemFifoFenceSync::SemaphoreGeq: {
      const bool g84 = chip.generation == G::G84;
      uint32_t acquire = 0;
      // G84's SEMAPHORED has no ACQUIRE_SWITCH; GF100-GP10x let the channel be switched out while it waits.
      if (!nvmf_semaphored_value(chip, NvMemFifoSemaphoreOp::AcquireGeq, !g84, false, false, &acquire)) [[unlikely]] return Result::BadArgument;
      const uint32_t dma[1] = {ch.vm_dma_handle};
      return append_whole(chip, push, [&](NvMemFifoPushWriter& w) {
        if (g84 && !w.increasing(subc, kSetContextDmaSemaphore, ArrayView<const uint32_t>(dma))) [[unlikely]] return false;
        return w.semaphore(subc, other_slot_va, sequence, acquire);
      });
    }
    case NvMemFifoFenceSync::SemExecuteCircGeq: {
      NvMemFifoSemExecute op;
      op.op = NvMemFifoSemExecuteOp::AcquireCircGeq;
      op.acquire_switch_tsg = true;
      uint32_t acquire = 0;
      if (!nvmf_sem_execute_value(chip, op, &acquire)) [[unlikely]] return Result::BadArgument;
      return append_whole(chip, push, [&](NvMemFifoPushWriter& w) { return w.sem_execute(subc, other_slot_va, sequence, acquire); });
    }
  }
  return Result::Unsupported;
}

// ---- Reading ----

bool NvMemFifoSoftwareFence::method(uint32_t method, uint32_t data) {
  if (method != kNvmfFenceSoftwareMethod) return false;
  __atomic_store_n(&value_, data, __ATOMIC_RELEASE);
  return true;
}

NvMemFifoFenceReader NvMemFifoFenceReader::software(const NvMemFifoSoftwareFence& fence) {
  NvMemFifoFenceReader r;
  r.kind_ = NvMemFifoFenceRead::SoftwareObject;
  r.software_ = &fence;
  return r;
}

NvMemFifoFenceReader NvMemFifoFenceReader::userd(driver::IRegisterSpace& userd) {
  NvMemFifoFenceReader r;
  r.kind_ = NvMemFifoFenceRead::Userd;
  r.space_ = &userd;
  r.offset_ = kNvmfUserdReference;
  return r;
}

NvMemFifoFenceReader NvMemFifoFenceReader::slot(driver::IRegisterSpace& buffer, uint64_t slot_offset) {
  NvMemFifoFenceReader r;
  r.kind_ = NvMemFifoFenceRead::Slot;
  r.space_ = &buffer;
  r.offset_ = slot_offset;
  return r;
}

Optional<uint32_t> NvMemFifoFenceReader::current() const {
  switch (kind_) {
    case NvMemFifoFenceRead::None: break;
    case NvMemFifoFenceRead::SoftwareObject: return software_->current();
    case NvMemFifoFenceRead::Userd:
    case NvMemFifoFenceRead::Slot: {
      if ((offset_ & 3) != 0 || offset_ > space_->length() || space_->length() - offset_ < 4) [[unlikely]] return {};
      const uint32_t value = static_cast<uint32_t>(space_->read(offset_, 4));
      if (value == 0xffffffffu && bar0_ != nullptr && static_cast<uint32_t>(bar0_->read(0, 4)) == 0xffffffffu) [[unlikely]] return {};
      return value;
    }
  }
  return {};
}

Optional<uint64_t> NvMemFifoFenceReader::timestamp() const {
  if (kind_ != NvMemFifoFenceRead::Slot) return {};
  const uint64_t at = offset_ + kNvmfFenceSlotTimestamp;
  if ((at & 7) != 0 || at > space_->length() || space_->length() - at < 8) [[unlikely]] return {};
  // High, low, high again: a carry between the two reads is caught and the pair read once more.
  for (uint32_t attempt = 0; attempt < 3; ++attempt) {
    const uint32_t hi = static_cast<uint32_t>(space_->read(at + 4, 4));
    const uint32_t lo = static_cast<uint32_t>(space_->read(at, 4));
    if (static_cast<uint32_t>(space_->read(at + 4, 4)) == hi) return (uint64_t{hi} << 32) | lo;
  }
  return {};
}

NvMemFifoWait NvMemFifoFenceReader::wait(driver::ITimeSource& time, uint32_t sequence, uint64_t timeout_us) const {
  if (kind_ == NvMemFifoFenceRead::None) [[unlikely]] return NvMemFifoWait::BadArgument;
  const uint64_t start = time.now_us();
  for (;;) {
    const Optional<uint32_t> value = current();
    if (!value.has_value()) [[unlikely]] return NvMemFifoWait::NoDevice;
    if (nvmf_fence_passed(value.value(), sequence)) return NvMemFifoWait::Ok;
    if (time.now_us() - start >= timeout_us) return NvMemFifoWait::Timeout;
    time.delay_us(kPollUs);
  }
}

// ---- NV17-NV50 cross-channel waits ----

bool NvMemFifoSemaphoreSync::initialize(const NvMemFifoChip& chip, ByteView word, uint32_t dma_handle, uint32_t offset) {
  if (nvmf_fence_scheme(chip).sync != NvMemFifoFenceSync::DmaSemaphore) [[unlikely]] return false;
  const uint32_t limit = chip.gpfifo ? 0xffffu : 0xfffu;   // the SEMAPHORE_OFFSET width: 12 bits before NV50, 16 bits on NV50
  if ((offset & 3) != 0 || offset > limit) [[unlikely]] return false;
  if (!nvmf_store32(word, 0, 0)) [[unlikely]] return false;
  chip_ = chip;
  dma_handle_ = dma_handle;
  offset_ = offset;
  value_ = 0;
  ready_ = true;
  return true;
}

NvMemFifoFenceResult NvMemFifoSemaphoreSync::sync(NvMemFifoPushWriter& waited_on, uint32_t waited_on_subchannel, NvMemFifoPushWriter& waiting,
                                                  uint32_t waiting_subchannel) {
  if (!ready_) [[unlikely]] return Result::BadArgument;
  if (&waited_on == &waiting) [[unlikely]] return Result::BadArgument;
  const uint32_t v = value_;
  auto pair = [&](uint32_t subc, uint32_t acquire, uint32_t release) {
    return [this, subc, acquire, release](NvMemFifoPushWriter& w) {
      return w.dma_semaphore(subc, dma_handle_, offset_, false, acquire) && w.dma_semaphore(subc, dma_handle_, offset_, true, release);
    };
  };
  const auto first = pair(waited_on_subchannel, v, v + 1);
  const auto second = pair(waiting_subchannel, v + 1, v + 2);
  // Both dry runs first, so that neither channel gets half of the protocol.
  if (waited_on.failed() || waiting.failed()) [[unlikely]] return Result::BadArgument;
  uint32_t scratch[kScratchWords] = {};
  NvMemFifoPushWriter dry(chip_, ArrayView<uint32_t>(scratch));
  if (!first(dry)) [[unlikely]] return Result::BadArgument;
  const uint64_t first_words = dry.size();
  dry.reset();
  if (!second(dry)) [[unlikely]] return Result::BadArgument;
  if (first_words > waited_on.remaining() || dry.size() > waiting.remaining()) [[unlikely]] return Result::NoRoom;
  const Result a = append_whole(chip_, waited_on, first);
  if (a != Result::Ok) [[unlikely]] return a;
  const Result b = append_whole(chip_, waiting, second);
  if (b != Result::Ok) [[unlikely]] {
    (void)waited_on.rewind(waited_on.size() - first_words);
    return b;
  }
  value_ = v + 2;
  return Result::Ok;
}

}  // namespace hardware::nv_memfifo
