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

// Channels (docs/Hardware/Nvidia/MemoryAndFifo.md 5.4-5.9, 6.5, 10.2, 10.5 and 10.7): the RAMFC of every generation for a new channel,
// the NV04-NV4x channel stop with its register save into RAMFC, binding, enabling, disabling, preempting and unbinding per generation
// (the GA100+ channel-RAM commands and the internal doorbell included), where USERD lives and how it is cleared, and the GF100+ engine
// context pointers (the GV100+ copy-engine method buffer and the GR valid bit).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoMmu.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::nv_memfifo {

// ---- RAMFC (10.5) ----

// NV04-NV4x DMA channel: the pushbuffer DMA object (its offset in instance memory, 16-byte aligned) and where fetching starts.
struct NvMemFifoDmaChannel {
  uint32_t pushbuf_offset = 0;    // byte offset in the pushbuffer DMA object: DMA_PUT = DMA_GET = this
  uint32_t pushbuf_object = 0;    // instance-memory offset of the DMA object
  bool big_endian = false;        // DMA_FETCH bit 31
};
// The DMA_FETCH value for a new channel: trigger 128 bytes, size 128 bytes, 8 requests (| big-endian).
inline constexpr uint32_t nvmf_nv04_dma_fetch(bool big_endian) { return 0x00000078u | 0x00006000u | 0x00080000u | (big_endian ? 0x80000000u : 0u); }
// Writes channel `channel`'s RAMFC entry (ramfc_bytes x channel into `ramfc`, the RAMFC area of PRAMIN), cleared first.
[[nodiscard]] bool nvmf_nv04_ramfc(const NvMemFifoChip& chip, ByteView ramfc, uint32_t channel, const NvMemFifoDmaChannel& dma);

struct NvMemFifoGpfifo {
  uint64_t address = 0;           // the ring, 8-byte aligned, below 2^40
  uint32_t entries = 0;           // a power of two (8 bytes each)
};

// NV50/G84 RAMFC in the channel's instance block (layout of nvmf_nv50_channel_layout), cleared first.
struct NvMemFifoNv50Ramfc {
  uint64_t instance = 0;          // the instance block's VRAM address (4 KiB aligned)
  NvMemFifoGpfifo gpfifo;
  uint32_t pushbuf_object = 0;    // offset of the pushbuffer DMA object in the instance block (16-byte aligned)
  uint32_t ramht_entries = 4096;  // the channel's RAMHT (at the layout's RAMHT offset), a power of two >= 512
};
[[nodiscard]] bool nvmf_nv50_ramfc(const NvMemFifoChip& chip, ByteView block, const NvMemFifoNv50Ramfc& ramfc);

// GF100 and later RAMFC (instance block 0x000-0x1ff, cleared first).
struct NvMemFifoRamfc {
  NvMemFifoGpfifo gpfifo;
  uint64_t userd = 0;             // GF100-TU10x: USERD address (512-byte aligned); GA100+ take it from the runlist entry
  NvMemFifoAperture userd_aperture = NvMemFifoAperture::Vram;
  uint32_t channel = 0;           // GK104+: 0xe8 [11:0]
  bool privileged = false;        // GK104+: HCE_PRIV_MODE; GV100+: also CONFIG AUTH_LEVEL
  uint32_t nonstall_vector = 0;   // GA100+: INTR_NOTIFY [11:0] (the runlist's non-stall vector)
};
[[nodiscard]] bool nvmf_ramfc(const NvMemFifoChip& chip, ByteView block, const NvMemFifoRamfc& ramfc);

// ---- Channel control (10.7) ----

struct NvMemFifoChannelRef {
  uint32_t id = 0;
  uint64_t instance = 0;                              // NV50/G84: the instance block (its RAMFC is bound); GF100-TU10x: the bound block
  NvMemFifoAperture aperture = NvMemFifoAperture::Vram;
  uint32_t runlist = 0;                               // GK104-TU10x: 0x800004 [19:16]
  uint32_t block = 0;                                 // GA100+: the runlist block (BAR0)
  uint32_t channel_ram = 0;                           // GA100+: its channel RAM (BAR0, NvMemFifoRunlistBlock::channel_ram)
  uint32_t block_channels = 0;                        // GA100+: channels of the runlist
};

// NV04-NV4x: nothing; NV50/G84: the channel table entry (RAMFC >> 12 or >> 8, | enable); GF100: 0x003000 + 8c; GK104-TU10x: 0x800000 + 8c
// and the runlist field; GA100+: nothing (the runlist entry carries the instance block).
[[nodiscard]] NvMemFifoWait nvmf_channel_bind(const NvMemFifoChip& chip, driver::IRegisterSpace& bar0, const NvMemFifoChannelRef& channel);
// NV04-NV4x: the MODE bit; GF100: 0x003004 + 8c = 0x001f0001; GK104-TU10x: ENABLE_SET; GA100+: channel RAM 2, then the internal doorbell.
// NV50/G84 channels run by being on the runlist: Unsupported.
[[nodiscard]] NvMemFifoWait nvmf_channel_enable(const NvMemFifoChip& chip, driver::IRegisterSpace& bar0, const NvMemFifoChannelRef& channel);
// GF100: clear 0x003004 + 8c bit 0; GK104-TU10x: ENABLE_CLR; GA100+: channel RAM 3. NV04-NV4x use nvmf_nv04_channel_stop.
[[nodiscard]] NvMemFifoWait nvmf_channel_disable(const NvMemFifoChip& chip, driver::IRegisterSpace& bar0, const NvMemFifoChannelRef& channel);
// Preempt a channel (GF100-TU10x) or a TSG (GK110+: 0x01000000 | id; GA100+ runlist +0x098), polling the pending bit for 2000 ms.
[[nodiscard]] NvMemFifoWait nvmf_channel_preempt(const NvMemFifoChip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time,
                                                 const NvMemFifoChannelRef& channel, bool tsg, uint32_t tsg_id);
