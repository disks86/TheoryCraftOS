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


// The PGRAPH stage of a Maxwell / Pascal discrete GPU (docs/Hardware/Nvidia/MaxwellPascal.md section 7 step 8, "PGRAPH (7.8..7.10), which
// asks ACR (or SEC2) to boot FECS/GPCCS"), run by NvMaxwellDevice after the copy engines, over the device's memory stage:
//
//   1. 7.8 "Read once": the topology (GPCs, TPCs, PPCs, the SM list and the screen tile map).
//   2. 8.1: the firmware. GM107/GM108: nouveau's FECS/GPCCS images (nouveau/nv<chipset>_fuc409c/d, _fuc41ac/d); GM200+: the register
//      lists sw_nonctx, sw_ctx, sw_bundle_init and sw_method_init. A missing file is NoFirmware before anything is written: the device
//      then runs without PGRAPH, as it does without the ACR's files.
//   3. 7.9: the PGRAPH init (GP107/GP108 start with the GR reset of section 16), with the VBIOS tables of steps 6 and 11 and the ZBC tables
//      of step 23 (the manager lives in NvMaxwellPgraphKept, so a resume reloads what user space added: 15).
//   4. 7.10 "Start": the ACR boots FECS (and GPCCS) where it manages them (INvMaxwellGrBoot, the device's NvMaxwellSecureBoot), then the
//      falcons are started; GM107/GM108 load nouveau's images with the csdata lists by PIO.
//   5. 11.2 and 7.10 "Golden context" step 2: the generation channel's memory, all in coherent system memory mapped at 4 KiB pages into a
//      GR address space of its own (tables in coherent system memory, like the BAR spaces): the page pool, bundle and attribute buffers,
//      and the context buffer (CB_RESERVED + the FECS context size). The channel's 4 KiB instance block is coherent system memory too, so
//      that the CPU writes the context pointer and reads the saved image directly; FECS gets it with the system-memory target in the
//      instance word (bits 29:28 = 2, coherent: the status file's decisions).
//   6. 7.10 steps 1-6: the golden image, copied into NvMaxwellPgraphKept. A resume finds the image kept (15: "the golden context image is
//      kept in system memory") and does not generate it again unless FECS now reports another context size.
//
// stop() unmaps and frees the generation memory (one TLB invalidate, nothing written to a dead GPU) and forgets the falcons; the kept
// image and ZBC entries stay with their owner. GR itself is reset by the device's PMC_ENABLE write-back. service() is one PGRAPH
// interrupt pass (14.2) once the stage is up.
//
// Not synchronized: the device runs every call under its owner's lock (NvMaxwellInstance).
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/Driver/FirmwareSource.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalcon.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalconGr.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellAddressSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellGrContext.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellGrFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellGrGolden.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellGrInit.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellGrIntr.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellGrStart.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellGrTopology.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellStatus.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellZbc.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/Optional.hpp"

namespace hardware::nv_maxwell {

// The GR address space of the generation channel: 1 GiB from VA 0, the buffers from 1 MiB up with an unmapped 4 KiB page after each.
inline constexpr uint64_t kNvMaxwellGrSpaceBytes = uint64_t{1} << 30;
inline constexpr uint64_t kNvMaxwellGrFirstVa = uint64_t{1} << 20;
// The instance word's target for a coherent system-memory instance block (bits 29:28 = 2).
inline constexpr uint32_t kNvMaxwellInstanceTargetCoherent = 0x20000000u;

// What survives a suspend (15): the golden image and the ZBC entries. Owned by the instance, lent to every device it creates.
struct NvMaxwellPgraphKept {
  explicit NvMaxwellPgraphKept(allocators::IAllocator& allocator) : golden(allocator) {}
  ByteBuffer golden;                  // the saved context image (empty: none yet)
  uint32_t context_size = 0;          // the FECS context size it was generated with
  uint16_t chipset = 0;               // the chip it belongs to (another chip forgets everything)
  bool nouveau_firmware = false;      // the firmware it was generated with
  Optional<NvMaxwellZbc> zbc;         // the ZBC tables (11.5), created with the stage
  uint32_t golden_runs = 0;           // golden generations done (a resume that kept the image adds none)
  void forget() {
    golden.clear();
    context_size = 0;
    chipset = 0;
    nouveau_firmware = false;
    zbc.reset();
  }
};

// The device's ACR, asked to boot FECS / GPCCS (7.10 "Start" step 1, 8.6 step 5).
class INvMaxwellGrBoot {
 public:
  [[nodiscard]] virtual NvMaxwellStatus boot_gr() = 0;

