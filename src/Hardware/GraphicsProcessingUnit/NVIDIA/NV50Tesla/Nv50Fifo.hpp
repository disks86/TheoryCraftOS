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

// PFIFO and channels of the NV50 family (docs/Hardware/Nvidia/NV50Tesla.md 10.1-10.10, 14.2 step "software objects"): PFIFO init with
// the double-buffered runlist, channel creation (instance block, the channel VM joined to it, RAMHT, the pushbuffer DMA object, RAMFC,
// USERD, the channel table bind and start), the engine context pointers with the context kick on detach, objects and DMA objects in
// RAMHT (the classes of 1.1 with the instance forms of 10.7), the PFIFO pause of 10.10, the channel VM's TLB flushes (9.3) and the NV50
// software class (NVSW) with its vblank semaphore release.
//
// MemoryAndFifo supplies the encoders and register sequences (nvmf_nv50_fifo_init, nvmf_nv50_channel_layout, nvmf_nv50_ramfc,
// nvmf_nv50_dma_object, NvMemFifoRamht, NvMemFifoRunlist, nvmf_nv50_engine_bind / _unbind, the address-space walker); this class owns
// the state and runs the document's order. Where the document's sequence differs from a MemoryAndFifo helper (the two-step channel
// bind and unbind of 10.3, the NV50 pause of 10.10), the unit writes the document's sequence itself (status file, gap list).
//
// Not synchronized: the device that owns the FIFO calls everything under its device lock, the PFIFO interrupt handler included (its
// fast routine only disarms INTR_0 and defers; 3.11 of the driver contract). vblank_release() polls the BAR flush and so runs in a
// thread, never in the fast routine.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoAddressSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoInterrupt.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoObjects.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoRamht.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoRunlist.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50Chip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50Instmem.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/Optional.hpp"
#include "Utility/RangeAllocator.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::nv_nv50 {

inline constexpr uint32_t kFifoIntr = 0x002100, kFifoCaches = 0x002500, kFifoChannelTable = 0x002600, kFifoPull0 = 0x003250,
                          kFifoHash = 0x003258;
inline constexpr uint32_t kFifoPull0Enable = 1u << 0, kFifoPull0HashFailed = 1u << 4, kFifoPull0HashBusy = 1u << 12;
inline constexpr uint32_t kUserdBase = 0xc00000, kUserdStride = 0x2000;
inline constexpr uint32_t kSemaInstance = 0x001704, kSemaDma = 0x001710;
inline constexpr uint32_t kSemaOffsetG80 = 0x001570, kSemaValueG80 = 0x001574, kSemaOffsetG84 = 0x060010, kSemaValueG84 = 0x060014;
inline constexpr uint32_t kNv50Channels = 128;
inline constexpr uint64_t kNv50ChannelVmBytes = uint64_t{1} << 40;   // 10.1 / 9.2: every channel has a 40-bit space
// The class user space binds for the software object. The document names the class only as nvkm's "NVSW"; 0x506e is the number
// nouveau's ABI 16 accepts for it (status file).
inline constexpr uint16_t kNv50SoftwareClass = 0x506e;

// The PFIFO engine ids of 10.7 (RAMHT context bits 23:20) and of the context pointer slots of 10.8.
enum class Nv50FifoEngine : uint8_t { Software = 0, Graph = 1, Mpeg = 2, Ce0 = 3, Vp = 4, Crypt = 5, Bsp = 6, Count = 7 };

// Where objects of a class go (10.7).
struct Nv50ClassInfo {
  Nv50FifoEngine engine = Nv50FifoEngine::Software;
  Nv50Engine unit = Nv50Engine::Count;   // the engine of 1.1 that executes it (Count for the software class)
  bool instance = false;                 // a 16-byte object instance (word 0 = class): PGRAPH, PMPEG and PCRYPT classes
};
// The class's engine on this chip; empty for a class the chip does not have, or whose engine is not in `engines` (fused off, 7.1).
[[nodiscard]] Optional<Nv50ClassInfo> nv50_class_info(const Nv50Chip& chip, Nv50EngineSet engines, uint16_t cls);
// The FIFO engine id of an engine of 1.1; Count for the blocks that are not FIFO engines (PFIFO, PMU, display).
Nv50FifoEngine nv50_fifo_engine(Nv50Engine engine);
// The TLB client of 9.3 for a FIFO engine; empty for the software engine.
[[nodiscard]] Optional<uint32_t> nv50_tlb_client(Nv50FifoEngine engine);

