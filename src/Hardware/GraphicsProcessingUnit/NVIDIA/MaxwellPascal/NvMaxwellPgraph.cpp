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


#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellPgraph.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalconChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellMmu.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellRegisters.hpp"

namespace hardware::nv_maxwell {

namespace {

constexpr uint64_t k4K = 0x1000;

constexpr uint64_t round_up(uint64_t value, uint64_t align) { return (value + align - 1) & ~(align - 1); }

}  // namespace

NvMaxwellPgraph::NvMaxwellPgraph(allocators::IAllocator& allocator, NvMaxwellMemory& memory, driver::IRegisterSpace& bar0,
                                 driver::ITimeSource& time)
    : allocator_(allocator), memory_(memory), bar0_(bar0), time_(time), space_(allocator, memory.system_tables()) {}

bool NvMaxwellPgraph::alive() const { return !nvmaxwell_is_dead(bar0_.read32(reg::kPmcBoot0)); }

NvMaxwellStatus NvMaxwellPgraph::start(const NvMaxwellChip& chip, const NvMaxwellPgraphSetup& setup, NvMaxwellPgraphKept& kept) {
  if (running_) return NvMaxwellStatus::Ok;
  if (chip.tegra || !memory_.running()) [[unlikely]] return NvMaxwellStatus::Unsupported;
  chip_ = chip;
  report_ = NvMaxwellPgraphReport{};
  nouveau_ = nvmaxwell_ctxsw_firmware(chip) == NvMaxwellCtxswFirmware::Nouveau;
  // A kept state of another chip (a board swapped while suspended) or another firmware is of no use.
  if (kept.chipset != chip.chipset || kept.nouveau_firmware != nouveau_) {
    kept.forget();
    kept.chipset = chip.chipset;
    kept.nouveau_firmware = nouveau_;
  }
  if (!kept.zbc.has_value()) kept.zbc.emplace(chip);
  const NvMaxwellStatus s = run(setup, kept);
  if (s != NvMaxwellStatus::Ok) [[unlikely]] {
    stop();
    return s;
  }
  running_ = true;
  return NvMaxwellStatus::Ok;
}

NvMaxwellStatus NvMaxwellPgraph::run(const NvMaxwellPgraphSetup& setup, NvMaxwellPgraphKept& kept) {
  const bool needs_vbios = chip_.gr == NvMaxwellGr::Gm107 || chip_.gr == NvMaxwellGr::Gm200;
  if (needs_vbios && (!setup.rom || !setup.bit)) [[unlikely]] return NvMaxwellStatus::BadArgument;
  if (!nouveau_ && !setup.boot) [[unlikely]] return NvMaxwellStatus::BadArgument;

  // 1. 7.8 "Read once".
  NvMaxwellStatus s = nvmaxwell_gr_read_topology(chip_, bar0_, &topology_);
  if (s != NvMaxwellStatus::Ok) [[unlikely]] return s;
  // 2. The firmware, read before the first write so that a board without it is left as it was.
  if (s = read_firmware(setup); s != NvMaxwellStatus::Ok) [[unlikely]] return s;

  // 3. 7.9 steps 1-23.
  NvMaxwellGrInitInputs in;
  in.topology = &topology_;
  in.scratch = &scratch_;
  in.zbc = &kept.zbc.value();
  in.gr_engine = setup.gr_engine;
  in.nonctx = lists_.value().nonctx.view();
  in.gm107_debug_write = memory_.gm107_debug_word(true);
  in.gm107_debug_read = memory_.gm107_debug_word(false);
  if (needs_vbios) {
    in.rom = setup.rom;
    in.bit = setup.bit;
    in.scripts = setup.scripts;
  }
  in.nouveau_firmware = nouveau_;
  if (s = nvmaxwell_gr_init(chip_, bar0_, time_, in, &report_.init); s != NvMaxwellStatus::Ok) [[unlikely]] return s;

  // 4. 7.10 "Start" (step 24 of 7.9).
  if (s = start_falcons(setup); s != NvMaxwellStatus::Ok) [[unlikely]] return s;

  // 5. The generation channel's memory (11.2, 7.10 golden step 2).
  if (s = memory_for_golden(); s != NvMaxwellStatus::Ok) [[unlikely]] return s;

  // 6. The golden image, unless a resume kept one of this size.
  return golden(kept);
}

NvMaxwellStatus NvMaxwellPgraph::read_firmware(const NvMaxwellPgraphSetup& setup) {
  gr_engine_ = setup.gr_engine;
  images_.emplace(allocator_);
  lists_.emplace(allocator_);
  if (nouveau_) return nvmaxwell_gr_read_firmware(chip_, setup.firmware, images_.value());
  return nvmaxwell_load_gr_lists(chip_, setup.firmware, allocator_, lists_.value());
}

NvMaxwellStatus NvMaxwellPgraph::start_falcons(const NvMaxwellPgraphSetup& setup) {
  nv_falcon::NvFalconChip falcon_chip;
  if (!nv_falcon_chip(chip_.chipset, &falcon_chip)) [[unlikely]] return NvMaxwellStatus::Unsupported;
  nv_falcon::NvFalconConfig fecs_config, gpccs_config;
  if (nv_falcon_config(falcon_chip, nv_falcon::NvFalconEngine::Fecs, {}, &fecs_config) != nv_falcon::NvFalconStatus::Ok ||
      nv_falcon_config(falcon_chip, nv_falcon::NvFalconEngine::Gpccs, {}, &gpccs_config) != nv_falcon::NvFalconStatus::Ok) [[unlikely]]
    return NvMaxwellStatus::Unsupported;
  gr_.reset();
  fecs_.emplace(bar0_, time_, fecs_config);
  gpccs_.emplace(bar0_, time_, gpccs_config);
  gr_.emplace(fecs_.value(), gpccs_.value(), falcon_chip);
  bool acr_done = false;
  if (nvmaxwell_acr_boots_fecs(chip_)) {
    // 7.10 "Start" step 1: SEC2's BOOTSTRAP_FALCON on GP102..GP108; on GM200..GP100 the HS load already started them (8.6 step 5).
    const NvMaxwellStatus s = setup.boot->boot_gr();
    if (s != NvMaxwellStatus::Ok) [[unlikely]] return s;
    acr_done = true;
    report_.acr_booted = true;
  }
  return nvmaxwell_gr_start(chip_, gr_.value(), images_.value(), acr_done, &report_.start);
}

NvMaxwellStatus NvMaxwellPgraph::allocate(Block& block, uint64_t bytes, uint64_t va_align) {
  const uint64_t mapped = round_up(bytes, k4K);
  uint64_t va = round_up(next_va_, va_align < k4K ? k4K : va_align);
  // The block and the guard page after it must fit in the space.
  if (bytes == 0 || va > kNvMaxwellGrSpaceBytes - k4K || mapped > kNvMaxwellGrSpaceBytes - k4K - va) [[unlikely]]
    return NvMaxwellStatus::OutOfMemory;
  const uint64_t limit = uint64_t{1} << nvmaxwell_sysmem_bits(chip_);
  if (!block.buffer.allocate(allocator_, mapped, k4K, driver::DmaZone::Anywhere) || block.buffer.bus() > limit - block.buffer.size())
      [[unlikely]] {
    block.buffer.release();
    return NvMaxwellStatus::OutOfMemory;
  }
  NvMaxwellMapRequest map;
  map.va = va;
  map.bytes = mapped;
  map.aperture = nv_memfifo::NvMemFifoAperture::SystemCoherent;
  map.physical = block.buffer.bus();
  map.page_shift = 12;
  map.kind = 0;                        // pitch: FECS and the units address bytes
  map.attributes.privileged = true;    // 11.2: privileged mappings
  const NvMaxwellStatus s = space_.map(map);
  if (s != NvMaxwellStatus::Ok) [[unlikely]] {
    block.buffer.release();
    return s;
  }
  block.va = va;
  block.mapped = mapped;
  mapped_any_ = true;
  next_va_ = va + mapped + k4K;
  return NvMaxwellStatus::Ok;
}

NvMaxwellStatus NvMaxwellPgraph::memory_for_golden() {
  NvMaxwellStatus s = nvmaxwell_gr_buffer_sizes(chip_, topology_, &report_.sizes);
  if (s != NvMaxwellStatus::Ok) [[unlikely]] return s;
  const uint32_t context_size = report_.start.context_size;
  if (context_size == 0) [[unlikely]] return NvMaxwellStatus::FirmwareError;   // FECS reported no image size (7.10 step 6)

  NvMaxwellSpaceSetup setup;
  setup.start = 0;
  setup.bytes = kNvMaxwellGrSpaceBytes;
  setup.mode = memory_.report().big_page;
  setup.big_page_bytes = memory_.report().space_big_page_bytes;
  if (s = space_.initialize(chip_, setup); s != NvMaxwellStatus::Ok) [[unlikely]] return s;
  next_va_ = kNvMaxwellGrFirstVa;
  if (s = allocate(page_pool_, report_.sizes.page_pool, kGrPagePoolAlign); s != NvMaxwellStatus::Ok) [[unlikely]] return s;
  if (s = allocate(bundle_, report_.sizes.bundle, kGrBundleAlign); s != NvMaxwellStatus::Ok) [[unlikely]] return s;
  if (s = allocate(attrib_, report_.sizes.attrib, kGrAttribAlign); s != NvMaxwellStatus::Ok) [[unlikely]] return s;
  if (s = allocate(context_, uint64_t{kGrGoldenReserved} + context_size, k4K); s != NvMaxwellStatus::Ok) [[unlikely]] return s;
  report_.buffers = {page_pool_.va, bundle_.va, attrib_.va};
  report_.context_va = context_.va;

  // The instance block: zero but for the root words of 9.1 (the context pointer is the golden generation's).
  const uint64_t limit = uint64_t{1} << 40;   // the instance word holds address >> 12 in bits 27:0
  if (!instance_.allocate(allocator_, k4K, k4K, driver::DmaZone::Anywhere) || instance_.bus() > limit - k4K) [[unlikely]] {
    instance_.release();
    return NvMaxwellStatus::OutOfMemory;
  }
  nv_memfifo::NvMemFifoPdb root;
  if (s = space_.root(false, &root); s != NvMaxwellStatus::Ok) [[unlikely]] return s;
  if (s = nvmaxwell_bind_instance(chip_, instance_.view(), root, false); s != NvMaxwellStatus::Ok) [[unlikely]] return s;
  memory_.system_tables().tables_written();
  report_.instance_bus = instance_.bus();
  // The space is new, but its PDB may name memory an earlier space used: nothing stale may stay in the TLB (9.4).
  return space_.invalidate(bar0_, time_, false);
}

NvMaxwellStatus NvMaxwellPgraph::golden(NvMaxwellPgraphKept& kept) {
  const uint32_t context_size = report_.start.context_size;
  if (kept.golden.size() != 0 && kept.context_size == context_size) {
    // 15: the image kept in system memory over the suspend is the one every new context copies.
    report_.golden_kept = true;
    return NvMaxwellStatus::Ok;
  }
  kept.golden.clear();
  kept.context_size = 0;
  NvMaxwellGoldenInputs in;
  in.topology = &topology_;
  in.scratch = &scratch_;
  in.gr_engine = gr_engine_;
  in.context_size = context_size;
  in.nouveau_firmware = nouveau_;
  in.ctx = lists_.value().ctx.view();
  in.bundles = lists_.value().bundles.view();
  in.methods = lists_.value().methods.view();
  NvMaxwellGoldenMemory mem;
  mem.instance = instance_.view();
  mem.instance_address = instance_.bus();
  mem.instance_target = kNvMaxwellInstanceTargetCoherent;
  mem.context = context_.buffer.view();
  mem.context_va = context_.va;
  mem.buffers = report_.buffers;
  const NvMaxwellStatus s = nvmaxwell_gr_golden(chip_, bar0_, time_, gr_.value(), in, mem, kept.golden, &report_.golden);
  if (s != NvMaxwellStatus::Ok) [[unlikely]] {
    kept.golden.clear();
    return s;
  }
  kept.context_size = context_size;
  ++kept.golden_runs;
  return NvMaxwellStatus::Ok;
}

NvMaxwellStatus NvMaxwellPgraph::service(INvMaxwellGrEvents* events, NvMaxwellGrReport* report) {
  if (!running_ || !report) [[unlikely]] return NvMaxwellStatus::BadArgument;
  nvmaxwell_gr_intr(chip_, topology_, nouveau_, bar0_, events, report);
  return report->read;
}

void NvMaxwellPgraph::release_memory() {
  const bool live = alive();
  Block* const blocks[] = {&page_pool_, &bundle_, &attrib_, &context_};
  for (Block* block : blocks) {
    if (block->mapped != 0 && space_.ready()) (void)space_.unmap(block->va, block->mapped);
    block->buffer.release();
    block->va = block->mapped = 0;
  }
  // Nothing the GPU may still have cached points at the buffers once they are freed.
  if (mapped_any_ && live && space_.ready()) (void)space_.invalidate(bar0_, time_, false);
  mapped_any_ = false;
  instance_.release();
  space_.shutdown();
  memory_.system_tables().trim();
  next_va_ = 0;
}

void NvMaxwellPgraph::stop() {
  release_memory();
  gr_.reset();
  fecs_.reset();
  gpccs_.reset();
  images_.reset();
  lists_.reset();
  running_ = false;
}

}  // namespace hardware::nv_maxwell
