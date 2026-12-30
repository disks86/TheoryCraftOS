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

// The copy and video engines of a driving Fermi device (docs/Hardware/Nvidia/NVC0Fermi.md 7.1 step 8, 8.1, 8.5, 13.1, 13.3, 14.2,
// 10.11): the five engine Falcons of NvFermiEngines composed with the device's memory and PFIFO.
//
// - Bring-up (7.1 step 8, after PFIFO and PGRAPH): each engine the board has (1.4, the fuses of 7.2) is started with its firmware, or left
//   down with the reason. The copy engines run nouveau's built-in firmware, which this OS has no image of (status file G6): the owner
//   passes code and data in (`NvFermiEngineSetConfig::copy`), and without them CE0/CE1 stay down (NoFirmware) and their classes are not
//   offered. The video engines run NVIDIA's images through IFirmwareSource (8.5): the self-bootstrapping one is placed in instance memory
//   (VRAM, 256-byte aligned, kept while the engine runs, flushed through the BAR before the DMA) or the d/c pair goes in by PIO. 13.3: a
//   video engine without its firmware is not advertised.
// - Engine contexts (13.3): a zeroed object in instance memory per channel and engine, mapped into the channel's address space with 4 KiB
//   pages, its VA | 4 in the RAMFC pointer of the engine (CE0 0x230, CE1 0x240, MSPDEC 0x250, MSPPP 0x260, MSVLD 0x270).
// - Interrupts (14.2): the copy engines' error (8.5) names the faulting channel, which is queued for the recovery of 10.11 with that
//   engine; a halted firmware (bit 4) takes the engine down (its PMC bit leaves the armed set and its class is no longer offered); the
//   other bits are acknowledged.
// - Recovery (10.11 step 3): after the PMC pulse the engine's firmware is loaded and started again from the images kept.
//
// Not synchronized: the device calls everything under its lock (bring-up and stop in start()/stop(), contexts in create/destroy_channel,
// interrupts and the reinit hook in the deferred work).
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/FirmwareSource.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiEngines.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiFalconInterrupt.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiFifo.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiMemory.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/FixedString.hpp"
#include "Utility/Optional.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::nv_fermi {

// The engine bits of NvFermiChannelConfig::engines and of NvFermiEngineSet::up(): bit (1 << NvFermiFalconId).
constexpr uint8_t nvf_falcon_bit(NvFermiFalconId id) { return static_cast<uint8_t>(1u << static_cast<uint32_t>(id)); }
inline constexpr uint8_t kNvfFalconCopyBits = (1u << 0) | (1u << 1);
inline constexpr uint8_t kNvfFalconVideoBits = (1u << 2) | (1u << 3) | (1u << 4);
// The runlist engine of a falcon (10.1) and back.
NvFermiEngine nvf_fifo_engine_of_falcon(NvFermiFalconId id);
[[nodiscard]] Optional<NvFermiFalconId> nvf_falcon_of_fifo_engine(NvFermiEngine engine);

// The copy-engine firmware (code and data, nouveau's ce gf100.fuc3 build): the owner's images (G6).
struct NvFermiCopyImages {
  ConstByteView code;
  ConstByteView data;
};

struct NvFermiEngineSetConfig {
  NvFermiCopyImages copy;                       // empty: the copy engines stay down (NoFirmware)
  driver::IFirmwareSource* firmware = nullptr;  // NVIDIA's video images (8.5); null: the video engines stay down
};

// The context object of 13.3: 256 bytes used, allocated as one 4 KiB page so it can be mapped with a 4 KiB PTE of its own.
inline constexpr uint64_t kNvfEngineContextBytes = 0x1000;
inline constexpr uint64_t kNvfEngineContextUsed = 0x100;

// One pass of an engine's interrupt (14.2).
struct NvFermiEngineInterrupt {
  NvFermiFalconId id = NvFermiFalconId::Ce0;
  uint32_t pending = 0;          // acknowledged in base + 0x004
  bool device_lost = false;      // the falcon read all-ones (nothing acknowledged)
  bool halted = false;           // bit 4: the engine was taken down
  bool error = false;            // a copy engine's error (8.5)
  NvFermiCeReport ce;            // the decode, for a copy engine
  bool channel_queued = false;   // the faulting channel was found and queued for 10.11
  uint32_t channel = 0;
};

class NvFermiEngineSet {
 public:
  NvFermiEngineSet(allocators::IAllocator& allocator, const NvFermiChip& chip, const NvFermiEngineFuses& fuses, driver::IRegisterSpace& bar0,
                   driver::ITimeSource& time, NvFermiMemory& memory, NvFermiFifo& fifo);
  ~NvFermiEngineSet() { stop(); }
  NvFermiEngineSet(const NvFermiEngineSet&) = delete;
  NvFermiEngineSet& operator=(const NvFermiEngineSet&) = delete;

  // Starts every engine the board has that has its firmware. Never fails as a whole: `status(id)` says, per engine, Ok (up), Unsupported
  // (not on this board: 1.4, fuses), NoFirmware (no images; `missing(id)` names the video image looked for), NoSpace (out of memory for
  // the images), or the status of the falcon bring-up (8.1: Timeout, NoDevice, DeviceError, NoSpace for an image above the limits).
  void start(const NvFermiEngineSetConfig& config);
  // Shuts every engine down (8.1), releases every context, the kept images and the self-bootstrap blocks. The channels must be gone
  // already (PFIFO stopped first), so the contexts only give their memory back.
  void stop();

