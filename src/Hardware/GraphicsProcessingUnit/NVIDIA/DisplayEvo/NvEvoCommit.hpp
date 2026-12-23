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

// The commit of the NV50+ display (docs/Hardware/Nvidia/DisplayEvo.md 9.4, 10.3): the sync-buffer layout, the core and flip notifier
// resets and waits, and the submission order of one update: every plane channel's methods (each list ends in its UPDATE) are sent and
// kicked first, then the core's with its notifier reset, and the driver waits for the core notifier (2 s) and then for each flipped
// plane's notifier to reach BEGUN (2 s). The method lists themselves come from NvEvoPlane, NvEvoHeadMethods, NvEvoCursorLut and
// NvEvoCoreMethods, in the order 10.3 gives.
//
// Locking: the caller owns the push buffers and the sync buffer for the duration of the commit (one commit at a time per display).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoCoreMethods.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoPush.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoStatus.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::nv_evo {

// ---- Sync-buffer layout (9.4): one 4 KiB buffer ----
inline constexpr uint32_t kNvEvoSyncBufferBytes = 0x1000;
inline constexpr uint32_t kNvEvoCoreNotifierOffset = 0;
inline constexpr uint64_t kNvEvoNotifierTimeoutUs = 2'000'000;
// The sync slot of a plane: EVO base of head h is h, overlay of head h is 4 + h; NVDisplay window n is n. ~0 for a plane the chip lacks.
uint32_t nv_evo_sync_slot(const NvEvoChip& chip, NvEvoChannelKind kind, uint32_t index);
constexpr uint32_t nv_evo_sync_semaphore_offset(uint32_t slot, uint32_t which) { return 0x40u * (1u + slot) + (which & 1u) * 0x10u; }
// The two notifier copies of a slot, alternated on every flip.
constexpr uint32_t nv_evo_sync_notifier_offset(uint32_t slot, uint32_t copy) { return 0x40u * (1u + slot) + 0x20u + (copy & 1u) * 0x10u; }

// ---- Notifiers (9.4) ----
enum class NvEvoNotifierState : uint8_t { NotBegun = 0, Begun = 1, Finished = 2, Invalid = 3 };
// The words a notifier occupies: the core NOTIFIER_1/2/3 on EVO (nv_evo_core_notifier_words), 4 on NVDisplay; 1 for an EVO flip notifier.
// Core: EVO writes 0 to word 0; NVDisplay writes NOT_BEGUN and zeroes words 1 to 3. BadArgument for an offset outside the buffer or
// not aligned to the class (4 bytes EVO, 16 NVDisplay).
[[nodiscard]] NvEvoStatus nv_evo_core_notifier_reset(const NvEvoChip& chip, ArrayView<uint32_t> sync, uint32_t offset);
// DONE (EVO word 0 bit 0) or status FINISHED (NVDisplay bits 31:30).
[[nodiscard]] bool nv_evo_core_notifier_done(const NvEvoChip& chip, ArrayView<const uint32_t> sync, uint32_t offset);
[[nodiscard]] NvEvoStatus nv_evo_core_notifier_wait(const NvEvoChip& chip, ArrayView<const uint32_t> sync, uint32_t offset, driver::ITimeSource& time);
// Flip notifier (BASE_NOTIFIER_1 word 0 on EVO, NV_DISP_NOTIFIER on NVDisplay): reset to NOT_BEGUN, read the status, wait for BEGUN or
// FINISHED (a flip that finished has begun).
[[nodiscard]] NvEvoStatus nv_evo_flip_notifier_reset(const NvEvoChip& chip, ArrayView<uint32_t> sync, uint32_t offset);
NvEvoNotifierState nv_evo_flip_notifier_state(const NvEvoChip& chip, ArrayView<const uint32_t> sync, uint32_t offset);
// Present count of a flip notifier: bits 15:0 (EVO) or 7:0 (NVDisplay).
uint32_t nv_evo_flip_notifier_count(const NvEvoChip& chip, ArrayView<const uint32_t> sync, uint32_t offset);
[[nodiscard]] NvEvoStatus nv_evo_flip_notifier_wait_begun(const NvEvoChip& chip, ArrayView<const uint32_t> sync, uint32_t offset, driver::ITimeSource& time);

// ---- One update (10.3 step 9 and 10) ----
struct NvEvoCommitPlane {
  NvEvoPushBuffer* push = nullptr;           // the plane channel's push buffer (non-owning, non-null)
  const NvEvoMethodList* methods = nullptr;  // its flip methods, ending in its UPDATE (non-owning, non-null)
  bool wait_begun = false;                   // the flip carries a notifier at `notifier_offset`: reset it first and wait for BEGUN
  uint32_t notifier_offset = 0;
};
struct NvEvoCommit {
  const NvEvoMethodList* core = nullptr;     // the core's methods, ending in nv_evo_core_update (may be null: planes only)
  bool wait_core = true;                     // the core update has NOTIFY on (nv_evo_core_update notify): reset and wait for it.
                                             // A cursor-only change sets false.
  uint32_t core_notifier_offset = kNvEvoCoreNotifierOffset;
  ArrayView<const NvEvoCommitPlane> planes;
};
// Sends the update in the order of 10.3: plane notifiers reset, every plane list submitted and kicked, the core notifier reset, the
// core list submitted and kicked, the core notifier wait, the flip notifier waits. BadArgument for a null pointer or a bad offset
// (checked before anything is sent); a push or wait failure is passed up (Timeout when a notifier does not move in 2 s), with what came
// before it sent.
[[nodiscard]] NvEvoStatus nv_evo_commit(const NvEvoChip& chip, NvEvoPushBuffer& core, const NvEvoCommit& commit, ArrayView<uint32_t> sync,
                                        driver::ITimeSource& time);

}  // namespace hardware::nv_evo