enum class Nv50FifoStatus : uint8_t {
  Ok,
  BadArgument,   // a malformed request, an id that is not open, a class or engine the chip does not have
  NotReady,      // start() has not run (or failed)
  NoChannel,     // all 126 channel ids are in use
  OutOfMemory,   // instance memory, the channel's object area or a container ran out
  Exists,        // the handle is already in the channel's RAMHT
  Full,          // RAMHT has no free slot
  InUse,         // the engine already has a context on this channel, or the channel is already running
  Timeout,       // a 2 s poll ran out (runlist update, pause, flush, context kick); see each call for what was still done
  NoDevice,      // the GPU answered all-ones
};
const char* nv50_fifo_status_name(Nv50FifoStatus status);

// The NV50 software object's state on one channel (10.7 NVSW table).
struct Nv50VblankSemaphore {
  uint32_t ctxdma = 0;     // the DMA object's offset in the instance block >> 4 (what 0x3258 holds after the RAMHT lookup)
  uint32_t offset = 0;     // 0x0400
  uint32_t value = 0;      // 0x0404
  int32_t armed_head = -1; // 0x0408: the head whose next vblank releases it; -1 when not armed
  bool has_ctxdma = false;
};

class Nv50Fifo final : public nv_memfifo::INvMemFifoSoftwareObjects {
 public:
  Nv50Fifo(allocators::IAllocator& allocator, const Nv50Chip& chip, Nv50EngineSet engines, const nv_memfifo::NvMemFifoChip& memfifo,
           driver::IRegisterSpace& bar0, driver::ITimeSource& time, Nv50Instmem& instmem);
  ~Nv50Fifo() { stop(); }
  Nv50Fifo(const Nv50Fifo&) = delete;
  Nv50Fifo& operator=(const Nv50Fifo&) = delete;

  // 10.2 with 10.5: two 4 KiB runlist buffers in instance memory, then the init sequence (PMC reset of PFIFO, 0x250c, 0x2044, the
  // interrupt registers, the channel table, the empty runlist, CACHE1 push and pull, channel switching).
  [[nodiscard]] Nv50FifoStatus start();
  // Closes every channel (as close_channel does) and frees the runlists.
  void stop();
  bool ready() const { return ready_; }
  // 15.5 suspend step 3-4 (nvkm's channel fini): every running channel stopped (0x2600 bit 31 cleared) and taken off the runlist, every
  // engine context of every channel kicked out (10.8 steps 1-3) so that the engines write their state into the images, the six context
  // words put back (the images stay attached), then each table entry unbound. Every channel, object and image stays as it is, in
  // instance memory that the caller then saves. Calls other than resume(), stop() and the queries are refused until resume(). Timeout
  // when the runlist update or a context kick ran out (the suspend still completes: the context's last state may be lost).
  [[nodiscard]] Nv50FifoStatus suspend();
  // 15.5 resume (after instance memory is back): the PFIFO init of 10.2 with the empty runlist, then every channel that was running bound
  // and started again (two steps, 10.3; RAMFC and USERD keep the channel's state) and the runlist submitted.
  [[nodiscard]] Nv50FifoStatus resume_channels();
  bool suspended() const { return suspended_; }
  // The engines objects and contexts may be made for from now on (an engine that failed to start or was held in reset after a storm
  // is taken out; what channels already have stays until they close).
  void set_engines(Nv50EngineSet engines) { engines_ = engines; }
  Nv50EngineSet engines() const { return engines_; }

