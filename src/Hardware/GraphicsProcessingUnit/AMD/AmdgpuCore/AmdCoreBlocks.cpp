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

#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreBlocks.hpp"

namespace hardware::amd_core {

namespace {

enum class Need : uint8_t { kRequired, kOptional };

struct Builder {
  const DiscoveryTable& table;
  BlockList& list;
  BlockListResult result;

  // Adds the block of `group` chosen by `ip`'s version. Returns false only on an error that ends the build.
  bool add(BlockGroup group, Ip ip, Need need) {
    const IpEntry* entry = table.find(ip, 0);
    if (!entry) return true;   // no such hardware on this device
    const ImplementationRow* row = find_implementation(group, ip, entry->version);
    if (!row) {
      if (need == Need::kOptional) return true;
      result.error = BlockListError::kUnknownVersion;
      result.failed_group = group;
      result.failed_ip = ip;
      result.failed_version = entry->version;
      return false;
    }
    if (list.count >= kMaxBlocks) [[unlikely]] {
      result.error = BlockListError::kTooManyBlocks;
      return false;
    }
    list.blocks[list.count++] = BlockEntry{group, ip, entry->version, row->implementation};
    return true;
  }
};

}  // namespace

const BlockEntry* BlockList::find(BlockGroup group) const {
  for (const BlockEntry& b : view()) {
    if (b.group == group) return &b;
  }
  return nullptr;
}

const ImplementationRow* find_implementation(BlockGroup group, Ip ip, IpVersion version) {
  const uint32_t v = version.base();
  for (const ImplementationRow& row : kImplementations) {
    if (row.group == group && row.ip == ip && row.version == v) return &row;
  }
  return nullptr;
}

BlockListResult build_block_list(const DiscoveryTable& table, const HarvestState& harvest, const BlockListOptions& options, BlockList* out) {
  BlockList list;
  Builder b{table, list, {}};
  if (!table.find(Ip::kGc, 0)) [[unlikely]] {
    b.result.error = BlockListError::kNoGc;
    return b.result;
  }
  const bool psp_loads = options.load_method == FirmwareLoadMethod::kPsp;
  bool ok = b.add(BlockGroup::kCommon, Ip::kGc, Need::kRequired) && b.add(BlockGroup::kGmc, Ip::kGc, Need::kRequired);
  if (ok && options.virtual_function) {
    ok = b.add(BlockGroup::kPsp, Ip::kMp0, Need::kRequired) && b.add(BlockGroup::kIh, Ip::kOsssys, Need::kRequired);
  } else if (ok) {
    ok = b.add(BlockGroup::kIh, Ip::kOsssys, Need::kRequired) && b.add(BlockGroup::kPsp, Ip::kMp0, Need::kRequired);
  }
  if (ok && psp_loads) ok = b.add(BlockGroup::kSmu, Ip::kMp1, Need::kRequired);
  if (ok) {
    // Display: DCE (DCN) versions, or DCI on GC 12.
    const uint32_t before = list.count;
    ok = b.add(BlockGroup::kDisplay, Ip::kDce, Need::kOptional);
    if (ok && list.count == before) ok = b.add(BlockGroup::kDisplay, Ip::kDci, Need::kOptional);
  }
  ok = ok && b.add(BlockGroup::kGc, Ip::kGc, Need::kRequired) && b.add(BlockGroup::kSdma, Ip::kSdma0, Need::kRequired) &&
       b.add(BlockGroup::kRas, Ip::kMp0, Need::kOptional);
  if (ok && !psp_loads) ok = b.add(BlockGroup::kSmu, Ip::kMp1, Need::kRequired);
  if (ok) {
    // Multimedia: UVD and VCE where the device has a UVD, VCN (with JPEG) otherwise. UVD and VCN share hardware ID 12 in a discovery
    // table, so the entry's version tells them apart.
    const IpEntry* uvd = table.find(Ip::kUvd, 0);
    if (uvd && find_implementation(BlockGroup::kMm, Ip::kUvd, uvd->version)) {
      ok = b.add(BlockGroup::kMm, Ip::kUvd, Need::kOptional) && b.add(BlockGroup::kMm, Ip::kVce, Need::kOptional);
    } else if (!harvest.vcn_jpeg_disabled) {
      ok = b.add(BlockGroup::kMm, Ip::kVcn, Need::kOptional);
    }
  }
  ok = ok && b.add(BlockGroup::kMes, Ip::kGc, Need::kOptional) && b.add(BlockGroup::kVpe, Ip::kVpe, Need::kOptional) &&
       b.add(BlockGroup::kUmschMm, Ip::kVcn, Need::kOptional) && b.add(BlockGroup::kIsp, Ip::kIsp, Need::kOptional) &&
       b.add(BlockGroup::kUalink, Ip::kGc, Need::kOptional);
  if (ok) *out = list;
  return b.result;
}

}  // namespace hardware::amd_core
