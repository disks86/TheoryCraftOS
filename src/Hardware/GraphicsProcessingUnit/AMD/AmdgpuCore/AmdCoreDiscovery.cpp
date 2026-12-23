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

#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreDiscovery.hpp"

namespace hardware::amd_core {

namespace {

// Little-endian reads at absolute offsets of an untrusted view: false (and *out untouched) when the field is not inside.
class Bytes {
 public:
  explicit Bytes(ConstByteView data) : data_(data) {}
  uint64_t size() const { return data_.size(); }
  bool has(uint64_t offset, uint64_t count) const { return offset <= data_.size() && count <= data_.size() - offset; }
  [[nodiscard]] bool u8(uint64_t offset, uint8_t* out) const { return data_.try_get(offset, out); }
  [[nodiscard]] bool u16(uint64_t offset, uint16_t* out) const {
    uint64_t value;
    if (!le(offset, 2, &value)) [[unlikely]] return false;
    *out = static_cast<uint16_t>(value);
    return true;
  }
  [[nodiscard]] bool u32(uint64_t offset, uint32_t* out) const {
    uint64_t value;
    if (!le(offset, 4, &value)) [[unlikely]] return false;
    *out = static_cast<uint32_t>(value);
    return true;
  }
  [[nodiscard]] bool u64(uint64_t offset, uint64_t* out) const { return le(offset, 8, out); }
  [[nodiscard]] bool view(uint64_t offset, uint64_t count, ConstByteView* out) const { return data_.try_subview(offset, count, out); }

