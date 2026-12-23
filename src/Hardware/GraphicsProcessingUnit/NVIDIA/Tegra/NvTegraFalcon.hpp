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

// The Falcon (and RISC-V) core of a host1x engine as the CPU drives it (docs/Hardware/Nvidia/Tegra.md 5.8, 6.5, 8.3, 8.4): the DMA load of an image's
// code and data, the start, the idle wait, method calls, the RISC-V direct start of the Tegra264 VIC and the boot-ROM start of the Tegra234 NVDEC.
//
// Why not the Falcon unit's NvFalcon: that class drives the falcons of a discrete GPU through BAR0 (HWCFG probing, PMC resets, a DMA load that waits for
// DMATRFCMD.IDLE after every chunk, 2 s chunk timeouts, ctxdma 0). The host1x engines follow 8.3 instead: the scrub poll on DMACTL, ctxdma 1, one IDLE
// wait after all chunks, 100 ms timeouts, and their own interrupt and interface set-up. Their register offsets are those of 5.8 in the engine's aperture.
//
// Not synchronized: the engine that owns the core serializes its calls.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraFalconImage.hpp"

namespace hardware::nv_tegra {

enum class NvTegraFalconStatus : uint8_t {
  Ok,
  BadArgument,     // the image's address cannot be programmed (DMATRFBASE holds address bits 39:8)
  ScrubTimeout,    // DMACTL kept a scrubbing bit (10 ms)
  DmaTimeout,      // DMATRFCMD stayed FULL, or never became IDLE (100 ms)
  IdleTimeout,     // the core did not become idle after the start (100 ms), or after a method
  ReadyTimeout,    // RISC-V: DEBUGINFO was not cleared (2 s; 100 ms behind the boot ROM)
  BootRomFailed,   // RISCV_BR_RETCODE never read PASS (100 ms)
  DeviceLost,      // the last read of a failed poll was all-ones
};
const char* falcon_status_name(NvTegraFalconStatus status);

// Where the Tegra234 NVDEC boot ROM finds one stage (8.4): bus addresses of its manifest, code and data in the carveout.
struct NvTegraBootRomStage {
  uint64_t manifest = 0, code = 0, data = 0;
};

class NvTegraFalcon {
 public:
  NvTegraFalcon(driver::IRegisterSpace& registers, driver::ITimeSource& time) : registers_(registers), time_(time) {}

  // 8.3 steps 1 to 7 for the image at `image_iova` (the address the engine reaches its buffer at), then the start: Falcon (BOOTVEC 0, STARTCPU, idle
  // wait on IDLESTATE) or, with `riscv`, the direct start of 8.4 (DEBUGINFO = 0xabcd1234 before the load; BCR_CTRL, the boot vector, STARTCPU, the
  // idle wait on RISCV_CPUCTL.ACTIVE_STAT, then DEBUGINFO polled every 1 ms for 2 s until 0).
  [[nodiscard]] NvTegraFalconStatus boot(uint64_t image_iova, const NvTegraFalconImage& image, bool riscv);
  // 6.5: METHOD_OFFSET = method >> 2, METHOD_DATA = data. The caller waits for idle afterwards.
  void execute_method(uint32_t method, uint32_t data);
  // A method by its word (the method offset already divided by 4): the firmware methods of the RISC-V NVDEC (5.8).
  void execute_method_word(uint32_t word, uint32_t data);
  // Polls every 10 us for up to 100 ms: IDLESTATE == 0 (Falcon) or RISCV_CPUCTL.ACTIVE_STAT set (RISC-V).
  [[nodiscard]] NvTegraFalconStatus wait_idle(bool riscv);

  // 8.4 steps 1 to 8 for one stage of the Tegra234 NVDEC boot ROM.
  [[nodiscard]] NvTegraFalconStatus boot_rom_start(const NvTegraBootRomStage& stage);

 private:
  [[nodiscard]] NvTegraFalconStatus wait(uint32_t offset, uint32_t mask, uint32_t expected, uint64_t timeout_us, uint64_t interval_us,
                                         NvTegraFalconStatus on_timeout);
  [[nodiscard]] NvTegraFalconStatus copy(const NvTegraFalconSection& section, bool imem);

  driver::IRegisterSpace& registers_;
  driver::ITimeSource& time_;
};

}  // namespace hardware::nv_tegra
