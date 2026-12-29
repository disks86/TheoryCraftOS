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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Channel.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoPush.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Registers.hpp"
#include "Hardware/Driver/DmaMemory.hpp"

namespace hardware::nv_nv30 {

namespace mf = nv_memfifo;

namespace {

constexpr uint64_t kJumpLimit = 0x20000000;   // the old-style JUMP's 29-bit byte offset
constexpr uint64_t kOffsetLimit = 1ull << 32;

Nv30Status from_wait(mf::NvMemFifoWait wait) {
  switch (wait) {
    case mf::NvMemFifoWait::Ok: return Nv30Status::Ok;
    case mf::NvMemFifoWait::Timeout: return Nv30Status::Timeout;
    case mf::NvMemFifoWait::NoDevice: return Nv30Status::NoDevice;
    case mf::NvMemFifoWait::Unsupported: return Nv30Status::Unsupported;
    case mf::NvMemFifoWait::BadArgument: return Nv30Status::BadArgument;
  }
  return Nv30Status::BadArgument;
}

// Whether every line of one side of a copy, [offset + i * pitch, + line_bytes) for i < lines, lies inside the 32-bit offset range.
bool copy_side_fits(uint32_t offset, int32_t pitch, uint32_t line_bytes, uint32_t lines) {
  const int64_t first = offset;
  const int64_t last = first + int64_t{pitch} * (int64_t{lines} - 1);
  const int64_t low = first < last ? first : last;
  const int64_t high = first < last ? last : first;
  return low >= 0 && static_cast<uint64_t>(high) + line_bytes <= kOffsetLimit;
}

}  // namespace

// ---- USERD ----

uint64_t Nv30Userd::read(uint64_t offset, uint8_t bytes) {
  if (offset > kNv30UserdBytes || bytes > kNv30UserdBytes - offset) [[unlikely]] return ~uint64_t{0};
  // Curie: DMA_GET may point into a called subroutine; DMA_CGET says how far the main buffer has been consumed (section 10).
  const uint64_t at = curie_ && offset == kNv30UserdGet ? kNv30UserdCget : offset;
  return bar0_.read(base_ + at, bytes);
}

void Nv30Userd::write(uint64_t offset, uint8_t bytes, uint64_t value) {
  if (offset > kNv30UserdBytes || bytes > kNv30UserdBytes - offset) [[unlikely]] return;
  bar0_.write(base_ + offset, bytes, value);
}

// ---- Open and close ----

uint64_t Nv30KernelChannel::push_space_bytes() const {
  if (setup_.push_in_gart) return setup_.gart != nullptr ? setup_.gart->aperture_bytes() : 0;
  return setup_.vram_bytes;
}

Nv30Status Nv30KernelChannel::open(const Nv30ChannelSetup& setup) {
  if (open_) [[unlikely]] return Nv30Status::Busy;
  const bool services = setup.chip && setup.bar0 && setup.time && setup.fifo && setup.objects && setup.software;
  if (!services || !setup.fifo->ready() || !setup.fifo->channel_usable(setup.channel)) [[unlikely]] return Nv30Status::BadArgument;
  const bool gart_ready = setup.gart != nullptr && setup.gart->ready();
  if (setup.push_in_gart && !gart_ready) [[unlikely]] return Nv30Status::BadArgument;
  const uint64_t space = setup.push_in_gart ? setup.gart->aperture_bytes() : setup.vram_bytes;
  if (setup.push.size() != kNv30PushWords || (setup.push_offset & 3) != 0 || setup.push_offset > kJumpLimit - kNv30PushBytes ||
      space < kNv30PushBytes || setup.push_offset > space - kNv30PushBytes || setup.vram_bytes == 0 || setup.vram_bytes > kOffsetLimit) [[unlikely]] {
    return Nv30Status::BadArgument;
  }
  // The handles: distinct, and neither 0 (the hardware's empty RAMHT slot) nor ~0 (refused by section 17).
  const uint32_t vh = setup.vram_handle, gh = setup.gart_handle;
  if (vh == 0 || gh == 0 || vh == ~0u || gh == ~0u || vh == gh) [[unlikely]] return Nv30Status::BadArgument;
  if (setup.kernel_objects) {
    constexpr uint32_t kKernelHandles[] = {kNv30HandleSoftware, kNv30HandleBlit, kNv30HandleM2mf};
    for (uint32_t h : kKernelHandles) {
      if (h == vh || h == gh) [[unlikely]] return Nv30Status::BadArgument;
    }
  }
  setup_ = setup;
  sequence_ = 0;
  const Optional<uint32_t> userd = setup.fifo->userd(setup.channel);
  if (!userd.has_value()) [[unlikely]] return Nv30Status::BadArgument;
  userd_.emplace(*setup.bar0, userd.value(), setup.chip->curie);

  Nv30Objects& objects = *setup.objects;
  const Optional<uint32_t> vram = objects.create_dma(mf::kNvmfDmaInMemory, mf::NvMemFifoDmaTarget::Vram, mf::NvMemFifoDmaAccess::ReadWrite, 0,
                                                     setup.vram_bytes - 1);
  if (!vram.has_value()) [[unlikely]] {
    teardown();
    return Nv30Status::OutOfMemory;
  }
  vram_instance_ = vram.value();

  if (gart_ready) {
    if (setup.gart->kind() == Nv30GartKind::Nv04) {
      gart_instance_ = setup.gart->table_instance();
    } else {
      const Optional<uint32_t> gart = setup.gart->create_dma_object(objects, mf::kNvmfDmaInMemory, mf::NvMemFifoDmaAccess::ReadWrite, 0,
                                                                    setup.gart->aperture_bytes());
      if (!gart.has_value()) [[unlikely]] {
        teardown();
        return Nv30Status::OutOfMemory;
      }
      gart_instance_ = gart.value();
      gart_owned_ = true;
    }
  }

  if (setup.kernel_objects) {
    const Optional<uint32_t> m2mf = objects.create_graphics(kNv30M2mfClass, setup.big_endian);
    const Optional<uint32_t> blit = objects.create_graphics(kNv30BlitClass, setup.big_endian);
    m2mf_instance_ = m2mf.value_or(0);
    blit_instance_ = blit.value_or(0);
    if (m2mf_instance_ == 0 || blit_instance_ == 0) [[unlikely]] {
      teardown();
      return Nv30Status::OutOfMemory;
    }
  }

  // RAMHT. DMA objects take the PGRAPH engine field (the engine that reads them); the software object has no instance.
  const uint32_t c = setup.channel;
  struct Entry {
    uint32_t handle;
    Nv30Engine engine;
    uint32_t instance;   // 0: the software object (no instance)
  };
  const Entry entries[] = {{vh, Nv30Engine::Graphics, vram_instance_},
                           {gh, Nv30Engine::Graphics, gart_instance_},
                           {kNv30HandleM2mf, Nv30Engine::Graphics, m2mf_instance_},
                           {kNv30HandleBlit, Nv30Engine::Graphics, blit_instance_},
                           {kNv30HandleSoftware, Nv30Engine::Software, 0}};
  const uint32_t entry_count = setup.kernel_objects ? 5u : 2u;
  for (uint32_t i = 0; i < entry_count; ++i) {
    const Entry& e = entries[i];
    if (i == 1 && gart_instance_ == 0) continue;
    const Optional<uint32_t> instance = e.instance != 0 ? Optional<uint32_t>(e.instance) : Optional<uint32_t>();
    const mf::NvMemFifoRamhtStatus bound = objects.bind(c, e.handle, e.engine, instance);
    if (bound != mf::NvMemFifoRamhtStatus::Ok) [[unlikely]] {
      teardown();
      // A handle already taken in this channel is the caller's mistake; a full hash chain is a lack of room.
      return bound == mf::NvMemFifoRamhtStatus::Exists ? Nv30Status::Busy : Nv30Status::OutOfMemory;
    }
    bound_ |= 1u << i;
  }
  if (setup.kernel_objects) {
    if (!setup.software->add(c, kNv30HandleSoftware)) [[unlikely]] {
      teardown();
      return Nv30Status::OutOfMemory;
    }
    software_added_ = true;
  }

  ring_.emplace(setup.fifo->fifo_chip(), setup.push, static_cast<uint32_t>(setup.push_offset));
  if (!ring_.value().init()) [[unlikely]] {
    teardown();
    return Nv30Status::BadArgument;
  }
  // The fetcher starts at the ring start and runs through the 32 NOP words to the first PUT.
  const uint32_t push_object = setup.push_in_gart ? gart_instance_ : vram_instance_;
  const Nv30Status started = setup.fifo->start_channel(c, push_object, static_cast<uint32_t>(setup.push_offset), setup.big_endian);
  if (started != Nv30Status::Ok) [[unlikely]] {
    teardown();
    return started;
  }
  started_ = true;
  // The PGRAPH context before anything is fetched (nothing is until the first kick): the OBJECT methods below bind PGRAPH objects.
  if (setup.graph != nullptr) {
    const Optional<uint32_t> context = setup.graph->create_context(c, *setup.fifo);
    if (!context.has_value()) [[unlikely]] {
      teardown();
      return Nv30Status::OutOfMemory;
    }
    context_ = context.value();
  }
  open_ = true;
  if (setup.kernel_objects) {
    const Nv30Status objects_bound = bind_objects();
    if (objects_bound != Nv30Status::Ok) [[unlikely]] {
      teardown();
      return objects_bound;
    }
  }
  kick();
  return Nv30Status::Ok;
}

Nv30Status Nv30KernelChannel::bind_objects() {
  const uint32_t software[] = {kNv30HandleSoftware};
  const uint32_t blit[] = {kNv30HandleBlit};
  const uint32_t m2mf[] = {kNv30HandleM2mf};
  Nv30Status status = method(kNv30SubchannelSoftware, kNv30MethodObject, ArrayView<const uint32_t>(software));
  if (status == Nv30Status::Ok) status = method(kNv30SubchannelBlit, kNv30MethodObject, ArrayView<const uint32_t>(blit));
  if (status == Nv30Status::Ok) status = method(kNv30SubchannelM2mf, kNv30MethodObject, ArrayView<const uint32_t>(m2mf));
  return status;
}

void Nv30KernelChannel::close() {
  if (!open_) return;
  teardown();
}

void Nv30KernelChannel::teardown() {
  Nv30Objects& objects = *setup_.objects;
  const uint32_t c = setup_.channel;
  if (started_) (void)setup_.fifo->stop_channel(c, true);   // stop_channel only fails for an unusable channel, which open refused
  started_ = false;
  // The context is unloaded from PGRAPH before it is freed; on a timeout Nv30Graph keeps the image (PGRAPH may still write it) and the
  // engine reset of the device's next start takes it back.
  if (context_ != 0 && setup_.graph != nullptr) (void)setup_.graph->destroy_context(c, context_, *setup_.time);
  context_ = 0;
  if (software_added_) setup_.software->clear_channel(c);
  software_added_ = false;
  // Only the entries this channel made: a handle that was already taken stays as it was.
  const uint32_t handles[] = {setup_.vram_handle, setup_.gart_handle, kNv30HandleM2mf, kNv30HandleBlit, kNv30HandleSoftware};
  for (uint32_t i = 0; i < 5; ++i) {
    if ((bound_ & (1u << i)) != 0) (void)objects.unbind(c, handles[i]);
  }
  bound_ = 0;
  const uint32_t graphics_bytes = setup_.chip->rankine ? kNv30RankineObjectBytes : kNv30CurieObjectBytes;
  if (m2mf_instance_ != 0) (void)objects.destroy(m2mf_instance_, graphics_bytes);
  if (blit_instance_ != 0) (void)objects.destroy(blit_instance_, graphics_bytes);
  if (gart_owned_) (void)objects.destroy(gart_instance_, 16);
  if (vram_instance_ != 0) (void)objects.destroy(vram_instance_, 16);
  m2mf_instance_ = blit_instance_ = gart_instance_ = vram_instance_ = 0;
  gart_owned_ = false;
  ring_.reset();
  userd_.reset();
  open_ = false;
}

// ---- Submission ----

// Safe: a DmaBuffer is page aligned (so 4-byte aligned) and the view covers only its own bytes, rounded down to whole words.
ArrayView<uint32_t> nv30_push_words(const driver::DmaBuffer& pages) {
  return ArrayView<uint32_t>(reinterpret_cast<uint32_t*>(pages.view().data()), pages.size() / 4);
}

Nv30Status Nv30KernelChannel::reserve(uint32_t words) {
  if (!open_) [[unlikely]] return Nv30Status::BadArgument;
  return from_wait(ring_.value().reserve(userd_.value(), *setup_.time, words));
}

Nv30Status Nv30KernelChannel::emit(uint32_t header, ArrayView<const uint32_t> data) {
  const Nv30Status reserved = reserve(static_cast<uint32_t>(data.size()) + 1);
  if (reserved != Nv30Status::Ok) [[unlikely]] return reserved;
  const ArrayView<uint32_t> space = ring_.value().space();
  space[0] = header;
  if (!space.subview(1, data.size()).copy_from(data)) [[unlikely]] return Nv30Status::BadArgument;
  return ring_.value().advance(static_cast<uint32_t>(data.size()) + 1) ? Nv30Status::Ok : Nv30Status::BadArgument;
}

Nv30Status Nv30KernelChannel::method(uint32_t subchannel, uint32_t method, ArrayView<const uint32_t> data) {
  if (subchannel >= kNv30Subchannels || method > kNv30MaxMethod || (method & 3) != 0 || data.empty() || data.size() > kNv30MaxCount) [[unlikely]] {
    return Nv30Status::BadArgument;
  }
  return emit(mf::nvmf_nv04_increasing(subchannel, method, static_cast<uint32_t>(data.size())), data);
}

Nv30Status Nv30KernelChannel::method_repeat(uint32_t subchannel, uint32_t method, ArrayView<const uint32_t> data) {
  if (subchannel >= kNv30Subchannels || method > kNv30MaxMethod || (method & 3) != 0 || data.empty() || data.size() > kNv30MaxCount) [[unlikely]] {
    return Nv30Status::BadArgument;
  }
  return emit(mf::nvmf_nv04_non_increasing(subchannel, method, static_cast<uint32_t>(data.size())), data);
}

bool Nv30KernelChannel::call_reachable(uint64_t offset, uint64_t bytes) const {
  const uint64_t space = push_space_bytes();
  return open_ && bytes != 0 && ((offset | bytes) & 3) == 0 && offset <= space && bytes <= space - offset && offset < kOffsetLimit;
}

Nv30Status Nv30KernelChannel::call(uint64_t offset, uint64_t bytes) {
  if (!call_reachable(offset, bytes)) [[unlikely]] return Nv30Status::BadArgument;
  const uint32_t nop[] = {mf::kNvmfNop};
  return emit(mf::nvmf_nv04_call(static_cast<uint32_t>(offset)), ArrayView<const uint32_t>(nop));
}

void Nv30KernelChannel::kick() {
  if (!open_) [[unlikely]] return;
  mf::NvMemFifoDmaRing& ring = ring_.value();
  if (setup_.write_combined && ring.current() != ring.put()) {
    // Section 10: in write-combined memory a read of the buffer pushes the pending writes out before PUT is written. The atomic load keeps
    // the compiler from dropping the read.
    (void)__atomic_load_n(&setup_.push[ring.current() - 1], __ATOMIC_ACQUIRE);
  }
  if (setup_.clean_push && ring.current() != ring.put()) {
    // The words written since the last PUT: [put, current), or after a wrap [put, end) and [0, current) (the JUMP and the skip area
    // included).
    const ConstByteView all = words_as_bytes(ArrayView<const uint32_t>(setup_.push.data(), setup_.push.size()));
    const uint64_t put = uint64_t{ring.put()} * 4, current = uint64_t{ring.current()} * 4;
    if (current > put) {
      driver::dma_clean(all.subview(put, current - put));
    } else {
      driver::dma_clean(all.subview(put, all.size() - put));
      driver::dma_clean(all.first(current));
    }
  }
  ring.kick(userd_.value());
}

// ---- Fences ----

Nv30Status Nv30KernelChannel::fence(uint32_t* sequence) {
  const uint32_t next = sequence_ + 1;
  const uint32_t data[] = {next};
  const Nv30Status status = method(0, kNv30MethodSetReference, ArrayView<const uint32_t>(data));
  if (status != Nv30Status::Ok) [[unlikely]] return status;
  sequence_ = next;
  kick();
  *sequence = next;
  return Nv30Status::Ok;
}

bool Nv30KernelChannel::fence_done(uint32_t sequence) {
  if (!open_) [[unlikely]] return false;
  // Sequences wrap: the reference has reached `sequence` when it lies at most 2^31 - 1 ahead of it.
  return static_cast<int32_t>(userd_.value().read32(kNv30UserdReference) - sequence) >= 0;
}

Nv30Status Nv30KernelChannel::wait(uint32_t sequence, uint64_t timeout_us) {
  if (!open_) [[unlikely]] return Nv30Status::BadArgument;
  bool gone = false;
  const bool done = driver::IRegisterSpace::poll(*setup_.time, timeout_us, 10, [&] {
    if (fence_done(sequence)) return true;
    gone = setup_.bar0->read32(reg::kBoot0) == 0xffffffffu;
    return gone;
  });
  if (gone) [[unlikely]] return Nv30Status::NoDevice;
  return done ? Nv30Status::Ok : Nv30Status::Timeout;
}

// ---- M2MF ----

Nv30Status Nv30KernelChannel::copy(const Nv30Copy& c) {
  if (!open_ || c.lines == 0 || c.line_bytes == 0 || !copy_side_fits(c.src_offset, c.src_pitch, c.line_bytes, c.lines) ||
      !copy_side_fits(c.dst_offset, c.dst_pitch, c.line_bytes, c.lines)) [[unlikely]] {
    return Nv30Status::BadArgument;
  }
  const uint32_t buffers[] = {c.src_handle, c.dst_handle};
  Nv30Status status = method(kNv30SubchannelM2mf, kNv30M2mfDmaBufferIn, ArrayView<const uint32_t>(buffers));
  int64_t src = c.src_offset, dst = c.dst_offset;
  for (uint32_t done = 0; status == Nv30Status::Ok && done < c.lines;) {
    const uint32_t left = c.lines - done;
    const uint32_t lines = left < kNv30M2mfMaxLines ? left : kNv30M2mfMaxLines;
    const uint32_t words[] = {static_cast<uint32_t>(src), static_cast<uint32_t>(dst), static_cast<uint32_t>(c.src_pitch),
                              static_cast<uint32_t>(c.dst_pitch), c.line_bytes, lines, kNv30M2mfFormatBytes, 0};
    const uint32_t zero[] = {0};
    status = method(kNv30SubchannelM2mf, kNv30M2mfOffsetIn, ArrayView<const uint32_t>(words));
    if (status == Nv30Status::Ok) status = method(kNv30SubchannelM2mf, kNv30M2mfNop, ArrayView<const uint32_t>(zero));
    if (status == Nv30Status::Ok) status = method(kNv30SubchannelM2mf, kNv30M2mfOffsetOut, ArrayView<const uint32_t>(zero));
    src += int64_t{c.src_pitch} * lines;
    dst += int64_t{c.dst_pitch} * lines;
    done += lines;
  }
  return status;
}

}  // namespace hardware::nv_nv30