  // 10.3 steps 1-2: a channel id (1-126), its 64 KiB instance block, the channel VM (40 bits) joined to the block, an empty RAMHT and the
  // pushbuffer DMA object. The channel does not run until start_channel().
  [[nodiscard]] Nv50FifoStatus open_channel(uint32_t* id);
  // 10.3 steps 3-5: RAMFC for the IB ring at `ib_va` (in the channel VM, 8-byte aligned) of `ib_entries` entries (a power of two), USERD
  // cleared, the channel table entry bound then started, the runlist resubmitted with the channel.
  [[nodiscard]] Nv50FifoStatus start_channel(uint32_t id, uint64_t ib_va, uint32_t ib_entries);
  // Destruction (10.3): off the runlist (resubmitted), every engine context kicked out and detached (10.8), the table entry stopped then
  // unbound, objects, contexts, VM and instance block freed. Timeout when a runlist update or a context kick ran out: the channel is
  // closed all the same (10.8 step 2: "a timeout is reported but not fatal").
  [[nodiscard]] Nv50FifoStatus close_channel(uint32_t id);
  bool channel_open(uint32_t id) const;
  bool channel_running(uint32_t id) const;
  uint32_t open_channels() const;
  // The channel's instance block, or an invalid object for an id that is not open.
  Nv50Object instance_block(uint32_t id) const;
  // USERD of the channel (10.4): the BAR0 offset of its page.
  static constexpr uint32_t userd(uint32_t id) { return kUserdBase + id * kUserdStride; }
  // Submission (10.4): USERD IB_PUT (0x8c) = `ib_put`. The caller has written the pushbuffer and the IB entries and made them visible.
  [[nodiscard]] Nv50FifoStatus kick(uint32_t id, uint32_t ib_put);
  // Fault recovery (15.5): the channel is stopped (0x2600 bit 31 cleared, then unbound), taken off the runlist and every engine context
  // kicked out and freed (10.8); its work is lost. The id stays open, with channel_faulted() true, until close_channel(). BadArgument for
  // an id that is not open; Ok without doing anything for a channel that is already faulted. Timeout as for close_channel().
  [[nodiscard]] Nv50FifoStatus fault_channel(uint32_t id);
  bool channel_faulted(uint32_t id) const;
  // The open channel whose instance block starts at VRAM offset `instance` (a fault report's channel, 14.3, 14.4).
  [[nodiscard]] Optional<uint32_t> channel_of_instance(uint64_t instance) const;
  // The engine's context image on the channel, or an invalid object.
  Nv50Object context_image(uint32_t id, Nv50FifoEngine engine) const;

  // ---- The channel VM (9.2, 9.3) ----
  nv_memfifo::NvMemFifoAddressSpace* vm(uint32_t id);
  // Maps or unmaps in the channel's VM, then flushes the TLB of every engine that has a context on the channel (PGRAPH with the idle
  // wait of 9.3). Timeout when a flush ran out (the mapping is made).
  [[nodiscard]] Nv50FifoStatus vm_map(uint32_t id, const nv_memfifo::NvMemFifoMapRequest& request);
  [[nodiscard]] Nv50FifoStatus vm_unmap(uint32_t id, uint64_t va, uint64_t bytes);

  // ---- Engine contexts (10.8) ----
  // Allocates a zeroed context image of `bytes` (4 KiB aligned) and points the engine's slot at it. The image's CPU view comes back in
  // `image` for the caller to fill (the PGRAPH initial values, the PMPEG words). InUse when the engine already has one.
  [[nodiscard]] Nv50FifoStatus attach_context(uint32_t id, Nv50FifoEngine engine, uint64_t bytes, Nv50Object* image);
  // Kicks the context out (0xb860 / 0x2520, 0x32fc), clears the six words and frees the image. Timeout: the kick ran out (the words
  // are cleared and the image freed all the same).
  [[nodiscard]] Nv50FifoStatus detach_context(uint32_t id, Nv50FifoEngine engine);
  bool has_context(uint32_t id, Nv50FifoEngine engine) const;

