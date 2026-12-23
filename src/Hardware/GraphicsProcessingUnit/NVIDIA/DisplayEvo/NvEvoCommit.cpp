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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoCommit.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoInstance.hpp"

namespace hardware::nv_evo {
namespace {

bool is_nvd(const NvEvoChip& chip) { return chip.family == NvEvoFamily::NvDisplay; }
bool is_evo(const NvEvoChip& chip) { return chip.family == NvEvoFamily::Evo1 || chip.family == NvEvoFamily::Evo2; }

uint32_t core_words(const NvEvoChip& chip) { return is_nvd(chip) ? 4u : nv_evo_core_notifier_words(chip); }
uint32_t flip_words(const NvEvoChip& chip) { return is_nvd(chip) ? 4u : 1u; }

// An offset is usable when the display has notifiers, it meets the class alignment and its words lie in both the sync buffer and the
// caller's view of it.
bool offset_ok(const NvEvoChip& chip, uint64_t view_words, uint32_t offset, uint32_t words) {
  const uint32_t align = is_nvd(chip) ? 16u : 4u;
  const uint64_t limit = view_words * 4u < kNvEvoSyncBufferBytes ? view_words * 4u : kNvEvoSyncBufferBytes;
  return (is_evo(chip) || is_nvd(chip)) && (offset & (align - 1)) == 0 && words * 4u <= limit && offset <= limit - words * 4u;
}

constexpr uint32_t kStatusShift = 30;

}  // namespace

uint32_t nv_evo_sync_slot(const NvEvoChip& chip, NvEvoChannelKind kind, uint32_t index) {
  if (is_nvd(chip)) return kind == NvEvoChannelKind::Window && index < 32 ? index : ~0u;
  if (!is_evo(chip) || index >= 4) return ~0u;
  if (kind == NvEvoChannelKind::Base) return index;
  if (kind == NvEvoChannelKind::Overlay) return 4u + index;
  return ~0u;
}

NvEvoStatus nv_evo_core_notifier_reset(const NvEvoChip& chip, ArrayView<uint32_t> sync, uint32_t offset) {
  if (!offset_ok(chip, sync.size(), offset, core_words(chip))) [[unlikely]] return NvEvoStatus::BadArgument;
  // EVO: DONE in word 0 cleared. NVDisplay: status NOT_BEGUN (0) and the timestamp and reserved words zeroed.
  const uint32_t n = is_nvd(chip) ? 4u : 1u;
  for (uint32_t i = 0; i < n; ++i) nv_evo_device_store(sync, offset / 4u + i, 0);
  return NvEvoStatus::Ok;
}

bool nv_evo_core_notifier_done(const NvEvoChip& chip, ArrayView<const uint32_t> sync, uint32_t offset) {
  if (!offset_ok(chip, sync.size(), offset, core_words(chip))) [[unlikely]] return false;
  const uint32_t w = nv_evo_device_word(sync, offset / 4u);
  return is_nvd(chip) ? (w >> kStatusShift) == static_cast<uint32_t>(NvEvoNotifierState::Finished) : (w & 1u) != 0;
}

NvEvoStatus nv_evo_core_notifier_wait(const NvEvoChip& chip, ArrayView<const uint32_t> sync, uint32_t offset, driver::ITimeSource& time) {
  if (!offset_ok(chip, sync.size(), offset, core_words(chip))) [[unlikely]] return NvEvoStatus::BadArgument;
  const bool nvd = is_nvd(chip);
  const uint32_t mask = nvd ? 3u << kStatusShift : 1u;
  const uint32_t want = nvd ? static_cast<uint32_t>(NvEvoNotifierState::Finished) << kStatusShift : 1u;
  if (!nv_evo_poll_word(sync, offset / 4u, mask, want, time, kNvEvoNotifierTimeoutUs)) [[unlikely]] return NvEvoStatus::Timeout;
  return NvEvoStatus::Ok;
}

NvEvoStatus nv_evo_flip_notifier_reset(const NvEvoChip& chip, ArrayView<uint32_t> sync, uint32_t offset) {
  if (!offset_ok(chip, sync.size(), offset, flip_words(chip))) [[unlikely]] return NvEvoStatus::BadArgument;
  for (uint32_t i = 0; i < flip_words(chip); ++i) nv_evo_device_store(sync, offset / 4u + i, 0);
  return NvEvoStatus::Ok;
}

NvEvoNotifierState nv_evo_flip_notifier_state(const NvEvoChip& chip, ArrayView<const uint32_t> sync, uint32_t offset) {
  if (!offset_ok(chip, sync.size(), offset, flip_words(chip))) [[unlikely]] return NvEvoNotifierState::Invalid;
  return static_cast<NvEvoNotifierState>(nv_evo_device_word(sync, offset / 4u) >> kStatusShift);
}

uint32_t nv_evo_flip_notifier_count(const NvEvoChip& chip, ArrayView<const uint32_t> sync, uint32_t offset) {
  if (!offset_ok(chip, sync.size(), offset, flip_words(chip))) [[unlikely]] return 0;
  return nv_evo_device_word(sync, offset / 4u) & (is_nvd(chip) ? 0xffu : 0xffffu);
}

NvEvoStatus nv_evo_flip_notifier_wait_begun(const NvEvoChip& chip, ArrayView<const uint32_t> sync, uint32_t offset, driver::ITimeSource& time) {
  if (!offset_ok(chip, sync.size(), offset, flip_words(chip))) [[unlikely]] return NvEvoStatus::BadArgument;
  const uint64_t index = offset / 4u;
  const bool moved = driver::IRegisterSpace::poll(time, kNvEvoNotifierTimeoutUs, 10, [&] {
    const uint32_t state = nv_evo_device_word(sync, index) >> kStatusShift;
    return state == static_cast<uint32_t>(NvEvoNotifierState::Begun) || state == static_cast<uint32_t>(NvEvoNotifierState::Finished);
  });
  if (!moved) [[unlikely]] return NvEvoStatus::Timeout;
  return NvEvoStatus::Ok;
}

NvEvoStatus nv_evo_commit(const NvEvoChip& chip, NvEvoPushBuffer& core, const NvEvoCommit& commit, ArrayView<uint32_t> sync, driver::ITimeSource& time) {
  if (!is_evo(chip) && !is_nvd(chip)) [[unlikely]] return NvEvoStatus::Unsupported;
  // Check everything before sending anything.
  for (const NvEvoCommitPlane& p : commit.planes) {
    if (p.push == nullptr || p.methods == nullptr || (p.wait_begun && !offset_ok(chip, sync.size(), p.notifier_offset, flip_words(chip)))) [[unlikely]] {
      return NvEvoStatus::BadArgument;
    }
  }
  const bool core_wait = commit.core != nullptr && commit.wait_core;
  if (core_wait && !offset_ok(chip, sync.size(), commit.core_notifier_offset, core_words(chip))) [[unlikely]] return NvEvoStatus::BadArgument;

  // Planes first (each list ends in its UPDATE, interlocked with the core when the core update follows).
  for (const NvEvoCommitPlane& p : commit.planes) {
    if (p.wait_begun) {
      if (const NvEvoStatus s = nv_evo_flip_notifier_reset(chip, sync, p.notifier_offset); s != NvEvoStatus::Ok) [[unlikely]] return s;
    }
    if (const NvEvoStatus s = p.methods->submit(*p.push); s != NvEvoStatus::Ok) [[unlikely]] return s;
    if (const NvEvoStatus s = p.push->kick(); s != NvEvoStatus::Ok) [[unlikely]] return s;
  }
  if (commit.core != nullptr) {
    if (core_wait) {
      if (const NvEvoStatus s = nv_evo_core_notifier_reset(chip, sync, commit.core_notifier_offset); s != NvEvoStatus::Ok) [[unlikely]] return s;
    }
    if (const NvEvoStatus s = commit.core->submit(core); s != NvEvoStatus::Ok) [[unlikely]] return s;
    if (const NvEvoStatus s = core.kick(); s != NvEvoStatus::Ok) [[unlikely]] return s;
    if (core_wait) {
      if (const NvEvoStatus s = nv_evo_core_notifier_wait(chip, sync, commit.core_notifier_offset, time); s != NvEvoStatus::Ok) [[unlikely]] return s;
    }
  }
  for (const NvEvoCommitPlane& p : commit.planes) {
    if (!p.wait_begun) continue;
    if (const NvEvoStatus s = nv_evo_flip_notifier_wait_begun(chip, sync, p.notifier_offset, time); s != NvEvoStatus::Ok) [[unlikely]] return s;
  }
  return NvEvoStatus::Ok;
}

}  // namespace hardware::nv_evo
