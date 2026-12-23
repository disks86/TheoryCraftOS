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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayCatalog.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayCatalogData.hpp"

namespace hardware::qcom_display {

namespace {

// The first element of `blocks` whose id is `id` (catalog tables are short: a linear scan over a few lines of cache).
template <class Config, class Id>
const Config* find_by_id(ArrayView<const Config> blocks, Id id) {
  for (const Config& block : blocks) {
    if (block.id == id) return &block;
  }
  return nullptr;
}

}  // namespace

const SsppConfig* Catalog::find_sspp(SsppId id) const { return find_by_id(sspp, id); }
const LmConfig* Catalog::find_lm(uint8_t id) const { return id == kNoBlock ? nullptr : find_by_id(lm, id); }
const DsppConfig* Catalog::find_dspp(uint8_t id) const { return id == kNoBlock ? nullptr : find_by_id(dspp, id); }
const PingpongConfig* Catalog::find_pingpong(uint8_t id) const { return id == kNoBlock ? nullptr : find_by_id(pingpong, id); }
const Merge3dConfig* Catalog::find_merge_3d(uint8_t id) const { return id == kNoBlock ? nullptr : find_by_id(merge_3d, id); }
const DscConfig* Catalog::find_dsc(uint8_t id) const { return id == kNoBlock ? nullptr : find_by_id(dsc, id); }
const IntfConfig* Catalog::find_intf(uint8_t id) const { return id == kNoBlock ? nullptr : find_by_id(intf, id); }
const CtlConfig* Catalog::find_ctl(uint8_t id) const { return id == kNoBlock ? nullptr : find_by_id(ctl, id); }
const WbConfig* Catalog::find_wb(uint8_t id) const { return id == kNoBlock ? nullptr : find_by_id(wb, id); }
const CwbConfig* Catalog::find_cwb(uint8_t id) const { return id == kNoBlock ? nullptr : find_by_id(cwb, id); }

const IntfConfig* Catalog::find_intf_for(IntfType type, uint8_t controller) const {
  // HDMI: one transmitter per SoC, whose INTF carries no controller index (kNoController in the catalog): matched by type alone.
  if (type == IntfType::Hdmi) {
    for (const IntfConfig& block : intf)
      if (block.type == IntfType::Hdmi) return &block;
    return nullptr;
  }
  if (controller == kNoController) [[unlikely]] return nullptr;
  for (const IntfConfig& block : intf) {
    if (block.type == type && block.controller == controller) return &block;
  }
  return nullptr;
}

ArrayView<const Catalog> catalogs() { return ArrayView<const Catalog>(catalog_data::kCatalogs); }

const Catalog* find_catalog(uint8_t major, uint8_t minor) {
  for (const Catalog& entry : catalogs()) {
    if (entry.major == major && entry.minor == minor) return &entry;
  }
  return nullptr;
}

const Catalog* find_catalog_by_soc(StringView soc) {
  if (soc.empty()) [[unlikely]] return nullptr;
  for (const Catalog& entry : catalogs()) {
    if (soc.equals_ignore_case(StringView(entry.compatible))) return &entry;
  }
  return nullptr;
}

}  // namespace hardware::qcom_display
