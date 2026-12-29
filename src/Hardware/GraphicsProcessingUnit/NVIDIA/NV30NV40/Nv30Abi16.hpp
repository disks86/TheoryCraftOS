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

// The kernel-to-user interface of an NV30/NV40 chip (docs/Hardware/Nvidia/NV30NV40.md section 17): the nouveau "ABI16" ioctls that Mesa's
// nv30 Gallium driver and the X driver use, for one DRM file (one client).
//
//   - GETPARAM: the values of section 17 (MemoryAndFifo's nvmf_uapi_getparam over this device); HAS_PAGEFLIP answers 0 while no display is
//     offered (status file, I2).
//   - CHANNEL_ALLOC / CHANNEL_FREE: a user channel (Nv30KernelChannel with kernel_objects = false) with its own 64 KiB ring in GART pages,
//     the VRAM and GART DMA objects under the two handles the client chose, its PGRAPH context, and a one-page GART notifier buffer whose
//     GEM handle is returned. pushbuf_domains is GART: CALL targets are offsets in the ring's DMA object, so push buffers live in the GART.
//     The subchannel list is empty (Mesa creates its own objects).
//   - GROBJ_ALLOC / NOTIFIEROBJ_ALLOC / GPUOBJ_FREE: objects of the classes of section 11 in the channel's RAMHT; notifier ranges carved
//     from the notifier buffer (16-byte aligned, first fit) with a DMA object over each.
//   - GEM_NEW / GEM_INFO / GEM_CPU_PREP / GEM_CPU_FINI and closing a handle: buffers of Nv30BufferManager (VRAM, GART or both; a tile pitch
//     gives the buffer a PFB tile region while it is in VRAM).
//   - GEM_PUSHBUF: MemoryAndFifo's checks, placement and relocations (NvMemFifoUapiPushbuf), then a CALL to each push and a NOP in the
//     channel's ring, all in one reservation, a SET_REFERENCE fence and PUT. Every buffer of the submission stays pinned until the fence
//     passes, so nothing moves under the GPU; CPU_PREP waits for those fences.
//   - ioctl(): decodes a request code, copies the structure and the arrays in and the results out through INv30UserMemory.
//
// The ioctls of NV50 and later (VM_INIT, VM_BIND, EXEC, SVM_INIT, SVM_BIND, GET_ZCULL_INFO) answer Enosys, SETPARAM and NVIF Einval.
//
// Threads: every call takes the device's lock (Nv30Device::lock()), which also serializes it against the other clients and the 3D device.
// The device must outlive every client: the DRM node closes its files before it stops the device.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoUapi.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoUapiPushbuf.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Device.hpp"
#include "ObjectContainer/Dictionary.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::nv_nv30 {

// The Linux errno values the ioctls answer (MemoryAndFifo's, and EEXIST for a handle a channel already uses).
enum class Nv30Errno : int32_t {
  Ok = 0,
  Enoent = 2,
  Enomem = 12,
  Efault = 14,
  Ebusy = 16,
  Eexist = 17,
  Enodev = 19,
  Einval = 22,
  Enospc = 28,
  Enosys = 38,
};
Nv30Errno nv30_errno(nv_memfifo::NvMemFifoErrno error);

// The deprecated ioctls the nv30 driver still uses (section 17), which MemoryAndFifo's table gives no structure for.
struct Nv30Abi16GrobjAlloc { int32_t channel; uint32_t handle; int32_t grclass; };
struct Nv30Abi16GpuobjFree { int32_t channel; uint32_t handle; };
static_assert(sizeof(Nv30Abi16GrobjAlloc) == 12 && sizeof(Nv30Abi16GpuobjFree) == 8);

// The request code of an ioctl: direction << 30 | size << 16 | 'd' << 8 | (0x40 + number); 0 for one without a structure.
uint32_t nv30_abi16_code(nv_memfifo::NvMemFifoIoctl ioctl);
// The ioctl a request code names, with its structure's size. Einval for another type or number, or a size or direction that differs.
[[nodiscard]] Nv30Errno nv30_abi16_decode(uint32_t code, nv_memfifo::NvMemFifoIoctl* ioctl, uint32_t* size);

