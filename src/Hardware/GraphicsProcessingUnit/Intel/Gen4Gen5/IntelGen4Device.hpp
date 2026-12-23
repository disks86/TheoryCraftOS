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

// Identification of the Gen4, G4X and Ironlake graphics devices (docs/Hardware/Intel/Gen4Gen5.md sections 1 and 4): the PCI table, the
// per-group feature table, the layout of BAR 0, the aperture size, the interrupt kind, and the IntelMemDevice the memory and submission
// library (MemoryAndSubmission unit) is driven with.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4DeviceTable.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Pack.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemPlatform.hpp"

namespace hardware::intel_gen4 {

// The row of the PCI table for a device ID, or null if the ID is not one of this document.
const DeviceRow* find_device(uint16_t device_id);
// Whether `bridge_id` (the device ID read at 00:00.0) is one the table names for the device. The document needs the host bridge for the GTT
// size, stolen memory and the flush page (4); a mismatch means the device is not the chipset the table describes.
bool host_bridge_matches(const DeviceRow& row, uint16_t bridge_id);

// The feature table of section 1, one column per group (Ironlake desktop and mobile differ only in DRPS).
struct Features {
  bool video_ring;                 // the BSD/VCS command streamer at 0x4000
  uint8_t eus;                     // execution units
  uint8_t threads_per_eu;
  uint8_t max_vs_threads;
  uint8_t max_gs_threads;
  uint8_t max_wm_threads;
  uint16_t urb_rows;               // URB size in 512-bit rows
  bool pln;                        // the PLN instruction in the EUs
  bool physical_status_page;       // HWS_PGA takes a physical address (else a GGTT address)
  bool reset_disturbs_display;
  uint8_t dma_address_bits;
  bool drps;                       // Ironlake mobile dynamic render frequency (15.3)
  bool hiz_in_hardware;            // hierarchical depth and separate stencil exist (unused, 11.14)
  bool logical_contexts;           // MI_SET_CONTEXT
  uint32_t timestamp_period_ns;    // the reference user-mode driver's tick (11.16): 80 ns
};
Features features(Group group, bool mobile);

GenIndex gen_index(Group group);
inline bool is_g4x(Group g) { return g == Group::G45 || g == Group::GM45; }
inline bool is_gen4(Group g) { return g == Group::I965G || g == Group::I965GM; }   // "Gen4" without qualification

// The device as the MemoryAndSubmission library takes it (platform I965G, I965GM, G4x or Ironlake; mobile from the table).
intel_mem::IntelMemDevice mem_device(const DeviceRow& row, uint8_t revision, bool vtd_active);

// The layout of BAR 0 (4): registers from 0, the GTT entries from gtt_offset; the BAR's expected size.
struct Bar0Layout {
  uint32_t register_bytes;   // 512 KiB on 965, 2 MiB on G4X/ILK
  uint32_t gtt_offset;       // where the GTT entries start
  uint32_t expected_bytes;   // 1 MiB on 965, 4 MiB on G4X/ILK (inferred by the document; the probe decides)
};
Bar0Layout bar0_layout(Group group);
// The probed size of BAR 0 is acceptable when it holds the register range and a GTT of `gtt_bytes` at the group's offset.
bool bar0_size_usable(Group group, uint64_t probed_bytes, uint64_t gtt_bytes);

// The aperture size (BAR 2) from MSAC bits 2:1 (G45 PRM 7.2.29): 0 = 128 MiB, 1 = 256 MiB, 3 = 512 MiB; 2 is illegal (false).
[[nodiscard]] bool aperture_from_msac(uint8_t msac, uint64_t* bytes);

// Section 4, Interrupt: MSI only on Ironlake; legacy INTx before (MSI is lost or delayed on 965GM and G4X).
inline bool uses_msi(Group g) { return g == Group::Ironlake; }

// The register base of an engine of this document: render 0x2000, video 0x4000 (G4X, ILK). False for a missing engine.
enum class Engine : uint8_t { Render, Video };
[[nodiscard]] bool engine_base(Group group, Engine engine, uint32_t* base);

const char* group_name(Group group);

}  // namespace hardware::intel_gen4
