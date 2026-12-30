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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringGspHost.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoFence.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoPush.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringCommands.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringKinds.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringMethods.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringPushGroup.hpp"

namespace hardware::nv_turing {

namespace mf = nv_memfifo;
namespace gsp = nv_gsp;
using A = mf::NvMemFifoAperture;
using F = NvTuringFifoStatus;
using M = NvTuringMemStatus;
using Step = NvTuringGspHostStep;
using Kind = gsp::NvGspEngineKind;

namespace {

constexpr uint64_t kPage = 0x1000;
constexpr uint64_t kVaStart = 0x100000;               // kernel-space addresses below are never handed out: 0 means "not mapped"
constexpr uint64_t kVaBytes = uint64_t{1} << 40;      // GPFIFO and push addresses must stay below 2^40 (10.2, 10.4)
constexpr uint32_t kFenceWords = 32;                  // room the kernel's fence takes after a segment (10.10: at most 9 words)
constexpr uint32_t kSetObjectWords = 8;               // the video channel's first segment (13.2)
constexpr uint64_t kIdleUs = 2'000'000;               // 6: 2 s
constexpr uint64_t kPollUs = 10;
constexpr uint32_t kAllOnes = 0xffffffffu;

class Guard {
 public:
  explicit Guard(kernel::Mutex& m) : m_(m) { m_.lock(); }
  ~Guard() { m_.unlock(); }
  Guard(const Guard&) = delete;
  Guard& operator=(const Guard&) = delete;

