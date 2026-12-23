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

// Power management of the NV50+ display (docs/Hardware/Nvidia/DisplayEvo.md section 15): DPMS of one output (the head detached by a core
// commit, then the backlight, the DP link, the OR and the eDP panel power, and the way back up), and suspend and resume of the engine (stop
// every channel keeping PUT, interrupts off; then the engine init with the instance block rebuilt when VRAM was lost, and the channels
// restarted at the saved PUT or at 0). The full mode set after resume, and the NV04 suspend (the VGA and extended state, NvEvoNv04State),
// are the caller's; DPMS on NV04 is nv_evo_nv04_dpms (12.1.6).
//
// Locking: both classes drive the objects they were given and are used by the display's owner, from a context that can sleep (2 s OR and
// channel waits, the DP scripts, the 300 ms panel power wait).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoDp.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoEngine.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoHotplug.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoInstance.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoOutput.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoStatus.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::nv_evo {

// ---- DPMS ----

// One output and the pieces that power it. DPMS off starts with the head detached: the caller's core commit disables the head and sends
// nv_evo_or_control() with head_mask 0 (owner none) for this OR, and waits for the update, before NvEvoDpms::off().
struct NvEvoDpmsOutput {
  NvEvoOrType type = NvEvoOrType::Sor;
  uint32_t index = 0;
  NvEvoDpTrainer* dp = nullptr;          // DP: the link is turned off (script 4) and must be trained again by the mode set
  NvEvoDpOutputKey dp_key;
  NvEvoBacklight* backlight = nullptr;   // a panel whose backlight is on this SOR
  NvEvoPanelPower* panel = nullptr;      // an eDP panel's PANEL_POWER GPIO
};

class NvEvoDpms {
 public:
  explicit NvEvoDpms(NvEvoOutputs& outputs) : outputs_(outputs) {}

  // After the detach: the backlight to 0 (the level is kept for on()), the DP link off, the OR powered down (DAC: power down, data, vsync
  // and hsync all off; SOR and PIOR: the normal state off), then the panel power off. Every step runs even when an earlier one failed; the
  // first failure is returned. Unsupported for NV04 (12.1.6) and a DAC on NVDisplay; GspOwned under GSP-RM (RM's DPMS control).
  [[nodiscard]] NvEvoStatus off(const NvEvoDpmsOutput& output);
  // The way back: panel power, the OR powered up, the backlight to the level off() saved. The DP link and the head come back with the mode
  // set (link training, core commit), which the caller makes next. Stops at the first failure.
  [[nodiscard]] NvEvoStatus on(const NvEvoDpmsOutput& output);

  uint32_t saved_backlight() const { return saved_level_; }

 private:
  NvEvoOutputs& outputs_;
  uint32_t saved_level_ = 0;
  bool have_level_ = false;
};

// ---- Suspend and resume ----

// One channel the display runs. `push_address` and `push_memory` are the push buffer's (DMA channels).
struct NvEvoChannelSave {
  NvEvoChannelId id;
  uint64_t push_address = 0;
  NvEvoMemory push_memory = NvEvoMemory::Vram;
  bool running = false;   // in: running before suspend; suspend clears it and sets `restart`, resume sets it again
  bool restart = false;   // resume starts it again
  uint32_t put = 0;       // the PUT saved at suspend (DMA)
  bool fresh_push = false;   // out of resume: started at 0, the caller must start a fresh push buffer (its contents were in lost VRAM)
};

// An object of the instance block that resume writes again when VRAM was not preserved: a ctxdma bound under `handle` for each user index.
struct NvEvoResumeObject {
  NvEvoCtxDma dma;
  uint32_t handle = 0;
  ArrayView<const uint32_t> users;
};

class NvEvoPowerState {
 public:
  NvEvoPowerState(NvEvoEngine& engine, const NvEvoChip& chip) : engine_(engine), chip_(chip) {}

  // Stops every running channel, the last started first (so the core goes last), keeping PUT, then turns the display interrupts off (the
  // engine fini). A channel that does not go idle is still taken as stopped (its PUT is kept) and the rest are stopped; the first failure
  // is returned after the fini. Unsupported on NV04 (the caller saves the VGA state with NvEvoNv04State).
  [[nodiscard]] NvEvoStatus suspend(ArrayView<NvEvoChannelSave> channels);
  // The engine init (7.2 to 7.4), then, when `vram_preserved` is false, the instance block reset and every object written and bound again
  // (`instance` may be null on GB202, which has no ctxdmas), then every channel suspend stopped started again in its original order: a DMA
  // channel at its saved PUT when its push buffer survived (system memory, or VRAM preserved), else at 0 with `fresh_push` set. Stops at the
  // first failure. The caller then makes a full mode set of every active head (the supervisor runs the VBIOS scripts again).
  [[nodiscard]] NvEvoStatus resume(const NvEvoInitParams& params, bool vram_preserved, NvEvoInstance* instance,
                                   ArrayView<const NvEvoResumeObject> objects, ArrayView<NvEvoChannelSave> channels);

  bool suspended() const { return suspended_; }
  // Whether a DMA channel's push buffer outlives a suspend: system memory always, VRAM only when it was preserved.
  static bool push_survives(const NvEvoChannelSave& channel, bool vram_preserved) {
    return channel.push_memory != NvEvoMemory::Vram || vram_preserved;
  }

 private:
  NvEvoEngine& engine_;
  const NvEvoChip& chip_;
  bool suspended_ = false;
};

}  // namespace hardware::nv_evo
