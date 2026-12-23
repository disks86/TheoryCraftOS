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

#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwRuntimeDb.hpp"

#include "Utility/ByteStream.hpp"

namespace hardware::amd_fw {

const char* runtime_db_error_name(RuntimeDbError error) {
  switch (error) {
    case RuntimeDbError::None: return "none";
    case RuntimeDbError::NoDatabase: return "no database";
    case RuntimeDbError::BadVersion: return "bad version";
    case RuntimeDbError::BadCount: return "bad entry count";
    case RuntimeDbError::Truncated: return "truncated";
    case RuntimeDbError::NotFound: return "not found";
    case RuntimeDbError::EntryTooSmall: return "entry too small";
    case RuntimeDbError::BadOffset: return "bad offset";
  }
  return "?";
}

bool runtime_db_location(IpVersion mp0, bool apu, uint64_t vram_bytes, uint64_t discovery_offset, uint64_t* offset) {
  if (apu || mp0.is(13, 0, 6) || mp0.is(13, 0, 12) || mp0.is(13, 0, 14) || mp0.is(13, 0, 15)) return false;
  uint64_t at = 0;
  if (mp0.is(15, 0, 3)) {
    if (__builtin_add_overflow(discovery_offset, kRuntimeDbFromDiscovery, &at)) [[unlikely]] return false;
  } else {
    if (vram_bytes < kRuntimeDbFromTop) [[unlikely]] return false;
    at = vram_bytes - kRuntimeDbFromTop;
  }
  if (at > vram_bytes || vram_bytes - at < kRuntimeDbBytes) [[unlikely]] return false;
  *offset = at;
  return true;
}

RuntimeDbError parse_runtime_db(ConstByteView db, RuntimeDb* out) {
  ByteReader in(db);
  const uint16_t cookie = in.le16();
  const uint16_t version = in.le16();
  if (!in.ok() || cookie != kRuntimeDbCookie) return RuntimeDbError::NoDatabase;   // no database is a normal outcome
  if (version != kRuntimeDbVersion) [[unlikely]] return RuntimeDbError::BadVersion;
  const uint16_t count = in.le16();
  if (!in.ok()) [[unlikely]] return RuntimeDbError::Truncated;
  if (count >= kRuntimeDbMaxEntries) [[unlikely]] return RuntimeDbError::BadCount;
  if (!in.seek(kRuntimeDbEntriesOffset)) [[unlikely]] return RuntimeDbError::Truncated;
  RuntimeDb parsed;
  parsed.bytes = db;
  parsed.entry_count = count;
  for (uint32_t i = 0; i < count; ++i) {
    RuntimeDbEntry& e = parsed.entries[i];
    e.type = in.le32();
    e.offset = in.le16();
    e.size = in.le16();
  }
  if (!in.ok()) [[unlikely]] return RuntimeDbError::Truncated;
  *out = parsed;
  return RuntimeDbError::None;
}

RuntimeDbError runtime_db_entry(const RuntimeDb& db, PspRuntimeEntry type, uint16_t minimum, ConstByteView* body) {
  const uint32_t count = db.entry_count < kRuntimeDbMaxEntries ? db.entry_count : kRuntimeDbMaxEntries;
  for (uint32_t i = 0; i < count; ++i) {
    const RuntimeDbEntry& e = db.entries[i];
    if (e.type != static_cast<uint32_t>(type)) continue;
    if (e.size < minimum) [[unlikely]] return RuntimeDbError::EntryTooSmall;
    ConstByteView view;
    if (!db.bytes.try_subview(e.offset, minimum, &view)) [[unlikely]] return RuntimeDbError::BadOffset;
    *body = view;
    return RuntimeDbError::None;
  }
  return RuntimeDbError::NotFound;
}

RuntimeDbError runtime_db_boot_config(const RuntimeDb& db, uint32_t* bitmask) {
  ConstByteView body;
  const RuntimeDbError e = runtime_db_entry(db, PspRuntimeEntry::BootConfig, kBootCfgEntryBytes, &body);
  if (e != RuntimeDbError::None) return e;
  ByteReader in(body);
  *bitmask = in.le32();
  return RuntimeDbError::None;
}

RuntimeDbError runtime_db_scpm(const RuntimeDb& db, uint32_t* status) {
  ConstByteView body;
  const RuntimeDbError e = runtime_db_entry(db, PspRuntimeEntry::PptableErrStatus, kScpmEntryBytes, &body);
  if (e != RuntimeDbError::None) return e;
  ByteReader in(body);
  *status = in.le32();
  return RuntimeDbError::None;
}

RuntimeDbDecision runtime_db_decide(ConstByteView bytes) {
  RuntimeDbDecision d;
  RuntimeDb db;
  if (bytes.empty() || parse_runtime_db(bytes, &db) != RuntimeDbError::None) {
    d.memory_training = true;   // no (valid) database: train
    return d;
  }
  uint32_t scpm = 0;
  if (runtime_db_scpm(db, &scpm) == RuntimeDbError::None && scpm != static_cast<uint32_t>(ScpmStatus::Disabled)) {
    d.scpm_enabled = true;
    d.scpm_status = scpm;
  }
  uint32_t config = 0;
  if (runtime_db_boot_config(db, &config) == RuntimeDbError::None) {
    d.boot_config_valid = true;
    d.boot_config = config;
    d.memory_training = (config & kBootCfgTwoStageDramTraining) != 0;
  } else {
    d.memory_training = true;
  }
  return d;
}

}  // namespace hardware::amd_fw
