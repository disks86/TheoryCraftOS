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

// The VP2 xtensa engines of the NV50 family (docs/Hardware/Nvidia/NV50Tesla.md 8.3, 13.3; NV50Tesla.Video.md section 2): PVP at
// 0x00f000 and PBSP at 0x103000 on G84, G86, G92, G94, G96 and GT200. The host interface is at base + 0xc00.
//
// Start (8.3 steps 1-7): the image nouveau/nv84_xucYYY (YYY = base >> 12) from the owner's firmware source, at most 0x40000 bytes,
// copied into a 0x40000-byte VRAM buffer aligned to 0x1000 (the rest zero); 0xd10 / 0xd08; the clock gating word; INTR cleared and
// INTR_EN set; code region 12 = the buffer, physical VRAM; SCRATCH_H2X = PMC.BOOT_0; region 15 through DMA slot 15; INTR and INTR_EN
// again. The FIFO interface (step 8) is opened from the interrupt handler, once the microcode reports itself booted. Stop (step 9):
// INTR_EN = 0, FIFO_CTRL = 0, the buffer freed.
//
// Interrupt (13.3, nvkm's handler as 8.3 step 8 describes it): CHANNEL_CUR, the two status words 0xd04 / 0xd0c and INTR are read,
// INTR is acknowledged (W1C) and read again; when the status words read 0x10001 / 0x200, a channel is current and nothing is left
// pending, FIFO_CTRL gets 0x111 (PVP) or 0x1111 (PBSP). Bit 4 (WATCHDOG) means the engine hung.
//
// An engine without its image is NoFirmware and not touched (the device holds it in reset). Not synchronized: the device calls
// everything under its lock, the interrupt handler included (from the deferred pass).
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/FirmwareSource.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50Chip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50Instmem.hpp"
#include "Utility/StringView.hpp"