  uint8_t up() const { return up_; }   // nvf_falcon_bit per running engine
  uint8_t copy_up() const { return up_ & kNvfFalconCopyBits; }
  uint8_t video_up() const { return static_cast<uint8_t>((up_ & kNvfFalconVideoBits) >> 2); }   // bit 0 MSVLD, 1 MSPDEC, 2 MSPPP
  NvFermiStatus status(NvFermiFalconId id) const { return status_[index(id)]; }
  const FixedString<64>& missing(NvFermiFalconId id) const { return missing_[index(id)]; }
  bool self_bootstrapped(NvFermiFalconId id) const { return boot_block_[index(id)] != 0; }
  uint64_t boot_address(NvFermiFalconId id) const { return boot_block_[index(id)]; }
  // The PMC interrupt bits (14.1) of the running engines.
  uint32_t interrupt_mask() const;

  // 13.3: contexts for the engines in `engines` (nvf_falcon_bit) on live channel `id`. Unsupported when one is not up; BadArgument for a
  // channel that is not live or already has one of them; NoSpace when instance memory or the channel's address space is full; the
  // statuses of the mapping and the RAMFC write. On failure nothing of this call stays (contexts made before it stay).
  [[nodiscard]] NvFermiStatus attach(uint32_t id, uint8_t engines);
  // After the channel is destroyed: its context objects go back to instance memory (the mappings went with its address space).
  void forget(uint32_t id);
  uint8_t contexts_of(uint32_t id) const { return id < kNvfChannels ? channels_[id].engines : 0; }
  uint64_t context_vram(uint32_t id, NvFermiFalconId falcon) const;
  uint64_t context_va(uint32_t id, NvFermiFalconId falcon) const;
  uint32_t live_contexts() const { return live_contexts_; }

  // 14.2 for one engine: the pending bits, acknowledged. A copy engine's error queues its channel for 10.11 (`fifo.queue_recovery`); a
  // halt takes the engine down. A pass on an engine that is not up acknowledges nothing.
  NvFermiEngineInterrupt interrupt(NvFermiFalconId id);
  // 10.11 step 3 after the engine's PMC pulse: the firmware loaded and started again. False when the engine was not up or the restart
  // failed (the engine is then down, `status(id)` the failure).
  bool reinit(NvFermiFalconId id);
  uint32_t restarts() const { return restarts_; }

 private:
  // A started engine: its falcon and the images kept for a restart (the PIO pair, or the self-bootstrapping image's bytes).
  struct Engine {
    Engine(allocators::IAllocator& allocator, driver::IRegisterSpace& bar0, driver::ITimeSource& time, const NvFermiChip& chip, NvFermiFalconId id)
        : falcon(bar0, time, chip, id), code(allocator), data(allocator) {}
    NvFermiEngineFalcon falcon;
    ByteBuffer code;
    ByteBuffer data;
  };
  struct ChannelContexts {
    uint8_t engines = 0;
    uint64_t vram[kNvfEngineFalcons] = {};
    uint64_t va[kNvfEngineFalcons] = {};
  };

  static uint32_t index(NvFermiFalconId id) { return static_cast<uint32_t>(id) % kNvfEngineFalcons; }
  [[nodiscard]] NvFermiStatus start_copy(NvFermiFalconId id, const NvFermiCopyImages& images);
  [[nodiscard]] NvFermiStatus start_video(NvFermiFalconId id, driver::IFirmwareSource& source);
  [[nodiscard]] NvFermiStatus boot(NvFermiFalconId id);   // the falcon start from the kept images
  [[nodiscard]] NvFermiStatus attach_one(uint32_t id, NvFermiFalconId falcon, uint64_t* vram, uint64_t* va);
  void take_down(NvFermiFalconId id, NvFermiStatus why);
  void release_engine(NvFermiFalconId id);

  allocators::IAllocator& allocator_;
  NvFermiChip chip_;
  NvFermiEngineFuses fuses_;
  driver::IRegisterSpace& bar0_;
  driver::ITimeSource& time_;
  NvFermiMemory& memory_;
  NvFermiFifo& fifo_;
  UniquePointer<Engine> engines_[kNvfEngineFalcons];   // non-null while that engine is up
  NvFermiStatus status_[kNvfEngineFalcons] = {NvFermiStatus::NoFirmware, NvFermiStatus::NoFirmware, NvFermiStatus::NoFirmware,
                                              NvFermiStatus::NoFirmware, NvFermiStatus::NoFirmware};
  FixedString<64> missing_[kNvfEngineFalcons];
  uint64_t boot_block_[kNvfEngineFalcons] = {};       // instance-memory block of a self-bootstrapping image (0: PIO)
  uint8_t up_ = 0;
  ChannelContexts channels_[kNvfChannels];
  uint32_t live_contexts_ = 0;
  uint32_t restarts_ = 0;
};

}  // namespace hardware::nv_fermi
