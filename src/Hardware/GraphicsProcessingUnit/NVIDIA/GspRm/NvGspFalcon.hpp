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

// The falcon operations the GSP-RM boot needs on GSP, SEC2 and FSP (docs/Hardware/Nvidia/GspRm.md sections 5.1, 7.2, 8.2.4, 8.3, 8.10),
// written against docs/Hardware/Nvidia/Falcon.md sections 5 to 7.5: reset (nouveau's disable-then-enable with the GA102+ reset preparation
// and core select), the switch to the RISC-V core, IMEM and DMEM PIO, physical DMA loads, the boot ROM parameters, start, boot-and-wait,
// and the RISC-V state. These three falcons are GP102 and later falcons: they have an engine reset (falcon + 0x3c0) and no PMC enable bit.
//
// The Falcon unit (NVIDIA/Falcon, same wave) implements the same document for every falcon; once it exists this class should become a thin
// use of it (integration request R1 in the status file). Not synchronized: one boot sequence drives a falcon at a time.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::nv_gsp {

enum class NvGspFalconStatus : uint8_t {
  Ok,
  Timeout,       // a poll ran out (scrubbing, core select, DMA, halt)
  Locked,        // BCR_CTRL reads as a priv error: the core select is locked
  BadArgument,   // an address or size the transfer rules do not allow
};
[[nodiscard]] const char* nv_gsp_falcon_status_name(NvGspFalconStatus status);

class NvGspFalcon {
 public:
  // Falcon.md 6 "Polling and timeouts".
  static constexpr uint64_t kScrubTimeoutUs = 10'000;        // GM200..TU1xx: DMACTL bits 2:1
  static constexpr uint64_t kScrubTimeoutGa102Us = 20'000;   // GA102+: HWCFG2 bit 12
  static constexpr uint64_t kResetReadyUs = 150;             // GA102+: HWCFG2 bit 31, no error if it never sets
  static constexpr uint64_t kCoreSelectUs = 10'000;
  static constexpr uint64_t kHaltTimeoutUs = 2'000'000;
  static constexpr uint64_t kDmaChunkTimeoutUs = 2'000'000;
  static constexpr uint64_t kEngineResetHoldUs = 10;
  static constexpr uint64_t kPollUs = 10;

  // `base` is the falcon's BAR0 base (reg::kGspFalcon, kSec2Falcon, kFspFalcon); `ga102` selects the GA102+ register behaviour (reset
  // preparation, core select, HWCFG2 scrubbing, RISC-V CPUCTL).
  NvGspFalcon(driver::IRegisterSpace& bar0, driver::ITimeSource& time, uint32_t base, bool ga102) : bar0_(bar0), time_(time), base_(base), ga102_(ga102) {}

  uint32_t base() const { return base_; }
  bool ga102() const { return ga102_; }
  uint32_t read(uint32_t offset) { return bar0_.read32(base_ + offset); }
  void write(uint32_t offset, uint32_t value) { bar0_.write32(base_ + offset, value); }
  uint32_t read2(uint32_t offset) { return bar0_.read32(base_ + kFalcon2Offset + offset); }
  void write2(uint32_t offset, uint32_t value) { bar0_.write32(base_ + kFalcon2Offset + offset, value); }

  // Falcon.md 7.1: disable (core select, ITFEN off, interrupts masked, engine reset) then enable (engine reset, core select, wait for
  // scrubbing, RM = PMC_BOOT_0).
  [[nodiscard]] NvGspFalconStatus reset();
  // Resets and selects the RISC-V core: on GA102+ the engine reset followed by BCR_CTRL = 0x111 (Falcon.md 7.1, GspRm.md 7.2 step 4);
  // Turing and GA100 have no core-select register, so this is reset().
  [[nodiscard]] NvGspFalconStatus reset_into_riscv();
  // GA102+: if the RISC-V core is selected, select the falcon core and wait for BCR_CTRL valid (10 ms). Ok at once before GA102.
  [[nodiscard]] NvGspFalconStatus select_falcon_core();

  // IMEM PIO (Falcon.md 6): `address` 256-byte aligned, blocks tagged from `tag`, the last block padded with zeros.
  [[nodiscard]] NvGspFalconStatus load_imem(uint32_t address, uint32_t tag, ConstByteView code, bool secure);
  // DMEM PIO: `address` 4-byte aligned; a trailing partial word is zero-filled.
  [[nodiscard]] NvGspFalconStatus load_dmem(uint32_t address, ConstByteView data);
  [[nodiscard]] NvGspFalconStatus read_dmem(uint32_t address, ByteView out);
  // Physical DMA (Falcon.md 6): `bytes` from bus address `source` + `source_offset` (256-byte chunks, FBOFFS starting at `source_offset`,
  // which also tags IMEM blocks) to IMEM or DMEM at `target`. `source`, `source_offset`, `target` and `bytes` 256-byte aligned.
  [[nodiscard]] NvGspFalconStatus dma_load(uint64_t source, uint32_t source_offset, uint32_t target, uint32_t bytes, bool imem, bool secure);
  // Enables physical DMA without a context: FBIF_CTL bit 7, DMACTL = 0 (GspRm.md 8.10 CORE_RESET, Falcon.md 7.2).
  void allow_physical_dma();

  // GA102+ boot ROM parameters (Falcon.md 7.4 step 4): PKC data offset, engine ID mask, ucode ID, RSA-3K.
  void set_brom(uint32_t pkc_offset, uint32_t engine_id_mask, uint32_t ucode_id);
  // Starts the CPU: CPUCTL_ALIAS = 2 when CPUCTL's alias enable is set, otherwise CPUCTL = 2 (GspRm.md 8.10 CORE_START).
  void start();
  [[nodiscard]] NvGspFalconStatus wait_halted(uint64_t timeout_us = kHaltTimeoutUs);
  // Falcon.md 7.5: mailboxes, BOOTVEC, start, wait for the halt (2 s), then the mailboxes as the image left them.
  [[nodiscard]] NvGspFalconStatus boot(uint32_t mailbox0, uint32_t mailbox1, uint32_t boot_vector, uint32_t* out0, uint32_t* out1);

  // The RISC-V core runs: falcon2 + 0x240 bit 0 (Turing, GA100) or + 0x388 bit 7 (GA102+).
  [[nodiscard]] bool riscv_active();
  // GA102+: RISC-V CPUCTL bit 4.
  [[nodiscard]] bool riscv_halted();

 private:
  static constexpr uint32_t kFalcon2Offset = 0x1000;
  NvGspFalconStatus engine_reset();
  NvGspFalconStatus wait_scrubbing();
  void reset_preparation();

  driver::IRegisterSpace& bar0_;
  driver::ITimeSource& time_;
  uint32_t base_;
  bool ga102_;
};

}  // namespace hardware::nv_gsp
