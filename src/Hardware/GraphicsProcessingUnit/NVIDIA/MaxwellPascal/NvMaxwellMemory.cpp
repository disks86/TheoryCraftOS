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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellMemFifo.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellMmu.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellPoll.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoMmu.hpp"

namespace hardware::nv_maxwell {

using nv_memfifo::NvMemFifoAperture;
using nv_memfifo::NvMemFifoPdb;
using nv_memfifo::NvMemFifoTable;

namespace {

constexpr uint64_t k4K = 0x1000, k64K = 0x10000, k128K = 0x20000, k1M = 0x100000;
constexpr uint32_t kInstanceBlockBytes = 0x1000;
constexpr uint32_t kPraminWindow = 0x001700;

// The table handle is the address of the DmaBuffer element in the Hive that owns it: Hive elements never move until erased, and free_table
// checks Hive::contains() before it uses the value, so a stale or foreign handle is ignored instead of followed.
uint64_t handle_of(const driver::DmaBuffer* buffer) { return reinterpret_cast<uintptr_t>(buffer); }
const driver::DmaBuffer* buffer_of(uint64_t handle) { return reinterpret_cast<const driver::DmaBuffer*>(static_cast<uintptr_t>(handle)); }

bool power_of_two(uint64_t n) { return n != 0 && (n & (n - 1)) == 0; }

}  // namespace

// ---- system-memory tables ----

bool NvMaxwellSystemTables::allocate_table(uint64_t bytes, uint32_t align, NvMemFifoTable* out) {
  if (!out || bytes == 0 || !power_of_two(align)) [[unlikely]] return false;
  driver::DmaBuffer* buffer = buffers_.emplace();
  if (!buffer) [[unlikely]] return false;
  const uint64_t alignment = align < k4K ? k4K : align;
  const uint64_t limit = uint64_t{1} << limit_bits_;
  if (!buffer->allocate(allocator_, bytes, alignment, driver::DmaZone::Anywhere) || buffer->bus() > limit - buffer->size()) [[unlikely]] {
    buffers_.erase(buffer);
    return false;
  }
  out->address = buffer->bus();
  out->aperture = NvMemFifoAperture::SystemCoherent;
  out->view = buffer->view();
  out->handle = handle_of(buffer);
  return true;
}

void NvMaxwellSystemTables::free_table(const NvMemFifoTable& table) {
  const driver::DmaBuffer* buffer = buffer_of(table.handle);
  if (!buffers_.contains(buffer)) [[unlikely]] return;
  buffers_.erase(buffer);
}

void NvMaxwellSystemTables::tables_written() {
  ObjectCursor cursor;
  for (bool more = buffers_.first(&cursor); more; more = buffers_.next(&cursor)) buffers_.element(cursor)->clean();
}

// ---- the memory stage ----

NvMaxwellMemory::NvMaxwellMemory(allocators::IAllocator& allocator, driver::IRegisterSpace& bar0, driver::ITimeSource& time)
    : allocator_(allocator), bar0_(bar0), time_(time), vram_(allocator), tables_(allocator), bar1_(allocator, tables_), bar2_(allocator, tables_) {}

NvMaxwellStatus NvMaxwellMemory::start(const NvMaxwellChip& chip, const NvMaxwellFbInfo& fb, const NvMaxwellLtcInfo& ltc, uint64_t bar1_bytes,
                                       uint64_t bar2_bytes) {
  if (running_) [[unlikely]] return NvMaxwellStatus::InUse;
  if (chip.tegra || !fb.has_vram) [[unlikely]] return NvMaxwellStatus::Unsupported;
  // 9.1: a BAR space lies inside the 40-bit (Maxwell) or 49-bit (Pascal) space; PCI apertures are powers of two.
  if (!power_of_two(bar1_bytes) || !power_of_two(bar2_bytes) || bar1_bytes < k1M || bar2_bytes < k1M ||
      bar1_bytes > (uint64_t{1} << nvmaxwell_va_bits(chip)) || bar2_bytes > (uint64_t{1} << nvmaxwell_va_bits(chip))) [[unlikely]]
    return NvMaxwellStatus::BadArgument;
  chip_ = chip;
  report_ = NvMaxwellMemoryReport{};
  report_.bar1_bytes = bar1_bytes;
  report_.bar2_bytes = bar2_bytes;
  tables_.set_limit_bits(nvmaxwell_sysmem_bits(chip));
  const NvMaxwellStatus s = run(chip, fb, ltc);
  if (s != NvMaxwellStatus::Ok) [[unlikely]] {
    stop();
    return s;
  }
  running_ = true;
  return NvMaxwellStatus::Ok;
}

NvMaxwellStatus NvMaxwellMemory::run(const NvMaxwellChip& chip, const NvMaxwellFbInfo& fb, const NvMaxwellLtcInfo& ltc) {
  // 1. VRAM management over the detected heaps.
  nv_memfifo::NvMemFifoChip mf;
  NvMaxwellStatus s = nvmaxwell_memfifo_chip(chip, &mf);
  if (s != NvMaxwellStatus::Ok) [[unlikely]] return s;
  if (!vram_.initialize(mf, fb.vram)) [[unlikely]] return NvMaxwellStatus::BadArgument;
  vram_ready_ = true;
  vram_bytes_ = fb.vram.size;
  // What BAR1's linear view covers: all of VRAM, or on a mixed board (two heaps) the lower region up to the end of the lower heap (7.4 step
  // 2). The heap itself starts after the VGA reserve, but [0, start) is VRAM too: the firmware's console is there.
  vram_lower_bytes_ = fb.vram.heap_count == 2 ? fb.vram.heaps[0].start + fb.vram.heaps[0].bytes : fb.vram.size;

  // 2-4. Flush page, debug buffers, the MMU set-up of 7.4 steps 4-8.
  if (s = setup_mmu(); s != NvMaxwellStatus::Ok) [[unlikely]] return s;
  // 5. Compression tags and the LTC set-up (7.5 steps 2-3).
  if (s = setup_ltc(ltc); s != NvMaxwellStatus::Ok) [[unlikely]] return s;
  // 6. BAR1, then BAR2 (9.4).
  if (s = setup_bar(1, bar1_, report_.bar1_bytes, &report_.bar1_block); s != NvMaxwellStatus::Ok) [[unlikely]] return s;
  bar1_bound_ = true;
  if (s = setup_bar(2, bar2_, report_.bar2_bytes, &report_.bar2_block); s != NvMaxwellStatus::Ok) [[unlikely]] return s;
  bar2_bound_ = true;
  return NvMaxwellStatus::Ok;
}

NvMaxwellStatus NvMaxwellMemory::setup_mmu() {
  const bool gm107 = chip_.fb == NvMaxwellFb::Gm107;
  // 9.1: GM107/GM108 have one global big page size (nouveau's 128 KiB); GM200+ choose per space (the unit's spaces: 128 KiB on GM20x,
  // which keeps one tag line per big page, 9.2); Pascal per space with 64 KiB.
  report_.big_page = gm107 ? NvMaxwellBigPage::Global128K : NvMaxwellBigPage::PerSpace;
  report_.space_big_page_bytes = chip_.is_pascal() ? static_cast<uint32_t>(k64K) : static_cast<uint32_t>(k128K);

  // 7.4 step 4: a system page below 2^40 (0x100c10 holds address >> 8).
  if (!flush_page_.allocate(allocator_, k4K, k4K, driver::DmaZone::Anywhere)) [[unlikely]] return NvMaxwellStatus::OutOfMemory;
  if (flush_page_.bus() > (uint64_t{1} << 40) - k4K) [[unlikely]] return NvMaxwellStatus::OutOfMemory;
  report_.flush_page = flush_page_.bus();

  // 7.4 step 5: two buffers of the big page size in VRAM.
  const uint64_t debug_bytes = report_.space_big_page_bytes;
  const Optional<NvMaxwellVramBlock> write = allocate_vram(debug_bytes, k4K);
  if (!write.has_value()) [[unlikely]] return NvMaxwellStatus::OutOfMemory;
  report_.debug_write = write.value();
  const Optional<NvMaxwellVramBlock> read = allocate_vram(debug_bytes, k4K);
  if (!read.has_value()) [[unlikely]] return NvMaxwellStatus::OutOfMemory;
  report_.debug_read = read.value();

  NvMaxwellMmuSetup setup;
  setup.flush_page = report_.flush_page;
  setup.debug_write.aperture = NvMemFifoAperture::Vram;
  setup.debug_write.address = report_.debug_write.address;
  setup.debug_read.aperture = NvMemFifoAperture::Vram;
  setup.debug_read.address = report_.debug_read.address;
  setup.debug_bytes = debug_bytes;
  setup.big_page = report_.big_page;
  return nvmaxwell_fb_mmu_init(chip_, bar0_, setup);
}

NvMaxwellStatus NvMaxwellMemory::setup_ltc(const NvMaxwellLtcInfo& ltc) {
  // 7.5 step 2: GM107..GM206 keep their tags in VRAM; the Pascal dGPUs have no base rule (19): nvmaxwell_tag_plan says Unsupported and the
  // LTC runs without a tag store (compressed kinds fall back, 9.3).
  const uint32_t mmu_ctrl = bar0_.read32(reg::kFbMmuCtrl);
  if (NvMaxwellStatus r = nvmaxwell_check_read(mmu_ctrl); r != NvMaxwellStatus::Ok) [[unlikely]] return r;
  NvMaxwellTagPlan plan;
  const NvMaxwellStatus planned = nvmaxwell_tag_plan(chip_, ltc, vram_bytes_, mmu_ctrl, &plan);
  if (planned == NvMaxwellStatus::Unsupported) return nvmaxwell_ltc_init(chip_, bar0_, time_, ltc, nullptr, 0);
  if (planned != NvMaxwellStatus::Ok) [[unlikely]] return planned;
  if (plan.tag_lines == 0 || plan.size_bytes == 0) return nvmaxwell_ltc_init(chip_, bar0_, time_, ltc, nullptr, 0);
  const uint64_t alignment = plan.alignment < k4K ? k4K : plan.alignment;
  if (!power_of_two(alignment)) [[unlikely]] return NvMaxwellStatus::BadArgument;
  const Optional<NvMaxwellVramBlock> store = allocate_vram(plan.size_bytes, alignment);
  if (!store.has_value()) [[unlikely]] return NvMaxwellStatus::OutOfMemory;
  report_.tag_store = store.value();
  uint32_t base = 0;
  if (NvMaxwellStatus b = nvmaxwell_tag_base(plan, report_.tag_store.address, &base); b != NvMaxwellStatus::Ok) [[unlikely]] return b;
  if (NvMaxwellStatus i = nvmaxwell_ltc_init(chip_, bar0_, time_, ltc, &base, 0); i != NvMaxwellStatus::Ok) [[unlikely]] return i;
  report_.tag_base = base;
  report_.tag_lines = plan.tag_lines;
  return NvMaxwellStatus::Ok;
}

NvMaxwellStatus NvMaxwellMemory::setup_bar(uint32_t bar, NvMaxwellAddressSpace& space, uint64_t bytes, NvMaxwellVramBlock* block) {
  NvMaxwellSpaceSetup setup;
  setup.start = 0;
  setup.bytes = bytes;
  setup.mode = report_.big_page;
  setup.big_page_bytes = report_.space_big_page_bytes;
  NvMaxwellStatus s = space.initialize(chip_, setup);
  if (s != NvMaxwellStatus::Ok) [[unlikely]] return s;
  if (bar == 1) {
    // BAR1 keeps the firmware's linear view of VRAM (see the header): [0, n) -> VRAM [0, n), n = the aperture or the lower heap if smaller.
    const uint64_t lower = vram_lower_bytes_;
    const uint64_t identity = bytes < lower ? bytes : (lower & ~(k64K - 1));
    if (identity != 0) {
      NvMaxwellMapRequest map;
      map.va = 0;
      map.bytes = identity;
      map.aperture = NvMemFifoAperture::Vram;
      map.physical = 0;
      map.kind = 0;   // pitch
      if (s = space.map(map); s != NvMaxwellStatus::Ok) [[unlikely]] return s;
    }
    report_.bar1_identity_bytes = identity;
  } else {
    // BAR2: every table of the aperture now, so that instance memory is mapped without allocating.
    if (s = space.preallocate(0, bytes, 12); s != NvMaxwellStatus::Ok) [[unlikely]] return s;
  }
  const Optional<NvMaxwellVramBlock> instance = allocate_vram(kInstanceBlockBytes, k4K);
  if (!instance.has_value()) [[unlikely]] return NvMaxwellStatus::OutOfMemory;
  *block = instance.value();
  NvMemFifoPdb root;
  if (s = space.root(false, &root); s != NvMaxwellStatus::Ok) [[unlikely]] return s;
  if (s = write_instance_block(*block, root); s != NvMaxwellStatus::Ok) [[unlikely]] return s;
  return nvmaxwell_bar_bind(chip_, bar0_, time_, bar, block->address);
}

NvMaxwellStatus NvMaxwellMemory::write_instance_block(const NvMaxwellVramBlock& block, const NvMemFifoPdb& root) {
  // The block is built in a CPU copy (zero but for the root words of 9.1) and written whole, so nothing of an earlier user survives.
  uint8_t image[kInstanceBlockBytes] = {};
  const ByteView view(image, sizeof(image));
  const NvMaxwellStatus s = nvmaxwell_bind_instance(chip_, view, root, false);
  if (s != NvMaxwellStatus::Ok) [[unlikely]] return s;
  return write_vram_bytes(block.address, view);
}

NvMaxwellStatus NvMaxwellMemory::write_vram_bytes(uint64_t address, ConstByteView bytes) {
  if ((address & 3) != 0 || (bytes.size() & 3) != 0) [[unlikely]] return NvMaxwellStatus::BadArgument;
  if (NvMaxwellStatus r = nvmaxwell_check_read(bar0_.read32(kPraminWindow)); r != NvMaxwellStatus::Ok) [[unlikely]] return r;
  nv_memfifo::NvMemFifoChip mf;
  NvMaxwellStatus s = nvmaxwell_memfifo_chip(chip_, &mf);
  if (s != NvMaxwellStatus::Ok) [[unlikely]] return s;
  {
    nv_memfifo::NvMemFifoPramin window(mf, bar0_);
    for (uint64_t at = 0; at < bytes.size(); at += 4) {
      const uint32_t word = uint32_t{bytes[at]} | uint32_t{bytes[at + 1]} << 8 | uint32_t{bytes[at + 2]} << 16 | uint32_t{bytes[at + 3]} << 24;
      if (!window.write32(NvMemFifoAperture::Vram, address + at, word)) [[unlikely]] return NvMaxwellStatus::BadArgument;
    }
  }   // the window register is put back here
  return nvmaxwell_host_flush(bar0_, time_);
}

NvMaxwellStatus NvMaxwellMemory::read_vram32(uint64_t address, uint32_t* value) {
  if (!value || (address & 3) != 0) [[unlikely]] return NvMaxwellStatus::BadArgument;
  if (NvMaxwellStatus r = nvmaxwell_check_read(bar0_.read32(kPraminWindow)); r != NvMaxwellStatus::Ok) [[unlikely]] return r;
  nv_memfifo::NvMemFifoChip mf;
  const NvMaxwellStatus s = nvmaxwell_memfifo_chip(chip_, &mf);
  if (s != NvMaxwellStatus::Ok) [[unlikely]] return s;
  nv_memfifo::NvMemFifoPramin window(mf, bar0_);
  // VRAM content may be any value, all-ones included: only the window register above says whether the GPU is there.
  if (!window.read32(NvMemFifoAperture::Vram, address, value)) [[unlikely]] return NvMaxwellStatus::BadArgument;
  return NvMaxwellStatus::Ok;
}

NvMaxwellStatus NvMaxwellMemory::write_vram(uint64_t address, ArrayView<const uint32_t> words) {
  if ((address & 3) != 0) [[unlikely]] return NvMaxwellStatus::BadArgument;
  if (NvMaxwellStatus r = nvmaxwell_check_read(bar0_.read32(kPraminWindow)); r != NvMaxwellStatus::Ok) [[unlikely]] return r;
  nv_memfifo::NvMemFifoChip mf;
  NvMaxwellStatus s = nvmaxwell_memfifo_chip(chip_, &mf);
  if (s != NvMaxwellStatus::Ok) [[unlikely]] return s;
  {
    nv_memfifo::NvMemFifoPramin window(mf, bar0_);
    uint64_t at = address;
    for (uint32_t word : words) {
      if (!window.write32(NvMemFifoAperture::Vram, at, word)) [[unlikely]] return NvMaxwellStatus::BadArgument;
      at += 4;
    }
  }   // the window register is put back here
  return nvmaxwell_host_flush(bar0_, time_);
}

Optional<NvMaxwellVramBlock> NvMaxwellMemory::allocate_vram(uint64_t bytes, uint64_t alignment, bool compressed, bool scanout) {
  if (!vram_ready_ || bytes == 0 || !power_of_two(alignment)) [[unlikely]] return {};
  nv_memfifo::NvMemFifoVramRequest request;
  request.bytes = bytes;
  request.page_bytes = alignment < k4K ? k4K : alignment;
  request.compressed = compressed;
  request.scanout = scanout;
  const Optional<nv_memfifo::NvMemFifoVramBlock> got = vram_.allocate(request);
  if (!got.has_value()) return {};
  NvMaxwellVramBlock block;
  block.address = got.value().address;
  block.bytes = got.value().bytes;
  block.valid = true;
  return block;
}

void NvMaxwellMemory::release_vram(NvMaxwellVramBlock& block) {
  if (block.valid && vram_ready_) (void)vram_.release(block.address);
  block = NvMaxwellVramBlock{};
}

Optional<uint32_t> NvMaxwellMemory::gm107_debug_word(bool write) const {
  if (!running_ || chip_.fb != NvMaxwellFb::Gm107) return {};
  nv_memfifo::NvMemFifoDebugBuffer buffer;
  buffer.aperture = NvMemFifoAperture::Vram;
  buffer.address = write ? report_.debug_write.address : report_.debug_read.address;
  return nvmaxwell_gm107_debug_word(chip_, buffer);
}

void NvMaxwellMemory::stop() {
  const bool alive = !nvmaxwell_is_dead(bar0_.read32(reg::kPmcBoot0));
  // 9.4 step 3, in reverse order of the binds. A dead GPU gets no writes.
  if (bar2_bound_ && alive) (void)nvmaxwell_bar_unbind(chip_, bar0_, time_, 2);
  if (bar1_bound_ && alive) (void)nvmaxwell_bar_unbind(chip_, bar0_, time_, 1);
  bar2_bound_ = bar1_bound_ = false;
  bar2_.shutdown();
  bar1_.shutdown();
  tables_.trim();
  release_vram(report_.bar2_block);
  release_vram(report_.bar1_block);
  release_vram(report_.tag_store);
  release_vram(report_.debug_read);
  release_vram(report_.debug_write);
  flush_page_.release();
  vram_ready_ = false;
  running_ = false;
}

}  // namespace hardware::nv_maxwell
