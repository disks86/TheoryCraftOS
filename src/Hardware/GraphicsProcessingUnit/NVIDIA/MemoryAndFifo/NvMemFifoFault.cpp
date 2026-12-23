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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoFault.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoBits.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoFaultNames.hpp"

namespace hardware::nv_memfifo {

namespace {

using G = NvMemFifoGeneration;
using namespace names;

constexpr uint32_t bits(uint32_t value, uint32_t low, uint32_t count) { return (value >> low) & ((1u << count) - 1); }

bool nv50_family(const NvMemFifoChip& chip) { return chip.generation == G::Nv50 || chip.generation == G::G84; }
bool fault_units(const NvMemFifoChip& chip) { return chip.at_least(G::Fermi) && !chip.fault_buffers; }

// The generated tables per generation (14.4, 14.5; Tables companion section 2).
const NvMemFifoNameTable* engine_table(const NvMemFifoChip& chip) {
  switch (chip.generation) {
    case G::Fermi: return &kGf100FifoMmuFaultEngine;
    case G::Kepler: return &kGk104FifoMmuFaultEngine;
    case G::Maxwell: return &kGm107FifoMmuFaultEngine;
    case G::Pascal: return &kGp100FifoMmuFaultEngine;
    case G::Volta: return &kGv100FifoMmuFaultEngine;
    default: return chip.at_least(G::Turing) ? &kTu102FifoMmuFaultEngine : nullptr;
  }
}
const NvMemFifoNameTable& reason_table(const NvMemFifoChip& chip) {
  if (chip.generation == G::Fermi) return kGf100FifoMmuFaultReason;
  return chip.at_least(G::Volta) ? kGv100FifoMmuFaultReason : kGk104FifoMmuFaultReason;
}
const NvMemFifoNameTable& client_table(const NvMemFifoChip& chip, bool hub) {
  if (chip.generation == G::Fermi) return hub ? kGf100FifoMmuFaultHubclient : kGf100FifoMmuFaultGpcclient;
  if (chip.at_least(G::Volta)) return hub ? kGv100FifoMmuFaultHubclient : kGv100FifoMmuFaultGpcclient;
  return hub ? kGk104FifoMmuFaultHubclient : kGk104FifoMmuFaultGpcclient;
}

void name(const NvMemFifoChip& chip, NvMemFifoMmuFault* f) {
  const NvMemFifoNameTable* engines = engine_table(chip);
  f->engine_name = engines ? engines->name(f->engine) : "UNKNOWN";
  if (chip.generation == G::Volta && engines && engines->find(f->engine) == nullptr) f->engine_name = nvmf_gv100_fixed_engine_name(f->engine);
  f->reason_name = reason_table(chip).name(f->reason);
  f->client_name = client_table(chip, f->hub).name(f->client);
  // GF100-GM20x report one write bit; GP100 reports the 3-bit access type of the GV100 list (status file, open gaps).
  f->access_name = chip.at_least(G::Pascal) ? kGv100FifoMmuFaultAccess.name(f->access) : kGf100FifoMmuFaultAccess.name(f->access);
}

// info1 (the entry's word at +0x1c and the info-fault register): [4:0] type, bit 7 replayable, [14:8] client, [19:16] access, bit 20
// hub, [28:24] GPC, bit 30 replayable enabled, bit 31 valid.
void decode_info1(uint32_t info1, NvMemFifoMmuFault* f) {
  f->reason = bits(info1, 0, 5);
  f->replayable = bits(info1, 7, 1) != 0;
  f->client = bits(info1, 8, 7);
  f->access = bits(info1, 16, 4);
  f->hub = bits(info1, 20, 1) != 0;
  f->gpc = bits(info1, 24, 5);
  f->replayable_enabled = bits(info1, 30, 1) != 0;
  f->valid = bits(info1, 31, 1) != 0;
}

}  // namespace

bool NvMemFifoMmuFault::write() const {
  // GV100 list: 1 VIRT_WRITE, 2 VIRT_ATOMIC, 4 VIRT_ATOMIC_WEAK, 9 PHYS_WRITE, 0xa PHYS_ATOMIC. GF100-GM20x: 1 WRITE (same value).
  return access == 1 || access == 2 || access == 4 || access == 9 || access == 0xa;
}

// ---- NV50 ----

bool nvmf_nv50_trap_narrow(const NvMemFifoChip& chip) { return chip.chipset < 0xa3 || chip.chipset == 0xaa || chip.chipset == 0xac; }

bool nvmf_nv50_decode_trap(const NvMemFifoChip& chip, const uint32_t (&words)[6], NvMemFifoNv50Trap* out) {
  if (!nv50_family(chip)) [[unlikely]] return false;
  NvMemFifoNv50Trap t;
  for (uint32_t i = 0; i < 6; ++i) t.words[i] = words[i];
  const uint32_t width = nvmf_nv50_trap_narrow(chip) ? 4 : 8;
  t.engine = bits(words[0], 0, width);
  t.reason = bits(words[0], width, width);
  t.client = bits(words[0], 2 * width, width);
  t.subclient = bits(words[0], 3 * width, width);
  t.instance = ((uint64_t{words[2]} << 16) | words[1]) << 12;
  t.address = (uint64_t{words[5] & 0xff} << 32) | (uint64_t{words[4] & 0xffff} << 16) | (words[3] & 0xffff);
  t.read = (words[5] & 0x100) != 0;
  t.reason_name = kVmFault.name(t.reason);
  const NvMemFifoName* engine = kVmEngine.find(t.engine);
  t.engine_name = engine ? engine->name : "UNKNOWN";
  if (engine != nullptr && engine->sub != nullptr) {
    t.client_name = engine->sub->name(t.client);
  } else {
    const NvMemFifoName* client = kVmClient.find(t.client);
    t.client_name = client ? client->name : "UNKNOWN";
    if (client != nullptr && client->sub != nullptr) t.subclient_name = client->sub->name(t.subclient);
  }
  *out = t;
  return true;
}

bool nvmf_nv50_vm_trap(const NvMemFifoChip& chip, driver::IRegisterSpace& bar0, NvMemFifoNv50Trap* out) {
  if (!nv50_family(chip)) [[unlikely]] return false;
  const uint32_t status = static_cast<uint32_t>(bar0.read(kNvmfNv50VmTrap, 4));
  if ((status & 0x80000000u) == 0) return false;
  if (status == 0xffffffffu) [[unlikely]] return false;   // the GPU fell off the bus
  const uint32_t index = status & 0x00ffffff;
  uint32_t words[6] = {};
  for (uint32_t i = 0; i < 6; ++i) {
    bar0.write(kNvmfNv50VmTrap, 4, index | (i << 24));
    words[i] = static_cast<uint32_t>(bar0.read(kNvmfNv50VmTrapData, 4));
  }
  bar0.write(kNvmfNv50VmTrap, 4, index | 0x80000000u);
  return nvmf_nv50_decode_trap(chip, words, out);
}

// ---- GF100-GP10x fault units ----

bool nvmf_decode_fault_unit(const NvMemFifoChip& chip, uint32_t unit, uint32_t instance_word, uint32_t va_lo, uint32_t va_hi, uint32_t type,
                            NvMemFifoMmuFault* out) {
  if (!fault_units(chip)) [[unlikely]] return false;
  NvMemFifoMmuFault f;
  f.engine = unit;
  f.instance = uint64_t{instance_word} << 12;
  f.address = (uint64_t{va_hi} << 32) | va_lo;
  f.gpc = bits(type, 24, 5);
  if (chip.at_least(G::Pascal)) {
    f.hub = bits(type, 20, 1) != 0;
    f.access = bits(type, 16, 3);
    f.client = bits(type, 8, 7);
    f.reason = bits(type, 0, 5);
  } else {
    f.client = chip.generation == G::Maxwell ? bits(type, 8, 6) : bits(type, 8, 5);
    f.access = bits(type, 7, 1);
    f.hub = bits(type, 6, 1) != 0;
    f.reason = bits(type, 0, 4);
  }
  name(chip, &f);
  *out = f;
  return true;
}

bool nvmf_read_fault_unit(const NvMemFifoChip& chip, driver::IRegisterSpace& bar0, uint32_t unit, NvMemFifoMmuFault* out) {
  if (!fault_units(chip) || unit >= 32) [[unlikely]] return false;
  const uint64_t at = kNvmfFaultUnits + 0x10ull * unit;
  const uint32_t instance = static_cast<uint32_t>(bar0.read(at, 4));
  const uint32_t lo = static_cast<uint32_t>(bar0.read(at + 4, 4));
  const uint32_t hi = static_cast<uint32_t>(bar0.read(at + 8, 4));
  const uint32_t type = static_cast<uint32_t>(bar0.read(at + 0xc, 4));
  return nvmf_decode_fault_unit(chip, unit, instance, lo, hi, type, out);
}

// ---- GV100+ ----

bool nvmf_decode_fault_entry(const NvMemFifoChip& chip, ConstByteView entry, NvMemFifoMmuFault* out) {
  // GV100+ buffers, and the GP100-GP10x replayable buffer (same 32-byte entry, status file).
  if (!(chip.fault_buffers || chip.replayable_faults) || entry.size() < kNvmfFaultEntryBytes) [[unlikely]] return false;
  uint32_t w[8] = {};
  for (uint32_t i = 0; i < 8; ++i) {
    if (!nvmf_load32(entry, 4 * i, &w[i])) [[unlikely]] return false;
  }
  NvMemFifoMmuFault f;
  f.instance_aperture = static_cast<uint8_t>(bits(w[0], 8, 2));
  f.instance = (uint64_t{w[1]} << 32) | (w[0] & 0xfffff000u);
  f.address_aperture = static_cast<uint8_t>(bits(w[2], 0, 2));
  f.address = (uint64_t{w[3]} << 32) | (w[2] & 0xfffff000u);
  f.timestamp = (uint64_t{w[5]} << 32) | w[4];
  f.engine = bits(w[6], 0, 9);
  decode_info1(w[7], &f);
  name(chip, &f);
  *out = f;
  return true;
}

Optional<NvMemFifoInfoFaultRegisters> nvmf_info_fault_registers(const NvMemFifoChip& chip) {
  if (!chip.fault_buffers || chip.gsp_only) return {};
  NvMemFifoInfoFaultRegisters r;
  if (chip.generation == G::Volta) {
    r.address_lo = 0x100e4c;
    r.address_hi = 0x100e50;
    r.info0 = 0x100e54;
    r.instance_hi = 0x100e58;
    r.info1 = 0x100e5c;
    r.clear = 0x100e60;
  } else {
    r.address_lo = 0xb83080;
    r.address_hi = 0xb83084;
    r.info0 = 0xb83088;
    r.instance_hi = 0xb8308c;
    r.info1 = 0xb83090;
    r.clear = kNvmfTu102FaultStatus;
  }
  return r;
}

bool nvmf_decode_info_fault(const NvMemFifoChip& chip, uint32_t address_lo, uint32_t address_hi, uint32_t info0, uint32_t instance_hi,
                            uint32_t info1, NvMemFifoMmuFault* out) {
  if (!chip.fault_buffers) [[unlikely]] return false;
  NvMemFifoMmuFault f;
  f.address_aperture = static_cast<uint8_t>(bits(address_lo, 0, 2));
  f.address = (uint64_t{address_hi} << 32) | (address_lo & 0xfffff000u);
  f.instance = (uint64_t{instance_hi} << 32) | (info0 & 0xfffff000u);
  f.instance_aperture = static_cast<uint8_t>(bits(info0, 10, 2));
  f.engine = bits(info0, 0, 9);
  decode_info1(info1, &f);
  f.valid = true;   // bit 31 of info1 is not the info fault's valid bit (that is the status word's)
  name(chip, &f);
  *out = f;
  return true;
}

bool nvmf_read_info_fault(const NvMemFifoChip& chip, driver::IRegisterSpace& bar0, NvMemFifoMmuFault* out) {
  const Optional<NvMemFifoInfoFaultRegisters> regs = nvmf_info_fault_registers(chip);
  if (!regs.has_value()) [[unlikely]] return false;
  const NvMemFifoInfoFaultRegisters& r = regs.value();
  if (chip.generation != G::Volta) {
    const uint32_t status = static_cast<uint32_t>(bar0.read(kNvmfTu102FaultStatus, 4));
    if (status == 0xffffffffu || (status & 0x80000000u) == 0) return false;
  }
  const uint32_t lo = static_cast<uint32_t>(bar0.read(r.address_lo, 4));
  const uint32_t hi = static_cast<uint32_t>(bar0.read(r.address_hi, 4));
  const uint32_t info0 = static_cast<uint32_t>(bar0.read(r.info0, 4));
  const uint32_t instance_hi = static_cast<uint32_t>(bar0.read(r.instance_hi, 4));
  const uint32_t info1 = static_cast<uint32_t>(bar0.read(r.info1, 4));
  return nvmf_decode_info_fault(chip, lo, hi, info0, instance_hi, info1, out);
}

bool nvmf_clear_info_fault(const NvMemFifoChip& chip, driver::IRegisterSpace& bar0) {
  const Optional<NvMemFifoInfoFaultRegisters> regs = nvmf_info_fault_registers(chip);
  if (!regs.has_value()) [[unlikely]] return false;
  bar0.write(regs.value().clear, 4, 0x80000000u);
  return true;
}

NvMemFifoFaultStatus nvmf_decode_fault_status(uint32_t v) {
  NvMemFifoFaultStatus s;
  s.dropped = static_cast<uint8_t>(v & 0xff);
  s.replayable_pending = bits(v, 8, 1) != 0;
  s.non_replayable_pending = bits(v, 9, 1) != 0;
  s.replayable_error = bits(v, 10, 1) != 0;
  s.non_replayable_error = bits(v, 11, 1) != 0;
  s.replayable_overflow = bits(v, 12, 1) != 0;
  s.non_replayable_overflow = bits(v, 13, 1) != 0;
  s.replayable_getptr_corrupted = bits(v, 14, 1) != 0;
  s.non_replayable_getptr_corrupted = bits(v, 15, 1) != 0;
  s.busy_type = static_cast<uint8_t>(bits(v, 28, 2));
  s.busy = bits(v, 30, 1) != 0;
  s.info_valid = bits(v, 31, 1) != 0;
  return s;
}

const char* nvmf_dropped_fault_name(uint32_t bit) {
  static constexpr const char* kNames[8] = {"BAR1_PHYS", "BAR1_VIRT", "BAR2_PHYS", "BAR2_VIRT", "IFB_PHYS", "IFB_VIRT", "OTHER_PHYS", "OTHER_VIRT"};
  return bit < 8 ? kNames[bit] : "UNKNOWN";
}

const char* nvmf_gv100_fixed_engine_name(uint32_t engine) {
  using names::kGv100FifoMmuFaultEngine;
  static constexpr const char* kCopy[9] = {"CE0", "CE1", "CE2", "CE3", "CE4", "CE5", "CE6", "CE7", "CE8"};
  static constexpr const char* kEnc[3] = {"NVENC0", "NVENC1", "NVENC2"};
  if (const NvMemFifoName* listed = kGv100FifoMmuFaultEngine.find(engine)) return listed->name;
  if (engine == 2) return "GSP";
  if (engine == 10) return "NVDEC";
  if (engine >= 11 && engine <= 13) return kEnc[engine - 11];
  if (engine == 14) return "SEC";
  if (engine >= 15 && engine <= 23) return kCopy[engine - 15];
  if (engine == 64) return "GRAPHICS";
  return "UNKNOWN";
}

}  // namespace hardware::nv_memfifo
