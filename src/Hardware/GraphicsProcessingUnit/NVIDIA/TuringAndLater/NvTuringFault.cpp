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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringFault.hpp"

namespace hardware::nv_turing {

namespace {

using Src = NvTuringFaultSource;
using S = NvTuringFaultStatus;
namespace mf = nv_memfifo;

// A run of consecutive MMU engine IDs that name instances 0..count-1 of one source.
struct IdRange {
  uint16_t first;
  uint8_t count;
  Src source;
};

// TU102 `dev_fault.h` (TuringAndLater.Registers.md "TU102 fault identifiers").
constexpr IdRange kTu102[] = {
    {0x01, 1, Src::Display},   {0x02, 1, Src::Gsp},        {0x03, 1, Src::Ptp},  {0x06, 1, Src::Pmu},
    {0x08, 1, Src::Perf},      {0x09, 1, Src::Ifb},        {0x0a, 1, Src::Nvdec}, {0x0b, 3, Src::Nvenc},
    {0x0e, 1, Src::Sec},       {0x0f, 9, Src::CopyEngine}, {0x18, 1, Src::Nvjpg}, {0x19, 2, Src::Nvdec},   // NVDEC1, NVDEC2 below
    {0x1f, 1, Src::Physical},  {0x20, 15, Src::Host},      {0x40, 1, Src::Graphics}, {0x80, 64, Src::Bar1},   // BAR1_FN0-63
    {0xc0, 64, Src::Bar2},                                                                                   // BAR2_FN0-63
};
// GA100 `dev_fault.h`, used by GA100, GA10x and AD10x (9.7: "GA100 keeps these numbers but moves NVDEC0 from 10 to 25").
constexpr IdRange kGa100[] = {
    {0x01, 1, Src::Display},   {0x02, 1, Src::Gsp},         {0x03, 1, Src::Ptp},     {0x04, 1, Src::Fla},
    {0x06, 1, Src::Pmu},       {0x08, 1, Src::Perf},        {0x09, 1, Src::Ifb},     {0x0a, 1, Src::Ofa},
    {0x0b, 3, Src::Nvenc},     {0x0e, 1, Src::Sec},         {0x0f, 10, Src::CopyEngine}, {0x19, 5, Src::Nvdec},
    {0x1e, 1, Src::Nvjpg},     {0x1f, 1, Src::Physical},    {0x20, 32, Src::Host},   {0x40, 1, Src::Graphics},
    {0x80, 64, Src::Bar1},     {0xc0, 64, Src::Bar2},
};
// GH100 `dev_fault.h`: the renumbered table, which needs all nine bits.
constexpr IdRange kGh100[] = {
    {0x001, 1, Src::Display},  {0x002, 1, Src::Gsp},        {0x003, 1, Src::Ptp},    {0x004, 1, Src::Fla},
    {0x005, 1, Src::Pmu},      {0x006, 1, Src::Sec},        {0x007, 1, Src::Fsp},    {0x00a, 9, Src::Perf},
    {0x013, 8, Src::Nvdec},    {0x01b, 8, Src::Nvjpg},      {0x023, 3, Src::Nvenc},  {0x02b, 10, Src::CopyEngine},
    {0x035, 1, Src::Ofa},      {0x037, 1, Src::Ifb},        {0x038, 1, Src::Physical}, {0x040, 45, Src::Host},
    {0x100, 64, Src::Bar1},    {0x140, 64, Src::Bar2},      {0x180, 1, Src::Graphics},
};

NvTuringFaultEngine lookup(ArrayView<const IdRange> table, uint32_t id) {
  for (const IdRange& r : table) {
    if (id - r.first < r.count) return NvTuringFaultEngine{r.source, static_cast<uint8_t>(id - r.first)};
  }
  return NvTuringFaultEngine{};
}

}  // namespace

const char* nv_turing_fault_source_name(NvTuringFaultSource source) {
  switch (source) {
    case Src::Unknown: return "UNKNOWN";
    case Src::Display: return "DISPLAY";
    case Src::Gsp: return "GSP";
    case Src::Ptp: return "PTP";
    case Src::Pmu: return "PWR_PMU";
    case Src::Fla: return "FLA";
    case Src::Sec: return "SEC";
    case Src::Fsp: return "FSP";
    case Src::Perf: return "PERF";
    case Src::Ifb: return "IFB";
    case Src::Physical: return "PHYSICAL";
    case Src::Graphics: return "GRAPHICS";
    case Src::CopyEngine: return "CE";
    case Src::Nvdec: return "NVDEC";
    case Src::Nvenc: return "NVENC";
    case Src::Nvjpg: return "NVJPG";
    case Src::Ofa: return "OFA";
    case Src::Host: return "HOST";
    case Src::Bar1: return "BAR1";
    case Src::Bar2: return "BAR2";
  }
  return "UNKNOWN";
}

NvTuringFaultEngine nv_turing_fault_engine(const NvTuringChip& chip, uint32_t mmu_engine_id) {
  const uint32_t id = mmu_engine_id & 0x1ffu;
  switch (chip.family) {
    case NvTuringFamily::Tu10x:
    case NvTuringFamily::Tu11x: {
      NvTuringFaultEngine e = lookup(ArrayView<const IdRange>(kTu102, sizeof(kTu102) / sizeof(kTu102[0])), id);
      // TU102 numbers NVDEC0 at 0x0a and NVDEC1/NVDEC2 at 0x19/0x1a: the second run starts at instance 1.
      if (e.source == Src::Nvdec && id >= 0x19) e.instance = static_cast<uint8_t>(e.instance + 1);
      return e;
    }
    case NvTuringFamily::Ga100:
    case NvTuringFamily::Ga10x:
    case NvTuringFamily::Ad10x: return lookup(ArrayView<const IdRange>(kGa100, sizeof(kGa100) / sizeof(kGa100[0])), id);
    case NvTuringFamily::Gh100: return lookup(ArrayView<const IdRange>(kGh100, sizeof(kGh100) / sizeof(kGh100[0])), id);
    case NvTuringFamily::Gb10x:
    case NvTuringFamily::Gb20x: break;   // no published table (19)
  }
  return NvTuringFaultEngine{};
}

NvTuringFaultAction nv_turing_fault_action(const NvTuringFaultEngine& engine) {
  switch (engine.source) {
    case Src::Bar1: return NvTuringFaultAction::RebindBar1;
    case Src::Bar2: return NvTuringFaultAction::RebindBar2;
    case Src::Ifb: return NvTuringFaultAction::ReadIfb;
    default: return NvTuringFaultAction::RecoverChannel;
  }
}

NvTuringFaultStatus NvTuringFaultBuffer::size(const NvTuringChip& chip, driver::IRegisterSpace& bar0, uint32_t* entries, uint64_t* bytes) {
  *entries = 0;
  *bytes = 0;
  if (chip.gsp_only()) [[unlikely]] return S::Unsupported;
  mf::NvMemFifoChip mchip;
  if (!mf::nvmf_describe_chip(chip.chipset, &mchip)) [[unlikely]] return S::Unsupported;
  const Optional<uint32_t> count = mf::nvmf_fault_buffer_default_entries(mchip, bar0, mf::kNvmfFaultBufferNonReplayable);
  if (!count.has_value()) [[unlikely]] return bar0.read32(0) == 0xffffffffu ? S::Dead : S::BadArgument;
  const Optional<uint64_t> size = mf::nvmf_fault_buffer_bytes(count.value());
  if (!size.has_value()) [[unlikely]] return S::BadArgument;
  *entries = count.value();
  *bytes = size.value();
  return S::Ok;
}

NvTuringFaultStatus NvTuringFaultBuffer::enable(const NvTuringChip& chip, driver::IRegisterSpace& bar0, ByteView memory, uint32_t entries,
                                                uint64_t bar2_address) {
  if (chip.gsp_only()) [[unlikely]] return S::Unsupported;
  mf::NvMemFifoChip mchip;
  if (!mf::nvmf_describe_chip(chip.chipset, &mchip)) [[unlikely]] return S::Unsupported;
  if (!buffer_.initialize(mchip, mf::kNvmfFaultBufferNonReplayable, memory, entries)) [[unlikely]] return S::BadArgument;
  mf::NvMemFifoFaultBufferPlacement placement;
  placement.address = bar2_address;   // ADDR_MODE virtual: the BAR2 address, as nouveau programs it
  if (!mf::nvmf_fault_buffer_enable(mchip, bar0, mf::kNvmfFaultBufferNonReplayable, placement)) [[unlikely]] return S::BadArgument;
  const Optional<mf::NvMemFifoFaultVectors> vectors = mf::nvmf_tu102_fault_vectors(mchip, bar0);
  if (!vectors.has_value()) [[unlikely]] {
    (void)mf::nvmf_fault_buffer_disable(mchip, bar0, mf::kNvmfFaultBufferNonReplayable);
    return bar0.read32(0) == 0xffffffffu ? S::Dead : S::Unsupported;
  }
  chip_ = chip;
  mchip_ = mchip;
  vector_ = vectors.value().buffer[mf::kNvmfFaultBufferNonReplayable];
  info_vector_ = vectors.value().info;
  enabled_ = true;
  return S::Ok;
}

NvTuringFaultStatus NvTuringFaultBuffer::disable(driver::IRegisterSpace& bar0) {
  if (!enabled_) [[unlikely]] return S::BadArgument;
  enabled_ = false;
  return mf::nvmf_fault_buffer_disable(mchip_, bar0, mf::kNvmfFaultBufferNonReplayable) ? S::Ok : S::Unsupported;
}

NvTuringFaultStatus NvTuringFaultBuffer::process(driver::IRegisterSpace& bar0, INvTuringFaultSink& sink, mf::NvMemFifoFaultBufferReport* report) {
  if (!enabled_) [[unlikely]] return S::BadArgument;
  // Classifies each entry MemoryAndFifo hands over, clears an IFB fault, and passes it on.
  struct Adapter final : mf::INvMemFifoFaultSink {
    Adapter(const NvTuringChip& c, driver::IRegisterSpace& b, INvTuringFaultSink& s) : chip(c), bar(b), out(s) {}
    void fault(uint32_t, const mf::NvMemFifoMmuFault& entry) override {
      NvTuringFault f;
      f.entry = entry;
      f.engine = nv_turing_fault_engine(chip, entry.engine);
      f.action = nv_turing_fault_action(f.engine);
      if (f.action == NvTuringFaultAction::ReadIfb) (void)bar.read32(kNvTuringIfbFaultClear);
      out.fault(f);
    }
    const NvTuringChip& chip;
    driver::IRegisterSpace& bar;
    INvTuringFaultSink& out;
  } adapter(chip_, bar0, sink);
  mf::NvMemFifoFaultBufferReport local;
  mf::NvMemFifoFaultBufferReport* r = report != nullptr ? report : &local;
  if (!buffer_.process(bar0, adapter, r)) [[unlikely]] return S::BadArgument;
  return r->device_gone ? S::Dead : S::Ok;
}

}  // namespace hardware::nv_turing
