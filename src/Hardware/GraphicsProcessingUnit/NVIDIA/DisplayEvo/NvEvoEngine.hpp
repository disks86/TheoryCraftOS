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

// The NV50+ display engine itself (docs/Hardware/Nvidia/DisplayEvo.md sections 6.3, 6.4, 7.2 to 7.4): taking the display from the VBIOS,
// the capability copies, the instance pointer and the interrupt routing at init and fini, and starting and stopping every kind of channel
// (EVO1 and EVO2 DMA and PIO channels, NVDisplay core, window, window-immediate and cursor channels), plus method writes to PIO channels.
// The caller (a family unit) owns BAR0 and the memory; this class owns no memory and holds no lock: its owner serializes the calls.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoInstance.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoStatus.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::nv_evo {

struct NvEvoInitParams {
  uint64_t instance_address = 0;                    // the 64 KiB instance block, 64 KiB aligned
  NvEvoMemory instance_memory = NvEvoMemory::Vram;  // EVO: VRAM only (the INST word has no target); NVDisplay: any but VM
  bool gsp_rm = false;                              // GSP-RM runs on this GPU and owns the display's control (3.3, 14.4)
};

class NvEvoEngine {
 public:
  NvEvoEngine(const NvEvoChip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time) : chip_(chip), bar0_(bar0), time_(time) {}

  // 7.2 (EVO1), 7.3 (EVO2), 7.4 (NVDisplay). Timeout if the VBIOS does not give the display up within 2 s; BadArgument for an instance
  // block that is not 64 KiB aligned or out of reach of the INST register; Unsupported for NV04 (no EVO engine) and for a chip that needs
  // GSP-RM when the caller does not run it; GspOwned when GSP-RM runs (it initialises the engine itself); DeviceLost on an all-ones read.
  [[nodiscard]] NvEvoStatus init(const NvEvoInitParams& params);
  // The fini writes of 7.2 to 7.4 (interrupts off). Channels must be stopped first.
  void fini();
  bool initialized() const { return initialized_; }
  const NvEvoResources& resources() const { return resources_; }

  // DMA channel (core, base, overlay; window and window-immediate on NVDisplay): 6.3. `push_address` is the 4 KiB aligned push buffer,
  // `put_bytes` the PUT to start from (0 the first time, the saved PUT after a stop). The channel's exception interrupt is enabled. Timeout
  // when the channel does not become ready within 2 s.
  [[nodiscard]] NvEvoStatus start_dma(const NvEvoChannelId& channel, uint64_t push_address, NvEvoMemory push_memory, uint32_t put_bytes);
  // Stops a DMA channel and returns its PUT for the next start (6.3 teardown). Timeout if it does not go idle within 2 s (PUT is still saved).
  [[nodiscard]] NvEvoStatus stop_dma(const NvEvoChannelId& channel, uint32_t& saved_put);
  // PIO channel (EVO cursor and overlay-immediate; NVDisplay cursor): 6.3.
  [[nodiscard]] NvEvoStatus start_pio(const NvEvoChannelId& channel);
  [[nodiscard]] NvEvoStatus stop_pio(const NvEvoChannelId& channel);
  // Writes methods to a PIO channel: waits up to 100 ms for FREE (user area +8, bits 5:0) to report room for all of `data`, then writes
  // each word to the user area at `method + i*4`. BadArgument for a method outside the user area or more words than FREE can report.
  [[nodiscard]] NvEvoStatus pio_write(const NvEvoChannelId& channel, uint32_t method, ArrayView<const uint32_t> data);

  // Turns a channel's awaken interrupt on or off (14.2: EVO1 acknowledges the pending bit first; EVO2: 0x610090). NVDisplay routes awaken
  // through CTRL_DISP bit 8 for every channel, so there is nothing per channel to do.
  void set_awaken(const NvEvoChannelId& channel, bool enable);

  // The CHAN_CTRL register of a channel (6.3).
  uint32_t chan_ctrl_offset(const NvEvoChannelId& channel) const;

  static constexpr uint64_t kTimeoutUs = 2'000'000;
  static constexpr uint64_t kPioFreeTimeoutUs = 100'000;
  static constexpr uint64_t kPollUs = 10;

 private:
  [[nodiscard]] NvEvoStatus take_ownership();
  [[nodiscard]] NvEvoStatus init_evo1(const NvEvoInitParams& params);
  [[nodiscard]] NvEvoStatus init_evo2(const NvEvoInitParams& params);
  [[nodiscard]] NvEvoStatus init_nvd(const NvEvoInitParams& params);
  void unstick_core(uint32_t ctrl_offset);
  void enable_channel_exceptions(const NvEvoChannelId& channel);
  void set_channel_exceptions(const NvEvoChannelId& channel, bool on);
  // Undoes a start that timed out (CTRL enable bits, the exception enable) and answers Timeout.
  [[nodiscard]] NvEvoStatus abandon_start(const NvEvoChannelId& channel, bool dma);
  [[nodiscard]] bool wait_nvd_idle(const NvEvoChannelId& channel);
  bool ready() const { return initialized_; }

  const NvEvoChip& chip_;
  driver::IRegisterSpace& bar0_;
  driver::ITimeSource& time_;
  NvEvoResources resources_;
  bool initialized_ = false;
};

}  // namespace hardware::nv_evo
