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

#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcLmtt.hpp"

namespace hardware::intel_uc {

namespace {
constexpr uint64_t kMlLimit = uint64_t{1} << kLmttHawMultiLevel;
constexpr uint64_t kLmemCfgLimit = uint64_t{kLmemCfgPointerMask} * kLmttTableAlign + kLmttTableAlign;   // 2^47

// A 64-bit entry as two dwords: set high then low (the valid bit is in the low dword), clear low then high, so that the device never sees
// a valid half-written entry.
void store64(const UcSharedDwords& words, uint64_t index, uint64_t value) {
  if (value & kLmttValid) {
    words.store(2 * index + 1, static_cast<uint32_t>(value >> 32));
    UcSharedDwords::publish_fence();
    words.store(2 * index, static_cast<uint32_t>(value));
  } else {
    words.store(2 * index, static_cast<uint32_t>(value));
    UcSharedDwords::publish_fence();
    words.store(2 * index + 1, static_cast<uint32_t>(value >> 32));
  }
}
uint64_t load64(const UcSharedDwords& words, uint64_t index) { return words.load(2 * index) | uint64_t{words.load(2 * index + 1)} << 32; }
}  // namespace

const char* uc_lmtt_status_name(UcLmttStatus status) {
  switch (status) {
    case UcLmttStatus::Ok: return "ok";
    case UcLmttStatus::NotDiscrete: return "not discrete";
    case UcLmttStatus::NotReady: return "not ready";
    case UcLmttStatus::BadVf: return "bad VF";
    case UcLmttStatus::BadSize: return "bad size";
    case UcLmttStatus::BadAddress: return "bad address";
    case UcLmttStatus::OutOfMemory: return "out of memory";
    case UcLmttStatus::BadTable: return "bad table";
    case UcLmttStatus::AlreadyPrepared: return "already prepared";
    case UcLmttStatus::NotPrepared: return "not prepared";
    case UcLmttStatus::OutOfRange: return "out of range";
    case UcLmttStatus::InvalidateFailed: return "invalidate failed";
    case UcLmttStatus::ReadBackMismatch: return "read-back mismatch";
  }
  return "?";
}

UcLmtt::UcLmtt(IUcLmttOwner& owner, const UcPlatform& platform, const UcLmttOptions& options)
    : owner_(owner), platform_(platform), layout_(uc_lmtt_layout(platform)),
      haw_(layout_ == UcLmttLayout::MultiLevel ? kLmttHawMultiLevel : (options.large_haw ? kLmttHawLarge : kLmttHaw)) {}

UcLmtt::~UcLmtt() { release(); }

uint64_t UcLmtt::leaf_table_bytes() const {
  return layout_ == UcLmttLayout::TwoLevel ? (max_vf_bytes() / kLmttPageBytes) * 4 : uint64_t{kLmttMlL0Entries} * 4;
}
uint64_t UcLmtt::vram_limit() const { return layout_ == UcLmttLayout::TwoLevel ? max_vf_bytes() : kMlLimit; }
uint64_t UcLmtt::table_limit() const { return layout_ == UcLmttLayout::TwoLevel ? max_vf_bytes() : kMlLimit; }

UcLmttStatus UcLmtt::allocate(uint64_t bytes, uint64_t address_limit, UcLmttBlock* out) {
  UcLmttBlock block;
  if (!owner_.allocate_table(bytes, &block)) [[unlikely]] return UcLmttStatus::OutOfMemory;
  const bool fits = block.cpu.size() >= bytes && (block.vram & (kLmttTableAlign - 1)) == 0 && block.vram < address_limit &&
                    bytes <= address_limit - block.vram;
  // (UcSharedDwords is empty when the mapping is not dword aligned.)
  const UcSharedDwords words = fits ? UcSharedDwords(block.cpu.first(bytes)) : UcSharedDwords();
  if (!words.valid()) [[unlikely]] {
    owner_.release_table(block);
    return UcLmttStatus::BadTable;
  }
  // Whatever the owner gives, every entry starts invalid.
  words.fill(0, words.count(), 0);
  owner_.table_written(words.bytes());
  *out = block;
  return UcLmttStatus::Ok;
}

void UcLmtt::free_block(UcLmttBlock* block) {
  if (block->cpu.size() != 0) owner_.release_table(*block);
  *block = UcLmttBlock();
}

void UcLmtt::free_vf(Vf& vf) {
  free_block(&vf.leaves);
  free_block(&vf.directory);
  vf.bytes = 0;
  vf.l0_tables = 0;
  vf.prepared = false;
}

UcLmttStatus UcLmtt::init() {
  kernel::ScopedMutex hold(mutex_);
  if (!uc_has_lmtt(platform_)) [[unlikely]] return UcLmttStatus::NotDiscrete;
  if (ready_) return UcLmttStatus::Ok;
  const uint64_t bytes = uint64_t{kLmttRootEntries} * (layout_ == UcLmttLayout::TwoLevel ? 4 : 8);
  const UcLmttStatus status = allocate(bytes, kLmemCfgLimit, &root_);
  if (status != UcLmttStatus::Ok) [[unlikely]] return status;
  ready_ = true;
  return UcLmttStatus::Ok;
}

void UcLmtt::release() {
  kernel::ScopedMutex hold(mutex_);
  for (Vf& vf : vf_) free_vf(vf);
  free_block(&root_);
  ready_ = false;
}

UcLmttStatus UcLmtt::program(driver::IRegisterSpace& gt, const UcPlatform& gt_platform) {
  kernel::ScopedMutex hold(mutex_);
  if (!uc_has_lmtt(platform_)) [[unlikely]] return UcLmttStatus::NotDiscrete;
  if (!ready_) [[unlikely]] return UcLmttStatus::NotReady;
  const uint32_t value = uc_lmem_cfg(root_.vram);
  if (gt_platform.graphics_ip < 2000) {
    gt.write32(kLmemCfg, value);
    return UcLmttStatus::Ok;
  }
  if (!gt_platform.media_gt) {
    owner_.multicast_write32(kXe2LmemCfg, value);
    if (gt_platform.platform == UcPlatformId::CrescentIsland) gt.write32(kMertLmemCfg, value);
    return UcLmttStatus::Ok;
  }
  gt.write32(kXe2LmemCfg, value);
  if (gt_platform.media_ip >= 3500 && gt.read32(kXe2LmemCfg) != value) [[unlikely]] return UcLmttStatus::ReadBackMismatch;
  return UcLmttStatus::Ok;
}

UcLmttStatus UcLmtt::prepare(uint32_t vfid, uint64_t bytes) {
  kernel::ScopedMutex hold(mutex_);
  if (!ready_) [[unlikely]] return UcLmttStatus::NotReady;
  if (vfid < 1 || vfid > kUcMaxVfs) [[unlikely]] return UcLmttStatus::BadVf;
  if (bytes == 0 || (bytes & (kLmttPageBytes - 1)) != 0 || bytes > max_vf_bytes()) [[unlikely]] return UcLmttStatus::BadSize;
  Vf& vf = vf_[vfid];
  if (vf.prepared) [[unlikely]] return UcLmttStatus::AlreadyPrepared;

  if (layout_ == UcLmttLayout::TwoLevel) {
    const UcLmttStatus status = allocate(leaf_table_bytes(), table_limit(), &vf.leaves);
    if (status != UcLmttStatus::Ok) [[unlikely]] return status;
    const UcSharedDwords root(root_.cpu);
    UcSharedDwords::publish_fence();
    root.store(vfid, uc_lmtt2_pde(vf.leaves.vram));
    owner_.table_written(root.subview(vfid, 1).bytes());
  } else {
    const uint32_t tables = static_cast<uint32_t>((bytes + kLmttMlL0Span - 1) / kLmttMlL0Span);
    UcLmttStatus status = allocate(uint64_t{kLmttMlL1Entries} * 8, table_limit(), &vf.directory);
    if (status == UcLmttStatus::Ok) status = allocate(uint64_t{tables} * leaf_table_bytes(), table_limit(), &vf.leaves);
    if (status != UcLmttStatus::Ok) [[unlikely]] {
      free_vf(vf);
      return status;
    }
    const UcSharedDwords l1(vf.directory.cpu.first(uint64_t{kLmttMlL1Entries} * 8));
    for (uint32_t i = 0; i < tables; ++i) store64(l1, i, uc_lmttml_pde(vf.leaves.vram + uint64_t{i} * leaf_table_bytes()));
    owner_.table_written(l1.subview(0, uint64_t{tables} * 2).bytes());
    vf.l0_tables = tables;
    const UcSharedDwords root(root_.cpu);
    UcSharedDwords::publish_fence();
    store64(root, vfid, uc_lmttml_pde(vf.directory.vram));
    owner_.table_written(root.subview(2 * uint64_t{vfid}, 2).bytes());
  }
  vf.bytes = bytes;
  vf.prepared = true;
  // (Nothing valid changed yet, but the walk caches may hold the old invalid root entry.)
  if (!owner_.invalidate_lmtt()) [[unlikely]] return UcLmttStatus::InvalidateFailed;
  return UcLmttStatus::Ok;
}

UcLmttStatus UcLmtt::populate(uint32_t vfid, uint64_t offset, ArrayView<const UcLmttExtent> extents) {
  kernel::ScopedMutex hold(mutex_);
  if (!ready_) [[unlikely]] return UcLmttStatus::NotReady;
  if (vfid < 1 || vfid > kUcMaxVfs) [[unlikely]] return UcLmttStatus::BadVf;
  Vf& vf = vf_[vfid];
  if (!vf.prepared) [[unlikely]] return UcLmttStatus::NotPrepared;
  if ((offset & (kLmttPageBytes - 1)) != 0) [[unlikely]] return UcLmttStatus::BadAddress;
  if (offset > vf.bytes) [[unlikely]] return UcLmttStatus::OutOfRange;
  // Every extent is checked before anything is written.
  uint64_t end = offset;
  for (const UcLmttExtent& extent : extents) {
    if (((extent.vram | extent.bytes) & (kLmttPageBytes - 1)) != 0 || extent.bytes == 0) [[unlikely]] return UcLmttStatus::BadAddress;
    if (extent.vram >= vram_limit() || extent.bytes > vram_limit() - extent.vram) [[unlikely]] return UcLmttStatus::BadAddress;
    if (extent.bytes > vf.bytes - end) [[unlikely]] return UcLmttStatus::OutOfRange;
    end += extent.bytes;
  }
  const UcSharedDwords leaves(vf.leaves.cpu.first(layout_ == UcLmttLayout::TwoLevel ? leaf_table_bytes() : uint64_t{vf.l0_tables} * leaf_table_bytes()));
  uint64_t index = offset / kLmttPageBytes;
  const uint64_t first = index;
  for (const UcLmttExtent& extent : extents) {
    for (uint64_t page = 0; page < extent.bytes / kLmttPageBytes; ++page, ++index) {
      const uint64_t vram = extent.vram + page * kLmttPageBytes;
      // Multi-level: the level-0 tables follow each other, so the VF page number indexes them as one array.
      leaves.store(index, layout_ == UcLmttLayout::TwoLevel ? uc_lmtt2_pte(vram) : uc_lmttml_pte(vram));
    }
  }
  if (index != first) owner_.table_written(leaves.subview(first, index - first).bytes());
  if (!owner_.invalidate_lmtt()) [[unlikely]] return UcLmttStatus::InvalidateFailed;
  return UcLmttStatus::Ok;
}

UcLmttStatus UcLmtt::drop(uint32_t vfid) {
  kernel::ScopedMutex hold(mutex_);
  if (!ready_) [[unlikely]] return UcLmttStatus::NotReady;
  if (vfid < 1 || vfid > kUcMaxVfs) [[unlikely]] return UcLmttStatus::BadVf;
  Vf& vf = vf_[vfid];
  if (!vf.prepared) return UcLmttStatus::Ok;
  const UcSharedDwords root(root_.cpu);
  if (layout_ == UcLmttLayout::TwoLevel) {
    root.store(vfid, 0);
    owner_.table_written(root.subview(vfid, 1).bytes());
  } else {
    store64(root, vfid, 0);
    owner_.table_written(root.subview(2 * uint64_t{vfid}, 2).bytes());
  }
  // The device may still walk the old tables until the invalidation is done: keep them when it fails.
  if (!owner_.invalidate_lmtt()) [[unlikely]] return UcLmttStatus::InvalidateFailed;
  free_vf(vf);
  return UcLmttStatus::Ok;
}

uint64_t UcLmtt::prepared_bytes(uint32_t vfid) const {
  if (vfid < 1 || vfid > kUcMaxVfs) [[unlikely]] return 0;
  kernel::ScopedMutex hold(mutex_);
  return vf_[vfid].prepared ? vf_[vfid].bytes : 0;
}

bool UcLmtt::translate(uint32_t vfid, uint64_t offset, uint64_t* vram) const {
  if (vfid < 1 || vfid > kUcMaxVfs) [[unlikely]] return false;
  kernel::ScopedMutex hold(mutex_);
  const Vf& vf = vf_[vfid];
  if (!ready_ || !vf.prepared) return false;
  const UcSharedDwords root(root_.cpu);
  const uint64_t page = offset / kLmttPageBytes;
  if (layout_ == UcLmttLayout::TwoLevel) {
    const uint32_t pde = root.load(vfid);
    const uint32_t field_bits = haw_ - 16;   // bits (HAW-13):4
    const uint64_t table = uint64_t{(pde >> 4) & ((1u << field_bits) - 1)} * kLmttTableAlign;
    if (!(pde & kLmttValid) || table != vf.leaves.vram || page >= max_vf_bytes() / kLmttPageBytes) return false;
    const uint32_t pte = UcSharedDwords(vf.leaves.cpu.first(leaf_table_bytes())).load(page);
    if (!(pte & kLmttValid)) return false;
    *vram = uint64_t{(pte >> 5) & ((1u << (haw_ - 21)) - 1)} * kLmttPageBytes + (offset & (kLmttPageBytes - 1));   // bits (HAW-17):5
    return true;
  }
  const uint64_t l2 = load64(root, vfid);
  const uint64_t l1_table = ((l2 >> 4) & 0xFFFFFFFFull) * kLmttTableAlign;   // bits 35:4
  if (!(l2 & kLmttValid) || l1_table != vf.directory.vram || offset >= kMlLimit) return false;
  const uint64_t l1 = load64(UcSharedDwords(vf.directory.cpu.first(uint64_t{kLmttMlL1Entries} * 8)), offset / kLmttMlL0Span);
  const uint64_t l0_table = ((l1 >> 4) & 0xFFFFFFFFull) * kLmttTableAlign;
  if (!(l1 & kLmttValid) || l0_table < vf.leaves.vram) return false;
  const uint64_t which = (l0_table - vf.leaves.vram) / leaf_table_bytes();
  if (which >= vf.l0_tables || (l0_table - vf.leaves.vram) % leaf_table_bytes() != 0) return false;
  const UcSharedDwords leaves(vf.leaves.cpu.first(uint64_t{vf.l0_tables} * leaf_table_bytes()));
  const uint32_t pte = leaves.load(which * kLmttMlL0Entries + page % kLmttMlL0Entries);
  if (!(pte & kLmttValid)) return false;
  *vram = uint64_t{pte >> 5} * kLmttPageBytes + (offset & (kLmttPageBytes - 1));   // bits 31:5
  return true;
}

}  // namespace hardware::intel_uc