  // ---- Objects (10.6, 10.7) ----
  // An object of class `cls` under `handle`: its instance (if the class has one) in the channel's object area and its RAMHT entry, both
  // written with PFIFO paused (10.10). The software class gets a RAMHT entry of engine 0 with the placeholder instance.
  [[nodiscard]] Nv50FifoStatus create_object(uint32_t id, uint32_t handle, uint16_t cls);
  // A DMA object (10.6) under `handle`: 24 bytes in the object area, RAMHT engine 0.
  [[nodiscard]] Nv50FifoStatus create_dma_object(uint32_t id, uint32_t handle, const nv_memfifo::NvMemFifoDmaObject& object);
  [[nodiscard]] Nv50FifoStatus destroy_object(uint32_t id, uint32_t handle);
  // The RAMHT context word of a handle.
  [[nodiscard]] Optional<uint32_t> lookup(uint32_t id, uint32_t handle) const;
  // The DMA object (classes 0x0002, 0x0003, 0x003d) under `handle`: its offset in the instance block >> 4, the form engines are given
  // DMA objects in (PCOUNTER's RECORD_DMA, the semaphore DMA of 10.7). Empty for another object, a missing handle or channel.
  [[nodiscard]] Optional<uint32_t> dma_object(uint32_t id, uint32_t handle) const;

  // ---- Pause (10.10) ----
  [[nodiscard]] Nv50FifoStatus pause();
  void resume();

  // ---- The software class (10.7) ----
  // INvMemFifoSoftwareObjects (called from the PFIFO CACHE_ERROR handler, nvmf_nv04_pfifo_intr): SET_OBJECT of a software object, then its
  // methods 0x018c, 0x0400, 0x0404 and 0x0408.
  bool bind_object(uint32_t channel, uint32_t subchannel, uint32_t handle) override;
  bool method(uint32_t channel, uint32_t subchannel, uint32_t method, uint32_t data) override;
  const Nv50VblankSemaphore* vblank_semaphore(uint32_t id) const;
  // A vblank of `head` happened: releases every semaphore armed on it (0x1704, 0x1710, BAR flush, the offset and the value), in channel id
  // order, and disarms it. Returns how many were released. Runs in a thread (the BAR flush polls).
  uint32_t vblank_release(uint32_t head);

 private:
  struct Object {
    uint32_t handle = 0;
    uint16_t cls = 0;
    bool software = false;
    uint64_t offset = 0;   // in the instance block; 0 for none
  };
  struct Channel {
    explicit Channel(allocators::IAllocator& allocator) : objects(allocator) {}
    Nv50Object block;
    nv_memfifo::NvMemFifoNv50Channel layout;
    UniquePointer<nv_memfifo::NvMemFifoAddressSpace> vm;
    bool vm_joined = false;
    nv_memfifo::NvMemFifoRamht ramht;
    RangeAllocator<512> area;   // the object area of the instance block, after RAMHT (room for 352 DMA objects at most)
    uint32_t pushbuf = 0;       // the pushbuffer DMA object's offset in the block
    uint32_t table_value = 0;   // the channel table entry without the enable bit
    bool running = false;
    bool faulted = false;
    Nv50Object contexts[static_cast<uint8_t>(Nv50FifoEngine::Count)];
    List<Object> objects;
    uint8_t software_subchannels = 0;   // subchannels bound to a software object
    Nv50VblankSemaphore vblank;
  };

  Channel* channel(uint32_t id);
  const Channel* channel(uint32_t id) const;
  [[nodiscard]] Nv50FifoStatus commit_runlist();
  [[nodiscard]] Nv50FifoStatus flush_vm(const Channel& c);
  [[nodiscard]] Nv50FifoStatus insert(Channel& c, uint32_t id, uint32_t handle, uint32_t engine, Optional<uint32_t> instance,
                                      const Object& object);
  void free_channel(uint32_t id);
  Object* find_object(Channel& c, uint32_t handle);

  allocators::IAllocator& allocator_;
  Nv50Chip chip_;
  Nv50EngineSet engines_;
  nv_memfifo::NvMemFifoChip memfifo_;
  driver::IRegisterSpace& bar0_;
  driver::ITimeSource& time_;
  Nv50Instmem& instmem_;
  Nv50Object runlist_buffers_[2];
  UniquePointer<nv_memfifo::NvMemFifoRunlist> runlist_;
  nv_memfifo::NvMemFifoRunlistItem runlist_items_[kNv50Channels];
  UniquePointer<Channel> channels_[kNv50Channels];
  bool ready_ = false;
  bool suspended_ = false;
};

}  // namespace hardware::nv_nv50
