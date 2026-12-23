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

#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgAuxTable.hpp"

namespace hardware::intel_xehpg {

using intel_mem::EngineClass;

namespace {

constexpr uint32_t kMiLoadRegisterImmOne = 0x11000001u;   // MI_LOAD_REGISTER_IMM (opcode 0x22), one register
constexpr uint64_t kL3L2AddressMask = 0x0000'FFFF'FFFF'8000ull;   // bits 47:15
constexpr uint64_t kL1TableAddressMask = 0x0000'FFFF'FFFF'F800ull;   // bits 47:11

[[nodiscard]] XeHpgStatus put(intel_mem::IntelMemCommandWriter& w, ArrayView<const uint32_t> dwords) {
  if (!w.room(dwords.size())) [[unlikely]] return XeHpgStatus::NoSpace;
  return w.emit(dwords) ? XeHpgStatus::Ok : XeHpgStatus::NoSpace;
}

bool has_aux(const XeHpgIdentity& identity) { return identity.valid() && facts(identity.entry->family).aux_map_ccs; }

}  // namespace

bool aux_l3_entry(uint64_t l2_table, uint64_t* entry) {
  if (l2_table == 0 || (l2_table & ~kL3L2AddressMask) != 0) [[unlikely]] return false;
  *entry = l2_table | kAuxValid;
  return true;
}

bool aux_l2_entry(uint64_t l1_table, uint64_t* entry) {
  if (l1_table == 0 || (l1_table & ~kL1TableAddressMask) != 0) [[unlikely]] return false;
  *entry = l1_table | kAuxValid;
  return true;
}

bool aux_l1_entry(uint64_t ccs, uint64_t* entry) {
  if (ccs == 0 || (ccs & ~kAuxAddressMask) != 0) [[unlikely]] return false;
  *entry = ccs | kAuxValid;
  return true;
}

bool aux_engine_registers(EngineClass engine_class, uint32_t instance, AuxEngineRegisters* out) {
  uint32_t low = 0;
  switch (engine_class) {
    case EngineClass::Render: low = instance == 0 ? 0x4200 : 0; break;
    case EngineClass::Video: {
      static constexpr uint32_t kVideo[4] = {0x4210, 0x4220, 0x4290, 0x42a0};
      low = instance < 4 ? kVideo[instance] : 0;
      break;
    }
    case EngineClass::VideoEnhance: low = instance == 0 ? 0x4230 : (instance == 1 ? 0x42b0 : 0); break;
    case EngineClass::Compute: low = instance == 0 ? 0x42c0 : 0; break;
    case EngineClass::Copy: low = instance == 0 ? 0x4240 : 0; break;
    default: break;
  }
  if (low == 0) [[unlikely]] return false;
  *out = {low, low + 4, low + 8};
  return true;
}

uint32_t aux_context_pairs(EngineClass engine_class, AuxEngineRegisters (&out)[2]) {
  switch (engine_class) {
    case EngineClass::Render:
    case EngineClass::Compute:
      (void)aux_engine_registers(EngineClass::Render, 0, &out[0]);
      (void)aux_engine_registers(EngineClass::Compute, 0, &out[1]);
      return 2;
    case EngineClass::Video:
      (void)aux_engine_registers(EngineClass::Video, 0, &out[0]);
      (void)aux_engine_registers(EngineClass::Video, 2, &out[1]);
      return 2;
    case EngineClass::VideoEnhance: (void)aux_engine_registers(EngineClass::VideoEnhance, 0, &out[0]); return 1;
    case EngineClass::Copy: (void)aux_engine_registers(EngineClass::Copy, 0, &out[0]); return 1;
    default: return 0;
  }
}

XeHpgStatus emit_aux_context_setup(const XeHpgIdentity& identity, intel_mem::IntelMemCommandWriter& w, EngineClass engine_class, uint64_t root) {
  if (!identity.valid()) [[unlikely]] return XeHpgStatus::BadArgument;
  if (!has_aux(identity)) [[unlikely]] return XeHpgStatus::Unsupported;
  if (root == 0 || (root & ~kL3L2AddressMask) != 0) [[unlikely]] return XeHpgStatus::BadArgument;
  AuxEngineRegisters pairs[2];
  const uint32_t count = aux_context_pairs(engine_class, pairs);
  if (count == 0) [[unlikely]] return XeHpgStatus::Unsupported;
  uint32_t dwords[kAuxContextSetupMaxDwords] = {};
  uint32_t n = 0;
  // One MI_LOAD_REGISTER_IMM of 2 x count registers: length = 2 x registers - 1.
  dwords[n++] = (kMiLoadRegisterImmOne & ~0xFFu) | (2 * 2 * count - 1);
  for (uint32_t i = 0; i < count; ++i) {
    dwords[n++] = pairs[i].base_low;
    dwords[n++] = static_cast<uint32_t>(root);
    dwords[n++] = pairs[i].base_high;
    dwords[n++] = static_cast<uint32_t>(root >> 32);
  }
  return put(w, ArrayView<const uint32_t>(dwords, n));
}

XeHpgStatus emit_aux_invalidate(const XeHpgIdentity& identity, intel_mem::IntelMemCommandWriter& w, EngineClass engine_class,
                                uint32_t instance, bool remap) {
  if (!identity.valid()) [[unlikely]] return XeHpgStatus::BadArgument;
  if (!has_aux(identity)) [[unlikely]] return XeHpgStatus::Unsupported;
  AuxEngineRegisters r;
  if (!aux_engine_registers(engine_class, instance, &r)) [[unlikely]] return XeHpgStatus::BadArgument;
  const uint32_t dwords[kAuxInvalidateDwords] = {kMiLoadRegisterImmOne | (remap ? kMiLriMmioRemap : 0u), r.invalidate, 1u,
                                                 kMiSemaphoreWaitRegisterPollHeader, 0u, r.invalidate, 0u};
  return put(w, ArrayView<const uint32_t>(dwords));
}

// ---------------------------------------------------------------- the table

uint64_t XeHpgAuxTable::load(ByteView table, uint32_t index) {
  const ByteView bytes = table.subview(uint64_t{index} * 8, 8);
  uint64_t value = 0;
  for (uint32_t i = 0; i < 8; ++i) value |= uint64_t{bytes[i]} << (8 * i);
  return value;
}

void XeHpgAuxTable::store(ByteView table, uint32_t index, uint64_t value) {
  ByteView bytes = table.subview(uint64_t{index} * 8, 8);
  for (uint32_t i = 0; i < 8; ++i) bytes[i] = static_cast<uint8_t>(value >> (8 * i));
  driver::dma_clean(bytes);
}

uint64_t XeHpgAuxTable::new_table(uint64_t bytes) {
  if (!tables_.reserve(tables_.count() + 1)) [[unlikely]] return 0;
  driver::DmaBuffer table;
  // Aligned to its own size (the entries keep only the address bits above it).
  if (!table.allocate(allocator_, bytes, bytes)) [[unlikely]] return 0;
  table.clean();
  const uint64_t bus = table.bus();
  if (!tables_.push_back(static_cast<driver::DmaBuffer&&>(table))) [[unlikely]] return 0;   // reserved above
  return bus;
}

XeHpgStatus XeHpgAuxTable::initialize(const XeHpgIdentity& identity) {
  if (!identity.valid()) [[unlikely]] return XeHpgStatus::BadArgument;
  if (!has_aux(identity)) [[unlikely]] return XeHpgStatus::Unsupported;
  shutdown();
  root_ = new_table(kAuxL3L2TableBytes);
  return root_ != 0 ? XeHpgStatus::Ok : XeHpgStatus::OutOfMemory;
}

void XeHpgAuxTable::shutdown() {
  tables_.clear();
  root_ = 0;
  needs_invalidate_ = false;
}

uint64_t XeHpgAuxTable::l1_table(uint64_t address, bool create) {
  const ByteView l3 = table_view(root_, kAuxL3L2TableBytes);
  uint64_t e3 = load(l3, aux_l3_index(address));
  if ((e3 & kAuxValid) == 0) {
    if (!create) return 0;
    const uint64_t l2 = new_table(kAuxL3L2TableBytes);
    if (l2 == 0 || !aux_l3_entry(l2, &e3)) [[unlikely]] return 0;
    store(l3, aux_l3_index(address), e3);
  }
  const ByteView l2 = table_view(e3 & kL3L2AddressMask, kAuxL3L2TableBytes);
  uint64_t e2 = load(l2, aux_l2_index(address));
  if ((e2 & kAuxValid) == 0) {
    if (!create) return 0;
    const uint64_t l1 = new_table(kAuxL1TableBytes);
    if (l1 == 0 || !aux_l2_entry(l1, &e2)) [[unlikely]] return 0;
    store(l2, aux_l2_index(address), e2);
  }
  return e2 & kL1TableAddressMask;
}

XeHpgStatus XeHpgAuxTable::map(uint64_t main, uint64_t ccs, uint64_t bytes) {
  if (!ready()) [[unlikely]] return XeHpgStatus::NotReady;
  if (bytes == 0 || (main & (kAuxGranule - 1)) != 0 || (bytes & (kAuxGranule - 1)) != 0 || main >= kAuxAddressLimit ||
      bytes > kAuxAddressLimit - main) [[unlikely]]
    return XeHpgStatus::BadArgument;
  const uint64_t ccs_bytes = bytes / 256;
  if (ccs == 0 || (ccs & (kAuxCcsGranule - 1)) != 0 || ccs >= kAuxAddressLimit || ccs_bytes > kAuxAddressLimit - ccs) [[unlikely]]
    return XeHpgStatus::BadArgument;
  // Nothing of the range may be mapped.
  for (uint64_t a = main; a < main + bytes; a += kAuxGranule) {
    const uint64_t l1 = l1_table(a, false);
    if (l1 != 0 && (load(table_view(l1, kAuxL1TableBytes), aux_l1_index(a)) & kAuxValid) != 0) [[unlikely]] return XeHpgStatus::Busy;
  }
  // Every table on the way first, so that running out of memory maps nothing.
  for (uint64_t a = main; a < main + bytes; a += kAuxGranule)
    if (l1_table(a, true) == 0) [[unlikely]] return XeHpgStatus::OutOfMemory;
  uint64_t c = ccs;
  for (uint64_t a = main; a < main + bytes; a += kAuxGranule, c += kAuxCcsGranule) {
    uint64_t entry = 0;
    (void)aux_l1_entry(c, &entry);   // checked above: aligned, below 2^48
    store(table_view(l1_table(a, false), kAuxL1TableBytes), aux_l1_index(a), entry);
  }
  return XeHpgStatus::Ok;
}

XeHpgStatus XeHpgAuxTable::unmap(uint64_t main, uint64_t bytes) {
  if (!ready()) [[unlikely]] return XeHpgStatus::NotReady;
  if (bytes == 0 || (main & (kAuxGranule - 1)) != 0 || (bytes & (kAuxGranule - 1)) != 0 || main >= kAuxAddressLimit ||
      bytes > kAuxAddressLimit - main) [[unlikely]]
    return XeHpgStatus::BadArgument;
  for (uint64_t a = main; a < main + bytes; a += kAuxGranule) {
    const uint64_t l1 = l1_table(a, false);
    if (l1 == 0) continue;
    const ByteView table = table_view(l1, kAuxL1TableBytes);
    if ((load(table, aux_l1_index(a)) & kAuxValid) == 0) continue;
    store(table, aux_l1_index(a), 0);
    needs_invalidate_ = true;
  }
  return XeHpgStatus::Ok;
}

Optional<uint64_t> XeHpgAuxTable::translate(uint64_t main) const {
  if (!ready() || main >= kAuxAddressLimit) return Optional<uint64_t>();
  const ByteView l3 = table_view(root_, kAuxL3L2TableBytes);
  const uint64_t e3 = load(l3, aux_l3_index(main));
  if ((e3 & kAuxValid) == 0) return Optional<uint64_t>();
  const uint64_t e2 = load(table_view(e3 & kL3L2AddressMask, kAuxL3L2TableBytes), aux_l2_index(main));
  if ((e2 & kAuxValid) == 0) return Optional<uint64_t>();
  const uint64_t e1 = load(table_view(e2 & kL1TableAddressMask, kAuxL1TableBytes), aux_l1_index(main));
  if ((e1 & kAuxValid) == 0) return Optional<uint64_t>();
  return Optional<uint64_t>((e1 & kAuxAddressMask) + (main & (kAuxGranule - 1)) / 256);
}

}  // namespace hardware::intel_xehpg
