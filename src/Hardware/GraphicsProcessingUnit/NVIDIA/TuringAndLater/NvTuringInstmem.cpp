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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringInstmem.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoBits.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoMmu.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringBringUp.hpp"

namespace hardware::nv_turing {

namespace mf = nv_memfifo;
using S = NvTuringMemStatus;
using A = mf::NvMemFifoAperture;

namespace {

constexpr uint64_t kPage = 0x1000;

class Guard {
 public:
  explicit Guard(kernel::Mutex& m) : m_(m) { m_.lock(); }
  ~Guard() { m_.unlock(); }
  Guard(const Guard&) = delete;
  Guard& operator=(const Guard&) = delete;

 private:
  kernel::Mutex& m_;
};

constexpr bool power_of_two(uint64_t v) { return v != 0 && (v & (v - 1)) == 0; }

}  // namespace

NvTuringMemStatus NvTuringInstmem::init(const NvTuringChip& chip, driver::IRegisterSpace& bar0, const mf::NvMemFifoVram& vram, bool gsp_rm) {
  shutdown();
  if (chip.gsp_only() && !gsp_rm) [[unlikely]] return S::Unsupported;
  const Optional<mf::NvMemFifoChip> mchip = nv_turing_memfifo_chip(chip);
  if (!mchip.has_value()) [[unlikely]] return S::Unsupported;
  Guard guard(lock_);
  vram_.emplace(allocator_);
  if (!vram_.value().initialize(mchip.value(), vram)) [[unlikely]] {
    vram_.reset();
    return S::BadArgument;
  }
  chip_ = chip;
  mchip_ = mchip.value();
  bar0_ = &bar0;
  words_written_ = 0;
  table_error_ = S::Ok;
  ready_ = true;
  return S::Ok;
}

void NvTuringInstmem::shutdown() {
  Guard guard(lock_);
  if (vram_.has_value()) {
    for (Record& r : records_) (void)vram_.value().release(r.address);
  }
  records_.clear();
  vram_.reset();
  bar0_ = nullptr;
  ready_ = false;
}

// ---- PRAMIN ----

bool NvTuringInstmem::write_locked(uint64_t vram_address, ConstByteView bytes) {
  if (bar0_ == nullptr || (vram_address & 3) != 0 || (bytes.size() & 3) != 0) [[unlikely]] return false;
  if (bytes.empty()) return true;
  mf::NvMemFifoPramin pramin(mchip_, *bar0_);
  const uint64_t words = bytes.size() / 4;
  for (uint64_t i = 0; i < words; ++i) {
    uint32_t value = 0;
    if (!mf::nvmf_load32(bytes, 4 * i, &value) || !pramin.write32(A::Vram, vram_address + 4 * i, value)) [[unlikely]] return false;
  }
  words_written_ += words;
  // The posted BAR0 writes have reached VRAM once a read through the same window returns (10.6: write, then read back).
  uint32_t last = 0;
  if (!pramin.read32(A::Vram, vram_address + bytes.size() - 4, &last)) [[unlikely]] return false;
  // All-ones from a word that was not written all-ones: the GPU fell off the bus.
  uint32_t wanted = 0;
  (void)mf::nvmf_load32(bytes, bytes.size() - 4, &wanted);
  if (last == 0xffffffffu && wanted != 0xffffffffu && bar0_->read32(0) == 0xffffffffu) [[unlikely]] return false;
  return true;
}

bool NvTuringInstmem::read_locked(uint64_t vram_address, ByteView out) {
  if (bar0_ == nullptr || (vram_address & 3) != 0 || (out.size() & 3) != 0) [[unlikely]] return false;
  mf::NvMemFifoPramin pramin(mchip_, *bar0_);
  const uint64_t words = out.size() / 4;
  for (uint64_t i = 0; i < words; ++i) {
    uint32_t value = 0;
    if (!pramin.read32(A::Vram, vram_address + 4 * i, &value) || !mf::nvmf_store32(out, 4 * i, value)) [[unlikely]] return false;
  }
  return true;
}

NvTuringMemStatus NvTuringInstmem::write_words(uint64_t vram_address, ConstByteView bytes) {
  Guard guard(lock_);
  if (!ready_) [[unlikely]] return S::BadArgument;
  if ((vram_address & 3) != 0 || (bytes.size() & 3) != 0) [[unlikely]] return S::BadArgument;
  return write_locked(vram_address, bytes) ? S::Ok : S::Dead;
}

NvTuringMemStatus NvTuringInstmem::read_words(uint64_t vram_address, ByteView out) {
  Guard guard(lock_);
  if (!ready_) [[unlikely]] return S::BadArgument;
  if ((vram_address & 3) != 0 || (out.size() & 3) != 0) [[unlikely]] return S::BadArgument;
  return read_locked(vram_address, out) ? S::Ok : S::Dead;
}

bool NvTuringInstmem::vram_written(uint64_t vram_address, ConstByteView bytes) { return write_words(vram_address, bytes) == S::Ok; }

// ---- Records ----

NvTuringInstmem::Record* NvTuringInstmem::find(uint64_t address) {
  for (Record& r : records_) {
    if (r.address == address) return &r;
  }
  return nullptr;
}

NvTuringInstmem::Record* NvTuringInstmem::make(uint64_t bytes, uint64_t align, bool shadowed, bool table) {
  if (!ready_ || bytes == 0 || bytes > UINT64_MAX - (kPage - 1) || !power_of_two(align)) [[unlikely]] return nullptr;
  const uint64_t rounded = (bytes + kPage - 1) & ~(kPage - 1);
  mf::NvMemFifoVramRequest request;
  request.bytes = rounded;
  request.page_bytes = align < kPage ? kPage : align;
  const Optional<mf::NvMemFifoVramBlock> block = vram_.value().allocate(request);
  if (!block.has_value()) return nullptr;   // VRAM full: an ordinary outcome for the caller
  Record* r = records_.emplace(allocator_);
  if (r == nullptr) [[unlikely]] {
    (void)vram_.value().release(block.value().address);
    return nullptr;
  }
  r->address = block.value().address;
  r->bytes = rounded;
  r->table = table;
  bool ok = true;
  if (shadowed) ok = r->shadow.put_zeros(rounded);
  if (ok && table) ok = r->mirror.put_zeros(rounded);
  // Shadowed memory starts as zero in VRAM too, so shadow, mirror and VRAM agree.
  if (ok && shadowed) ok = write_locked(r->address, r->shadow.view());
  if (!ok) [[unlikely]] {
    drop(r);
    return nullptr;
  }
  return r;
}

void NvTuringInstmem::drop(Record* record) {
  if (vram_.has_value()) (void)vram_.value().release(record->address);
  (void)records_.erase(record);
}

Optional<NvTuringVramObject> NvTuringInstmem::allocate(uint64_t bytes, uint64_t align, bool shadowed) {
  Guard guard(lock_);
  Record* r = make(bytes, align, shadowed, false);
  if (r == nullptr) return {};
  NvTuringVramObject object;
  object.address = r->address;
  object.bytes = r->bytes;
  object.shadow = r->shadow.writable_view();
  object.handle = r->address;
  return object;
}

bool NvTuringInstmem::release(const NvTuringVramObject& object) {
  Guard guard(lock_);
  if (!object.valid()) [[unlikely]] return false;
  Record* r = find(object.address);
  if (r == nullptr || r->table) [[unlikely]] return false;
  drop(r);
  return true;
}

NvTuringMemStatus NvTuringInstmem::write_out(const NvTuringVramObject& object, uint64_t offset, uint64_t bytes) {
  Guard guard(lock_);
  Record* r = object.valid() ? find(object.address) : nullptr;
  if (r == nullptr || r->shadow.size() == 0 || (offset & 3) != 0 || (bytes & 3) != 0 || offset > r->bytes || bytes > r->bytes - offset)
      [[unlikely]] {
    return S::BadArgument;
  }
  return write_locked(r->address + offset, r->shadow.view().subview(offset, bytes)) ? S::Ok : S::Dead;
}

NvTuringMemStatus NvTuringInstmem::read_in(const NvTuringVramObject& object, uint64_t offset, uint64_t bytes) {
  Guard guard(lock_);
  Record* r = object.valid() ? find(object.address) : nullptr;
  if (r == nullptr || r->shadow.size() == 0 || (offset & 3) != 0 || (bytes & 3) != 0 || offset > r->bytes || bytes > r->bytes - offset)
      [[unlikely]] {
    return S::BadArgument;
  }
  return read_locked(r->address + offset, r->shadow.writable_view().subview(offset, bytes)) ? S::Ok : S::Dead;
}

NvTuringMemStatus NvTuringInstmem::save() {
  Guard guard(lock_);
  if (!ready_) [[unlikely]] return S::BadArgument;
  // Tables are written only by the CPU: their shadow already is their content.
  for (Record& r : records_) {
    if (r.table || r.shadow.size() == 0) continue;
    if (!read_locked(r.address, r.shadow.writable_view())) [[unlikely]] return S::Dead;
  }
  return S::Ok;
}

NvTuringMemStatus NvTuringInstmem::restore() {
  Guard guard(lock_);
  if (!ready_) [[unlikely]] return S::BadArgument;
  S first = S::Ok;
  for (Record& r : records_) {
    if (r.shadow.size() == 0) continue;
    if (!write_locked(r.address, r.shadow.view())) [[unlikely]] {
      if (first == S::Ok) first = S::Dead;
      continue;
    }
    if (r.table) r.mirror.writable_view().copy_from(r.shadow.view());
  }
  return first;
}

// ---- Page tables ----

bool NvTuringInstmem::allocate_table(uint64_t bytes, uint32_t align, mf::NvMemFifoTable* out) {
  Guard guard(lock_);
  // Tables are at most 4 KiB aligned (MemoryAndFifo asks 256 to 4096); each gets its own 4 KiB of VRAM.
  Record* r = make(bytes, kPage, true, true);
  if (r == nullptr || (r->address & (uint64_t{align} - 1)) != 0) [[unlikely]] {
    if (r != nullptr) drop(r);
    return false;
  }
  out->address = r->address;
  out->aperture = A::Vram;
  out->view = r->shadow.writable_view().first(bytes);
  out->handle = r->address;
  return true;
}

void NvTuringInstmem::free_table(const mf::NvMemFifoTable& table) {
  Guard guard(lock_);
  Record* r = find(table.handle);
  if (r != nullptr && r->table) drop(r);
}

bool NvTuringInstmem::flush_table(Record& record) {
  // Only the words that differ from what VRAM holds: a map changes a few entries of a few tables.
  const ConstByteView shadow = record.shadow.view();
  ByteView mirror = record.mirror.writable_view();
  const uint64_t words = shadow.size() / 4;
  for (uint64_t i = 0; i < words; ++i) {
    uint32_t now = 0, was = 0;
    (void)mf::nvmf_load32(shadow, 4 * i, &now);
    (void)mf::nvmf_load32(ConstByteView(mirror.data(), mirror.size()), 4 * i, &was);
    if (now == was) continue;
    // Runs of changed words go out as one batch (one read-back at the end of it).
    uint64_t end = i + 1;
    for (; end < words; ++end) {
      (void)mf::nvmf_load32(shadow, 4 * end, &now);
      (void)mf::nvmf_load32(ConstByteView(mirror.data(), mirror.size()), 4 * end, &was);
      if (now == was) break;
    }
    const ConstByteView run = shadow.subview(4 * i, 4 * (end - i));
    if (!write_locked(record.address + 4 * i, run)) [[unlikely]] return false;
    mirror.subview(4 * i, 4 * (end - i)).copy_from(run);
    i = end;
  }
  return true;
}

void NvTuringInstmem::tables_written() {
  Guard guard(lock_);
  for (Record& r : records_) {
    if (!r.table) continue;
    if (!flush_table(r)) [[unlikely]] table_error_ = S::Dead;
  }
}

NvTuringInstmemCounts NvTuringInstmem::counts() const {
  NvTuringInstmemCounts c;
  // For the log and the tests, taken while the owner is not changing anything.
  for (const Record& r : records_) {
    if (r.table) {
      ++c.tables;
    } else {
      ++c.objects;
    }
    c.bytes += r.bytes;
  }
  c.words_written = words_written_;
  return c;
}

// ---- NvTuringSysmemSpace ----

bool NvTuringSysmemSpace::fits(uint64_t offset, uint8_t bytes) const {
  const bool width = bytes == 1 || bytes == 2 || bytes == 4 || bytes == 8;
  return width && (offset & (bytes - 1)) == 0 && offset <= memory_.size() && bytes <= memory_.size() - offset;
}

// The one place this unit reads and writes system memory the GPU shares by width: the offset is checked to lie in the view and to be
// aligned to the access, so the cast address is valid and naturally aligned for the type, and the memory lives as long as the view.
uint64_t NvTuringSysmemSpace::read(uint64_t offset, uint8_t bytes) {
  if (!fits(offset, bytes)) [[unlikely]] return bytes >= 8 ? ~uint64_t{0} : (uint64_t{1} << (8 * bytes)) - 1;
  uint8_t* p = memory_.subview(offset, bytes).data();
  switch (bytes) {
    case 1: return __atomic_load_n(p, __ATOMIC_ACQUIRE);
    case 2: return __atomic_load_n(reinterpret_cast<uint16_t*>(p), __ATOMIC_ACQUIRE);
    case 4: return __atomic_load_n(reinterpret_cast<uint32_t*>(p), __ATOMIC_ACQUIRE);
    default: return __atomic_load_n(reinterpret_cast<uint64_t*>(p), __ATOMIC_ACQUIRE);
  }
}

void NvTuringSysmemSpace::write(uint64_t offset, uint8_t bytes, uint64_t value) {
  if (!fits(offset, bytes)) [[unlikely]] return;
  uint8_t* p = memory_.subview(offset, bytes).data();
  switch (bytes) {
    case 1: __atomic_store_n(p, static_cast<uint8_t>(value), __ATOMIC_RELEASE); break;
    case 2: __atomic_store_n(reinterpret_cast<uint16_t*>(p), static_cast<uint16_t>(value), __ATOMIC_RELEASE); break;
    case 4: __atomic_store_n(reinterpret_cast<uint32_t*>(p), static_cast<uint32_t>(value), __ATOMIC_RELEASE); break;
    default: __atomic_store_n(reinterpret_cast<uint64_t*>(p), value, __ATOMIC_RELEASE); break;
  }
}

}  // namespace hardware::nv_turing
