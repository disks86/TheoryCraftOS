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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellFaultBuffer.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellRegisters.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::nv_maxwell {
namespace {

constexpr const char* kTypeNames[16] = {
    "PDE", "PDE_SIZE", "PTE", "VA_LIMIT_VIOLATION", "UNBOUND_INST_BLOCK", "PRIV_VIOLATION", "RO_VIOLATION", nullptr,
    "PITCH_MASK_VIOLATION", "WORK_CREATION", "UNSUPPORTED_APERTURE", "COMPRESSION_FAILURE", "UNSUPPORTED_KIND", "REGION_VIOLATION",
    "POISONED", "ATOMIC_VIOLATION",
};
constexpr const char* kAccessNames[4] = {"READ", "WRITE", "ATOMIC", "PREFETCH"};
constexpr const char* kHubClients[32] = {
    "VIP", "CE0", "CE1", "DNISO", "FE", "FECS", "HOST", "HOST_CPU", "HOST_CPU_NB", "ISO", "MMU", "MSPDEC", "MSPPP", "MSVLD", "NISO", "P2P",
    "PD", "PERF", "PMU", "RASTERTWOD", "SCC", "SCC_NB", "SEC", "SSYNC", "GR_CE", "CE2", "XV", "MMU_NB", "MSENC", "DFALCON", "SKED", "AFALCON",
};
constexpr const char* kGpcClients[37] = {
    "L1_0", "T1_0", "PE_0", "L1_1", "T1_1", "PE_1", "L1_2", "T1_2", "PE_2", "L1_3", "T1_3", "PE_3", "RAST", "GCC", "GPCCS", "PROP_0",
    "PROP_1", "PROP_2", "PROP_3", "L1_4", "T1_4", "PE_4", "L1_5", "T1_5", "PE_5", "L1_6", "T1_6", "PE_6", "L1_7", "T1_7", "PE_7", "GPM",
    "LTP_UTLB_0", "LTP_UTLB_1", "LTP_UTLB_2", "LTP_UTLB_3", "GPC_RGG_UTLB",
};

template <uint32_t N>
const char* name_of(const char* const (&table)[N], uint32_t index) {
  return index < N ? table[index] : nullptr;
}

constexpr uint32_t bits(uint32_t value, uint32_t shift, uint32_t width) { return (value >> shift) & ((1u << width) - 1); }

// The dword 7 store that clears the valid bit of a consumed entry (5.7: software clears it).
void clear_valid(ByteView entry) {
  const ByteView word = entry.subview(28, 4);
  ByteReader reader(ConstByteView(word.data(), word.size()));
  const uint32_t info = reader.le32();
  if (!reader.ok()) [[unlikely]] return;
  ByteWriter writer(word);
  writer.le32(info & ~kFaultEntryValid);
}

}  // namespace

const char* nvmaxwell_fault_type_name(uint32_t type) { return name_of(kTypeNames, type); }
const char* nvmaxwell_fault_access_name(uint32_t access) { return name_of(kAccessNames, access); }
const char* nvmaxwell_hub_client_name(uint32_t client) { return name_of(kHubClients, client); }
const char* nvmaxwell_gpc_client_name(uint32_t client) { return name_of(kGpcClients, client); }

NvMaxwellStatus nvmaxwell_decode_fault_entry(ConstByteView entry, NvMaxwellReplayableFault* out) {
  if (!out || entry.size() < kFaultEntryBytes) [[unlikely]] return NvMaxwellStatus::BadArgument;
  ByteReader reader(entry.first(kFaultEntryBytes));
  uint32_t w[8];
  for (uint32_t& word : w) word = reader.le32();
  if (!reader.ok()) [[unlikely]] return NvMaxwellStatus::BadArgument;
  NvMaxwellReplayableFault f;
  f.instance_aperture = static_cast<uint8_t>(bits(w[0], 8, 2));
  f.instance = (uint64_t{w[1]} << 32) | (w[0] & 0xfffff000u);
  f.address = (uint64_t{w[3]} << 32) | w[2];
  f.timestamp = (uint64_t{w[5]} << 32) | w[4];
  f.type = static_cast<uint8_t>(bits(w[7], 0, 5));
  f.client = static_cast<uint8_t>(bits(w[7], 8, 7));
  f.access = static_cast<uint8_t>(bits(w[7], 16, 3));
  f.hub = bits(w[7], 20, 1) != 0;
  f.gpc = static_cast<uint8_t>(bits(w[7], 24, 5));
  f.valid = (w[7] & kFaultEntryValid) != 0;
  *out = f;
  return NvMaxwellStatus::Ok;
}

NvMaxwellStatus nvmaxwell_fault_buffer_size(const NvMaxwellChip& chip, driver::IRegisterSpace& bar0, uint32_t* entries, uint64_t* bytes) {
  if (!entries || !bytes) [[unlikely]] return NvMaxwellStatus::BadArgument;
  if (chip.fault_buffer == NvMaxwellFaultBuffer::None) [[unlikely]] return NvMaxwellStatus::Unsupported;
  const uint32_t count = bar0.read32(kFaultBufferEntries);
  const NvMaxwellStatus read = nvmaxwell_check_read(count);
  if (read != NvMaxwellStatus::Ok) [[unlikely]] return read;
  if (count == 0 || count > kFaultBufferMaxEntries) [[unlikely]] return NvMaxwellStatus::BadArgument;
  *entries = count;
  *bytes = (uint64_t{count} * kFaultEntryBytes + 0xfff) & ~uint64_t{0xfff};
  return NvMaxwellStatus::Ok;
}

NvMaxwellStatus NvMaxwellReplayableFaultBuffer::enable(const NvMaxwellChip& chip, driver::IRegisterSpace& bar0, NvMaxwellInterrupts& interrupts,
                                             ByteView memory, uint64_t address, uint32_t entries) {
  if (chip.fault_buffer == NvMaxwellFaultBuffer::None) [[unlikely]] return NvMaxwellStatus::Unsupported;
  if ((address & 0xfff) != 0 || entries == 0 || entries > kFaultBufferMaxEntries) [[unlikely]] return NvMaxwellStatus::BadArgument;
  if (memory.size() < uint64_t{entries} * kFaultEntryBytes) [[unlikely]] return NvMaxwellStatus::BadArgument;
  const uint32_t put = bar0.read32(kFaultBufferPut);
  const NvMaxwellStatus read = nvmaxwell_check_read(put);
  if (read != NvMaxwellStatus::Ok) [[unlikely]] return read;
  memory_ = memory;
  entries_ = entries;
  // Start consuming where the hardware will write next; an index past the buffer starts at 0.
  bar0.write32(kFaultBufferGet, put < entries ? put : 0);
  bar0.write32(kFaultBufferHi, static_cast<uint32_t>(address >> 32));
  bar0.write32(kFaultBufferLo, (static_cast<uint32_t>(address) & 0xfffff000u) | kFaultBufferEnable);
  enabled_ = true;
  interrupts.allow(0, reg::kIntrReplayableFault);
  return NvMaxwellStatus::Ok;
}

NvMaxwellStatus NvMaxwellReplayableFaultBuffer::disable(driver::IRegisterSpace& bar0, NvMaxwellInterrupts& interrupts) {
  if (!enabled_) [[unlikely]] return NvMaxwellStatus::BadArgument;
  interrupts.block(0, reg::kIntrReplayableFault);
  const uint32_t lo = bar0.read32(kFaultBufferLo);
  const NvMaxwellStatus read = nvmaxwell_check_read(lo);
  // A failed read leaves the buffer enabled in hardware: the object keeps saying so (its interrupt stays blocked), so that a later disable
  // (after a privring recovery) can still clear the bit.
  if (read != NvMaxwellStatus::Ok) [[unlikely]] return read;
  bar0.write32(kFaultBufferLo, lo & ~kFaultBufferEnable);
  enabled_ = false;
  return NvMaxwellStatus::Ok;
}

NvMaxwellStatus NvMaxwellReplayableFaultBuffer::process(driver::IRegisterSpace& bar0, INvMaxwellFaultSink& sink, NvMaxwellFaultBufferReport* report) {
  if (!report || !enabled_) [[unlikely]] return NvMaxwellStatus::BadArgument;
  *report = NvMaxwellFaultBufferReport{};
  const uint32_t get_value = bar0.read32(kFaultBufferGet);
  const uint32_t put = bar0.read32(kFaultBufferPut);
  NvMaxwellStatus read = nvmaxwell_check_read(get_value);
  if (read == NvMaxwellStatus::Ok) read = nvmaxwell_check_read(put);
  if (read != NvMaxwellStatus::Ok) [[unlikely]] return read;
  if (put >= entries_) [[unlikely]] {
    report->bad_put = true;
    return NvMaxwellStatus::Ok;
  }
  uint32_t get = get_value;
  if (get >= entries_) [[unlikely]] {
    report->bad_get = true;
    bar0.write32(kFaultBufferGet, put);
    return NvMaxwellStatus::Ok;
  }
  const uint32_t start = get;
  while (get != put) {
    const ByteView slot = memory_.subview(uint64_t{get} * kFaultEntryBytes, kFaultEntryBytes);
    NvMaxwellReplayableFault fault;
    if (nvmaxwell_decode_fault_entry(ConstByteView(slot.data(), slot.size()), &fault) != NvMaxwellStatus::Ok) [[unlikely]] break;
    if (!fault.valid) {
      report->waiting = true;   // PUT has moved past an entry the hardware has not finished writing: take it next time
      break;
    }
    sink.fault(fault);
    clear_valid(slot);
    ++report->processed;
    get = get + 1 == entries_ ? 0 : get + 1;
  }
  if (get != start) bar0.write32(kFaultBufferGet, get);
  return NvMaxwellStatus::Ok;
}

}  // namespace hardware::nv_maxwell
