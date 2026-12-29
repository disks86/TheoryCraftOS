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

// PGRAPH of a driving Fermi device (docs/Hardware/Nvidia/NVC0Fermi.md 7.1 step 8, 7.6, 7.7, 11.2, 11.3, 11.8, 14.4):
//
//   start(): NVIDIA's context-switch firmware read through IFirmwareSource (8.2: nouveau/nvXX_fuc409c/d, fuc41ac/d), the ZBC defaults,
//            the three global buffers of 11.2 in VRAM, the init sequence of 7.6 steps 1-17 (nvf_gr_bring_up), then the golden context
//            of 11.3 on a kernel channel made for it (a 0x80000 + context_size buffer in instance memory, mapped in that channel's VM),
//            the golden image kept, the kernel channel and its buffer given back;
//   attach(): the PGRAPH context of one channel (11.2): the global buffers mapped into its VM (4 KiB pages; page pool and bundle
//            buffer privileged, attribute buffer not), the patch list, the context image (a copy of the golden one with the header of
//            NVIDIA's firmware) and the patch buffer in instance memory, both mapped privileged, RAMFC 0x210/0x214 bound;
//   recover(): the PGRAPH reset of 7.7 with the golden image kept (the reinit hook of the PFIFO recovery, 10.11 step 3);
//   interrupt(): one PGRAPH interrupt (14.4); a channel error names the channel's instance block for the recovery;
//   ZBC (11.8): adding a colour or depth to the table and writing it to PGRAPH and the L2 (the FERMI_A ZBC_COLOR/ZBC_DEPTH interface of
//            section 17); the table is written again by every init sequence (7.6 step 16, the recovery).
//
// The built-in firmware of 8.2 is not offered: its images are built from fuc assembly the repository cannot assemble (status file, G6), so
// without NVIDIA's images start() reports NoFirmware and PGRAPH stays off.
//
// Not synchronized: NvFermiDevice calls every member with its device lock held. The channel contexts live in instance memory, which
// NvFermiMemory owns; a channel's mappings go with its address space when NvFermiFifo releases the channel, so forget() only gives the
// memory back.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/FirmwareSource.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiFecs.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiFifo.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiGrContext.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiGrInterrupt.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiGrTopology.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiStatus.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiZbc.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/FixedString.hpp"

namespace hardware::nv_fermi {

// Where start() stopped.
enum class NvFermiGraphStep : uint8_t { None, Firmware, Buffers, Init, Channel, Golden, Done };
const char* nvf_graph_step_name(NvFermiGraphStep step);

class NvFermiGraph final : private INvFermiGrContextBinding {
 public:
  NvFermiGraph(allocators::IAllocator& allocator, const NvFermiChip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time,
               NvFermiMemory& memory, NvFermiFifo& fifo)
      : chip_(chip), bar0_(bar0), time_(time), memory_(memory), fifo_(fifo), firmware_(allocator),
        golden_(allocator) {}
  ~NvFermiGraph() { stop(); }
  NvFermiGraph(const NvFermiGraph&) = delete;
  NvFermiGraph& operator=(const NvFermiGraph&) = delete;

  // The sequence of the file comment for the topology read at this start. NoFirmware without NVIDIA's four images (`missing_firmware()`
  // names the first one not found); BadArgument for a topology without TPCs; NoSpace when VRAM, instance memory or a channel runs out;
  // Timeout and DeviceError from 7.6 and 11.3. On failure everything start() took is given back and `failed_step()` names the step.
  [[nodiscard]] NvFermiStatus start(driver::IFirmwareSource& source, const NvFermiGrTopology& topology);
  // Gives back every channel context, the global buffers and the golden image. Safe to call twice.
  void stop();
  bool ready() const { return ready_; }
  NvFermiGraphStep failed_step() const { return failed_; }
  const FixedString<64>& missing_firmware() const { return missing_; }
  const NvFermiCtxInfo& info() const { return info_; }
  ConstByteView golden() const { return golden_.view(); }
  const NvFermiGrTopology& topology() const { return topology_; }

  // 11.2 for live channel `id`. BadArgument when PGRAPH is not up, the channel is not live or already has a context; NoSpace when
  // instance memory or its address space runs out; Timeout from a flush or a TLB invalidate. Nothing stays behind on failure.
  [[nodiscard]] NvFermiStatus attach(uint32_t id);
  bool attached(uint32_t id) const { return id < kNvfChannels && contexts_[id].used; }
  // After NvFermiFifo released channel `id` (its VM and mappings are gone): the context image and patch buffer go back.
  void forget(uint32_t id);
  // The context image of channel `id` as the CPU sees it (empty without a context): the tests' model and the debugger read it.
  ByteView context_view(uint32_t id) const { return attached(id) ? contexts_[id].image.view : ByteView(); }
  uint64_t context_va(uint32_t id) const { return attached(id) ? contexts_[id].image_va : 0; }
  uint32_t contexts() const { return live_contexts_; }

