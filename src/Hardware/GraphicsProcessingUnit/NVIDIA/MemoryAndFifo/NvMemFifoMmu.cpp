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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoMmu.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoBits.hpp"

namespace hardware::nv_memfifo {

namespace {

using A = NvMemFifoAperture;
using G = NvMemFifoGeneration;
using W = NvMemFifoWait;

constexpr uint64_t kTimeoutUs = 2'000'000;   // 6.3: every poll here is 2000 ms
constexpr uint64_t kIntervalUs = 10;

constexpr uint32_t kMmuCtrl = 0x100c80;          // GF100+: [23:16] PRI_FIFO_SPACE, bit 15 PRI_FIFO_EMPTY; NV50: VM flush
constexpr uint32_t kInvalidateVaddr = 0x100cb4;
constexpr uint32_t kInvalidatePdb = 0x100cb8;
constexpr uint32_t kInvalidateTrigger = 0x100cbc;
constexpr uint32_t kInvalidateUpperVaddr = 0x100ce8;
constexpr uint32_t kInvalidatePdbHigh = 0x100cec;
constexpr uint32_t kTu102InvalidatePdb = 0xb830a0;
constexpr uint32_t kTu102InvalidatePdbHigh = 0xb830a4;
constexpr uint32_t kTu102InvalidateTrigger = 0xb830b0;
constexpr uint32_t kNv50BarFlush = 0x00330c;
constexpr uint32_t kBarFlush = 0x070000;
constexpr uint32_t kXalFlush = 0x10f800;
constexpr uint32_t kXalFlushCompleted = 0x10f804;
constexpr uint32_t kBarBindStatus = 0x001710;
constexpr uint32_t kTu102BarBindStatus = 0xb80f50;
constexpr uint32_t kWindowNv50 = 0x001700;
constexpr uint32_t kWindowGh100 = 0x10fd40;
constexpr uint32_t kXalMaxOutstanding = 140;     // NV_XAL_EP_MEMOP_MAX_OUTSTANDING (6.2)

// TARGET codes of the PDB and the NV50-AD10x window: 0 VRAM, 2 coherent, 3 non-coherent.
Optional<uint32_t> target_code(A a) {
  switch (a) {
    case A::Vram: return uint32_t{0};
    case A::SystemCoherent: return uint32_t{2};
    case A::SystemNonCoherent: return uint32_t{3};
    case A::Peer: break;
  }
  return {};
}

bool nv50_family(const NvMemFifoChip& chip) { return chip.generation == G::Nv50 || chip.generation == G::G84; }

}  // namespace

const char* nvmf_wait_name(NvMemFifoWait wait) {
  switch (wait) {
    case W::Ok: return "ok";
    case W::Timeout: return "timeout";
    case W::BadArgument: return "bad argument";
    case W::Unsupported: return "unsupported";
    case W::NoDevice: return "no device";
  }
  return "unknown";
}

// ---- Instance block ----

Optional<uint32_t> nvmf_pdb_word(const NvMemFifoChip& chip, const NvMemFifoPdb& pdb) {
  if (chip.mmu != NvMemFifoMmuFormat::Gf100 && chip.mmu != NvMemFifoMmuFormat::Ver2) [[unlikely]] return {};
  const Optional<uint32_t> target = target_code(pdb.aperture);
  if (!target.has_value() || (pdb.address & 0xfff) != 0 || pdb.address >= (uint64_t{1} << 52)) [[unlikely]] return {};
  if (chip.tegra && pdb.aperture == A::Vram) [[unlikely]] return {};
  if (pdb.big_page_64k && !chip.big_page_per_instance) [[unlikely]] return {};
  if ((pdb.fault_replay_tex || pdb.fault_replay_gcc) && !chip.replayable_faults) [[unlikely]] return {};
  const bool ver2 = chip.mmu == NvMemFifoMmuFormat::Ver2;
  return target.value() | (uint32_t{pdb.volatile_} << 2) | (uint32_t{pdb.fault_replay_tex} << 4) | (uint32_t{pdb.fault_replay_gcc} << 5) |
         (uint32_t{ver2} << 10) | (uint32_t{pdb.big_page_64k} << 11) | (static_cast<uint32_t>(pdb.address) & 0xfffff000u);
}

bool nvmf_bind_instance_pdb(const NvMemFifoChip& chip, ByteView block, const NvMemFifoPdb& pdb) {
  const Optional<uint32_t> word = nvmf_pdb_word(chip, pdb);
  if (!word.has_value() || block.size() < 0x1000) [[unlikely]] return false;
  if (!chip.subcontexts && pdb.subcontext_mask != 1) [[unlikely]] return false;
  const uint32_t high = static_cast<uint32_t>(pdb.address >> 32);
  bool ok = nvmf_store32(block, kNvmfInstPdbLo, word.value()) && nvmf_store32(block, kNvmfInstPdbHi, high) &&
            nvmf_store32(block, kNvmfInstLimitLo, static_cast<uint32_t>(pdb.limit)) &&
            nvmf_store32(block, kNvmfInstLimitHi, static_cast<uint32_t>(pdb.limit >> 32));
  if (chip.subcontexts) {
    ok = ok && nvmf_store32(block, kNvmfInstAtsPasid, 0) && nvmf_store32(block, kNvmfInstSubctxValid, static_cast<uint32_t>(pdb.subcontext_mask)) &&
         nvmf_store32(block, kNvmfInstSubctxValid + 4, static_cast<uint32_t>(pdb.subcontext_mask >> 32));
    for (uint32_t i = 0; i < kNvmfSubcontexts && ok; ++i) {
      const bool valid = (pdb.subcontext_mask >> i) & 1;
      const uint64_t at = kNvmfInstSubctxPdb + 0x10 * i;
      // An invalid subcontext gets TARGET 1 ("invalid") in both words.
      ok = nvmf_store32(block, at, valid ? word.value() : 1) && nvmf_store32(block, at + 4, valid ? high : 1) && nvmf_store32(block, at + 8, 0);
    }
  }
  return ok;
}

bool nvmf_unbind_instance_pdb(ByteView block) {
  return nvmf_store32(block, kNvmfInstPdbLo, 0) && nvmf_store32(block, kNvmfInstLimitLo, 0);
}

// ---- TLB invalidation ----

NvMemFifoWait nvmf_nv50_tlb_flush(const NvMemFifoChip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time, uint32_t engine) {
  if (!nv50_family(chip)) [[unlikely]] return W::Unsupported;
  if (engine > 0xf) [[unlikely]] return W::BadArgument;
  bar0.write32(kMmuCtrl, (engine << 16) | 1);
  if (!bar0.poll32(kMmuCtrl, 1, 0, time, kTimeoutUs, kIntervalUs)) [[unlikely]] return W::Timeout;
  return W::Ok;
}

NvMemFifoInvalidate nvmf_invalidate_from_type(uint32_t type) {
  NvMemFifoInvalidate r;
  r.all_va = type & 1;
  r.all_pdb = (type >> 1) & 1;
  r.hub_only = (type >> 2) & 1;
  r.replay = static_cast<NvMemFifoReplay>((type >> 3) & 7);
  r.sys_membar = (type >> 6) & 1;
  r.ack = (type >> 7) & 3;
  r.cancel_client = (type >> 9) & 0x3f;
  r.cancel_gpc = (type >> 15) & 0x1f;
  r.cancel_hub = (type >> 20) & 1;
  r.use_pasid = (type >> 21) & 1;
  r.use_size = (type >> 22) & 1;
  r.prop_flush = (type >> 23) & 1;
  r.cache_level = (type >> 24) & 7;
  return r;
}

Optional<uint32_t> nvmf_invalidate_type(const NvMemFifoChip& chip, const NvMemFifoInvalidate& r) {
  if (chip.mmu != NvMemFifoMmuFormat::Gf100 && chip.mmu != NvMemFifoMmuFormat::Ver2) [[unlikely]] return {};
  if (static_cast<uint8_t>(r.replay) > 5 || r.ack > 2 || r.cancel_client > 0x3f || r.cancel_gpc > 0x1f || r.cache_level > 7) [[unlikely]] {
    return {};
  }
  const uint32_t type = uint32_t{r.all_va} | (uint32_t{r.all_pdb} << 1) | (uint32_t{r.hub_only} << 2) |
                        (uint32_t{static_cast<uint8_t>(r.replay)} << 3) | (uint32_t{r.sys_membar} << 6) | (uint32_t{r.ack} << 7) |
                        (uint32_t{r.cancel_client} << 9) | (uint32_t{r.cancel_gpc} << 15) | (uint32_t{r.cancel_hub} << 20) |
                        (uint32_t{r.use_pasid} << 21) | (uint32_t{r.use_size} << 22) | (uint32_t{r.prop_flush} << 23) |
                        (uint32_t{r.cache_level} << 24);
  if (!chip.at_least(G::Pascal) && (type & ~7u) != 0) [[unlikely]] return {};      // GF100-GM20x: ALL_VA, ALL_PDB, HUBTLB_ONLY
  if (!chip.at_least(G::Turing) && (type & (7u << 21)) != 0) [[unlikely]] return {};  // TU102+ fields
  return type;
}

NvMemFifoWait nvmf_tlb_invalidate(const NvMemFifoChip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time, NvMemFifoAperture aperture,
                                  uint64_t pdb, const NvMemFifoInvalidate& request) {
  if ((chip.mmu != NvMemFifoMmuFormat::Gf100 && chip.mmu != NvMemFifoMmuFormat::Ver2) || chip.gsp_only) [[unlikely]] return W::Unsupported;
  const Optional<uint32_t> type = nvmf_invalidate_type(chip, request);
  if (!type.has_value()) [[unlikely]] return W::BadArgument;
  const Optional<uint32_t> target = target_code(aperture);
  if (!request.all_pdb && (!target.has_value() || (pdb & 0xfff) != 0 || pdb >= (uint64_t{1} << 60))) [[unlikely]] return W::BadArgument;
  const uint64_t pdb_value = ((pdb >> 12) << 4) | (target.has_value() ? target.value() : 0);

  if (chip.at_least(G::Turing)) {
    if (!request.all_va || request.use_pasid || request.use_size) [[unlikely]] return W::BadArgument;
    if (!request.all_pdb) {
      // ADDR [31:4] = PD address >> 12; APERTURE bit 1: system memory.
      bar0.write32(kTu102InvalidatePdb, static_cast<uint32_t>((pdb >> 12) << 4) | (aperture == A::Vram ? 0u : 2u));
      bar0.write32(kTu102InvalidatePdbHigh, static_cast<uint32_t>(pdb >> 40) & 0xfffff);
    }
    bar0.write32(kTu102InvalidateTrigger, 0x80000000u | type.value());
    if (!bar0.poll32(kTu102InvalidateTrigger, 0x80000000u, 0, time, kTimeoutUs, kIntervalUs)) [[unlikely]] return W::Timeout;
    return W::Ok;
  }
  // GF100-GV100: room in the invalidate queue, the PDB, the trigger, then the queue empty.
  const bool room = driver::IRegisterSpace::poll(time, kTimeoutUs, kIntervalUs, [&] { return (bar0.read32(kMmuCtrl) & 0x00ff0000u) != 0; });
  if (!room) [[unlikely]] return W::Timeout;
  if (!request.all_pdb) {
    bar0.write32(kInvalidatePdb, static_cast<uint32_t>(pdb_value));
    if (chip.at_least(G::Pascal)) bar0.write32(kInvalidatePdbHigh, static_cast<uint32_t>(pdb_value >> 32));
  }
  if (!request.all_va) {
    bar0.write32(kInvalidateVaddr, static_cast<uint32_t>((request.va >> 12) << 4));
    bar0.write32(kInvalidateUpperVaddr, static_cast<uint32_t>(request.va >> 40) & 0xfffff);
  }
  bar0.write32(kInvalidateTrigger, 0x80000000u | type.value());
  if (!bar0.poll32(kMmuCtrl, 0x00008000u, 0x00008000u, time, kTimeoutUs, kIntervalUs)) [[unlikely]] return W::Timeout;
  return W::Ok;
}

// ---- PRAMIN ----

NvMemFifoPramin::NvMemFifoPramin(const NvMemFifoChip& chip, driver::IRegisterSpace& bar0) : chip_(chip), bar0_(bar0) {
  if (chip.at_least(G::Hopper)) window_register_ = kWindowGh100;
  else if (chip.at_least(G::Nv50)) window_register_ = kWindowNv50;
  if (window_register_ != 0) saved_ = current_ = bar0_.read32(window_register_);
}

Optional<uint32_t> NvMemFifoPramin::window_for(NvMemFifoAperture aperture, uint64_t address) {
  const uint64_t base = address & ~uint64_t{kNvmfPraminBytes - 1};   // nouveau keeps the window 1 MiB aligned
  if (window_register_ == kWindowGh100) {
    if (aperture != A::Vram || (base >> 16) > 0x3fffff) [[unlikely]] return {};
    return static_cast<uint32_t>(base >> 16);
  }
  const Optional<uint32_t> target = target_code(aperture);
  if (!target.has_value() || (base >> 16) > 0xffffff) [[unlikely]] return {};
  return static_cast<uint32_t>(base >> 16) | (target.value() << 24);
}

bool NvMemFifoPramin::read32(NvMemFifoAperture aperture, uint64_t address, uint32_t* value) {
  if ((address & 3) != 0 || !chip_.known()) [[unlikely]] return false;
  if (window_register_ == 0) {
    if (aperture != A::Vram || address >= kNvmfPraminBytes) [[unlikely]] return false;   // NV04-NV4x: instance memory directly
    *value = bar0_.read32(kNvmfPraminBase + address);
    return true;
  }
  const Optional<uint32_t> window = window_for(aperture, address);
  if (!window.has_value()) [[unlikely]] return false;
  if (window.value() != current_) {
    bar0_.write32(window_register_, window.value());
    current_ = window.value();
    moved_ = true;
  }
  *value = bar0_.read32(kNvmfPraminBase + (address & (kNvmfPraminBytes - 1)));
  return true;
}

bool NvMemFifoPramin::write32(NvMemFifoAperture aperture, uint64_t address, uint32_t value) {
  if ((address & 3) != 0 || !chip_.known()) [[unlikely]] return false;
  if (window_register_ == 0) {
    if (aperture != A::Vram || address >= kNvmfPraminBytes) [[unlikely]] return false;
    bar0_.write32(kNvmfPraminBase + address, value);
    return true;
  }
  const Optional<uint32_t> window = window_for(aperture, address);
  if (!window.has_value()) [[unlikely]] return false;
  if (window.value() != current_) {
    bar0_.write32(window_register_, window.value());
    current_ = window.value();
    moved_ = true;
  }
  bar0_.write32(kNvmfPraminBase + (address & (kNvmfPraminBytes - 1)), value);
  return true;
}

void NvMemFifoPramin::restore() {
  if (!moved_) return;
  bar0_.write32(window_register_, saved_);
  current_ = saved_;
  moved_ = false;
}

// ---- BAR flushes ----

NvMemFifoWait nvmf_bar_flush(const NvMemFifoChip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time) {
  if (!chip.at_least(G::Nv50)) [[unlikely]] return W::Unsupported;
  if (chip.at_least(G::Hopper)) {
    // Reading 0x10f800 starts a flush and returns its token; done when the completed token has passed it or the XAL is idle.
    const uint32_t start = bar0.read32(kXalFlush) & 0x7fffffffu;
    const bool done = driver::IRegisterSpace::poll(time, kTimeoutUs, kIntervalUs, [&] {
      const uint32_t completed = bar0.read32(kXalFlushCompleted);
      return ((start - (completed & 0x7fffffffu)) & 0x7fffffffu) > kXalMaxOutstanding || (completed & 0x80000000u) == 0;
    });
    return done ? W::Ok : W::Timeout;
  }
  const uint32_t reg = chip.generation == G::Nv50 ? kNv50BarFlush : kBarFlush;
  bar0.write32(reg, 1);
  if (!bar0.poll32(reg, 1u << 1, 0, time, kTimeoutUs, kIntervalUs)) [[unlikely]] return W::Timeout;
  return W::Ok;
}

NvMemFifoWait nvmf_bar_bind_wait(const NvMemFifoChip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time, uint32_t bar) {
  if (bar != 1 && bar != 2) [[unlikely]] return W::BadArgument;
  if (!chip.at_least(G::Fermi) || chip.gsp_only) [[unlikely]] return W::Unsupported;
  if (chip.chipset < 0x117) {
    const NvMemFifoWait first = nvmf_bar_flush(chip, bar0, time);
    if (first != W::Ok) [[unlikely]] return first;
    return nvmf_bar_flush(chip, bar0, time);
  }
  const uint32_t reg = chip.at_least(G::Turing) ? kTu102BarBindStatus : kBarBindStatus;
  const uint32_t mask = bar == 1 ? 0x3u : 0xcu;
  if (!bar0.poll32(reg, mask, 0, time, kTimeoutUs, kIntervalUs)) [[unlikely]] return W::Timeout;
  return W::Ok;
}

}  // namespace hardware::nv_memfifo
