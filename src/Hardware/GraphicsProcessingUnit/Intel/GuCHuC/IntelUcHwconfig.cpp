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

#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcHwconfig.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcAbi.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::intel_uc {

const char* uc_hwconfig_status_name(UcHwconfigStatus status) {
  switch (status) {
    case UcHwconfigStatus::Ok: return "ok";
    case UcHwconfigStatus::NotAvailable: return "no hwconfig table on this GT";
    case UcHwconfigStatus::QueryFailed: return "hwconfig size query failed";
    case UcHwconfigStatus::BadSize: return "bad hwconfig size";
    case UcHwconfigStatus::OutOfMemory: return "no memory for the hwconfig table";
    case UcHwconfigStatus::FetchFailed: return "hwconfig fetch failed";
    case UcHwconfigStatus::Malformed: return "malformed hwconfig table";
  }
  return "unknown";
}

namespace {

// Walks to the entry with `key`, or through the whole table when `key` is never found. False when an entry does not fit.
bool walk(ConstByteView table, uint32_t key, bool search, ConstByteView* values, bool* found) {
  *found = false;
  if (table.size() % 4 != 0) [[unlikely]] return false;
  ByteReader reader(table);
  while (!reader.at_end()) {
    const uint32_t entry_key = reader.le32();
    const uint32_t length = reader.le32();
    if (!reader.ok() || length > reader.remaining() / 4) [[unlikely]] return false;
    const ConstByteView entry = reader.take(uint64_t{length} * 4);
    if (search && entry_key == key) {
      *values = entry;
      *found = true;
      return true;
    }
  }
  return true;
}

}  // namespace

bool uc_hwconfig_valid(ConstByteView table) {
  bool found = false;
  ConstByteView unused;
  return walk(table, 0, false, &unused, &found);
}

bool uc_hwconfig_find(ConstByteView table, uint32_t key, ConstByteView* values) {
  bool found = false;
  return walk(table, key, true, values, &found) && found;
}

bool uc_hwconfig_value(ConstByteView table, uint32_t key, uint32_t* value) {
  ConstByteView values;
  if (!uc_hwconfig_find(table, key, &values) || values.size() < 4) return false;
  ByteReader reader(values);
  *value = reader.le32();
  return true;
}

UcHwconfigStatus UcHwconfig::fetch(UcMmioTransport& mmio, IUcGgtt& ggtt, const UcPlatform& platform, uint64_t ggtt_floor, uint64_t ggtt_top) {
  table_.clear();
  if (!uc_hwconfig_available(platform)) return UcHwconfigStatus::NotAvailable;
  // 1. Address 0, size 0: DATA0 is the table's size in bytes.
  const uint32_t query[] = {hxg_request(HxgType::Request, abi::kActionGetHwconfig), 0, 0, 0};
  UcMmioReply reply;
  if (mmio.send(ArrayView<const uint32_t>(query, 4), &reply) != UcMmioStatus::Ok) [[unlikely]] return UcHwconfigStatus::QueryFailed;
  const uint32_t bytes = reply.data0;
  if (bytes == 0 || bytes > kHwconfigMaxBytes || bytes % 4 != 0) [[unlikely]] return UcHwconfigStatus::BadSize;
  // 2. Into GGTT memory.
  UcGgttAllocation memory;
  if (!memory.allocate(ggtt, bytes, UcMemoryPlace::System, ggtt_floor, ggtt_top)) [[unlikely]] return UcHwconfigStatus::OutOfMemory;
  const uint32_t fetch[] = {hxg_request(HxgType::Request, abi::kActionGetHwconfig), static_cast<uint32_t>(memory.ggtt()),
                            static_cast<uint32_t>(memory.ggtt() >> 32), bytes};
  if (mmio.send(ArrayView<const uint32_t>(fetch, 4), &reply) != UcMmioStatus::Ok) [[unlikely]] return UcHwconfigStatus::FetchFailed;
  const ConstByteView written = memory.cpu().first(bytes);
  memory.device_wrote(written);
  // 3. Keep a copy; the GGTT memory goes back when `memory` leaves scope.
  if (!table_.append(written)) [[unlikely]] {
    table_.clear();
    return UcHwconfigStatus::OutOfMemory;
  }
  if (!uc_hwconfig_valid(table_.view())) [[unlikely]] {
    table_.clear();
    return UcHwconfigStatus::Malformed;
  }
  return UcHwconfigStatus::Ok;
}

}  // namespace hardware::intel_uc
