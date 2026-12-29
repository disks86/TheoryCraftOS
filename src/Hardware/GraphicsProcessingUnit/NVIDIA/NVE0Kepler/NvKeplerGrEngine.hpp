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

// The PGRAPH engine of one Kepler GPU above the register-level bring-up (docs/Hardware/Nvidia/NVE0Kepler.md 7.5 step 24, 8.1, 8.2,
// 10.3, 11.2, 11.3, 11.5), on the Falcon unit's FECS/GPCCS host interface (NvFalconGr) and on this unit's instance memory, VMs and
// channels:
//
//   - nvk_gr_read_firmware: NVIDIA's four context-switch images (fuc409c/d for FECS, fuc41ac/d for GPCCS), each tried as
//     `nouveau/nvXX_<name>` first and then `nouveau/<name>` (8.1).
//   - NvKeplerGrEngine::start: step 24 of 7.5 with NVIDIA's firmware (8.2 "Loading NVIDIA's firmware": MC_UNK260 around the PIO uploads, the
//     start handshake, the watchdog and the three size queries), the three global buffers of 11.2 allocated once in instance memory, and,
//     the first time, the golden context image of 11.5 built on a temporary channel of the GR runlist: its 0x80000 + context-size
//     buffer mapped privileged, the GR context pointer at buffer VA + 0x80000, steps 1-4, FECS BIND_POINTER and the image header words,
//     step 7 with the buffers mapped in that channel, WFI_GOLDEN_SAVE, 0x409b00 bit 31 cleared, the image copied out and the pointer
//     cleared again (step 9).
//   - NvKeplerGrContext: the PGRAPH state of one real channel (11.2, 11.5 "Each real channel"): the three global buffers mapped in the
//     channel's VM (page pool and bundle CB privileged, the attribute CB not), its own 0x1000-byte mmio list (privileged) holding the
//     buffer and distribution registers of 11.2 and 11.3 with the channel's VAs, its context buffer filled from the golden image with
//     the NVIDIA firmware's header words, and the GR context pointer of 10.3 in the channel's instance block.
//
// Only NVIDIA's external firmware is driven: nouveau's own FECS/GPCCS programs are its own design and are not reproduced (status file,
// open gaps), so the nouveau header words of 11.5 are not written either.
//
// Not synchronized: the device serializes (FECS takes one method at a time, and the channels and VMs underneath take no locks). Nothing
// here runs in an interrupt handler. A failed start() leaves the falcons as they are; the owner turns PGRAPH off through PMC_ENABLE
// (15.6), which resets them.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/FirmwareSource.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalcon.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalconGr.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerChannel.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerGrTopology.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::nv_kepler {

// 11.5: the golden buffer is 0x80000 bytes followed by the image; the GR context pointer of the golden channel points at the image.
inline constexpr uint64_t kNvKeplerGoldenOffset = 0x80000;
// The largest context image this unit accepts from FECS (a Kepler image is a few hundred KiB; anything this large is a broken answer).
inline constexpr uint32_t kNvKeplerMaxContextBytes = 0x400000;
// 11.5, the NVIDIA firmware's context header words (byte offsets in the image).
inline constexpr uint32_t kNvKeplerCtxPatchCount = 0x10;
inline constexpr uint32_t kNvKeplerCtxPatchLo = 0x14;
inline constexpr uint32_t kNvKeplerCtxPatchHi = 0x18;
inline constexpr uint32_t kNvKeplerCtxZcullMode = 0x1c;   // 1 = NO_CTXSW
inline constexpr uint32_t kNvKeplerCtxZcullPtr = 0x20;
inline constexpr uint32_t kNvKeplerCtxPm = 0x28;
inline constexpr uint32_t kNvKeplerCtxPmPtr = 0x2c;
inline constexpr uint32_t kNvKeplerCtxSaveOps = 0xf4;
inline constexpr uint32_t kNvKeplerCtxRestoreOps = 0xf8;
inline constexpr uint32_t kNvKeplerCtxHeaderBytes = 0x100;
inline constexpr uint32_t kNvKeplerFecsCurrentValid = 0x80000000u;   // 0x409b00 bit 31 (11.5 step 8)

