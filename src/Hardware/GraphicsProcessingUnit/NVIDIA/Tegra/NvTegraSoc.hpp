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

// The Tegra SoCs and their host1x parameters (docs/Hardware/Nvidia/Tegra.md 1.1, 4.1).
//
//   const NvTegraSocInfo* soc = soc_for_host1x(device);      // by the node's compatible strings, most specific first
//   if (!soc) return nullptr;                                  // not a host1x this unit knows
//   soc->revision, soc->channels, soc->syncpoints, ...
#pragma once
#include <stdint.h>
#include "Hardware/Driver/PlatformDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraTables.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/StringView.hpp"

namespace hardware::nv_tegra {

enum class NvTegraSoc : uint8_t { Tegra20, Tegra30, Tegra114, Tegra124, Tegra132, Tegra210, Tegra186, Tegra194, Tegra234, Tegra264 };

// host1x hardware revisions, named after the Linux register header directories (1.1). The order is the hardware's: comparisons are meaningful.
enum class NvTegraHost1xRevision : uint8_t { Hw01, Hw02, Hw04, Hw05, Hw06, Hw07, Hw08, Hw10 };

inline constexpr uint32_t kMaxChannels = 63;
inline constexpr uint32_t kMaxSyncpoints = 1024;
inline constexpr uint32_t kMaxSyncpointWords = kMaxSyncpoints / 32;
inline constexpr uint32_t kMaxSyncpointLines = 8;   // "syncpt0".."syncpt7" (4.1)

struct NvTegraSocInfo {
  NvTegraSoc soc;
  NvTegraHost1xRevision revision;
  const char* name;                 // "tegra210"
  const char* host1x_compatible;    // "nvidia,tegra210-host1x"
  uint16_t channels;
  uint16_t syncpoints;
  uint8_t mlocks;
  uint8_t syncpoint_bases;
  uint32_t sync_offset;             // HW01-05: where the sync block starts in the aperture; 0 from HW06 (the sync registers are in "vm")
  uint8_t dma_bits;                 // the host1x DMA mask
  bool skip_reset_assert;           // Tegra186: the resets are never asserted (16)
  bool reserves_vblank_syncpoints;  // HW01/02: syncpoints 26 and 27 belong to the DCs' vblank until the DCs are reset (6.4)
  ArrayView<const tables::StreamIdOverride> stream_ids;   // HW06+: the override table of Tegra.Tables.md (empty before)

  bool wide() const { return revision >= NvTegraHost1xRevision::Hw06; }        // 64-bit gathers, the VM and hypervisor apertures, MLOCKs per job
  bool has_common() const { return revision >= NvTegraHost1xRevision::Hw08; }  // the "common" aperture and the VM tables
  bool has_wait32() const { return revision >= NvTegraHost1xRevision::Hw02; }  // LOAD_SYNCPT_PAYLOAD_32 / WAIT_SYNCPT_32 (5.3)
};

// Every SoC of 1.1, in its order.
ArrayView<const NvTegraSocInfo> tegra_socs();
const NvTegraSocInfo* soc_info(NvTegraSoc soc);
// The SoC whose host1x compatible the device carries (its compatible strings are tried most specific first); null when none matches.
const NvTegraSocInfo* soc_for_host1x(const driver::PlatformDevice& device);
const char* host1x_revision_name(NvTegraHost1xRevision revision);   // "HW05"

// host1x class IDs (5.3, include/linux/host1x.h).
namespace host1x_class {
inline constexpr uint32_t kHost1x = 0x01, kNvJpg1 = 0x07, kNvEnc = 0x21, kNvEnc1 = 0x22, kGr2d = 0x51, kGr2dSb = 0x52, kVic = 0x5D, kGr3d = 0x60,
                          kNvJpg = 0xC0, kNvDec = 0xF0, kNvDec1 = 0xF5, kOfa = 0xF8;
}

}  // namespace hardware::nv_tegra