 private:
  [[nodiscard]] bool le(uint64_t offset, uint32_t count, uint64_t* out) const {
    ConstByteView part;
    if (!data_.try_subview(offset, count, &part)) [[unlikely]] return false;
    uint64_t value = 0;
    for (uint32_t i = 0; i < count; ++i) value |= uint64_t{part[i]} << (8 * i);
    *out = value;
    return true;
  }
  ConstByteView data_;
};

struct TableInfo {
  uint16_t offset = 0, checksum = 0, size = 0;
};

// The byte sum of `size` bytes at `offset` against `expected`.
DiscoveryError check_sum(const Bytes& bytes, uint64_t offset, uint64_t size, uint16_t expected) {
  ConstByteView part;
  if (!bytes.view(offset, size, &part)) [[unlikely]] return DiscoveryError::kTruncated;
  if (discovery_checksum(part) != expected) [[unlikely]] return DiscoveryError::kBadTableChecksum;
  return DiscoveryError::kNone;
}

// Whether a hardware ID fills some driver slot (an "unknown hw_id" is skipped, 7.2 "Walking it" step 3).
bool known_hw_id(uint16_t hw_id) {
  bool known = false;
  for (const uint16_t id : kIpHardwareId) known |= id != 0 && id == hw_id;
  return known;
}

uint32_t max_u32(uint32_t a, uint32_t b) { return a > b ? a : b; }

// GC table (7.2 "Other tables"). `size` is the table's own size (gpu_info_header.size), already checked to lie inside the binary.
DiscoveryError parse_gc(const Bytes& bytes, uint64_t at, uint32_t size, GcInfo& gc) {
  uint16_t major = 0, minor = 0;
  if (!bytes.u16(at + 4, &major) || !bytes.u16(at + 6, &minor)) [[unlikely]] return DiscoveryError::kTruncated;
  // Structure size of each known version (AmdgpuCore.IpBlocks.md): the table must hold at least the fields read.
  uint32_t need = 0;
  // A version the document does not describe leaves the GC information absent (the caller falls back to its per-chip defaults) rather
  // than refusing the whole binary.
  constexpr uint32_t kV1Sizes[] = {88, 100, 132, 164, 164, 184};
  if (major == 1 && minor < sizeof(kV1Sizes) / sizeof(kV1Sizes[0])) {
    need = kV1Sizes[minor];
  } else if (major == 2 && minor <= 1) {
    need = minor == 0 ? 80 : 108;
  } else [[unlikely]] {
    return DiscoveryError::kNone;
  }
  if (size < need) [[unlikely]] return DiscoveryError::kBadLayout;
  auto field = [&](uint32_t offset) {
    uint32_t value = 0;
    (void)bytes.u32(at + offset, &value);   // (inside: size >= need was checked and the table lies inside the binary)
    return value;
  };
  gc.present = true;
  gc.version_major = major;
  gc.version_minor = minor;
  gc.num_se = field(0x0C);
  gc.num_rb_per_se = field(0x18);
  gc.num_gl2c = field(0x1C);
  gc.num_gprs = field(0x20);
  gc.wave_size = field(0x38);
  gc.max_waves_per_simd = field(0x3C);
  gc.max_scratch_slots_per_cu = field(0x40);
  gc.lds_size = field(0x44);
  if (major == 1) {
    gc.num_sa_per_se = field(0x4C);
    const uint32_t wgp0 = field(0x10), wgp1 = field(0x14);
    if (minor <= 3) {
      gc.max_cu_per_sa = 2 * (wgp0 + wgp1);   // a work-group processor holds two CUs
    } else if (minor == 4) {
      const uint32_t sa0 = field(0x84) + field(0x8C) + field(0x94) + field(0x9C);
      const uint32_t sa1 = field(0x88) + field(0x90) + field(0x98) + field(0xA0);
      gc.max_cu_per_sa = 2 * max_u32(sa0, sa1);
    } else {
      gc.max_cu_per_sa = max_u32(wgp0 + wgp1, field(0xA4) + field(0xA8));   // v1.5: no factor 2
    }
  } else {
    gc.max_cu_per_sa = field(0x10);   // gc_num_cu_per_sh
    gc.num_sa_per_se = field(0x14);   // gc_num_sh_per_se
  }
  return DiscoveryError::kNone;
}

DiscoveryError parse_vcn(const Bytes& bytes, uint64_t at, uint32_t size, VcnInfo& vcn) {
  uint16_t major = 0;
  if (!bytes.u16(at + 4, &major)) [[unlikely]] return DiscoveryError::kTruncated;
  if (major != 1 || size < 96) [[unlikely]] return DiscoveryError::kBadLayout;
  uint32_t count = 0;
  if (!bytes.u32(at + 0x0C, &count)) [[unlikely]] return DiscoveryError::kTruncated;
  if (count > 4) [[unlikely]] return DiscoveryError::kBadLayout;
  vcn.present = true;
  vcn.instances = count;
  for (uint32_t i = 0; i < count; ++i) {
    if (!bytes.u32(at + 0x10 + 16 * i, &vcn.instance[i].number) || !bytes.u32(at + 0x14 + 16 * i, &vcn.instance[i].fuse)) [[unlikely]]
      return DiscoveryError::kTruncated;
  }
  return DiscoveryError::kNone;
}

void parse_mall(const Bytes& bytes, const TableInfo& info, MallInfo& mall) {
  uint32_t id = 0;
  uint16_t major = 0;
  uint32_t size = 0;
  if (!bytes.u32(info.offset, &id) || !bytes.u16(info.offset + 4, &major) || !bytes.u32(info.offset + 8, &size)) [[unlikely]] {
    mall.state = OptionalTableState::kTruncated;
    return;
  }
  if (id != kMallInfoTableId) [[unlikely]] {
    mall.state = OptionalTableState::kBadId;
    return;
  }
  if ((major != 1 && major != 2) || size < 48) [[unlikely]] {
    mall.state = OptionalTableState::kBadLayout;
    return;
  }
  if (!bytes.has(info.offset, 48)) [[unlikely]] {
    mall.state = OptionalTableState::kTruncated;
    return;
  }
  mall.version_major = major;
  (void)bytes.u32(info.offset + 0x0C, &mall.size_per_channel_kib);
  if (major == 1) {
    (void)bytes.u32(info.offset + 0x10, &mall.channels_present);
    (void)bytes.u32(info.offset + 0x14, &mall.half_use);
  }
  mall.state = OptionalTableState::kValid;
}

void parse_nps(const Bytes& bytes, const TableInfo& info, NpsInfo& nps) {
  uint32_t id = 0, size = 0;
  if (!bytes.u32(info.offset, &id) || !bytes.u32(info.offset + 8, &size)) [[unlikely]] {
    nps.state = OptionalTableState::kTruncated;
    return;
  }
  if (id != kNpsInfoTableId) [[unlikely]] {
    nps.state = OptionalTableState::kBadId;
    return;
  }
  const DiscoveryError sum = check_sum(bytes, info.offset, size, info.checksum);
  if (sum != DiscoveryError::kNone) [[unlikely]] {
    nps.state = sum == DiscoveryError::kTruncated ? OptionalTableState::kTruncated : OptionalTableState::kBadChecksum;
    return;
  }
  uint32_t count = 0;
  if (size < 212 || !bytes.u32(info.offset + 0x0C, &nps.nps_type) || !bytes.u32(info.offset + 0x10, &count) || count > 12) [[unlikely]] {
    nps.state = OptionalTableState::kBadLayout;
    return;
  }
  nps.count = count;
  for (uint32_t i = 0; i < count; ++i) {
    (void)bytes.u64(info.offset + 0x14 + 16 * i, &nps.range[i].base);
    (void)bytes.u64(info.offset + 0x1C + 16 * i, &nps.range[i].limit);
  }
  nps.state = OptionalTableState::kValid;
}

void parse_reserved(const Bytes& bytes, const TableInfo& info, ReservedMemory& reserved) {
  uint32_t signature = 0, version = 0, size = 0, count = 0;
  if (!bytes.u32(info.offset, &signature) || !bytes.u32(info.offset + 4, &version) || !bytes.u32(info.offset + 8, &size) ||
      !bytes.u32(info.offset + 0x0C, &count)) [[unlikely]] {
    reserved.state = OptionalTableState::kTruncated;
    return;
  }
  if (signature != kMemReservedSignature || version != kMemReservedVersion) [[unlikely]] {
    reserved.state = OptionalTableState::kBadId;
    return;
  }
  if (count > 16) [[unlikely]] {
    reserved.state = OptionalTableState::kBadLayout;
    return;
  }
  if (!bytes.has(info.offset + 0x10, uint64_t{20} * count)) [[unlikely]] {
    reserved.state = OptionalTableState::kTruncated;
    return;
  }
  reserved.count = count;
  for (uint32_t i = 0; i < count; ++i) {
    const uint64_t entry = info.offset + 0x10 + uint64_t{20} * i;
    (void)bytes.u32(entry, &reserved.region[i].id);
    (void)bytes.u64(entry + 4, &reserved.region[i].size);
    (void)bytes.u64(entry + 12, &reserved.region[i].start);
  }
  reserved.state = OptionalTableState::kValid;
}

DiscoveryError walk_ip_table(const Bytes& bytes, uint64_t at, DiscoveryTable& out) {
  uint16_t version = 0, dies = 0;
  uint8_t flags = 0;
  if (!bytes.u16(at + 4, &version) || !bytes.u16(at + 0x0C, &dies) || !bytes.u8(at + 0x4E, &flags)) [[unlikely]]
    return DiscoveryError::kTruncated;
  if (dies > 16) [[unlikely]] return DiscoveryError::kBadLayout;
  out.ip_header_version = version;
  out.base_addr_64 = version >= 4 && (flags & 1) != 0;
  out.dies = dies;
  const uint32_t base_bytes = out.base_addr_64 ? 8 : 4;
  for (uint32_t d = 0; d < dies; ++d) {
    uint16_t die_offset = 0, die_id = 0, ips = 0;
    if (!bytes.u16(at + 0x0E + 4 * d + 2, &die_offset)) [[unlikely]] return DiscoveryError::kTruncated;
    if (!bytes.u16(die_offset, &die_id) || !bytes.u16(uint64_t{die_offset} + 2, &ips)) [[unlikely]] return DiscoveryError::kTruncated;
    uint64_t entry = uint64_t{die_offset} + 4;
    for (uint32_t i = 0; i < ips; ++i) {
      uint16_t hw_id = 0;
      uint8_t instance = 0, count = 0, major = 0, minor = 0, revision = 0, last = 0;
      if (!bytes.u16(entry, &hw_id) || !bytes.u8(entry + 2, &instance) || !bytes.u8(entry + 3, &count) || !bytes.u8(entry + 4, &major) ||
          !bytes.u8(entry + 5, &minor) || !bytes.u8(entry + 6, &revision) || !bytes.u8(entry + 7, &last)) [[unlikely]]
        return DiscoveryError::kTruncated;
      const uint64_t size = 8 + uint64_t{base_bytes} * count;
      if (!bytes.has(entry, size)) [[unlikely]] return DiscoveryError::kTruncated;
      const bool keep = instance < kMaxInstances && known_hw_id(hw_id) && out.entry_count < kMaxDiscoveryEntries;
      if (!keep) {   // (an ordinary outcome: IPs the driver has no slot for)
        ++out.skipped_entries;
        entry += size;
        continue;
      }
      IpEntry& e = out.entries[out.entry_count++];
      e.hw_id = hw_id;
      e.die = static_cast<uint8_t>(die_id);
      e.instance = instance;
      e.version.major = major;
      e.version.minor = minor;
      e.version.revision = revision;
      if (hw_id == hwid::kUvd) {   // VCN: bits 7:6 capabilities, 5:0 revision
        e.vcn = static_cast<VcnCapability>(revision >> 6);
        e.version.revision = revision & 0x3F;
      }
      if (version >= 3) {
        e.version.subrevision = last & 0xF;
        e.version.variant = last >> 4;
      } else {
        e.harvest = last & 0xF;
      }
      e.bases_listed = count;
      e.base_count = count < kMaxSegments ? count : static_cast<uint8_t>(kMaxSegments);
      for (uint32_t b = 0; b < e.base_count; ++b) {
        if (out.base_addr_64) {
          uint64_t base = 0;
          (void)bytes.u64(entry + 8 + 8 * b, &base);
          e.base[b] = static_cast<uint32_t>(base) & 0x3FFFFFFFu;   // only bits 29:0 of the low word are the dword base
        } else {
          (void)bytes.u32(entry + 8 + 4 * b, &e.base[b]);
        }
      }
      entry += size;
    }
  }
  return DiscoveryError::kNone;
}

void reset(DiscoveryTable& out) {
  out.valid = false;
  out.version_major = out.version_minor = out.binary_size = out.ip_header_version = 0;
  out.base_addr_64 = false;
  out.dies = 0;
  out.entry_count = out.skipped_entries = 0;
  for (IpEntry& e : out.entries) e = IpEntry{};
  out.harvest_count = 0;
  for (auto& h : out.harvest_list) h = DiscoveryTable::HarvestEntry{};
  out.harvest_table_present = false;
  out.gc = GcInfo{};
  out.vcn = VcnInfo{};
  out.mall = MallInfo{};
  out.nps = NpsInfo{};
  out.reserved = ReservedMemory{};
}

DiscoveryError fail(DiscoveryTable& out, DiscoveryError error) {
  reset(out);
  return error;
}

}  // namespace

const char* discovery_error_name(DiscoveryError error) {
  switch (error) {
    case DiscoveryError::kNone: return "valid";
    case DiscoveryError::kTruncated: return "truncated";
    case DiscoveryError::kBadSignature: return "bad binary signature";
    case DiscoveryError::kBadChecksum: return "bad binary checksum";
    case DiscoveryError::kBadTableSignature: return "bad table signature";
    case DiscoveryError::kBadTableChecksum: return "bad table checksum";
    case DiscoveryError::kBadLayout: return "bad layout";
    case DiscoveryError::kNoIpTable: return "no IP discovery table";
  }
  return "unknown";
}

uint16_t discovery_checksum(ConstByteView bytes) {
  uint32_t sum = 0;
  for (const uint8_t b : bytes) sum += b;
  return static_cast<uint16_t>(sum);
}

DiscoveryError parse_discovery(ConstByteView binary, DiscoveryTable& out) {
  reset(out);
  Bytes bytes(binary);
  uint32_t signature = 0;
  uint16_t major = 0, minor = 0, checksum = 0, size = 0;
  if (!bytes.u32(0, &signature) || !bytes.u16(4, &major) || !bytes.u16(6, &minor) || !bytes.u16(8, &checksum) || !bytes.u16(10, &size))
      [[unlikely]]
    return fail(out, DiscoveryError::kTruncated);
  if (signature != kDiscoveryBinarySignature) [[unlikely]] return fail(out, DiscoveryError::kBadSignature);
  if (size < 12) [[unlikely]] return fail(out, DiscoveryError::kBadLayout);
  ConstByteView summed;
  if (!bytes.view(10, uint64_t{size} - 10, &summed)) [[unlikely]] return fail(out, DiscoveryError::kTruncated);
  if (discovery_checksum(summed) != checksum) [[unlikely]] return fail(out, DiscoveryError::kBadChecksum);
  bytes = Bytes(binary.first(size));   // nothing past binary_size belongs to the binary
  out.version_major = major;
  out.version_minor = minor;
  out.binary_size = size;
  // The table list: 7 fixed entries at 0x0C (version 1), or num_tables entries at 0x10 (version 2).
  uint32_t tables = kDiscoveryTableCount;
  uint64_t list = 0x0C;
  if (major == 2) {
    uint16_t count = 0;
    if (!bytes.u16(0x0C, &count)) [[unlikely]] return fail(out, DiscoveryError::kTruncated);
    tables = count;
    list = 0x10;
  }
  TableInfo info[kDiscoveryTableCount];
  for (uint32_t t = 0; t < tables && t < kDiscoveryTableCount; ++t) {
    if (!bytes.u16(list + 8 * t, &info[t].offset) || !bytes.u16(list + 8 * t + 2, &info[t].checksum) ||
        !bytes.u16(list + 8 * t + 4, &info[t].size)) [[unlikely]]
      return fail(out, DiscoveryError::kTruncated);
  }

  // Step 3: the four tables that are always checked.
  const TableInfo& ip = info[0];
  if (ip.offset == 0) [[unlikely]] return fail(out, DiscoveryError::kNoIpTable);
  {
    uint32_t sig = 0;
    uint16_t table_size = 0;
    if (!bytes.u32(ip.offset, &sig) || !bytes.u16(uint64_t{ip.offset} + 6, &table_size)) [[unlikely]]
      return fail(out, DiscoveryError::kTruncated);
    if (sig != kDiscoveryTableSignature) [[unlikely]] return fail(out, DiscoveryError::kBadTableSignature);
    if (table_size == 0) [[unlikely]] return fail(out, DiscoveryError::kNoIpTable);
    const DiscoveryError e = check_sum(bytes, ip.offset, table_size, ip.checksum);
    if (e != DiscoveryError::kNone) [[unlikely]] return fail(out, e);
  }
  uint32_t gc_size = 0, vcn_size = 0;
  if (info[1].offset != 0) {
    uint32_t id = 0;
    if (!bytes.u32(info[1].offset, &id) || !bytes.u32(uint64_t{info[1].offset} + 8, &gc_size)) [[unlikely]]
      return fail(out, DiscoveryError::kTruncated);
    if (gc_size != 0) {
      if (id != kGcTableId) [[unlikely]] return fail(out, DiscoveryError::kBadTableSignature);
      const DiscoveryError e = check_sum(bytes, info[1].offset, gc_size, info[1].checksum);
      if (e != DiscoveryError::kNone) [[unlikely]] return fail(out, e);
    }
  }
  if (info[2].offset != 0) {
    uint32_t sig = 0;
    if (!bytes.u32(info[2].offset, &sig)) [[unlikely]] return fail(out, DiscoveryError::kTruncated);
    if (sig != kHarvestTableSignature) [[unlikely]] return fail(out, DiscoveryError::kBadTableSignature);
    const DiscoveryError e = check_sum(bytes, info[2].offset, kHarvestTableBytes, info[2].checksum);
    if (e != DiscoveryError::kNone) [[unlikely]] return fail(out, e);
  }
  if (info[3].offset != 0) {
    uint32_t id = 0;
    if (!bytes.u32(info[3].offset, &id) || !bytes.u32(uint64_t{info[3].offset} + 8, &vcn_size)) [[unlikely]]
      return fail(out, DiscoveryError::kTruncated);
    if (vcn_size != 0) {
      if (id != kVcnInfoTableId) [[unlikely]] return fail(out, DiscoveryError::kBadTableSignature);
      const DiscoveryError e = check_sum(bytes, info[3].offset, vcn_size, info[3].checksum);
      if (e != DiscoveryError::kNone) [[unlikely]] return fail(out, e);
    }
  }

  // The walk.
  DiscoveryError e = walk_ip_table(bytes, ip.offset, out);
  if (e != DiscoveryError::kNone) [[unlikely]] return fail(out, e);
  if (info[1].offset != 0 && gc_size != 0) {
    e = parse_gc(bytes, info[1].offset, gc_size, out.gc);
    if (e != DiscoveryError::kNone) [[unlikely]] return fail(out, e);
  }
  if (info[2].offset != 0) {
    out.harvest_table_present = true;
    for (uint32_t i = 0; i < 32; ++i) {
      uint16_t hw_id = 0;
      uint8_t instance = 0;
      (void)bytes.u16(uint64_t{info[2].offset} + 8 + 4 * i, &hw_id);   // (the 136 bytes were checked by the sum)
      (void)bytes.u8(uint64_t{info[2].offset} + 10 + 4 * i, &instance);
      if (hw_id == 0) break;
      out.harvest_list[out.harvest_count].hw_id = hw_id;
      out.harvest_list[out.harvest_count].instance = instance;
      ++out.harvest_count;
    }
  }
  if (info[3].offset != 0 && vcn_size != 0) {
    e = parse_vcn(bytes, info[3].offset, vcn_size, out.vcn);
    if (e != DiscoveryError::kNone) [[unlikely]] return fail(out, e);
  }
  if (tables > 4 && info[4].offset != 0) parse_mall(bytes, info[4], out.mall);
  if (tables > 5 && info[5].offset != 0) parse_nps(bytes, info[5], out.nps);
  if (tables > 6 && info[6].offset != 0) parse_reserved(bytes, info[6], out.reserved);
  out.valid = true;
  return DiscoveryError::kNone;
}

const IpEntry* DiscoveryTable::find(uint16_t hw_id, uint8_t instance) const {
  for (uint32_t i = 0; i < entry_count; ++i)
    if (entries[i].hw_id == hw_id && entries[i].instance == instance) return &entries[i];
  return nullptr;
}

const IpEntry* DiscoveryTable::find(Ip ip, uint8_t instance) const {
  const uint32_t slot = static_cast<uint32_t>(ip);
  if (slot >= kIpCount) [[unlikely]] return nullptr;
  // A fixed table marks its entries with the slot; a discovery table only has hardware IDs.
  for (uint32_t i = 0; i < entry_count; ++i) {
    const IpEntry& e = entries[i];
    if (e.instance != instance) continue;
    if (e.fixed_slot != 0 ? e.fixed_slot == slot + 1 : e.hw_id == kIpHardwareId[slot]) return &e;
  }
  return nullptr;
}

uint32_t DiscoveryTable::instance_count(uint16_t hw_id) const {
  uint32_t count = 0;
  for (uint32_t i = 0; i < entry_count; ++i) count += entries[i].hw_id == hw_id;
  return count;
}

HarvestState discovery_harvest(const DiscoveryTable& table, const PciIdentity& identity) {
  HarvestState state;
  auto mark = [&](uint16_t hw_id, uint8_t instance) {
    if (instance >= kMaxInstances) return;
    const uint16_t bit = static_cast<uint16_t>(1u << instance);
    switch (hw_id) {
      case hwid::kUvd: state.vcn |= bit; break;
      case hwid::kDmu: state.dmu |= bit; break;
      case hwid::kUmc: state.umc |= bit; break;
      case hwid::kGc: state.gc |= bit; break;
      case hwid::kSdma0: state.sdma0 |= bit; break;
      case hwid::kMmhub: state.mmhub |= bit; break;
      case hwid::kLsdma: state.lsdma |= bit; break;
      case hwid::kIsp: state.isp |= bit; break;
      default: break;   // not a recognised harvest ID
    }
  };
  const IpEntry* gc = table.find(hwid::kGc, 0);
  const bool old_gc = gc && gc->version.base() < ip_version(10, 2, 0) && table.ip_header_version <= 2;
  if (old_gc) {
    // The per-entry nibble is honoured only on these device/revision pairs.
    const bool honoured = (identity.device == 0x731E && (identity.revision == 0xC6 || identity.revision == 0xC7)) ||
                          (identity.device == 0x7340 && identity.revision == 0xC9) || (identity.device == 0x7360 && identity.revision == 0xC7);
    if (honoured)
      for (uint32_t i = 0; i < table.entry_count; ++i)
        if (table.entries[i].harvest == 1) mark(table.entries[i].hw_id, table.entries[i].instance);
  } else {
    for (uint32_t i = 0; i < table.harvest_count; ++i) mark(table.harvest_list[i].hw_id, table.harvest_list[i].instance);
  }
  // Quirk: VCN 3.0.1 with a second instance on GC 10.3.2, PCI revision C1, C2, C3, C5, C7, CF or DF: the second instance is harvested.
  const IpEntry* vcn1 = table.find(hwid::kUvd, 1);
  if (vcn1 && vcn1->version.base() == ip_version(3, 0, 1) && gc && gc->version.base() == ip_version(10, 3, 2)) {
    const uint8_t r = identity.revision;
    if (r == 0xC1 || r == 0xC2 || r == 0xC3 || r == 0xC5 || r == 0xC7 || r == 0xCF || r == 0xDF) state.vcn |= 1u << 1;
  }
  uint16_t present = 0;
  for (uint32_t i = 0; i < table.entry_count; ++i)
    if (table.entries[i].hw_id == hwid::kUvd && table.entries[i].instance < kMaxInstances) present |= static_cast<uint16_t>(1u << table.entries[i].instance);
  state.vcn_jpeg_disabled = present != 0 && (present & ~state.vcn) == 0;
  return state;
}

const FixedChip* fixed_chip_for(Chip chip, const PciIdentity& identity) {
  FixedLayout layout;
  switch (chip) {
    case Chip::kVega10: layout = FixedLayout::kVega10; break;
    case Chip::kVega12: layout = FixedLayout::kVega12; break;
    case Chip::kRaven: layout = raven_is_raven2(identity) ? FixedLayout::kRaven2 : FixedLayout::kRaven; break;
    case Chip::kVega20: layout = FixedLayout::kVega20; break;
    case Chip::kArcturus: layout = FixedLayout::kArcturus; break;
    case Chip::kAldebaran: layout = FixedLayout::kAldebaran; break;
    case Chip::kCyanSkillfish:
      if (cyan_skillfish_is_v2(identity)) return nullptr;
      layout = FixedLayout::kCyanSkillfish;
      break;
    default: return nullptr;
  }
  for (const FixedChip& c : kFixedChips)
    if (c.layout == layout) return &c;
  return nullptr;
}

void fill_fixed_table(const FixedChip& chip, DiscoveryTable& out) {
  reset(out);
  // One entry per (slot, instance) named by either list, marked with its slot so that find(Ip) tells apart slots that share a hardware ID
  // (UVD and VCN, NBIO and NBIF) or have none (RSMU, SDMA4 to SDMA7).
  auto entry_for = [&](Ip ip, uint8_t instance) -> IpEntry* {
    const uint8_t mark = static_cast<uint8_t>(static_cast<uint32_t>(ip) + 1);
    for (uint32_t i = 0; i < out.entry_count; ++i)
      if (out.entries[i].fixed_slot == mark && out.entries[i].instance == instance) return &out.entries[i];
    if (out.entry_count >= kMaxDiscoveryEntries) [[unlikely]] return nullptr;
    IpEntry& e = out.entries[out.entry_count++];
    e.hw_id = 0;
    e.fixed_slot = mark;
    e.instance = instance;
    return &e;
  };
  for (uint32_t i = 0; i < chip.version_count; ++i) {
    const FixedIpVersion& v = chip.versions[i];
    if (IpEntry* e = entry_for(v.ip, v.instance)) {
      e->version.major = v.major;
      e->version.minor = v.minor;
      e->version.revision = v.revision;
    }
  }
  for (uint32_t i = 0; i < chip.base_count; ++i) {
    const FixedBase& b = chip.bases[i];
    if (IpEntry* e = entry_for(b.ip, b.instance)) {
      e->bases_listed = b.count;
      e->base_count = b.count < kMaxSegments ? b.count : static_cast<uint8_t>(kMaxSegments);
      for (uint32_t s = 0; s < e->base_count; ++s) e->base[s] = b.bases[s];
    }
  }
  out.dies = 1;
  out.valid = true;
}

const char* discovery_override_file(Chip chip, const PciIdentity& identity) {
  switch (chip) {
    case Chip::kVega10: return "amdgpu/vega10_ip_discovery.bin";
    case Chip::kVega12: return "amdgpu/vega12_ip_discovery.bin";
    case Chip::kRaven:
      if (raven_is_raven2(identity)) return "amdgpu/raven2_ip_discovery.bin";
      if (raven_is_picasso(identity)) return "amdgpu/picasso_ip_discovery.bin";
      return "amdgpu/raven_ip_discovery.bin";
    case Chip::kVega20: return "amdgpu/vega20_ip_discovery.bin";
    case Chip::kArcturus: return "amdgpu/arcturus_ip_discovery.bin";
    case Chip::kAldebaran: return "amdgpu/aldebaran_ip_discovery.bin";
    default: return nullptr;
  }
}

bool soc15_register_address(const DiscoveryTable& table, Ip ip, uint8_t instance, uint8_t segment, uint32_t offset, uint64_t* byte_address) {
  const IpEntry* e = table.find(ip, instance);
  if (!e || segment >= e->base_count) [[unlikely]] return false;
  *byte_address = 4 * (uint64_t{e->base[segment]} + offset);
  return true;
}

}  // namespace hardware::amd_core