// The FECS/GPCCS images of 8.1.
struct NvKeplerGrFirmware {
  explicit NvKeplerGrFirmware(allocators::IAllocator& allocator)
      : fecs_code(allocator), fecs_data(allocator), gpccs_code(allocator), gpccs_data(allocator) {}
  ByteBuffer fecs_code, fecs_data, gpccs_code, gpccs_data;
  char missing[48] = {};   // the unprefixed name of the first image that was not found (for the driver's status text)
};

// Reads the four images. NoFirmware when one is missing under both names (`missing` names it), BadFirmware for an image whose size is
// not a multiple of 4 bytes, BadArgument for a chip without a firmware prefix.
[[nodiscard]] NvKeplerStatus nvk_gr_read_firmware(driver::IFirmwareSource& source, const NvKeplerChip& chip, NvKeplerGrFirmware* out);

// The Falcon unit's statuses as this unit's: a refused, truncated or oversized image and a firmware error answer are BadFirmware, a
// priv-blocked falcon BadState.
NvKeplerStatus nvk_status_from_falcon(nv_falcon::NvFalconStatus status);

// The FECS instance word of a VRAM instance block (8.2 BIND_POINTER, 11.5 steps 6 and 8): 0x80000000 | address >> 12, aperture 0.
[[nodiscard]] Optional<uint32_t> nvk_fecs_instance_word(uint64_t instance_address);

// The global buffers mapped into one VM (11.2): page pool and bundle CB privileged, the attribute CB not.
struct NvKeplerGrMappings {
  NvKeplerMapping pagepool, bundle, attrib;
  // The VAs as the buffer registers take them, with the chip's bundle CB size.
  NvKeplerGrBuffers vas(uint32_t bundle_bytes) const;
};
// Maps the three buffers of `gr` into `vm`; on failure nothing stays mapped.
class NvKeplerGrContext;

class NvKeplerGrEngine {
 public:
  // `fifo` must have been started; `topology` is PGRAPH's (nvk_gr_topology). PGRAPH must have been initialised (nvk_gr_init, steps 1-23)
  // before start().
  NvKeplerGrEngine(allocators::IAllocator& allocator, NvKeplerFifoManager& fifo, const NvKeplerGrTopology& topology);
  ~NvKeplerGrEngine() { (void)stop(); }
  NvKeplerGrEngine(const NvKeplerGrEngine&) = delete;
  NvKeplerGrEngine& operator=(const NvKeplerGrEngine&) = delete;

  // 7.5 step 24 and 11.5. BadState when the FIFO is not ready, GR has no runlist or this chip's FECS cannot be configured; the statuses
  // of the falcon start (BadFirmware for an image that does not fit or a firmware that answers with an error, Timeout when it never
  // reports ready) and of the golden-context steps; BadFirmware for a context size of 0, past kNvKeplerMaxContextBytes or not a multiple
  // of 4; OutOfMemory for the buffers or the golden channel. On failure every buffer and the golden channel are given back. A second
  // start() (after resume) restarts the falcons and keeps the golden image when the context size is unchanged.
  [[nodiscard]] NvKeplerStatus start(const NvKeplerGrFirmware& firmware);
  // Frees the global buffers and the golden image. BadState while a channel context still exists; the golden channel's destroy status
  // when a channel kept after a failed build still cannot be destroyed.
  [[nodiscard]] NvKeplerStatus stop();
  // 15.8 step 1: PGRAPH's part of a suspend. The falcons are released (the FECS/GPCCS reset of 8.11) and the engine is not ready until
  // start() runs again after resume; the global buffers, the golden image and every channel context are kept. BadState when the
  // falcons cannot be driven on this chip; the reset's status otherwise.
  [[nodiscard]] NvKeplerStatus suspend();
  bool ready() const { return ready_; }

  uint32_t context_bytes() const { return sizes_.context; }
  const nv_falcon::NvFalconGrSizes& sizes() const { return sizes_; }
  ConstByteView golden() const { return golden_ ? golden_->view() : ConstByteView(); }
  const NvKeplerObject& pagepool() const { return pagepool_; }
  const NvKeplerObject& bundle() const { return bundle_; }
  const NvKeplerObject& attrib() const { return attrib_; }
  const NvKeplerGrTopology& topology() const { return topology_; }
  NvKeplerFifoManager& fifo() { return fifo_; }
  nv_falcon::NvFalconGr& falcons() { return falcon_gr_; }
  uint32_t contexts() const { return contexts_; }
  allocators::IAllocator& allocator() const { return allocator_; }

