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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellMmu.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellLtc.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellMemFifo.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellPoll.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellRegisters.hpp"

namespace hardware::nv_maxwell {
namespace {

using nv_memfifo::NvMemFifoAperture;
using nv_memfifo::NvMemFifoInvalidate;
using nv_memfifo::NvMemFifoPdb;

constexpr uint32_t k64K = 0x10000, k128K = 0x20000;
constexpr uint32_t kBarBlockValid = 0x80000000u;
constexpr uint64_t kBit40 = uint64_t{1} << 40;

bool is_gm107(const NvMaxwellChip& chip) { return chip.id == NvMaxwellChipId::Gm107 || chip.id == NvMaxwellChipId::Gm108; }

// The invalidate through MemoryAndFifo, preceded by the host flush of 9.4 step 1; a dead read during a wait is reported as such.
NvMaxwellStatus invalidate(const NvMaxwellChip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time, NvMemFifoAperture aperture,
                           uint64_t pdb, const NvMemFifoInvalidate& request) {
  nv_memfifo::NvMemFifoChip mf;
  const NvMaxwellStatus described = nvmaxwell_memfifo_chip(chip, &mf);
  if (described != NvMaxwellStatus::Ok) [[unlikely]] return described;
  if (!request.all_pdb) {
    if (aperture == NvMemFifoAperture::Peer || (chip.tegra && aperture == NvMemFifoAperture::Vram)) [[unlikely]] return NvMaxwellStatus::BadArgument;
    if ((pdb & 0xfff) != 0 || pdb >= (uint64_t{1} << nvmaxwell_sysmem_bits(chip))) [[unlikely]] return NvMaxwellStatus::BadArgument;
  }
  const NvMaxwellStatus flushed = nvmaxwell_host_flush(bar0, time);
  if (flushed != NvMaxwellStatus::Ok) [[unlikely]] return flushed;
  NvMaxwellReadWatch watch(bar0);
  const NvMaxwellStatus result = nvmaxwell_from_wait(nv_memfifo::nvmf_tlb_invalidate(mf, watch, time, aperture, pdb, request));
  if (result != NvMaxwellStatus::Ok && watch.bad_read() != NvMaxwellStatus::Ok) [[unlikely]] return watch.bad_read();
  return result;
}

NvMaxwellStatus bar_registers(const NvMaxwellChip& chip, uint32_t bar, uint32_t* block, uint32_t* pending) {
  if (bar == 1) {
    *block = reg::kBar1Block;
    *pending = 0x3;
    return NvMaxwellStatus::Ok;
  }
  if (bar != 2) [[unlikely]] return NvMaxwellStatus::BadArgument;
  if (chip.bar == NvMaxwellBar::Gm20b) [[unlikely]] return NvMaxwellStatus::Unsupported;   // BAR1 only (9.4)
  *block = reg::kBar2Block;
  *pending = 0xc;
  return NvMaxwellStatus::Ok;
}

}  // namespace

NvMaxwellStatus nvmaxwell_space_config(const NvMaxwellChip& chip, uint64_t start, uint64_t bytes, uint32_t big_page_bytes,
                                       nv_memfifo::NvMemFifoSpaceConfig* out) {
  if (!out) [[unlikely]] return NvMaxwellStatus::BadArgument;
  const uint64_t limit = uint64_t{1} << nvmaxwell_va_bits(chip);
  if ((start & 0xfff) != 0 || bytes == 0 || (bytes & 0xfff) != 0 || start >= limit || bytes > limit - start) [[unlikely]]
    return NvMaxwellStatus::BadArgument;
  if (chip.is_pascal() ? big_page_bytes != k64K : (big_page_bytes != k64K && big_page_bytes != k128K)) [[unlikely]]
    return NvMaxwellStatus::BadArgument;
  nv_memfifo::NvMemFifoSpaceConfig config;
  config.start = start;
  config.bytes = bytes;
  config.big_page_bytes = big_page_bytes;
  *out = config;
  return NvMaxwellStatus::Ok;
}

ArrayView<const uint8_t> nvmaxwell_kind_table(const NvMaxwellChip& chip) {
  return is_gm107(chip) ? ArrayView<const uint8_t>(kNvMaxwellKindsGm107, 256) : ArrayView<const uint8_t>(kNvMaxwellKindsGm200, 256);
}

NvMaxwellStatus nvmaxwell_choose_kind(const NvMaxwellChip& chip, uint8_t kind, NvMemFifoAperture aperture, uint8_t page_shift, bool tags,
                                      NvMaxwellKindChoice* out) {
  if (!out) [[unlikely]] return NvMaxwellStatus::BadArgument;
  const uint8_t entry = nvmaxwell_kind_table(chip)[kind];
  if (entry == kNvMaxwellKindInvalid) [[unlikely]] return NvMaxwellStatus::BadArgument;
  const bool memory_ok = chip.tegra ? (aperture != NvMemFifoAperture::Peer && aperture != NvMemFifoAperture::Vram) : aperture == NvMemFifoAperture::Vram;
  const bool keep = entry != kind && nvmaxwell_compression_supported(chip) && tags && page_shift >= 16 && memory_ok;
  out->compressed = keep;
  out->kind = keep ? kind : entry;
  return NvMaxwellStatus::Ok;
}

NvMaxwellStatus nvmaxwell_instance_pdb(const NvMaxwellChip& chip, const NvMemFifoPdb& root, bool replayable, NvMemFifoPdb* out) {
  if (!out) [[unlikely]] return NvMaxwellStatus::BadArgument;
  if (root.aperture == NvMemFifoAperture::Peer || (chip.tegra && root.aperture == NvMemFifoAperture::Vram)) [[unlikely]]
    return NvMaxwellStatus::BadArgument;
  if ((root.address & 0xfff) != 0 || root.address >= (uint64_t{1} << nvmaxwell_sysmem_bits(chip))) [[unlikely]] return NvMaxwellStatus::BadArgument;
  if (is_gm107(chip) && root.big_page_64k) [[unlikely]] return NvMaxwellStatus::BadArgument;   // a global size on GK104-style MMUs
  if (chip.is_pascal() && !root.big_page_64k) [[unlikely]] return NvMaxwellStatus::BadArgument;  // Pascal: 64 KiB always (9.1)
  if (replayable && !chip.is_pascal()) [[unlikely]] return NvMaxwellStatus::BadArgument;
  if (root.limit == 0 || root.limit >= (uint64_t{1} << nvmaxwell_va_bits(chip))) [[unlikely]] return NvMaxwellStatus::BadArgument;
  NvMemFifoPdb pdb = root;
  pdb.volatile_ = root.aperture == NvMemFifoAperture::SystemCoherent;
  pdb.fault_replay_tex = replayable;
  pdb.fault_replay_gcc = replayable;
  pdb.subcontext_mask = 1;
  *out = pdb;
  return NvMaxwellStatus::Ok;
}

NvMaxwellStatus nvmaxwell_pdb_word(const NvMaxwellChip& chip, const NvMemFifoPdb& root, bool replayable, uint32_t* out) {
  if (!out) [[unlikely]] return NvMaxwellStatus::BadArgument;
  NvMemFifoPdb pdb;
  const NvMaxwellStatus checked = nvmaxwell_instance_pdb(chip, root, replayable, &pdb);
  if (checked != NvMaxwellStatus::Ok) [[unlikely]] return checked;
  nv_memfifo::NvMemFifoChip mf;
  const NvMaxwellStatus described = nvmaxwell_memfifo_chip(chip, &mf);
  if (described != NvMaxwellStatus::Ok) [[unlikely]] return described;
  const Optional<uint32_t> word = nv_memfifo::nvmf_pdb_word(mf, pdb);
  if (!word.has_value()) [[unlikely]] return NvMaxwellStatus::BadArgument;
  *out = word.value();
  return NvMaxwellStatus::Ok;
}

NvMaxwellStatus nvmaxwell_bind_instance(const NvMaxwellChip& chip, ByteView block, const NvMemFifoPdb& root, bool replayable) {
  NvMemFifoPdb pdb;
  const NvMaxwellStatus checked = nvmaxwell_instance_pdb(chip, root, replayable, &pdb);
  if (checked != NvMaxwellStatus::Ok) [[unlikely]] return checked;
  nv_memfifo::NvMemFifoChip mf;
  const NvMaxwellStatus described = nvmaxwell_memfifo_chip(chip, &mf);
  if (described != NvMaxwellStatus::Ok) [[unlikely]] return described;
  if (!nv_memfifo::nvmf_bind_instance_pdb(mf, block, pdb)) [[unlikely]] return NvMaxwellStatus::BadArgument;
  return NvMaxwellStatus::Ok;
}

NvMaxwellStatus nvmaxwell_tlb_invalidate(const NvMaxwellChip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time,
                                         NvMemFifoAperture aperture, uint64_t pdb, NvMaxwellInvalidateScope scope) {
  NvMemFifoInvalidate request;   // PAGE_ALL
  request.all_va = true;
  request.hub_only = scope == NvMaxwellInvalidateScope::BarSpace;
  request.all_pdb = scope == NvMaxwellInvalidateScope::All;
  return invalidate(chip, bar0, time, aperture, pdb, request);
}

NvMaxwellStatus nvmaxwell_fault_replay(const NvMaxwellChip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time, NvMaxwellReplay replay) {
  if (!chip.is_pascal()) [[unlikely]] return NvMaxwellStatus::Unsupported;
  NvMemFifoInvalidate request;
  request.all_va = true;
  request.all_pdb = true;
  request.replay = replay == NvMaxwellReplay::Start ? nv_memfifo::NvMemFifoReplay::Start : nv_memfifo::NvMemFifoReplay::CancelGlobal;
  return invalidate(chip, bar0, time, NvMemFifoAperture::Vram, 0, request);
}

NvMaxwellStatus nvmaxwell_fault_cancel(const NvMaxwellChip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time, uint32_t client,
                                       uint32_t gpc, bool hub_client) {
  if (!chip.is_pascal()) [[unlikely]] return NvMaxwellStatus::Unsupported;
  if (client > 0x3f || gpc > 0x1f) [[unlikely]] return NvMaxwellStatus::BadArgument;
  NvMemFifoInvalidate request;
  request.all_va = true;
  request.all_pdb = true;
  request.replay = nv_memfifo::NvMemFifoReplay::CancelTargeted;
  request.cancel_client = static_cast<uint8_t>(client);
  request.cancel_gpc = static_cast<uint8_t>(gpc);
  request.cancel_hub = hub_client;
  return invalidate(chip, bar0, time, NvMemFifoAperture::Vram, 0, request);
}

NvMaxwellStatus nvmaxwell_bar_block_word(uint64_t instance, uint32_t* out) {
  if (!out || (instance & 0xfff) != 0 || instance >= kBit40) [[unlikely]] return NvMaxwellStatus::BadArgument;
  *out = kBarBlockValid | static_cast<uint32_t>(instance >> 12);
  return NvMaxwellStatus::Ok;
}

NvMaxwellStatus nvmaxwell_bar_bind(const NvMaxwellChip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time, uint32_t bar,
                                   uint64_t instance) {
  uint32_t block = 0, pending = 0, word = 0;
  const NvMaxwellStatus which = bar_registers(chip, bar, &block, &pending);
  if (which != NvMaxwellStatus::Ok) [[unlikely]] return which;
  const NvMaxwellStatus encoded = nvmaxwell_bar_block_word(instance, &word);
  if (encoded != NvMaxwellStatus::Ok) [[unlikely]] return encoded;
  bar0.write32(block, word);
  return nvmaxwell_poll(bar0, time, reg::kBarBindStatus, pending, 0);
}

NvMaxwellStatus nvmaxwell_bar_unbind(const NvMaxwellChip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time, uint32_t bar) {
  uint32_t block = 0, pending = 0;
  const NvMaxwellStatus which = bar_registers(chip, bar, &block, &pending);
  if (which != NvMaxwellStatus::Ok) [[unlikely]] return which;
  bar0.write32(block, 0);
  return nvmaxwell_poll(bar0, time, reg::kBarBindStatus, pending, 0);
}

NvMaxwellStatus nvmaxwell_bar_setup(const NvMaxwellChip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time, uint32_t bar,
                                    ByteView block, uint64_t instance, const NvMemFifoPdb& root) {
  uint32_t block_register = 0, pending = 0, word = 0;
  const NvMaxwellStatus which = bar_registers(chip, bar, &block_register, &pending);
  if (which != NvMaxwellStatus::Ok) [[unlikely]] return which;
  const NvMaxwellStatus encoded = nvmaxwell_bar_block_word(instance, &word);
  if (encoded != NvMaxwellStatus::Ok) [[unlikely]] return encoded;
  const NvMaxwellStatus joined = nvmaxwell_bind_instance(chip, block, root, false);
  if (joined != NvMaxwellStatus::Ok) [[unlikely]] return joined;
  // Section 6: instance blocks written by the CPU are flushed before the GPU is told to use them.
  const NvMaxwellStatus flushed = nvmaxwell_host_flush(bar0, time);
  if (flushed != NvMaxwellStatus::Ok) [[unlikely]] return flushed;
  return nvmaxwell_bar_bind(chip, bar0, time, bar, instance);
}

NvMaxwellStatus nvmaxwell_bar_fault_recover(driver::IRegisterSpace& bar0) {
  const uint32_t value = bar0.read32(reg::kBarFaultFlush);
  const NvMaxwellStatus read = nvmaxwell_check_read(value);
  if (read != NvMaxwellStatus::Ok) [[unlikely]] return read;
  bar0.write32(reg::kBarFaultFlush, value);
  return NvMaxwellStatus::Ok;
}

}  // namespace hardware::nv_maxwell
