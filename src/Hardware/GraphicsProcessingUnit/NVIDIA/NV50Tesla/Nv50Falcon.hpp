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

// The falcon engines of the NV50 family (docs/Hardware/Nvidia/NV50Tesla.md 8.2, 13.5, 13.6): MSVLD, MSPDEC and MSPPP (VP3 on G98 and
// MCP77/79, VP4 on the GT215 family and MCP89), SEC (G98, MCP77/79) and the copy engine PCE0 (GT215-GT218). The Falcon unit
// (NvFalconLegacyEngine) runs the load sequence of 8.2: capabilities, the boot-ROM wait of SEC, the self-bootstrapping image by DMA or
// the code and data images by PIO, the start and the video engines' interrupt routing. This file chooses the images, keeps the
// self-bootstrapping image's VRAM buffer for as long as the engine runs, handles the interrupts of 13.5 and stops the engines.
//
// Firmware. The video engines run NVIDIA's microcode (nouveau/nvXX_fucYYY or the d/c pair), read through the owner's firmware source;
// SEC and CE run nvkm's own microcode, which nvkm assembles into the driver: the owner passes those images in. An engine without its
// images is reported as NoFirmware and not started (the device holds it in reset).
//
// Not synchronized: the device calls everything under its lock, the interrupt handler included (from the deferred pass).
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/FirmwareSource.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalcon.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalconLegacyEngine.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50Chip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50Instmem.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::nv_nv50 {

// The images of the engines.
struct Nv50FalconFirmware {
  driver::IFirmwareSource* source = nullptr;   // the video engines' nouveau/nvXX_fucYYY files; null: none
  ConstByteView sec_code, sec_data;            // SEC (G98, MCP77/79): nvkm's g98 microcode
  ConstByteView ce_code, ce_data;              // PCE0 (GT215-GT218): nvkm's gt215 copy-engine microcode
  ConstByteView pmu_code, pmu_data;            // the PMU (GT215-GT218, MCP89; 15.3): nvkm's gt215 PMU microcode (Nv50Pmu)
};

enum class Nv50FalconState : uint8_t {
  Absent,       // the chip has no such falcon, or it is fused off / disabled by default
  NoFirmware,   // its images are not there
  Failed,       // init, load or start failed (last_status() says why)
  Running,
  Halted,       // the microcode stopped (13.5 bit 4): the engine takes no more work until it is reset and started again
};
const char* nv50_falcon_state_name(Nv50FalconState state);

// The engines of 13.1 that are falcons, in a fixed order.
inline constexpr Nv50Engine kNv50FalconEngines[] = {Nv50Engine::Msvld, Nv50Engine::Mspdec, Nv50Engine::Msppp, Nv50Engine::Sec,
                                                    Nv50Engine::Ce0};
inline constexpr uint32_t kNv50FalconCount = 5;
inline constexpr uint64_t kNv50FalconContextBytes = 256;   // 10.8: zero-filled
// The falcon base of an engine (8.2), 0 for one that is not a falcon.
uint32_t nv50_falcon_base(Nv50Engine engine);

// One interrupt of a falcon engine (13.5).
struct Nv50FalconInterrupt {
  uint32_t pending = 0;                       // IRQSTAT & IRQDEST & ~(IRQDEST >> 16)
  uint64_t instance = 0;                      // the channel: base + 0x050 bits 29:0 << 12
  bool method_error = false;                  // bit 6
  nv_falcon::NvFalconDispatchError dispatch;  // SEC and CE: the decoded error (status QUERY is the requested query interrupt)
  bool halted = false;                        // bit 4: the microcode stopped
  uint32_t other = 0;                         // the remaining bits (acknowledged)
};

class Nv50Falcons {
 public:
  Nv50Falcons(allocators::IAllocator& allocator, const Nv50Chip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time,
              Nv50Instmem& instmem)
      : allocator_(allocator), chip_(chip), bar0_(bar0), time_(time), instmem_(instmem) {}
  ~Nv50Falcons() { stop(); }
  Nv50Falcons(const Nv50Falcons&) = delete;
  Nv50Falcons& operator=(const Nv50Falcons&) = delete;

  // 8.2 for every falcon engine in `present` (out of reset already: the caller's PMC.ENABLE). Returns the engines now running; each
  // other one has state() NoFirmware or Failed and is left with its interrupts masked.
  Nv50EngineSet start(Nv50EngineSet present, const Nv50FalconFirmware& firmware);
  // 8.2 step 7 for one running engine (ITFEN bits 1:0 cleared, every interrupt masked) and its bootstrap buffer freed. The caller then
  // holds the engine in reset.
  void stop_engine(Nv50Engine engine);
  void stop();

  Nv50FalconState state(Nv50Engine engine) const;
  nv_falcon::NvFalconStatus last_status(Nv50Engine engine) const;
  Nv50EngineSet running() const;

  // 13.5 for one engine. False when the engine is not running or nothing it routes to the host is pending (or it reads all-ones).
  [[nodiscard]] bool intr(Nv50Engine engine, Nv50FalconInterrupt* out);

 private:
  struct Slot {
    Slot(driver::IRegisterSpace& bar0, driver::ITimeSource& time, const nv_falcon::NvFalconConfig& config, const nv_falcon::NvFalconChip& chip)
        : falcon(bar0, time, config), legacy(falcon, chip) {}
    nv_falcon::NvFalcon falcon;
    nv_falcon::NvFalconLegacyEngine legacy;
    Nv50Object bootstrap;   // the self-bootstrapping image in VRAM, while the engine runs
  };
  static int index_of(Nv50Engine engine);
  [[nodiscard]] nv_falcon::NvFalconStatus start_one(Nv50Engine engine, const Nv50FalconFirmware& firmware, int index);
  [[nodiscard]] nv_falcon::NvFalconStatus load_self_bootstrap(Slot& slot, ConstByteView image);

  allocators::IAllocator& allocator_;
  Nv50Chip chip_;
  driver::IRegisterSpace& bar0_;
  driver::ITimeSource& time_;
  Nv50Instmem& instmem_;
  UniquePointer<Slot> slots_[kNv50FalconCount];
  Nv50FalconState states_[kNv50FalconCount] = {};
  nv_falcon::NvFalconStatus status_[kNv50FalconCount] = {};
};

}  // namespace hardware::nv_nv50