 private:
  friend class NvKeplerGrContext;
  [[nodiscard]] NvKeplerStatus allocate_buffers();
  void free_buffers();
  [[nodiscard]] NvKeplerStatus build_golden(uint32_t runlist);
  [[nodiscard]] NvKeplerStatus golden_steps();
  // Gives the golden channel and its memory back; the status of the channel's destroy (on a failure everything is kept).
  [[nodiscard]] NvKeplerStatus release_scratch();

  allocators::IAllocator& allocator_;
  NvKeplerFifoManager& fifo_;
  NvKeplerGrTopology topology_;
  nv_falcon::NvFalconChip falcon_chip_;
  bool falcon_ok_ = false;
  nv_falcon::NvFalcon fecs_;
  nv_falcon::NvFalcon gpccs_;
  nv_falcon::NvFalconGr falcon_gr_;
  nv_falcon::NvFalconGrSizes sizes_;
  NvKeplerObject pagepool_, bundle_, attrib_;
  UniquePointer<ByteBuffer> golden_;   // freed whole at stop(): a ByteBuffer keeps its storage when cleared
  // The temporary channel of 11.5 while the golden image is built (kept only when its destroy failed).
  UniquePointer<NvKeplerVm> scratch_vm_;
  UniquePointer<NvKeplerChannel> scratch_channel_;
  NvKeplerGrMappings scratch_buffers_;
  NvKeplerObject scratch_buffer_;
  NvKeplerMapping scratch_map_;
  uint32_t contexts_ = 0;
  bool ready_ = false;
};

// Maps the three buffers of `gr` into `vm`; on failure nothing stays mapped.
[[nodiscard]] NvKeplerStatus nvk_gr_map_buffers(NvKeplerGrEngine& gr, NvKeplerVm& vm, NvKeplerGrMappings* out);
void nvk_gr_unmap_buffers(NvKeplerVm& vm, NvKeplerGrMappings* mappings);

class NvKeplerGrContext {
 public:
  // `channel` must live in `vm` and be on GR's runlist.
  NvKeplerGrContext(NvKeplerGrEngine& gr, NvKeplerChannel& channel, NvKeplerVm& vm) : gr_(gr), channel_(channel), vm_(vm) {}
  ~NvKeplerGrContext() { (void)destroy(); }
  NvKeplerGrContext(const NvKeplerGrContext&) = delete;
  NvKeplerGrContext& operator=(const NvKeplerGrContext&) = delete;

  // BadState when PGRAPH is not started, the channel is not live, is on another runlist or the context exists; OutOfMemory for the mmio
  // list, the context buffer or VA; BadState when the mmio list overflows. On failure nothing stays allocated, mapped or bound.
  [[nodiscard]] NvKeplerStatus create();
  // Gives everything back. BadState while the channel still holds its instance block (live, or kept after a failed destroy): the
  // hardware may still load this context, so it is kept until the channel is gone.
  [[nodiscard]] NvKeplerStatus destroy();
  bool live() const { return live_; }

  uint64_t context_va() const { return context_map_.va; }
  uint64_t mmio_va() const { return mmio_map_.va; }
  uint32_t mmio_pairs() const { return mmio_pairs_; }
  const NvKeplerGrMappings& buffers() const { return buffers_; }
  const NvKeplerObject& context() const { return context_; }
  const NvKeplerObject& mmio() const { return mmio_; }

 private:
  void release();

  NvKeplerGrEngine& gr_;
  NvKeplerChannel& channel_;
  NvKeplerVm& vm_;
  NvKeplerGrMappings buffers_;
  NvKeplerObject mmio_, context_;
  NvKeplerMapping mmio_map_, context_map_;
  uint32_t mmio_pairs_ = 0;
  bool bound_ = false;
  bool live_ = false;
};

}  // namespace hardware::nv_kepler