 protected:
  constexpr INvMaxwellGrBoot() = default;
  ~INvMaxwellGrBoot() = default;
};

struct NvMaxwellPgraphSetup {
  driver::IFirmwareSource* firmware = nullptr;          // null: NoFirmware
  uint32_t gr_engine = 0;                               // the GR engine's PFIFO engine ID (PTOP)
  INvMaxwellGrBoot* boot = nullptr;                     // required where the ACR boots FECS (GM200+); unused on GM107/GM108
  // The VBIOS (7.9 steps 6 and 11): required on GM107/GM108 and GM200/GM204/GM206, unused on Pascal. `scripts` only where the GM107
  // script table names a script.
  const nv_vbios::NvVbiosRom* rom = nullptr;
  const nv_vbios::NvVbiosBit* bit = nullptr;
  const nv_vbios::NvVbiosScriptEnvironment* scripts = nullptr;
};

struct NvMaxwellPgraphReport {
  NvMaxwellGrInitReport init;
  NvMaxwellGrStartReport start;
  NvMaxwellGoldenReport golden;
  NvMaxwellGrBufferSizes sizes;
  NvMaxwellGrBufferAddresses buffers;   // VAs in the GR space
  uint64_t context_va = 0;
  uint64_t instance_bus = 0;            // the generation channel's instance block
  bool golden_kept = false;             // the kept image was used (a resume)
  bool acr_booted = false;
};

class NvMaxwellPgraph {
 public:
  NvMaxwellPgraph(allocators::IAllocator& allocator, NvMaxwellMemory& memory, driver::IRegisterSpace& bar0, driver::ITimeSource& time);
  ~NvMaxwellPgraph() { stop(); }
  NvMaxwellPgraph(const NvMaxwellPgraph&) = delete;
  NvMaxwellPgraph& operator=(const NvMaxwellPgraph&) = delete;

  // Steps 1-6 above. `kept` must outlive the stage. Unsupported on the Tegra chips (the Tegra unit's) and without a running memory stage;
  // NoFirmware (nothing written, nothing kept) when a file of step 2 is missing; BadArgument for a missing input of the chip (no VBIOS on
  // GM107..GM206, no ACR boot on GM200+); otherwise the status of the part that failed. On failure every allocation is given back; GR
  // is left for the device's PMC reset.
  [[nodiscard]] NvMaxwellStatus start(const NvMaxwellChip& chip, const NvMaxwellPgraphSetup& setup, NvMaxwellPgraphKept& kept);
  void stop();
  bool running() const { return running_; }

  // One PGRAPH interrupt pass (14.2). BadArgument before start().
  [[nodiscard]] NvMaxwellStatus service(INvMaxwellGrEvents* events, NvMaxwellGrReport* report);

  const NvMaxwellGrTopology& topology() const { return topology_; }
  const NvMaxwellPgraphReport& report() const { return report_; }
  const NvMaxwellAddressSpace& space() const { return space_; }
  bool nouveau_firmware() const { return nouveau_; }
  // The global buffers' bus addresses (every channel maps them, 11.2), valid while running().
  uint64_t page_pool_bus() const { return page_pool_.buffer.bus(); }
  uint64_t bundle_bus() const { return bundle_.buffer.bus(); }
  uint64_t attrib_bus() const { return attrib_.buffer.bus(); }

 private:
  struct Block {
    driver::DmaBuffer buffer;
    uint64_t va = 0;
    uint64_t mapped = 0;
  };
  [[nodiscard]] NvMaxwellStatus run(const NvMaxwellPgraphSetup& setup, NvMaxwellPgraphKept& kept);
  [[nodiscard]] NvMaxwellStatus read_firmware(const NvMaxwellPgraphSetup& setup);
  [[nodiscard]] NvMaxwellStatus start_falcons(const NvMaxwellPgraphSetup& setup);
  [[nodiscard]] NvMaxwellStatus allocate(Block& block, uint64_t bytes, uint64_t va_align);
  [[nodiscard]] NvMaxwellStatus memory_for_golden();
  [[nodiscard]] NvMaxwellStatus golden(NvMaxwellPgraphKept& kept);
  void release_memory();
  bool alive() const;

  allocators::IAllocator& allocator_;
  NvMaxwellMemory& memory_;
  driver::IRegisterSpace& bar0_;
  driver::ITimeSource& time_;
  NvMaxwellChip chip_;
  NvMaxwellGrTopology topology_;
  NvMaxwellRegWrites scratch_;
  Optional<NvMaxwellGrFirmwareLists> lists_;     // GM200+ (held only while the stage runs)
  Optional<NvMaxwellGrFirmwareImages> images_;   // GM107/GM108 (empty elsewhere)
  Optional<nv_falcon::NvFalcon> fecs_, gpccs_;
  Optional<nv_falcon::NvFalconGr> gr_;
  NvMaxwellAddressSpace space_;
  Block page_pool_, bundle_, attrib_, context_;
  driver::DmaBuffer instance_;
  uint64_t next_va_ = 0;
  uint32_t gr_engine_ = 0;
  bool mapped_any_ = false;
  bool nouveau_ = false;
  bool running_ = false;
  NvMaxwellPgraphReport report_;
};

}  // namespace hardware::nv_maxwell