 private:
  kernel::Mutex& m_;
};

constexpr uint64_t round_page(uint64_t bytes) { return (bytes + kPage - 1) & ~(kPage - 1); }

// The one place the host sees system memory as 32-bit words (the GPFIFO ring and the push buffer, which the GPU reads as words): a
// DmaBuffer is at least cache-line aligned and its size a multiple of the line, so the words are aligned and whole; the view lives as
// long as the buffer.
ArrayView<uint32_t> words_of(const driver::DmaBuffer& buffer) {
  return ArrayView<uint32_t>(reinterpret_cast<uint32_t*>(buffer.view().data()), buffer.size() / 4);
}

F from_wait(mf::NvMemFifoWait wait) {
  switch (wait) {
    case mf::NvMemFifoWait::Ok: return F::Ok;
    case mf::NvMemFifoWait::Timeout: return F::Timeout;
    case mf::NvMemFifoWait::BadArgument: return F::BadArgument;
    case mf::NvMemFifoWait::Unsupported: return F::Unsupported;
    case mf::NvMemFifoWait::NoDevice: return F::Dead;
  }
  return F::Failed;
}

bool falcon(Kind kind) { return kind == Kind::Nvdec || kind == Kind::Nvenc || kind == Kind::Nvjpg || kind == Kind::Ofa; }

void store(uint64_t& word, uint64_t value) { __atomic_store_n(&word, value, __ATOMIC_RELEASE); }

// The page shift of a page size GspRm asks for (4 KiB, 64 KiB, 2 MiB: nv_gsp_gr_page_size); 0 for any other.
uint8_t page_shift_of(uint64_t page_size) {
  if (page_size == kPage) return 12;
  if (page_size == (uint64_t{1} << 16)) return 16;
  if (page_size == (uint64_t{1} << 21)) return 21;
  return 0;
}

constexpr bool power_of_two(uint64_t v) { return v != 0 && (v & (v - 1)) == 0; }

// One page of zeros: the source of the PRAMIN writes that clear a VRAM block for GspRm (INvGspGpuMemory: "zeroed VRAM").
constexpr uint8_t kZeroPage[kPage] = {};

}  // namespace

// ---- GpuMemory (INvGspGpuMemory) ----

NvTuringGspHost::GpuMemory::GpuMemory(NvTuringGspHost& host) : host_(host), vram_(host.allocator_), maps_(host.allocator_) {}

bool NvTuringGspHost::GpuMemory::allocate_vram(uint64_t bytes, uint64_t page_size, uint64_t* address) {
  if (address == nullptr || bytes == 0 || page_shift_of(page_size) == 0 || !host_.instmem_.ready()) [[unlikely]] return false;
  if (bytes > ~uint64_t{0} - (page_size - 1)) [[unlikely]] return false;
  const uint64_t rounded = (bytes + page_size - 1) & ~(page_size - 1);
  const Optional<NvTuringVramObject> block = host_.instmem_.allocate(rounded, page_size, false);
  if (!block.has_value()) [[unlikely]] return false;
  const NvTuringVramObject& o = block.value();
  for (uint64_t at = 0; at < o.bytes; at += kPage) {
    if (host_.instmem_.write_words(o.address + at, ConstByteView(kZeroPage, kPage)) != M::Ok) [[unlikely]] {
      (void)host_.instmem_.release(o);
      return false;
    }
  }
  if (!vram_.push_back(o)) [[unlikely]] {
    (void)host_.instmem_.release(o);
    return false;
  }
  *address = o.address;
  return true;
}

void NvTuringGspHost::GpuMemory::free_vram(uint64_t address, uint64_t bytes) {
  (void)bytes;   // the block's own size (rounded at allocation) is what goes back
  for (uint64_t i = 0; i < vram_.count(); ++i) {
    if (vram_[i].address != address) continue;
    (void)host_.instmem_.release(vram_[i]);
    (void)vram_.remove_at(i);
    return;
  }
}

NvTuringGspHost::GpuMemory::Shared* NvTuringGspHost::GpuMemory::find_shared(uint32_t vaspace) {
  if (vaspace == 0) return nullptr;
  for (Shared& s : shared_) {
    if (s.handle == vaspace) return &s;
  }
  return nullptr;
}

const mf::NvMemFifoAddressSpace* NvTuringGspHost::GpuMemory::shared_space(uint32_t vaspace) const {
  if (vaspace == 0) return nullptr;
  for (const Shared& s : shared_) {
    if (s.handle == vaspace && s.space.has_value()) return &s.space.value();
  }
  return nullptr;
}

uint32_t NvTuringGspHost::GpuMemory::shared_spaces() const {
  uint32_t n = 0;
  for (const Shared& s : shared_) n += s.handle != 0;
  return n;
}

mf::NvMemFifoAddressSpace* NvTuringGspHost::GpuMemory::space_of(uint32_t vaspace, RangeAllocator<256>** va) {
  if (vaspace == kNvTuringGspVaSpaceHandle) {
    if (!host_.space_.has_value()) [[unlikely]] return nullptr;
    *va = &host_.va_;
    return &host_.space_.value();
  }
  Shared* s = find_shared(vaspace);
  if (s == nullptr || !s->space.has_value()) [[unlikely]] return nullptr;
  *va = &s->va;
  return &s->space.value();
}

bool NvTuringGspHost::GpuMemory::map(uint32_t vaspace, uint64_t address, uint64_t bytes, uint64_t page_size, uint64_t alignment, bool read_only,
                                     uint64_t* va) {
  const uint8_t shift = page_shift_of(page_size);
  if (va == nullptr || bytes == 0 || shift == 0 || (address & (page_size - 1)) != 0 || (alignment != 0 && !power_of_two(alignment))) [[unlikely]] {
    return false;
  }
  if (bytes > ~uint64_t{0} - (page_size - 1)) [[unlikely]] return false;
  RangeAllocator<256>* range = nullptr;
  mf::NvMemFifoAddressSpace* space = space_of(vaspace, &range);
  if (space == nullptr) [[unlikely]] return false;
  const uint64_t rounded = (bytes + page_size - 1) & ~(page_size - 1);
  const uint64_t align = alignment > page_size ? alignment : page_size;
  const Optional<uint64_t> mapped = host_.space_map(*space, *range, A::Vram, address, rounded, shift, align, read_only, true);
  if (!mapped.has_value()) [[unlikely]] return false;
  if (!maps_.push_back(Mapping{vaspace, mapped.value(), rounded})) [[unlikely]] {
    host_.space_unmap(*space, *range, mapped.value(), rounded);
    return false;
  }
  *va = mapped.value();
  return true;
}

void NvTuringGspHost::GpuMemory::unmap(uint32_t vaspace, uint64_t va, uint64_t bytes) {
  (void)bytes;   // the mapping's own (rounded) size is taken out
  for (uint64_t i = 0; i < maps_.count(); ++i) {
    const Mapping m = maps_[i];
    if (m.vaspace != vaspace || m.va != va) continue;
    RangeAllocator<256>* range = nullptr;
    mf::NvMemFifoAddressSpace* space = space_of(vaspace, &range);
    if (space != nullptr) host_.space_unmap(*space, *range, m.va, m.bytes);
    (void)maps_.remove_at(i);
    return;
  }
}

bool NvTuringGspHost::GpuMemory::reserve_rm_window(uint32_t vaspace, gsp::NvGspPdeLevel* levels, uint32_t* count) {
  if (levels == nullptr || count == nullptr || vaspace == 0 || vaspace == kNvTuringGspVaSpaceHandle || find_shared(vaspace) != nullptr ||
      !host_.instmem_.ready()) [[unlikely]] {
    return false;
  }
  Shared* slot = nullptr;
  for (Shared& s : shared_) slot = slot == nullptr && s.handle == 0 ? &s : slot;
  if (slot == nullptr) [[unlikely]] return false;
  slot->handle = vaspace;   // drop_shared() gives everything below back on a failure
  slot->space.emplace(host_.allocator_, host_.instmem_);
  mf::NvMemFifoAddressSpace& space = slot->space.value();
  constexpr uint64_t kWindow = gsp::kRmManagedVaStart;
  if (nv_turing_space_init(host_.chip_, space, 0, kVaBytes) != M::Ok || !slot->va.reset(kVaStart, kVaBytes - kVaStart) ||
      !slot->va.reserve(kWindow, gsp::kRmManagedVaSize)) [[unlikely]] {
    drop_shared(*slot);
    return false;
  }
  // The directories down to the level of 512 MiB entries must exist over the window, without an entry of the host in it: the walk of
  // the last 4 KiB page below the window makes them (and one table below each of them that RM never sees).
  if (space.preallocate(kWindow - kPage, kPage, 12) != mf::NvMemFifoMapResult::Done || host_.instmem_.table_error() != M::Ok) [[unlikely]] {
    drop_shared(*slot);
    return false;
  }
  const Optional<mf::NvMemFifoPdb> pdb = space.pdb();
  if (!pdb.has_value()) [[unlikely]] {
    drop_shared(*slot);
    return false;
  }
  const mf::NvMemFifoLevels& geometry = space.levels();
  uint64_t table = pdb.value().address;
  uint32_t n = 0;
  bool reached = false;
  for (uint32_t i = 0; i < geometry.count && !reached; ++i) {
    const mf::NvMemFifoLevel& level = geometry.levels[i];
    if (level.va_shift < gsp::kRmManagedPageShift || level.dual || n >= gsp::kMaxPdeLevels) [[unlikely]] break;
    levels[n].address = table;
    levels[n].size = level.table_bytes();
    levels[n].page_shift = level.va_shift;
    ++n;
    reached = level.va_shift == gsp::kRmManagedPageShift;
    if (reached) break;
    // The next level's table: this level's entry over the window.
    const Optional<uint64_t> entry = space.directory_entry(kWindow, i);
    if (!entry.has_value()) [[unlikely]] break;
    const mf::NvMemFifoPde pde = mf::nvmf_decode_pde(host_.instmem_.memfifo_chip(), entry.value());
    if (!pde.table.present || pde.table.aperture != A::Vram) [[unlikely]] break;
    table = pde.table.address;
  }
  if (!reached) [[unlikely]] {
    drop_shared(*slot);
    return false;
  }
  *count = n;
  return true;
}

void NvTuringGspHost::GpuMemory::drop_shared(Shared& shared) {
  for (uint64_t i = maps_.count(); i > 0; --i) {
    if (maps_[i - 1].vaspace == shared.handle) (void)maps_.remove_at(i - 1);   // the whole space goes: no entry is taken out on its own
  }
  if (shared.space.has_value()) {
    const Optional<mf::NvMemFifoPdb> pdb = shared.space.value().pdb();
    if (pdb.has_value() && host_.bar0_ != nullptr && host_.time_ != nullptr) {
      (void)nv_turing_tlb_invalidate(host_.chip_, *host_.bar0_, *host_.time_, A::Vram, pdb.value().address, NvTuringTlbReason::Unmap);
    }
    shared.space.value().shutdown();
    shared.space.reset();
  }
  shared.handle = 0;
}

void NvTuringGspHost::GpuMemory::release_vaspace(uint32_t vaspace) {
  Shared* s = find_shared(vaspace);
  if (s != nullptr) drop_shared(*s);
}

void NvTuringGspHost::GpuMemory::clear() {
  for (Shared& s : shared_) {
    if (s.handle != 0) drop_shared(s);
  }
  maps_.clear();
  for (const NvTuringVramObject& o : vram_) (void)host_.instmem_.release(o);
  vram_.clear();
}

// ---- NvTuringPraminSpace ----

uint64_t NvTuringPraminSpace::read(uint64_t offset, uint8_t bytes) {
  if (!fits(offset, bytes)) [[unlikely]] return bytes >= 8 ? ~uint64_t{0} : (uint64_t{1} << (8 * bytes)) - 1;
  uint8_t word[4] = {};
  if (instmem_->read_words(base_ + offset, ByteView(word, sizeof(word))) != M::Ok) [[unlikely]] return kAllOnes;
  return uint64_t{word[0]} | uint64_t{word[1]} << 8 | uint64_t{word[2]} << 16 | uint64_t{word[3]} << 24;
}

void NvTuringPraminSpace::write(uint64_t offset, uint8_t bytes, uint64_t value) {
  if (!fits(offset, bytes)) [[unlikely]] return;
  const uint8_t word[4] = {static_cast<uint8_t>(value), static_cast<uint8_t>(value >> 8), static_cast<uint8_t>(value >> 16),
                           static_cast<uint8_t>(value >> 24)};
  (void)instmem_->write_words(base_ + offset, ConstByteView(word, sizeof(word)));   // a dead device drops it, as a BAR would
}

// ---- start-up ----

const char* nv_turing_gsp_host_step_name(NvTuringGspHostStep step) {
  switch (step) {
    case Step::None: return "none";
    case Step::Engines: return "engines";
    case Step::FalconSizes: return "falcon context sizes";
    case Step::MethodBuffer: return "method buffer size";
    case Step::Vram: return "vram";
    case Step::Space: return "kernel address space";
    case Step::VaSpace: return "va space object";
    case Step::PageDirectory: return "page directory";
    case Step::Done: return "done";
  }
  return "?";
}

NvTuringGspHostResult NvTuringGspHost::fail(Step step, const char* text, gsp::NvGspRmResult rm) {
  teardown();
  NvTuringGspHostResult r;
  r.step = step;
  r.rm = rm;
  r.text = text;
  return r;
}

bool NvTuringGspHost::setup_vram() {
  // 9.4: the usable regions (limits inclusive). NvTuringInstmem takes two heaps: the two largest, in address order.
  const gsp::NvGspStaticInfo& info = *info_;
  mf::NvMemFifoHeap best[2];
  uint32_t found = 0;
  for (uint32_t i = 0; i < info.region_count && i < gsp::kMaxFbRegions; ++i) {
    const gsp::NvGspFbRegion& region = info.regions[i];
    // The regions come from RM's reply: one that is reversed, that ends past the framebuffer RM reports, or whose rounding would wrap is
    // not VRAM this host can use, and is skipped rather than trusted.
    if (!region.usable() || region.limit < region.base) continue;
    if (region.limit >= ~uint64_t{0} - kPage || (info.fb_length != 0 && region.limit >= info.fb_length)) [[unlikely]] continue;
    const uint64_t start = (region.base + kPage - 1) & ~(kPage - 1);
    const uint64_t end = (region.limit + 1) & ~(kPage - 1);
    if (end <= start) continue;
    const mf::NvMemFifoHeap heap{start, end - start, !region.protected_region && region.compressed, true};
    if (found < 2) {
      best[found++] = heap;
    } else {
      const uint32_t smaller = best[0].bytes <= best[1].bytes ? 0 : 1;
      if (heap.bytes > best[smaller].bytes) best[smaller] = heap;
    }
  }
  if (found == 0) [[unlikely]] return false;
  if (found == 2 && best[1].start < best[0].start) {
    const mf::NvMemFifoHeap t = best[0];
    best[0] = best[1];
    best[1] = t;
  }
  mf::NvMemFifoVram vram;
  vram.size = info.fb_length;
  vram.heaps[0] = best[0];
  if (found == 2) vram.heaps[1] = best[1];
  vram.heap_count = static_cast<uint8_t>(found);
  return instmem_.init(chip_, *bar0_, vram, true) == M::Ok;
}

NvTuringGspHostResult NvTuringGspHost::start(const NvTuringGspHostSetup& setup) {
  stop();
  if (setup.chip == nullptr || setup.bar0 == nullptr || setup.time == nullptr || setup.client == nullptr || setup.info == nullptr ||
      !setup.client->created()) [[unlikely]] {
    return fail(Step::None, "a service is missing");
  }
  const gsp::NvGspChip* gchip = gsp::nv_gsp_chip_by_id(setup.chip->chipset);
  if (gchip == nullptr) [[unlikely]] return fail(Step::None, "not a GSP-RM chip");
  if (setup.chip->hopper_or_later()) [[unlikely]] return fail(Step::None, "no host TLB invalidation on Hopper and Blackwell (9.5)");
  chip_ = *setup.chip;
  family_ = gchip->family;
  bar0_ = setup.bar0;
  time_ = setup.time;
  client_ = setup.client;
  table_ = setup.channels;
  info_ = setup.info;

  // 1. Engines, runlists, falcon context sizes, the method buffer.
  device_info_ = UniquePointer<gsp::NvGspDeviceInfo>::make(allocator_);
  if (!device_info_) [[unlikely]] return fail(Step::Engines, "out of memory");
  gsp::NvGspRpc& rpc = client_->rpc();
  const uint32_t grce = gsp::nv_gsp_grce_mask(*gchip, *bar0_);
  const gsp::NvGspDeviceInfoResult engines = gsp::nv_gsp_get_device_info(rpc, client_->client(), client_->subdevice(), grce, device_info_.get());
  if (!engines.ok()) [[unlikely]] return fail(Step::Engines, "device information table refused", engines.rm);
  if (device_info_->engine_count == 0) [[unlikely]] return fail(Step::Engines, "no engines");
  const gsp::NvGspRmResult sizes = gsp::nv_gsp_get_falcon_context_sizes(rpc, setup.internal, device_info_.get());
  if (!sizes.ok()) [[unlikely]] return fail(Step::FalconSizes, "constructed falcon query refused", sizes);
  const gsp::NvGspRmResult method = gsp::nv_gsp_method_buffer_size(*client_, &method_buffer_bytes_);
  if (!method.ok()) [[unlikely]] return fail(Step::MethodBuffer, "method buffer size refused", method);
  if (method_buffer_bytes_ == 0) [[unlikely]] return fail(Step::MethodBuffer, "method buffer size 0");

  // 2. VRAM.
  if (!setup_vram()) [[unlikely]] return fail(Step::Vram, "no usable FB region");

  // 3. The kernel space and its RM object.
  space_.emplace(allocator_, instmem_);
  if (nv_turing_space_init(chip_, space_.value(), 0, kVaBytes) != M::Ok || !va_.reset(kVaStart, kVaBytes - kVaStart)) [[unlikely]] {
    space_.reset();
    return fail(Step::Space, "page tables");
  }
  const gsp::NvGspRmResult vaspace = gsp::nv_gsp_alloc_vaspace(*client_, kNvTuringGspVaSpaceHandle, true);
  if (!vaspace.ok()) [[unlikely]] return fail(Step::VaSpace, "FERMI_VASPACE_A refused", vaspace);
  vaspace_up_ = true;
  const Optional<mf::NvMemFifoPdb> pdb = space_.value().pdb();
  if (!pdb.has_value()) [[unlikely]] return fail(Step::PageDirectory, "no root");
  gsp::NvGspPageDirectory directory;
  directory.address = pdb.value().address;
  directory.entries = static_cast<uint32_t>(space_.value().levels().levels[0].entries());
  directory.aperture = gsp::NvGspAperture::Vidmem;
  const gsp::NvGspRmResult set = gsp::nv_gsp_set_page_directory(*client_, kNvTuringGspVaSpaceHandle, directory);
  if (!set.ok()) [[unlikely]] return fail(Step::PageDirectory, "SET_PAGE_DIRECTORY refused", set);
  directory_set_ = true;
  __atomic_fetch_add(&generation_, 1, __ATOMIC_ACQ_REL);   // mappings of an earlier start are gone with its space
  running_ = true;

  // 4. Graphics (GspRm.md 11.1): the golden context, and the scrubber channel where RM needs one. Its failure leaves the other engines.
  start_graphics(setup.internal);
  NvTuringGspHostResult r;
  r.step = Step::Done;
  r.text = "running";
  return r;
}

void NvTuringGspHost::stop() {
  if (client_ == nullptr) return;
  {
    Guard guard(lock_);
    for (NvTuringGspChannel& c : channels_) {
      if (!c.used) continue;
      if (free_rm(c) == F::Ok) release_memory(c);
    }
  }
  stop_graphics();
  teardown();
}

void NvTuringGspHost::abandon() {
  if (client_ == nullptr) return;
  {
    Guard guard(lock_);
    for (NvTuringGspChannel& c : channels_) {
      if (!c.used) continue;
      c.rm_channel = false;
      c.in_table = false;
      release_memory(c);
    }
  }
  scrubber_.reset();   // RM is gone with its channel: nothing to tell it
  graphics_.scrubber = false;
  directory_set_ = false;
  vaspace_up_ = false;
  teardown();
}

void NvTuringGspHost::teardown() {
  running_ = false;
  // A channel whose free RM refused keeps its memory: RM may still use it (the GPU then needs a reset before it is given back).
  bool held = false;
  for (const NvTuringGspChannel& c : channels_) held = held || c.used;
  if (directory_set_) (void)gsp::nv_gsp_unset_page_directory(*client_, kNvTuringGspVaSpaceHandle);
  directory_set_ = false;
  if (vaspace_up_) (void)client_->free(kNvTuringGspVaSpaceHandle);
  vaspace_up_ = false;
  if (!held) {
    // The global GR buffers last (every channel that used them is gone), then whatever GspRm still held of this unit's memory.
    if (gr_.has_value()) gr_.value().release_globals(memory_);
    gr_.reset();
    scrubber_.reset();
    memory_.clear();
    graphics_ = NvTuringGspGraphics{};
    if (space_.has_value()) space_.value().shutdown();
    space_.reset();
    instmem_.shutdown();
  }
  device_info_.reset();
  method_buffer_bytes_ = 0;
  if (!held) client_ = nullptr;
}

// ---- engines ----

Optional<NvTuringGspEngineInfo> NvTuringGspHost::engine(Kind kind, uint32_t instance) const {
  if (!device_info_) [[unlikely]] return {};
  const gsp::NvGspDeviceInfo& info = *device_info_;
  for (uint32_t i = 0; i < info.engine_count && i < gsp::kMaxDeviceEngines; ++i) {
    const gsp::NvGspEngine& e = info.engines[i];
    if (e.id.kind != kind || e.id.instance != instance) continue;
    const gsp::NvGspRunlist* runlist = info.runlist(e.runlist);
    if (runlist == nullptr) [[unlikely]] return {};
    NvTuringGspEngineInfo out;
    out.kind = kind;
    out.instance = instance;
    out.nv2080_type = e.nv2080_type;
    out.runlist = e.runlist;
    out.context_size = e.context_size;
    out.graphics_runlist = runlist->has_gr;
    // A GRCOPY is reached through subchannel 4 of a graphics channel (10.5), and a falcon engine without a size cannot be given its
    // context buffer (GspRm.md 10.7 step 1).
    if (kind == Kind::Copy && out.graphics_runlist) return {};
    if (falcon(kind) && out.context_size == 0) return {};
    return out;
  }
  return {};
}

// ---- mappings ----

Optional<uint64_t> NvTuringGspHost::space_map(mf::NvMemFifoAddressSpace& space, RangeAllocator<256>& range, A aperture, uint64_t physical,
                                              uint64_t bytes, uint8_t page_shift, uint64_t alignment, bool read_only, bool privileged) {
  const uint64_t page = uint64_t{1} << page_shift;
  if (bytes == 0 || bytes > ~uint64_t{0} - (page - 1) || bar0_ == nullptr || time_ == nullptr) [[unlikely]] return {};
  const uint64_t rounded = (bytes + page - 1) & ~(page - 1);
  const Optional<uint64_t> va = range.allocate(rounded, alignment > page ? alignment : page);
  if (!va.has_value()) [[unlikely]] return {};
  NvTuringMapping m;
  m.va = va.value();
  m.bytes = rounded;
  m.aperture = aperture;   // system memory coherent (snooped): the CPU's writes need no cache maintenance, the GPU's reach the CPU
  m.physical = physical;
  m.page_shift = page_shift;
  m.kind = kinds::kPitch;
  m.read_only = read_only;
  m.privileged = privileged;
  const Optional<mf::NvMemFifoPdb> pdb = space.pdb();
  if (!pdb.has_value() || nv_turing_map(chip_, NvTuringMemoryConfig{true, false, 0}, space, m) != M::Ok || instmem_.table_error() != M::Ok ||
      nv_turing_tlb_invalidate(chip_, *bar0_, *time_, A::Vram, pdb.value().address, NvTuringTlbReason::Map) != M::Ok) [[unlikely]] {
    (void)space.unmap(m.va, rounded);
    (void)range.release(m.va);
    return {};
  }
  return va;
}

void NvTuringGspHost::space_unmap(mf::NvMemFifoAddressSpace& space, RangeAllocator<256>& range, uint64_t address, uint64_t bytes) {
  (void)space.unmap(address, bytes);
  const Optional<mf::NvMemFifoPdb> pdb = space.pdb();
  if (pdb.has_value()) (void)nv_turing_tlb_invalidate(chip_, *bar0_, *time_, A::Vram, pdb.value().address, NvTuringTlbReason::Unmap);
  (void)range.release(address);
}

Optional<uint64_t> NvTuringGspHost::kernel_map(A aperture, uint64_t physical, uint64_t bytes) {
  if (!space_.has_value()) [[unlikely]] return {};
  return space_map(space_.value(), va_, aperture, physical, bytes, 12, kPage, false, false);
}

void NvTuringGspHost::kernel_unmap(uint64_t va, uint64_t bytes) {
  if (va == 0 || !space_.has_value()) return;
  space_unmap(space_.value(), va_, va, round_page(bytes));
}

// ---- graphics (E7) ----

const char* nv_turing_gsp_graphics_step_name(NvTuringGspGraphicsStep step) {
  switch (step) {
    case NvTuringGspGraphicsStep::None: return "not started";
    case NvTuringGspGraphicsStep::NoGr: return "no GR engine";
    case NvTuringGspGraphicsStep::Plan: return "GR context buffer information refused";
    case NvTuringGspGraphicsStep::Golden: return "golden context refused";
    case NvTuringGspGraphicsStep::Scrubber: return "scrubber channel refused";
    case NvTuringGspGraphicsStep::Ready: return "ready";
  }
  return "?";
}

uint32_t NvTuringGspHost::scrubber_chid() const {
  if (client_ == nullptr) return 0;
  return gsp::nv_gsp_first_chid(client_->rpc().version()) + kNvTuringGspChannels;
}

void NvTuringGspHost::start_graphics(gsp::NvGspInternal internal) {
  graphics_ = NvTuringGspGraphics{};
  if (device_info_->find(gsp::kNv2080Gr0) == nullptr) {
    graphics_.step = NvTuringGspGraphicsStep::NoGr;
    return;
  }
  gsp::NvGspGrContextPlan plan;
  const gsp::NvGspRmResult planned = gsp::nv_gsp_get_gr_context_plan(client_->rpc(), internal, &plan);
  if (!planned.ok()) [[unlikely]] {
    graphics_.step = NvTuringGspGraphicsStep::Plan;
    graphics_.rm = planned;
    return;
  }
  gr_.emplace(plan);
  gsp::NvGspGoldenConfig config;
  config.method_buffer_bytes = method_buffer_bytes_;
  const gsp::NvGspRmResult golden = gsp::nv_gsp_golden_context(*client_, family_, gr_.value(), memory_, config);
  if (!golden.ok()) [[unlikely]] {
    // A failed run gave everything back; a refused free of its objects keeps the global buffers (RM may use them) until teardown.
    if (!gr_.value().has_globals()) gr_.reset();
    graphics_.step = NvTuringGspGraphicsStep::Golden;
    graphics_.rm = golden;
    return;
  }
  const gsp::NvGspChip* gchip = gsp::nv_gsp_chip_by_id(chip_.chipset);
  if (gchip != nullptr && gsp::nv_gsp_needs_scrubber_channel(*gchip, client_->rpc().version())) {
    scrubber_.emplace();
    const gsp::NvGspRmResult scrub = scrubber_.value().init(*client_, family_, gr_.value(), memory_, scrubber_chid(), method_buffer_bytes_);
    if (!scrub.ok()) [[unlikely]] {
      scrubber_.reset();   // init gave its part back
      graphics_.step = NvTuringGspGraphicsStep::Scrubber;
      graphics_.rm = scrub;
      return;
    }
    graphics_.scrubber = true;
  }
  graphics_.step = NvTuringGspGraphicsStep::Ready;
}

void NvTuringGspHost::stop_graphics() {
  // GR fini (GspRm.md 11.1): the scrubber channel goes after the channels and before RM is unloaded or suspended.
  if (scrubber_.has_value() && gr_.has_value()) (void)scrubber_.value().fini(*client_, gr_.value(), memory_);
  scrubber_.reset();
  graphics_.scrubber = false;
  if (graphics_.ready()) graphics_.step = NvTuringGspGraphicsStep::None;
}

NvTuringFifoStatus NvTuringGspHost::create_graphics(NvTuringGspChannel& c) {
  // 11.1 step 3 (a later channel: MAIN and PATCH of its own, the global buffers shared), then the objects of step 4.
  const gsp::NvGspRmResult promoted = gr_.value().promote(*client_, memory_, c.handle, c.chid, kNvTuringGspVaSpaceHandle, &c.gr_buffers);
  if (!promoted.ok()) [[unlikely]] {
    rm_error_ = promoted;
    return F::Failed;
  }
  if (chip_.graphics) {
    const uint32_t handle = kNvTuringGspObjectHandleBase | c.chid;
    const gsp::NvGspRmResult threed = client_->alloc(c.handle, handle, chip_.classes.threed, ConstByteView());
    if (!threed.ok()) [[unlikely]] {
      rm_error_ = threed;
      return F::Failed;
    }
    c.object = handle;
  }
  const uint32_t compute = kNvTuringGspComputeHandleBase | c.chid;
  const gsp::NvGspRmResult allocated = client_->alloc(c.handle, compute, chip_.classes.compute, ConstByteView());
  if (!allocated.ok()) [[unlikely]] {
    rm_error_ = allocated;
    return F::Failed;
  }
  c.compute_object = compute;
  // 10.8 step 6: SET_OBJECT 3D on subchannel 0 and compute on 1 as the first submission.
  uint32_t words[kSetObjectWords] = {};
  mf::NvMemFifoPushWriter push(instmem_.memfifo_chip(), ArrayView<uint32_t>(words, kSetObjectWords));
  if (!nv_turing_bind_subchannels(chip_, push, NvTuringChannelKind::Graphics)) [[unlikely]] return F::Failed;
  uint32_t sequence = 0;
  return submit_locked(c, ArrayView<const uint32_t>(words, push.size()), &sequence);
}

uint32_t NvTuringGspHost::engine_class(Kind kind) const { return running_ ? gsp::nv_gsp_engine_class(family_, kind) : 0; }

Optional<uint64_t> NvTuringGspHost::map_system(const driver::DmaBuffer& buffer, uint64_t* generation) {
  if (buffer.size() == 0 || generation == nullptr) [[unlikely]] return {};
  Guard guard(lock_);
  if (!running_ || !space_.has_value()) [[unlikely]] return {};
  const Optional<uint64_t> va = kernel_map(A::SystemCoherent, buffer.bus(), buffer.size());
  if (va.has_value()) *generation = __atomic_load_n(&generation_, __ATOMIC_ACQUIRE);
  return va;
}

void NvTuringGspHost::unmap_system(uint64_t va, uint64_t bytes, uint64_t generation) {
  Guard guard(lock_);
  // A mapping of an earlier start went with that start's space; its address may belong to another mapping now.
  if (!running_ || generation != __atomic_load_n(&generation_, __ATOMIC_ACQUIRE)) return;
  kernel_unmap(va, bytes);
}

// ---- channels ----

void NvTuringGspHost::release_memory(NvTuringGspChannel& c) {
  // The GR buffers after the channel object (RM uses them while it tears the channel down): MAIN and PATCH freed, the globals kept.
  if (gr_.has_value()) gr_.value().release_channel(memory_, &c.gr_buffers);
  c.gr_buffers = gsp::NvGspGrChannelBuffers{};
  c.compute_object = 0;
  kernel_unmap(c.gpfifo_va, c.gpfifo.size());
  kernel_unmap(c.push_va, c.push.size());
  kernel_unmap(c.fence_va, c.fence.size());
  kernel_unmap(c.context_va, c.context.bytes);
  c.gpfifo_va = c.push_va = c.fence_va = c.context_va = 0;
  NvTuringVramObject* const objects[] = {&c.instance, &c.userd, &c.context};
  for (NvTuringVramObject* o : objects) {
    if (o->valid()) (void)instmem_.release(*o);
    *o = NvTuringVramObject{};
  }
  c.ring.reset();
  c.userd_space = NvTuringPraminSpace();
  c.fence_space = NvTuringSysmemSpace();
  c.method_buffer.release();
  c.gpfifo.release();
  c.push.release();
  c.fence.release();
  c.push_tail = 0;
  c.sequence = 0;
  c.object = 0;
  c.engine = NvTuringGspEngineInfo{};
  store(c.rc_state, 0);
  c.handle = 0;
  c.used = false;
}

NvTuringFifoStatus NvTuringGspHost::free_rm(NvTuringGspChannel& c) {
  if (c.rm_channel) {
    // 10.6 "Freeing a channel": the engine objects, then the channel (free_tree frees the tracked descendants first).
    const gsp::NvGspRmResult freed = client_->free_tree(c.handle);
    if (!freed.ok()) [[unlikely]] {
      rm_error_ = freed;
      return F::Failed;
    }
    c.rm_channel = false;
  }
  if (c.in_table && table_ != nullptr) (void)table_->remove(c.handle);
  c.in_table = false;
  return F::Ok;
}

NvTuringFifoStatus NvTuringGspHost::create_channel(Kind kind, uint32_t instance, NvTuringGspChannel** out) {
  *out = nullptr;
  if (!running_) [[unlikely]] return F::BadArgument;
  // Graphics needs the golden context (GspRm.md 11.1); OFA has no methods (13.5).
  const bool graphics = kind == Kind::Graphics;
  if (graphics && (!graphics_.ready() || !gr_.has_value() || chip_.classes.compute == 0)) [[unlikely]] return F::Unsupported;
  if (!graphics && kind != Kind::Copy && kind != Kind::Nvdec && kind != Kind::Nvenc && kind != Kind::Nvjpg) [[unlikely]] return F::Unsupported;
  const Optional<NvTuringGspEngineInfo> engine_info = engine(kind, instance);
  if (!engine_info.has_value()) [[unlikely]] return F::Unsupported;
  const uint32_t engine_class = graphics ? chip_.classes.compute : gsp::nv_gsp_engine_class(family_, kind);
  if (engine_class == 0) [[unlikely]] return F::Unsupported;
  Guard guard(lock_);
  uint32_t slot = kNvTuringGspChannels;
  for (uint32_t i = 0; i < kNvTuringGspChannels && slot == kNvTuringGspChannels; ++i) slot = channels_[i].used ? slot : i;
  if (slot == kNvTuringGspChannels) [[unlikely]] return F::NoRoom;
  NvTuringGspChannel& c = channels_[slot];
  c.used = true;
  c.engine = engine_info.value();
  // Channel IDs: the slot above RM's reserved ones (GspRm.md 10.6: chid 0 is RM's with 570.144).
  c.chid = gsp::nv_gsp_first_chid(client_->rpc().version()) + slot;
  auto undo = [this, &c](F status) {
    if (free_rm(c) == F::Ok) release_memory(c);
    return status;
  };

  // 10.6 step 1: the instance block (RAMFC in its first 0x200 bytes) and USERD in VRAM, zeroed (10.2, 10.3); the ring, the push buffer
  // and the fence slot in system memory, in the kernel space. Step 2: the method buffer in system memory.
  const Optional<NvTuringVramObject> inst = instmem_.allocate(kPage, kPage, true);
  if (!inst.has_value()) [[unlikely]] return undo(F::Failed);
  c.instance = inst.value();
  const Optional<NvTuringVramObject> userd = instmem_.allocate(kPage, kPage, true);
  if (!userd.has_value()) [[unlikely]] return undo(F::Failed);
  c.userd = userd.value();
  c.userd_space = NvTuringPraminSpace(instmem_, c.userd.address, gsp::kUserdBytes);
  if (!c.method_buffer.allocate(allocator_, round_page(method_buffer_bytes_), kPage) ||
      !c.gpfifo.allocate(allocator_, uint64_t{kNvTuringGspGpfifoEntries} * 8, kPage) || !c.push.allocate(allocator_, kNvTuringGspPushBytes, kPage) ||
      !c.fence.allocate(allocator_, kPage, kPage)) [[unlikely]] {
    return undo(F::Failed);
  }
  driver::DmaBuffer* const buffers[] = {&c.gpfifo, &c.push, &c.fence};
  uint64_t* const addresses[] = {&c.gpfifo_va, &c.push_va, &c.fence_va};
  for (uint32_t i = 0; i < 3; ++i) {
    const Optional<uint64_t> va = kernel_map(A::SystemCoherent, buffers[i]->bus(), buffers[i]->size());
    if (!va.has_value()) [[unlikely]] return undo(F::Failed);
    *addresses[i] = va.value();
  }
  c.fence_space = NvTuringSysmemSpace(c.fence.view());
  c.fence_space.write32(0, 0);
  c.sequence = 0;
  c.ring.emplace(instmem_.memfifo_chip(), words_of(c.gpfifo), kNvTuringGspGpfifoEntries);
  if (!c.ring.value().init()) [[unlikely]] return undo(F::Failed);

  // Steps 3 to 5.
  gsp::NvGspChannelConfig config;
  config.chid = c.chid;
  config.runlist = c.engine.runlist;
  config.runqueue = 0;
  config.privileged = true;
  config.gpfifo_va = c.gpfifo_va;
  config.gpfifo_bytes = uint64_t{kNvTuringGspGpfifoEntries} * 8;
  config.vaspace = kNvTuringGspVaSpaceHandle;
  config.engine_type = c.engine.nv2080_type;
  config.inst_address = c.instance.address;
  config.inst_size = kPage;
  config.userd_address = c.userd.address;
  config.userd_size = gsp::kUserdBytes;
  config.mthdbuf_address = c.method_buffer.bus();
  config.mthdbuf_size = method_buffer_bytes_;
  const gsp::NvGspChannelResult channel = gsp::nv_gsp_alloc_channel(*client_, family_, config);
  if (!channel.ok()) [[unlikely]] {
    rm_error_ = channel.rm;
    return undo(F::Failed);
  }
  c.handle = channel.handle;
  store(c.rc_state, uint64_t{channel.handle} << 32);
  c.token = channel.doorbell_token;
  c.rm_channel = true;
  if (table_ != nullptr) {
    if (!table_->add(channel.handle, c.engine.nv2080_type, c.chid)) [[unlikely]] return undo(F::Failed);
    c.in_table = true;
  }
  if (graphics) {
    const F made = create_graphics(c);
    if (made != F::Ok) [[unlikely]] return undo(made);
    *out = &c;
    return F::Ok;
  }

  // 10.7 steps 2 and 3 on a falcon engine: the context buffer, zeroed, mapped with 4 KiB pages, promoted.
  if (falcon(kind)) {
    const Optional<NvTuringVramObject> context = instmem_.allocate(c.engine.context_size, kPage, true);
    if (!context.has_value()) [[unlikely]] return undo(F::Failed);
    c.context = context.value();
    const Optional<uint64_t> va = kernel_map(A::Vram, c.context.address, c.context.bytes);
    if (!va.has_value()) [[unlikely]] return undo(F::Failed);
    c.context_va = va.value();
    const gsp::NvGspRmResult promoted = gsp::nv_gsp_promote_engine_context(*client_, channel.handle, c.chid, c.engine.nv2080_type, c.context_va,
                                                                           c.engine.context_size);
    if (!promoted.ok()) [[unlikely]] {
      rm_error_ = promoted;
      return undo(F::Failed);
    }
  }
  // Step 6: the engine object.
  const uint32_t object = kNvTuringGspObjectHandleBase | c.chid;
  const gsp::NvGspRmResult allocated = gsp::nv_gsp_alloc_engine_object(*client_, family_, channel.handle, object, c.engine.nv2080_type);
  if (!allocated.ok()) [[unlikely]] {
    rm_error_ = allocated;
    return undo(F::Failed);
  }
  c.object = object;

  // 13.2: a video engine's class on subchannel 4, {class, ENGINE SW}; a copy runlist fixes its engine and takes no SET_OBJECT (10.5).
  if (kind != Kind::Copy) {
    uint32_t words[kSetObjectWords] = {};
    mf::NvMemFifoPushWriter push(instmem_.memfifo_chip(), ArrayView<uint32_t>(words, kSetObjectWords));
    if (!push.set_object(kNvTuringSubchannelVideo, mthd::host::set_object::kNvclass.place(engine_class) |
                                                       mthd::host::set_object::kEngine.place(mthd::host::set_object::engine::kSw))) [[unlikely]] {
      return undo(F::Failed);
    }
    uint32_t sequence = 0;
    const F bound = submit_locked(c, ArrayView<const uint32_t>(words, push.size()), &sequence);
    if (bound != F::Ok) [[unlikely]] return undo(bound);
  }
  *out = &c;
  return F::Ok;
}

NvTuringFifoStatus NvTuringGspHost::destroy_channel(NvTuringGspChannel* channel) {
  if (channel == nullptr || channel < channels_ || channel >= channels_ + kNvTuringGspChannels) [[unlikely]] return F::BadArgument;
  Guard guard(lock_);
  if (!channel->used) [[unlikely]] return F::BadArgument;
  const F freed = free_rm(*channel);
  if (freed != F::Ok) [[unlikely]] return freed;
  release_memory(*channel);
  return F::Ok;
}

NvTuringFifoStatus NvTuringGspHost::submit(NvTuringGspChannel& c, ArrayView<const uint32_t> words, uint32_t* sequence) {
  Guard guard(lock_);
  if (!c.used || !c.ring.has_value()) [[unlikely]] return F::BadArgument;
  return submit_locked(c, words, sequence);
}

NvTuringFifoStatus NvTuringGspHost::submit_locked(NvTuringGspChannel& c, ArrayView<const uint32_t> words, uint32_t* sequence) {
  if (c.killed()) [[unlikely]] return F::Killed;
  if (words.empty()) [[unlikely]] return F::BadArgument;
  const uint64_t capacity = c.push.size() / 4;
  if (words.size() > capacity - kFenceWords) [[unlikely]] return F::NoRoom;
  uint64_t at = c.push_tail / 4;
  if (at + words.size() + kFenceWords > capacity) {
    // 10.3: a push buffer region may be reused once a semaphore released after it has been seen; the last fence covers all of it.
    const F idle = wait(c, c.sequence, kIdleUs);
    if (idle != F::Ok) [[unlikely]] return idle == F::Timeout ? F::NoRoom : idle;
    at = 0;
  }
  ArrayView<uint32_t> ring = words_of(c.push);
  ring.subview(at, words.size()).copy_from(words);
  mf::NvMemFifoPushWriter fence(instmem_.memfifo_chip(), ring.subview(at + words.size(), kFenceWords));
  const uint32_t next = c.sequence + 1;
  if (!nv_turing_fence_release(fence, chip_.classes.channel, 0, c.fence_va, next)) [[unlikely]] return F::NoRoom;
  const uint64_t total = words.size() + fence.size();
  driver::dma_clean(c.push.view().subview(4 * at, 4 * total));

  // 10.4 and 16: the entry, GPPut, the write barrier, the USERD read-back, the doorbell with RM's token.
  mf::NvMemFifoGpfifoRing& gp = c.ring.value();
  const mf::NvMemFifoWait reserved = gp.reserve(c.userd_space, *time_, 1);
  if (reserved == mf::NvMemFifoWait::Timeout) [[unlikely]] return F::NoRoom;
  if (reserved != mf::NvMemFifoWait::Ok) [[unlikely]] return from_wait(reserved);
  mf::NvMemFifoGpEntry entry;
  entry.address = c.push_va + 4 * at;
  entry.length_words = static_cast<uint32_t>(total);
  if (gp.push(entry) != mf::NvMemFifoGpError::None) [[unlikely]] return F::BadArgument;
  driver::dma_clean(c.gpfifo.view());
  driver::RegisterWindow usermode(*bar0_, kNvTuringUsermodeBase, kNvTuringUsermodeBytes);
  const F kicked = from_wait(gp.kick(c.userd_space, &usermode, Optional<uint32_t>(c.token)));
  if (kicked != F::Ok) [[unlikely]] return kicked;
  c.sequence = next;
  c.push_tail = 4 * (at + total);
  __atomic_fetch_add(&submissions_, 1, __ATOMIC_RELAXED);
  *sequence = next;
  return F::Ok;
}

NvTuringFifoStatus NvTuringGspHost::wait(NvTuringGspChannel& c, uint32_t sequence, uint64_t timeout_us) {
  if (!c.used) [[unlikely]] return F::BadArgument;
  mf::NvMemFifoFenceReader reader = mf::NvMemFifoFenceReader::slot(c.fence_space, 0);
  reader.set_presence_check(bar0_);
  // Polls in short steps so that a channel RM reports as dead (RC_TRIGGERED) ends the wait with Killed instead of a timeout.
  const uint64_t start = time_->now_us();
  for (;;) {
    if (c.killed()) [[unlikely]] return F::Killed;
    const mf::NvMemFifoWait waited = reader.wait(*time_, sequence, 0);
    if (waited == mf::NvMemFifoWait::Ok) return F::Ok;
    if (waited != mf::NvMemFifoWait::Timeout) [[unlikely]] return from_wait(waited);
    if (time_->now_us() - start >= timeout_us) return F::Timeout;
    time_->delay_us(kPollUs);
  }
}

bool NvTuringGspHost::channel_error(uint32_t handle) {
  if (handle != 0) {
    for (NvTuringGspChannel& c : channels_) {
      uint64_t state = __atomic_load_n(&c.rc_state, __ATOMIC_ACQUIRE);
      bool marked = false;
      // Only while the slot still holds `handle`: a channel freed (and its slot reused) meanwhile is left alone.
      while (!marked && (state >> 32) == handle) {
        marked = __atomic_compare_exchange_n(&c.rc_state, &state, state | 1, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
      }
      if (!marked) continue;
      __atomic_fetch_add(&channel_errors_, 1, __ATOMIC_RELAXED);
      return true;
    }
  }
  __atomic_fetch_add(&unmatched_errors_, 1, __ATOMIC_RELAXED);
  return false;
}

NvTuringGspHostCounts NvTuringGspHost::counts() const {
  NvTuringGspHostCounts out;
  if (device_info_) {
    out.engines = device_info_->engine_count;
    out.runlists = device_info_->runlist_count;
  }
  for (const NvTuringGspChannel& c : channels_) out.channels += c.used;
  out.submissions = __atomic_load_n(&submissions_, __ATOMIC_RELAXED);
  out.channel_errors = __atomic_load_n(&channel_errors_, __ATOMIC_RELAXED);
  out.unmatched_errors = __atomic_load_n(&unmatched_errors_, __ATOMIC_RELAXED);
  out.method_buffer_bytes = method_buffer_bytes_;
  return out;
}

}  // namespace hardware::nv_turing
