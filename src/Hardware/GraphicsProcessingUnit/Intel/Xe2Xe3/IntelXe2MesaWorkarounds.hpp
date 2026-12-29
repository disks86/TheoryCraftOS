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
// Whether a user-space (command-stream) workaround applies to a device: the table "User-space workarounds known to Mesa" of
// docs/Hardware/Intel/Xe2Xe3.Workarounds.md (generated into IntelXe2MesaWorkaroundTables.hpp), read with the stepping Mesa derives
// from the PCI revision (Xe2Xe3.md 1.6). These are the workarounds a command builder applies (11.2, 16.3); the register workarounds
// the kernel driver applies are in IntelXe2Workarounds.hpp. Pure functions over constants: no state, no locking.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2MesaWorkaroundTables.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Platform.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_xe2 {

ArrayView<const MesaWorkaroundRow> mesa_workarounds();
// The row of `id`, or null when the document does not list it.
const MesaWorkaroundRow* find_mesa_workaround(uint64_t id);
// The table's column for a platform; false for a platform the table has no column for (Crescent Island).
[[nodiscard]] bool mesa_column(Xe2Platform platform, MesaColumn* out);
// True when `id` applies to `platform` at PCI revision `pci_revision`. A release stepping (1.6: a revision Mesa does not name) is
// past every listed fix, so only `all` applies to it. False for an identifier the table does not list.
bool mesa_workaround_applies(uint64_t id, Xe2Platform platform, uint8_t pci_revision);

}  // namespace hardware::intel_xe2
