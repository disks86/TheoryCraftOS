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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringImage.hpp"

namespace hardware::nv_turing {

namespace {

using S = NvTuringMemStatus;
using A = nv_memfifo::NvMemFifoAperture;
namespace mf = nv_memfifo;

constexpr uint8_t kKindInvalid = 0x07;

S from_wait(mf::NvMemFifoWait wait) {
  switch (wait) {
    case mf::NvMemFifoWait::Ok: return S::Ok;
    case mf::NvMemFifoWait::Timeout: return S::Timeout;
    case mf::NvMemFifoWait::BadArgument: return S::BadArgument;
    case mf::NvMemFifoWait::Unsupported: return S::Unsupported;
    case mf::NvMemFifoWait::NoDevice: return S::Dead;
  }
  return S::Failed;
}

S from_map(mf::NvMemFifoMapResult result) {
  switch (result) {
    case mf::NvMemFifoMapResult::Done: return S::Ok;
    case mf::NvMemFifoMapResult::OutOfMemory: return S::OutOfMemory;
    case mf::NvMemFifoMapResult::BadRange:
    case mf::NvMemFifoMapResult::BadArgument: return S::BadArgument;
    case mf::NvMemFifoMapResult::AlreadyMapped: return S::AlreadyMapped;
    case mf::NvMemFifoMapResult::Unsupported: return S::Unsupported;
    default: return S::Failed;
  }
}

Optional<mf::NvMemFifoChip> memfifo_chip(const NvTuringChip& chip) {
  mf::NvMemFifoChip out;
  if (!mf::nvmf_describe_chip(chip.chipset, &out)) [[unlikely]] return {};
  return out;
}

// GA102-class memory systems (9.4): the post-L2 compression page rule applies to GA102 to GA107 and to Ada, which keeps that memory
// system (status file).
bool plc_page_rule(const NvTuringChip& chip) { return chip.family == NvTuringFamily::Ga10x || chip.family == NvTuringFamily::Ad10x; }

}  // namespace

const char* nv_turing_mem_status_name(NvTuringMemStatus status) {
  switch (status) {
    case S::Ok: return "ok";
    case S::Unsupported: return "not on this chip";
    case S::BadArgument: return "bad argument";
    case S::Timeout: return "timeout";
    case S::Dead: return "device does not answer";
    case S::OutOfMemory: return "out of memory";
    case S::AlreadyMapped: return "already mapped";
    case S::Failed: return "failed";
  }
  return "?";
}

NvTuringMmuFormat nv_turing_mmu_format(const NvTuringChip& chip) {
  NvTuringMmuFormat format;
  if (chip.hopper_or_later()) {
    format.version = 3;
    format.va_bits = 57;
    format.levels = 6;
  }
  format.comptagline = chip.chipset < 0x170;
  return format;
}

NvTuringMemStatus nv_turing_space_init(const NvTuringChip& chip, mf::NvMemFifoAddressSpace& space, uint64_t start, uint64_t bytes) {
  const NvTuringMmuFormat format = nv_turing_mmu_format(chip);
  const uint64_t limit = uint64_t{1} << format.va_bits;
  if (((start | bytes) & 0xfffu) != 0 || bytes == 0 || start >= limit || bytes > limit - start) [[unlikely]] return S::BadArgument;
  const Optional<mf::NvMemFifoChip> mchip = memfifo_chip(chip);
  if (!mchip.has_value()) [[unlikely]] return S::Unsupported;
  mf::NvMemFifoSpaceConfig config;
  config.start = start;
  config.bytes = bytes;
  config.big_page_bytes = format.big_page_bytes;
  if (!space.initialize(mchip.value(), config)) [[unlikely]] return S::Failed;
  return S::Ok;
}

Optional<uint8_t> nv_turing_page_kind(const NvTuringChip& chip, const NvTuringMemoryConfig& config, uint8_t kind, A aperture, uint64_t physical,
                                      uint8_t page_shift) {
  if (kind == kKindInvalid) [[unlikely]] return {};
  uint8_t k = nv_turing_mapping_kind(kind, config.gsp_rm);
  if (k == kKindInvalid) [[unlikely]] return {};
  if (!nv_turing_kind_compressible(k)) return k;
  // Compression needs VRAM and pages the tag lines cover (64 KiB and up).
  if (aperture != A::Vram || page_shift < 16) return nv_turing_uncompressed_kind(k);
  const bool excluded = plc_page_rule(chip) && nv_turing_page_excluded_from_plc(config.l2_slices, physical, uint64_t{1} << page_shift);
  if (config.disable_plc_globally || excluded) k = nv_turing_disable_plc_kind(k);
  return k;
}

NvTuringMemStatus nv_turing_map(const NvTuringChip& chip, const NvTuringMemoryConfig& config, mf::NvMemFifoAddressSpace& space,
                                const NvTuringMapping& mapping, NvTuringMapResult* result) {
  if (mapping.page_shift != 12 && mapping.page_shift != 16 && mapping.page_shift != 21) [[unlikely]] return S::BadArgument;
  const uint64_t page = uint64_t{1} << mapping.page_shift;
  if (mapping.bytes == 0 || ((mapping.va | mapping.bytes | mapping.physical) & (page - 1)) != 0) [[unlikely]] return S::BadArgument;
  if (mapping.physical > ~uint64_t{0} - mapping.bytes) [[unlikely]] return S::BadArgument;
  if (!space.ready()) [[unlikely]] return S::BadArgument;
  const Optional<uint8_t> first_kind = nv_turing_page_kind(chip, config, mapping.kind, mapping.aperture, mapping.physical, mapping.page_shift);
  if (!first_kind.has_value()) [[unlikely]] return S::BadArgument;

  NvTuringMapResult out;
  out.kind = first_kind.value();
  out.compressed = nv_turing_kind_compressible(out.kind);
  const bool turing_tags = out.compressed && nv_turing_mmu_format(chip).comptagline;
  // The kind can only change from page to page under the GA102 rule; elsewhere one run covers the mapping.
  const bool per_page = out.compressed && plc_page_rule(chip) && !config.disable_plc_globally;
  // From GA100 on the PTE has no tag line (9.4), but MemoryAndFifo's VER2 encoder writes `comptag_first + (offset >> 16)` into bits
  // 53:36 of every compressed PTE (integration request R3). Mapping each compressed page with its own request at offset 0 keeps the
  // field 0, as the hardware expects.
  const bool one_page_runs = out.compressed && !nv_turing_mmu_format(chip).comptagline;
  const uint64_t pages = mapping.bytes >> mapping.page_shift;
  const uint8_t requested = nv_turing_mapping_kind(mapping.kind, config.gsp_rm);

  uint64_t done = 0;   // pages mapped so far
  while (done < pages) {
    const uint64_t run_physical = mapping.physical + (done << mapping.page_shift);
    const Optional<uint8_t> run_kind = nv_turing_page_kind(chip, config, mapping.kind, mapping.aperture, run_physical, mapping.page_shift);
    if (!run_kind.has_value()) [[unlikely]] return S::BadArgument;   // (cannot happen after the first page; kept as a guard)
    uint64_t run = 1;
    if (one_page_runs) {
      run = 1;
    } else if (per_page) {
      while (done + run < pages) {
        const Optional<uint8_t> next =
            nv_turing_page_kind(chip, config, mapping.kind, mapping.aperture, run_physical + (run << mapping.page_shift), mapping.page_shift);
        if (!next.has_value() || next.value() != run_kind.value()) break;
        ++run;
      }
    } else {
      run = pages;
    }
    mf::NvMemFifoMapRequest request;
    request.va = mapping.va + (done << mapping.page_shift);
    request.bytes = run << mapping.page_shift;
    request.aperture = mapping.aperture;
    request.physical = run_physical;
    request.page_shift = mapping.page_shift;
    request.kind = run_kind.value();
    request.tags = nv_turing_kind_compressible(run_kind.value());
    if (turing_tags) {
      // 9.4: GSP-RM's 1:1 tags, one line per 64 KiB of VRAM: the line of the run's first page, advancing with the address.
      const Optional<uint32_t> line = nv_turing_comptagline(chip.chipset, run_physical);
      if (!line.has_value()) [[unlikely]] {
        if (done != 0) (void)space.unmap(mapping.va, done << mapping.page_shift);
        return S::BadArgument;
      }
      request.comptag_first = line.value();
      if (done == 0) out.first_comptagline = line.value();
    }
    request.attributes.read_only = mapping.read_only;
    request.attributes.privileged = mapping.privileged;
    request.attributes.volatile_ = mapping.volatile_;
    const mf::NvMemFifoMapResult mapped = space.map(request);
    if (mapped != mf::NvMemFifoMapResult::Done) [[unlikely]] {
      if (done != 0) (void)space.unmap(mapping.va, done << mapping.page_shift);
      return from_map(mapped);
    }
    // A page whose compressible kind differs from the one asked for got the _DISABLE_PLC kind.
    if (request.tags && run_kind.value() != requested) out.plc_disabled_pages += static_cast<uint32_t>(run);
    done += run;
  }
  if (result != nullptr) *result = out;
  return S::Ok;
}

NvTuringMemStatus nv_turing_tlb_invalidate(const NvTuringChip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time, A aperture,
                                           uint64_t pdb, NvTuringTlbReason reason) {
  // GSP-RM or not, the host invalidates after changing tables it owns (9.5; GspRm.md 9.1 host-owned VA spaces). MemoryAndFifo refuses
  // the chips 9.5 gives no register form for (VER3: Hopper and Blackwell).
  if (aperture == A::Peer || (pdb & 0xfffu) != 0) [[unlikely]] return S::BadArgument;
  const Optional<mf::NvMemFifoChip> mchip = memfifo_chip(chip);
  if (!mchip.has_value()) [[unlikely]] return S::Unsupported;
  mf::NvMemFifoInvalidate request;
  request.all_va = true;
  request.ack = reason == NvTuringTlbReason::Map ? 0 : 1;
  return from_wait(mf::nvmf_tlb_invalidate(mchip.value(), bar0, time, aperture, pdb, request));
}

NvTuringMemStatus nv_turing_bar_tlb_flush(const NvTuringChip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time) {
  if (chip.gsp_only()) [[unlikely]] return S::Unsupported;
  const Optional<mf::NvMemFifoChip> mchip = memfifo_chip(chip);
  if (!mchip.has_value()) [[unlikely]] return S::Unsupported;
  return from_wait(mf::nvmf_tlb_invalidate(mchip.value(), bar0, time, A::Vram, 0, mf::nvmf_invalidate_from_type(0x7)));
}

NvTuringMemStatus nv_turing_bar_bind(const NvTuringChip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time, const NvTuringBar& bar) {
  if (chip.gsp_only()) [[unlikely]] return S::Unsupported;
  if ((bar.bar != 1 && bar.bar != 2) || bar.space == nullptr || bar.block.size() < 0x1000) [[unlikely]] return S::BadArgument;
  const Optional<mf::NvMemFifoChip> mchip = memfifo_chip(chip);
  if (!mchip.has_value()) [[unlikely]] return S::Unsupported;
  Optional<mf::NvMemFifoPdb> pdb = bar.space->pdb();
  // The BAR space starts at 0 and covers the whole BAR (9.6 step 1).
  if (!pdb.has_value() || bar.space->start() != 0 || bar.space->end() < bar.bar_bytes) [[unlikely]] return S::BadArgument;
  mf::NvMemFifoGf100Bar binding;
  binding.bar = bar.bar;
  binding.block = bar.block;
  binding.block_address = bar.block_address;
  binding.block_aperture = A::Vram;
  binding.space = pdb.value();
  binding.space.big_page_64k = true;
  binding.bar_bytes = bar.bar_bytes;
  binding.halve = false;   // DEBUG_CYA = 0: nouveau's default (9.6, 19)
  if (bar.sync != nullptr) {
    // The block is a shadow of VRAM: fill it as the bind below will (MemoryAndFifo joins the block to the space with the limit of the
    // whole BAR), write it out, and only then let the bind write the binding register. The bind writes the same words into the shadow again.
    mf::NvMemFifoPdb joined = binding.space;
    joined.limit = bar.bar_bytes - 1;
    if (bar.bar_bytes < 0x1000 || !mf::nvmf_bind_instance_pdb(mchip.value(), bar.block, joined)) [[unlikely]] return S::BadArgument;
    if (!bar.sync->vram_written(bar.block_address, ConstByteView(bar.block.data(), 0x1000))) [[unlikely]] return S::Dead;
  }
  if (const S s = from_wait(mf::nvmf_gf100_bar_bind(mchip.value(), bar0, time, binding)); s != S::Ok) [[unlikely]] return s;
  return nv_turing_bar_tlb_flush(chip, bar0, time);
}

NvTuringMemStatus nv_turing_bar_unbind(const NvTuringChip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time, uint32_t bar) {
  if (chip.gsp_only()) [[unlikely]] return S::Unsupported;
  if (bar != 1 && bar != 2) [[unlikely]] return S::BadArgument;
  const Optional<mf::NvMemFifoChip> mchip = memfifo_chip(chip);
  if (!mchip.has_value()) [[unlikely]] return S::Unsupported;
  return from_wait(mf::nvmf_gf100_bar_unbind(mchip.value(), bar0, time, bar));
}

}  // namespace hardware::nv_turing