// User memory of the calling process, for the arrays GEM_PUSHBUF points at. False when the range is not mapped readable (writable).
class INv30UserMemory {
 public:
  [[nodiscard]] virtual bool copy_in(uint64_t address, ByteView out) = 0;
  [[nodiscard]] virtual bool copy_out(uint64_t address, ConstByteView in) = 0;

 protected:
  constexpr INv30UserMemory() = default;
  ~INv30UserMemory() = default;
};

// What an mmap of a GEM map_handle reaches: system pages (GART buffers and evicted ones) or a VRAM range behind BAR1.
struct Nv30MapTarget {
  uint32_t handle = 0;
  uint64_t bytes = 0;
  bool vram = false;
  uint64_t vram_offset = 0;     // when vram: the buffer's offset in VRAM (BAR1 offset)
  ByteView pages;               // otherwise: the CPU's view of the pages; valid until the buffer moves
};

inline constexpr uint32_t kNv30NotifierBytes = 4096;
inline constexpr uint32_t kNv30NotifierAlign = 16;
inline constexpr uint64_t kNv30CpuPrepWaitUs = 30'000'000;   // GEM_CPU_PREP gives up (Ebusy) after 30 s
inline constexpr uint32_t kNv30Abi16Ioctls = 0x45;

class Nv30Abi16Client {
 public:
  Nv30Abi16Client(Nv30Device& device, allocators::IAllocator& allocator);
  ~Nv30Abi16Client();
  Nv30Abi16Client(const Nv30Abi16Client&) = delete;
  Nv30Abi16Client& operator=(const Nv30Abi16Client&) = delete;

  // One ioctl: `args` is the structure as copied in (its size must be the one the code names); the results are written back into it.
  [[nodiscard]] Nv30Errno ioctl(uint32_t code, ByteView args, INv30UserMemory& user);

  [[nodiscard]] Nv30Errno getparam(nv_memfifo::NvMemFifoUapiGetParam& args);
  [[nodiscard]] Nv30Errno channel_alloc(nv_memfifo::NvMemFifoUapiChannelAlloc& args);
  [[nodiscard]] Nv30Errno channel_free(const nv_memfifo::NvMemFifoUapiChannelFree& args);
  [[nodiscard]] Nv30Errno grobj_alloc(const Nv30Abi16GrobjAlloc& args);
  [[nodiscard]] Nv30Errno notifierobj_alloc(nv_memfifo::NvMemFifoUapiNotifierObjAlloc& args);
  [[nodiscard]] Nv30Errno gpuobj_free(const Nv30Abi16GpuobjFree& args);
  [[nodiscard]] Nv30Errno gem_new(nv_memfifo::NvMemFifoUapiGemNew& args);
  [[nodiscard]] Nv30Errno gem_info(nv_memfifo::NvMemFifoUapiGemInfo& args);
  [[nodiscard]] Nv30Errno gem_cpu_prep(const nv_memfifo::NvMemFifoUapiCpuPrep& args);
  [[nodiscard]] Nv30Errno gem_cpu_fini(const nv_memfifo::NvMemFifoUapiCpuFini& args);
  // `bos` is updated in place (presumed placements); the caller copies it back when presumed_updated() is non-zero.
  [[nodiscard]] Nv30Errno gem_pushbuf(nv_memfifo::NvMemFifoUapiGemPushbuf& args, ArrayView<nv_memfifo::NvMemFifoUapiPushbufBo> bos,
                                      ArrayView<const nv_memfifo::NvMemFifoUapiPushbufReloc> relocs,
                                      ArrayView<const nv_memfifo::NvMemFifoUapiPushbufPush> pushes);
  // DRM GEM_CLOSE: the handle goes away at once; the buffer is freed when the GPU is done with it. Enoent for an unknown handle.
  [[nodiscard]] Nv30Errno gem_close(uint32_t handle);
  // What mmap of `map_handle` (from GEM_INFO) reaches. Empty for an unknown one.
  [[nodiscard]] Optional<Nv30MapTarget> map_target(uint64_t map_handle);