  // 7.7 (NvFermiFifo's reinit hook after the PMC pulse of PGRAPH). False when PGRAPH is not up or the reset failed; PGRAPH then stays
  // off (`ready()` false) and the classes go with it.
  [[nodiscard]] bool recover();
  uint32_t recoveries() const { return recoveries_; }
  bool last_halt_failed() const { return halt_failed_; }

  // 14.4: one PGRAPH interrupt. False when nothing was pending. A channel error leaves `report->channel_error` set with the instance.
  bool interrupt(NvFermiGrReport* report);

  // 11.8 / section 17: adds a colour (format of the FERMI_A list) or depth (format 1) clear value, or finds the same one, and writes the
  // entry. BadArgument when PGRAPH is not up, for a format outside 11.8 or a value that disagrees with an entry of the same data-stream
  // value; NoSpace when the 15 entries are used.
  [[nodiscard]] NvFermiStatus zbc_color(uint8_t format, const uint32_t (&ds)[4], const uint32_t (&l2)[4], uint8_t* index);
  [[nodiscard]] NvFermiStatus zbc_depth(uint8_t format, uint32_t ds, uint32_t l2, uint8_t* index);
  const NvFermiZbc& zbc() const { return zbc_; }

 private:
  struct Context {
    bool used = false;
    NvFermiInstanceBlock image;
    NvFermiInstanceBlock patch;
    uint64_t image_va = 0;
  };
  // The mappings one attach() or golden generation made, so a failure can take them out again.
  struct Mappings {
    static constexpr uint32_t kMax = 5;   // three global buffers, the patch buffer, the image (or the golden buffer)
    struct Entry {
      uint64_t va = 0;
      uint64_t bytes = 0;
      NvFermiMapped mapped;
    };
    Entry entries[kMax];
    uint32_t count = 0;
    void undo(NvFermiMemory& memory, NvFermiFifo& fifo, uint32_t id);
  };
  // The global buffers of 11.2, mapped into channel `id`'s address space: the VAs in `out`, each mapping recorded in `mappings`.
  [[nodiscard]] NvFermiStatus map_globals(uint32_t id, Mappings& mappings, NvFermiGrGlobals* out);
  // Maps `bytes` of VRAM at `vram` into channel `id` at a free 4 KiB-aligned range with 4 KiB pages, uncompressed pitch kind.
  [[nodiscard]] NvFermiStatus map_vram(uint32_t id, uint64_t vram, uint64_t bytes, bool privileged, Mappings& mappings, uint64_t* va);
  [[nodiscard]] NvFermiStatus generate_golden();
  [[nodiscard]] NvFermiStatus fail(NvFermiGraphStep step, NvFermiStatus status);
  void release_globals();
  NvFermiGrInitParams init_params() const;

  // INvFermiGrContextBinding: RAMFC 0x210/0x214 of the golden-context channel.
  [[nodiscard]] NvFermiStatus bind_graph_context(uint64_t va) override;
  [[nodiscard]] NvFermiStatus unbind_graph_context() override;

  const NvFermiChip& chip_;
  driver::IRegisterSpace& bar0_;
  driver::ITimeSource& time_;
  NvFermiMemory& memory_;
  NvFermiFifo& fifo_;
  NvFermiNvidiaFirmware firmware_;
  ByteBuffer golden_;
  NvFermiCtxInfo info_;
  NvFermiGrTopology topology_;
  NvFermiZbc zbc_;
  FixedString<64> missing_;
  // The global buffers (VRAM addresses): page pool, bundle buffer, attribute buffer.
  uint64_t page_pool_ = 0, bundle_ = 0, attrib_ = 0;
  uint64_t attrib_bytes_ = 0;
  uint32_t golden_channel_ = kNvfChannels;
  Context contexts_[kNvfChannels];
  uint32_t live_contexts_ = 0;
  uint32_t recoveries_ = 0;
  bool halt_failed_ = false;
  bool ready_ = false;
  NvFermiGraphStep failed_ = NvFermiGraphStep::None;
};

}  // namespace hardware::nv_fermi