// GA100+: preempt the whole runlist (+0x098 = 0, poll bit 21).
[[nodiscard]] NvMemFifoWait nvmf_runlist_preempt(const NvMemFifoChip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time, uint32_t block);
// NV50/G84 clear the table entry; GF100 0x003000 + 8c = 0; GK104-TU10x 0x800000 + 8c = 0; GA100+ channel RAM 0xffffffff.
[[nodiscard]] NvMemFifoWait nvmf_channel_unbind(const NvMemFifoChip& chip, driver::IRegisterSpace& bar0, const NvMemFifoChannelRef& channel);

// GA100+ channel-RAM state commands (5.9).
enum class NvMemFifoChannelRamCommand : uint32_t {
  Enable = 0x2,
  Disable = 0x3,
  ForceContextReload = 0x200,
  ClearPbdmaFaulted = 0x11,
  ClearEngineFaulted = 0x21,
  ClearAll = 0xffffffffu,
};
[[nodiscard]] NvMemFifoWait nvmf_channel_ram_command(const NvMemFifoChip& chip, driver::IRegisterSpace& bar0, const NvMemFifoChannelRef& channel,
                                                     NvMemFifoChannelRamCommand command);

// NV04-NV4x stop (10.7): CACHES off; if the channel is loaded, stop the pusher and puller, save the registers into its RAMFC entry, zero
// them, reset GET/PUT and load the "no channel" id; then clear its MODE bit and turn CACHES back on.
[[nodiscard]] NvMemFifoWait nvmf_nv04_channel_stop(const NvMemFifoChip& chip, driver::IRegisterSpace& bar0, ByteView ramfc, uint32_t channel);

// ---- USERD (6.5, 10.2) ----

inline constexpr uint32_t kNvmfUserdPut = 0x40, kNvmfUserdGet = 0x44, kNvmfUserdReference = 0x48, kNvmfUserdPutHi = 0x4c,
                          kNvmfUserdTopLevelGet = 0x58, kNvmfUserdTopLevelGetHi = 0x5c, kNvmfUserdGetHi = 0x60, kNvmfUserdGpGet = 0x88,
                          kNvmfUserdGpPut = 0x8c;

enum class NvMemFifoUserdKind : uint8_t {
  Bar0,       // NV04-NV4x, NV50/G84: a window of BAR0
  Bar1Array,  // GF100-GP10x: one slot of the USERD array PFIFO finds through 0x002254, mapped in BAR1
  Anywhere,   // GV100+: 0x200 bytes the driver places (VRAM or system memory), named in RAMFC / the runlist entry
};
struct NvMemFifoUserdLocation {
  NvMemFifoUserdKind kind = NvMemFifoUserdKind::Anywhere;
  uint64_t offset = 0;    // BAR0 offset, or BAR1 offset of the slot (array base + stride x channel)
  uint32_t bytes = 0;     // the slot's size
};
// Where channel `channel`'s USERD is. `array_bar1` is the BAR1 offset of the USERD array (GF100-GP10x). Empty for an unusable channel.
[[nodiscard]] Optional<NvMemFifoUserdLocation> nvmf_userd_location(const NvMemFifoChip& chip, uint32_t channel, uint64_t array_bar1);
// Clears the GPFIFO-era words 0x40-0x5c, 0x60, 0x88 and 0x8c before a channel starts.
[[nodiscard]] bool nvmf_userd_clear(ByteView userd);

// ---- Engine context pointers (GF100+, 10.5) ----

enum class NvMemFifoContextEngine : uint8_t { Gr, Ce, Sec, Mspdec, Msppp, Msvld, Vic, Msenc, Nvdec, Nvenc };

// Binds the context at `va` (4 KiB aligned, in the channel's address space) of engine `engine` instance `instance`: every slot of 10.5
// gets va | 4 (virtual) and the high word; NVDEC and NVENC 0 also their second slot; GV100+ GR sets RAMFC 0xac bit 16; GV100+ CE writes
// the method-buffer address (a BAR2 address, no mode bit) to 0x220/0x224 and sets 0xac bit 17. Unsupported where the engine has no
// context pointer on the chip (Kepler-Pascal copy engines, SEC after GK104, ...).
[[nodiscard]] NvMemFifoWait nvmf_engine_context_bind(const NvMemFifoChip& chip, ByteView block, NvMemFifoContextEngine engine, uint32_t instance,
                                                     uint64_t va);
// Zeroes the same slots and clears the valid bit.
[[nodiscard]] NvMemFifoWait nvmf_engine_context_unbind(const NvMemFifoChip& chip, ByteView block, NvMemFifoContextEngine engine,
                                                       uint32_t instance);

}  // namespace hardware::nv_memfifo
