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

#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcDump.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcRegisters.hpp"

namespace hardware::viv_gc {

namespace {

// Section 15: the register dump list, in the document's order.
constexpr uint32_t kDumpList[] = {
    reg::kHiAxiStatus,           reg::kHiClockControl,       reg::kHiIdleState,          reg::kHiAxiConfig,         reg::kHiIntrEnbl,
    reg::kHiChipIdentity,        reg::kHiChipFeature,        reg::kHiChipModel,          reg::kHiChipRev,           reg::kHiChipDate,
    reg::kHiChipTime,            reg::kHiChipMinorFeature0,  reg::kHiCacheControl,       reg::kHiAxiControl,        reg::kPmPowerControls,
    reg::kPmModuleControls,      reg::kPmModuleStatus,       reg::kPmPulseEater,         reg::kMcMmuFePageTable,    reg::kMcMmuTxPageTable,
    reg::kMcMmuPePageTable,      reg::kMcMmuPezPageTable,    reg::kMcMmuRaPageTable,     reg::kMcDebugMemory,       reg::kMcMemoryBaseAddrRa,
    reg::kMcMemoryBaseAddrFe,    reg::kMcMemoryBaseAddrTx,   reg::kMcMemoryBaseAddrPez,  reg::kMcMemoryBaseAddrPe,  reg::kMcMemoryTimingControl,
    reg::kMcBusConfig,           reg::kFeDmaStatus,          reg::kFeDmaDebugState,      reg::kFeDmaAddress,        reg::kFeDmaLow,
    reg::kFeDmaHigh,             reg::kFeAutoFlush,
};
static_assert(sizeof(kDumpList) / sizeof(kDumpList[0]) == kDumpRegisterCount, "the list of section 15");
constexpr bool is_pm(uint32_t offset) { return offset >= reg::kPmPowerControls && offset <= reg::kPmPulseEater; }
constexpr bool is_fe_status(uint32_t offset) { return offset >= reg::kFeDmaStatus && offset <= reg::kFeAutoFlush; }

void put32(ByteView out, uint64_t at, uint32_t value) {
  for (uint32_t i = 0; i < 4; ++i) out[at + i] = static_cast<uint8_t>(value >> (8 * i));
}

}  // namespace

ArrayView<const uint32_t> dump_register_list() { return ArrayView<const uint32_t>(kDumpList, kDumpRegisterCount); }

bool read_dump_registers(VivGcHardware& hardware, ByteView out) {
  if (out.size() < uint64_t{kDumpRegisterCount} * 8) [[unlikely]] return false;
  uint64_t at = 0;
  for (const uint32_t offset : kDumpList) {
    const uint32_t value = is_pm(offset) ? hardware.read_pm(offset) : is_fe_status(offset) ? hardware.read_fe(offset) : hardware.read(offset);
    put32(out, at, offset);
    put32(out, at + 4, value);
    at += 8;
  }
  return true;
}

bool write_devcoredump(ByteBuffer& file, ArrayView<const VivGcDumpObject> objects) {
  const uint64_t start = file.size();
  // Sizes first, so that every offset is known before anything is written and nothing passes 4 GiB.
  const uint64_t headers = (objects.size() + 1) * uint64_t{kDumpHeaderBytes};
  uint64_t total = headers;
  for (const VivGcDumpObject& object : objects) {
    if (object.data.size() > 0xFFFFFFFFull - total) [[unlikely]] return false;
    total += object.data.size();
  }
  if (total > 0xFFFFFFFFull - start || !file.reserve_more(total)) [[unlikely]] return false;

  auto header = [&](DumpType type, uint64_t offset, uint64_t size, uint64_t iova) {
    return file.put32(kDumpMagic) && file.put32(static_cast<uint32_t>(type)) && file.put32(static_cast<uint32_t>(offset)) &&
           file.put32(static_cast<uint32_t>(size)) && file.put32(static_cast<uint32_t>(iova)) && file.put32(static_cast<uint32_t>(iova >> 32)) &&
           file.put32(0) && file.put32(0);
  };
  uint64_t offset = start + headers;
  bool ok = true;
  for (const VivGcDumpObject& object : objects) {
    ok = ok && header(object.type, offset, object.data.size(), object.iova);
    offset += object.data.size();
  }
  ok = ok && header(DumpType::End, offset, 0, 0);
  for (const VivGcDumpObject& object : objects) ok = ok && file.append(object.data);
  if (!ok) [[unlikely]] {
    file.truncate(start);   // (cannot happen after reserve_more; kept so that a partial file never stays)
    return false;
  }
  return true;
}

}  // namespace hardware::viv_gc