namespace hardware::nv_nv50 {

inline constexpr Nv50Engine kNv50XtensaEngines[] = {Nv50Engine::Pvp, Nv50Engine::Pbsp};
inline constexpr uint32_t kNv50XtensaCount = 2;
inline constexpr uint64_t kNv50XtensaImageBytes = 0x40000;     // 8.3 step 1: the largest image and the buffer size
inline constexpr uint64_t kNv50XtensaImageAlign = 0x1000;
inline constexpr uint64_t kNv50XtensaContextBytes = 0x10000;   // 10.8, 13.3: zero-filled

// Registers relative to the engine base (8.3; the xtensa host interface is base + 0xc00).
namespace xt {
inline constexpr uint32_t kIntr = 0xc20;            // W1C: bit 2 X2H, 3 VM_FAULT, 4 WATCHDOG, 5 LIMIT_FAULT
inline constexpr uint32_t kChannelCur = 0xc28;
inline constexpr uint32_t kRegionBase0 = 0xc30;     // + 0xc x r: BASE, SETUP (+4), LIMIT (+8)
inline constexpr uint32_t kStatusA = 0xd04;         // undocumented status words (8.3 step 8)
inline constexpr uint32_t kUnknownD08 = 0xd08;      // undocumented, written at load (8.3 step 2)
inline constexpr uint32_t kStatusB = 0xd0c;
inline constexpr uint32_t kUnknownD10 = 0xd10;
inline constexpr uint32_t kCg = 0xd28;              // G80_CG clock gating
inline constexpr uint32_t kLimitFaultAddr = 0xd3c;
inline constexpr uint32_t kIntrEn = 0xd84;
inline constexpr uint32_t kFifoCtrl = 0xd94;
inline constexpr uint32_t kScratchH2x = 0xde0;
inline constexpr uint32_t kIntrX2h = 1u << 2, kIntrVmFault = 1u << 3, kIntrWatchdog = 1u << 4, kIntrLimitFault = 1u << 5;
inline constexpr uint32_t kIntrAll = 0x3f;
inline constexpr uint32_t kCgVp = 0x9c544, kCgBsp = 0x90044;               // 8.3 step 3
inline constexpr uint32_t kFifoCtrlVp = 0x111, kFifoCtrlBsp = 0x1111;      // 8.3 step 8
inline constexpr uint32_t kBootedA = 0x10001, kBootedB = 0x200;
inline constexpr uint32_t kRegionPhysicalVram = 0x1c;                      // SETUP: mode 1 (physical), target 0 (VRAM) (8.3 step 5)
inline constexpr uint32_t kRegionDmaSlot15 = 0xf;                          // SETUP: through DMA object slot 15 (step 7)
constexpr uint32_t region_base(uint32_t r) { return kRegionBase0 + 0xc * r; }
constexpr uint32_t region_setup(uint32_t r) { return kRegionBase0 + 0xc * r + 4; }
constexpr uint32_t region_limit(uint32_t r) { return kRegionBase0 + 0xc * r + 8; }
}  // namespace xt

enum class Nv50XtensaState : uint8_t {
  Absent,       // the chip has no such engine, or it is fused off / disabled by default
  NoFirmware,   // the owner has no image (nouveau/nv84_xucYYY)
  Failed,       // the image is too large, or instance memory could not hold it
  Loaded,       // started; the microcode has not yet reported itself booted (FIFO interface still closed)
  Running,      // FIFO_CTRL set: the engine takes methods
  Hung,         // WATCHDOG fired (13.3): the engine takes no more work until it is reset and loaded again
};
const char* nv50_xtensa_state_name(Nv50XtensaState state);

// The engine base (8.3) of PVP / PBSP, 0 for any other engine.
uint32_t nv50_xtensa_base(Nv50Engine engine);
// The image name of 8.3 step 1 (nouveau/nv84_xucYYY, YYY = base >> 12: "nouveau/nv84_xuc00f", "nouveau/nv84_xuc103"); empty for an
// engine that is not xtensa.
StringView nv50_xtensa_firmware_name(Nv50Engine engine);

// One interrupt of an xtensa engine (13.3).
struct Nv50XtensaInterrupt {
  uint32_t status = 0;          // INTR as read (before the acknowledge)
  uint32_t left = 0;            // INTR read again after the acknowledge
  uint32_t channel = 0;         // CHANNEL_CUR
  uint64_t instance = 0;        // CHANNEL_CUR as an instance address (bits 29:0 << 12, 10.8's form)
  bool watchdog = false, vm_fault = false, limit_fault = false, x2h = false;
  uint32_t limit_address = 0;   // LIMIT_FAULT_ADDR, when limit_fault
  bool fifo_opened = false;     // this interrupt opened the FIFO interface (8.3 step 8)
};

class Nv50Xtensas {
 public:
  Nv50Xtensas(allocators::IAllocator& allocator, const Nv50Chip& chip, driver::IRegisterSpace& bar0, Nv50Instmem& instmem)
      : allocator_(allocator), chip_(chip), bar0_(bar0), instmem_(instmem) {}
  ~Nv50Xtensas() { stop(); }
  Nv50Xtensas(const Nv50Xtensas&) = delete;
  Nv50Xtensas& operator=(const Nv50Xtensas&) = delete;

  // 8.3 steps 1-7 for every xtensa engine in `present` (out of reset already: the caller's PMC.ENABLE). Returns the engines now loaded;
  // each other one has state() NoFirmware or Failed and has not been written to.
  Nv50EngineSet start(Nv50EngineSet present, driver::IFirmwareSource* source);
  // 8.3 step 9 for one engine (only while PMC.ENABLE has it: an engine in reset does not answer), its buffer freed. The caller then
  // holds it in reset.
  void stop_engine(Nv50Engine engine);
  void stop();

  Nv50XtensaState state(Nv50Engine engine) const;
  Nv50EngineSet loaded() const;
  // 13.3 / 8.3 step 8 for one engine. False when the engine is not loaded, INTR reads all-ones, or INTR reads 0 and the FIFO interface
  // was not opened by this call (nothing for the host).
  [[nodiscard]] bool intr(Nv50Engine engine, Nv50XtensaInterrupt* out);

 private:
  static int index_of(Nv50Engine engine);
  [[nodiscard]] Nv50XtensaState start_one(Nv50Engine engine, driver::IFirmwareSource* source, int index);

  allocators::IAllocator& allocator_;
  Nv50Chip chip_;
  driver::IRegisterSpace& bar0_;
  Nv50Instmem& instmem_;
  Nv50Object images_[kNv50XtensaCount];
  Nv50XtensaState states_[kNv50XtensaCount] = {};
};

}  // namespace hardware::nv_nv50
