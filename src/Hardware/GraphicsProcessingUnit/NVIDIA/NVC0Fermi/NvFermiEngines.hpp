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

// The engine Falcons of a Fermi GPU that PFIFO feeds (docs/Hardware/Nvidia/NVC0Fermi.md 8.1, 8.5, 13.1, 13.3): the copy engines CE0 and CE1
// and the video engines MSVLD, MSPDEC and MSPPP, each brought up through NvFalcon's legacy engine (docs/Hardware/Nvidia/Falcon.md 7.6):
//
// - which engines a board has (the chip table of 1.4, CE1's absence on five chips, the engine fuses of 7.2);
// - the facts per engine: base, PMC enable and interrupt bits (15.1, 13.1, 13.3), class, RAMFC context pointer, runlist;
// - the generic bring-up of 8.1: capabilities, the boot-ROM wait of a secret falcon, interrupts off, the code and data by PIO (tagged
//   IMEM blocks, DMEM zero-filled up to the limit) or a self-bootstrapping image in VRAM by DMA, the start, and the engine-specific
//   step of 8.5 (CE instance index at base + 0x084; the video engines' interrupt enables and routing 0xfff2);
// - NVIDIA's firmware for the video engines (nouveau/nvXX_fucYYY, or the d/c pair) through IFirmwareSource;
// - the shutdown and the copy engines' dispatch error.
//
// Not synchronized: the device serializes the calls of one engine (bring-up, stop, and the interrupt work run under its lock).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/FirmwareSource.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalcon.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalconLegacyEngine.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiMaster.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiStatus.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/FixedString.hpp"

namespace hardware::nv_fermi {

enum class NvFermiFalconId : uint8_t { Ce0, Ce1, Msvld, Mspdec, Msppp };
inline constexpr uint32_t kNvfEngineFalcons = 5;

struct NvFermiFalconInfo {
  const char* name;
  nv_falcon::NvFalconEngine engine;
  uint32_t base;            // the 4 KiB falcon window in BAR0
  uint32_t pmc_enable;      // 0x000200 bit (15.1)
  uint32_t pmc_interrupt;   // 0x000100 bit (13.1, 13.3)
  uint16_t class_id;        // 0x90b5, 0x90b8, 0x90b1, 0x90b2, 0x90b3
  uint16_t ramfc_context;   // RAMFC context pointer: 0x230, 0x240, 0x270, 0x250, 0x260
  uint8_t runlist;          // 4, 5, 3, 1, 2
  uint8_t instance;         // CE instance index of 8.5 (0 for the others)
};
const NvFermiFalconInfo& nvf_falcon_info(NvFermiFalconId id);
inline bool nvf_falcon_is_video(NvFermiFalconId id) { return id == NvFermiFalconId::Msvld || id == NvFermiFalconId::Mspdec || id == NvFermiFalconId::Msppp; }

// Whether the board has the engine: the copy engines the chip instantiates (1.4) minus the fused ones (7.2: 0x100 CE0, 0x200 CE1); the
// video engines on every Fermi chip (1.4) unless fused (0x004 MSVLD, 0x002 MSPDEC and MSPPP).
bool nvf_falcon_present(const NvFermiChip& chip, const NvFermiEngineFuses& fuses, NvFermiFalconId id);

// The NvFalcon description of the chip and of one engine falcon, written from this document's tables (the Falcon unit's own table leaves
// out GF117's video engines, which 1.4 and 13.3 give it).
nv_falcon::NvFalconChip nvf_falcon_chip(const NvFermiChip& chip);
nv_falcon::NvFalconConfig nvf_falcon_config(NvFermiFalconId id);

NvFermiStatus nvf_status_of_falcon(nv_falcon::NvFalconStatus status);

// NVIDIA's image for a video engine (8.5): nouveau/nvXX_fucYYY (self-bootstrapping, `self_bootstrap` true) or the pair nouveau/nvXX_fucYYYd
// and ...c. NoFirmware when neither is installed (`missing` names it), BadArgument for a copy engine (their firmware is built in, G6).
[[nodiscard]] NvFermiStatus nvf_video_read_firmware(driver::IFirmwareSource* source, const NvFermiChip& chip, NvFermiFalconId id, ByteBuffer& code,
                                                    ByteBuffer& data, bool* self_bootstrap, FixedString<64>* missing = nullptr);

// One engine falcon. The PMC enable bit must be set (7.1 step 3) before start.
class NvFermiEngineFalcon {
 public:
  NvFermiEngineFalcon(driver::IRegisterSpace& bar0, driver::ITimeSource& time, const NvFermiChip& chip, NvFermiFalconId id)
      : id_(id), falcon_(bar0, time, nvf_falcon_config(id)), legacy_(falcon_, nvf_falcon_chip(chip)) {}
  NvFermiEngineFalcon(const NvFermiEngineFalcon&) = delete;
  NvFermiEngineFalcon& operator=(const NvFermiEngineFalcon&) = delete;

  NvFermiFalconId id() const { return id_; }
  const NvFermiFalconInfo& info() const { return nvf_falcon_info(id_); }

  // 8.1 steps 1-7 with the code and data by PIO. NoSpace when an image is above the falcon's code or data limit (nothing loaded),
  // BadArgument for an empty code image or an engine already started, Timeout when a secret falcon's boot ROM does not finish, NoDevice
  // for a falcon that reads all-ones, DeviceError for one blocked on the priv bus.
  [[nodiscard]] NvFermiStatus start(ConstByteView code, ConstByteView data);
  // 8.1 with the self-bootstrapping image at `vram_address` (256-byte aligned, below 2^40): 0x618 = 0x114, 0x11c = 0, 0x110 = address >> 8,
  // 0x114 = 0, 0x118 = 0x6610, then the start.
  [[nodiscard]] NvFermiStatus start_self_bootstrap(uint64_t vram_address);
  // Shutdown (8.1): mask(base + 0x048, 3, 0), base + 0x014 = all ones.
  void stop();
  bool started() const { return legacy_.started(); }

  // The copy engines' error interrupt (8.5, 14.2): the decoded status, method, subchannel and data; false when it is not pending (or for a
  // video engine). Acknowledges the interrupt.
  [[nodiscard]] bool take_dispatch_error(nv_falcon::NvFalconDispatchError* out) { return legacy_.take_dispatch_error(out); }

 private:
  NvFermiFalconId id_;
  nv_falcon::NvFalcon falcon_;
  nv_falcon::NvFalconLegacyEngine legacy_;
};

}  // namespace hardware::nv_fermi