  uint32_t presumed_updated() const { return presumed_updated_; }
  uint64_t buffers() const { return gems_.count(); }
  uint32_t channels() const;
  // Submissions whose fence has not been seen yet (each pins its buffers).
  uint64_t in_flight() const;

 private:
  struct Gem {
    Nv30Buffer* buffer = nullptr;
    nv_memfifo::NvMemFifoUapiBufferLayout layout{};
    uint32_t uses = 0;          // in-flight entries (each holds one pin)
    bool closed = false;        // the handle is gone; freed when uses reaches 0
    bool notifier = false;      // a channel's notifier buffer (pinned, freed with the channel)
    bool push = false;          // scratch: a push of the current submission lies in it
  };
  struct Object {
    uint32_t handle = 0;
    uint32_t instance = 0;
    uint32_t bytes = 0;
    bool mpeg = false;
    uint32_t notifier_offset = 0;   // NOTIFIEROBJ_ALLOC: its range of the notifier buffer
    uint32_t notifier_size = 0;     // 0: not a notifier object
  };
  struct InFlight {
    uint32_t handle = 0;
    uint32_t sequence = 0;
  };
  struct Channel {
    explicit Channel(allocators::IAllocator& allocator) : objects(allocator), in_flight(allocator) {}
    Nv30KernelChannel ring;
    driver::DmaBuffer push;
    uint64_t push_gart = 0;
    bool push_mapped = false;
    uint32_t id = 0;
    uint32_t notifier_handle = 0;
    uint64_t notifier_gart = 0;     // the notifier buffer's GART offset (pinned there)
    bool mpeg_claimed = false;      // NV31/NV40 PMPEG: this channel owns the engine
    uint32_t mpeg_context = 0;      // NV44 PMPEG: the channel's context
    List<Object> objects;
    List<InFlight> in_flight;
  };
  class Buffers;

  [[nodiscard]] Nv30Errno dispatch(nv_memfifo::NvMemFifoIoctl ioctl, ByteView args, INv30UserMemory& user);
  [[nodiscard]] Nv30Errno pushbuf_from_user(ByteView args, INv30UserMemory& user);
  [[nodiscard]] bool live() const;
  Gem* find(uint32_t handle);
  Channel* channel(int64_t id);
  [[nodiscard]] Nv30Errno new_buffer(const Nv30BufferDesc& desc, const nv_memfifo::NvMemFifoUapiBufferLayout& layout, bool notifier,
                                     uint32_t* handle);
  void free_buffer(uint32_t handle);
  void retire();
  void retire(Channel& c, bool all);
  [[nodiscard]] Nv30Errno wait_gem(uint32_t handle, bool no_wait);
  void close_channel(Channel& c);
  [[nodiscard]] Nv30Errno bind_object(Channel& c, uint32_t handle, Nv30Engine engine, uint32_t instance, uint32_t bytes, bool mpeg,
                                      uint32_t notifier_offset, uint32_t notifier_size);
  [[nodiscard]] bool class_allowed(uint32_t cls) const;
  Optional<uint32_t> carve_notifier(Channel& c, uint32_t size) const;

  Nv30Device& device_;
  allocators::IAllocator& allocator_;
  nv_memfifo::NvMemFifoChip chip_{};
  nv_memfifo::NvMemFifoUapiClient client_;
  Dictionary<uint32_t, Gem> gems_;
  UniquePointer<Channel> channels_[kNv30Channels];
  uint32_t next_handle_ = 1;
  uint32_t presumed_updated_ = 0;
};

}  // namespace hardware::nv_nv30
