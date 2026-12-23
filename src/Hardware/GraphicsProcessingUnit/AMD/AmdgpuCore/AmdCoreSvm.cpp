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

#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreSvm.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreUapi.hpp"

namespace hardware::amd_core {

namespace {

namespace attr = uapi::kfd::kfd_ioctl_svm_attr_type;
using namespace uapi_err;

constexpr uint64_t bit(int index) { return 1ull << uint32_t(index); }

bool is_per_process_xnack(IpVersion gc) {
  uint32_t v = gc.base();
  return v == IpVersion{9, 4, 2}.encoded() || v == IpVersion{9, 4, 3}.encoded() || v == IpVersion{9, 4, 4}.encoded() ||
         v == IpVersion{9, 5, 0}.encoded();
}
bool at_least_10_1_1(IpVersion gc) { return gc.base() >= IpVersion{10, 1, 1}.encoded(); }

}  // namespace

bool svm_gpu_considered(IpVersion gc) { return gc.major >= 9; }

bool svm_gpu_allows_xnack(const SvmProcessGpu& gpu, bool enable) {
  if (!svm_gpu_considered(gpu.gc) || !enable) {
    return true;   // XNACK off runs everywhere; GFX 8 and older are left out of the choice
  }
  if (is_per_process_xnack(gpu.gc)) {
    return true;
  }
  if (at_least_10_1_1(gpu.gc)) {
    return false;
  }
  return !gpu.noretry;
}

bool svm_default_xnack(ArrayView<const SvmProcessGpu> gpus) {
  for (const SvmProcessGpu& gpu : gpus) {
    if (!svm_gpu_considered(gpu.gc)) {
      continue;
    }
    if (at_least_10_1_1(gpu.gc) || gpu.noretry) {
      return false;
    }
  }
  return true;
}

AmdCoreSvmRanges::AmdCoreSvmRanges(allocators::IAllocator& allocator, ISvmMemory& memory, ArrayView<const SvmProcessGpu> gpus,
                                   uint32_t page_shift, uint8_t default_granularity, bool svm_disabled)
    : allocator_(allocator),
      memory_(memory),
      page_shift_(page_shift),
      default_granularity_(default_granularity > kSvmMaxGranularity ? uint8_t(kSvmMaxGranularity) : default_granularity),
      svm_disabled_(svm_disabled),
      ranges_(allocator) {
  for (const SvmProcessGpu& gpu : gpus) {
    if (gpu_count_ == kSvmMaxGpus) [[unlikely]] {
      break;
    }
    gpus_[gpu_count_++] = gpu;
  }
  xnack_ = svm_default_xnack(ArrayView<const SvmProcessGpu>(gpus_).first(gpu_count_));
}

int AmdCoreSvmRanges::gpu_index(uint32_t gpu_id) const {
  for (uint32_t i = 0; i < gpu_count_; ++i) {
    if (gpus_[i].gpu_id == gpu_id) {
      return int(i);
    }
  }
  return -1;
}

uint64_t AmdCoreSvmRanges::supported_mask() const {
  uint64_t mask = 0;
  for (uint32_t i = 0; i < gpu_count_; ++i) {
    mask |= uint64_t(gpus_[i].svm_supported) << i;
  }
  return mask;
}

SvmRange AmdCoreSvmRanges::default_range(uint64_t first, uint64_t last) {
  SvmRange range;
  range.id = next_id_++;
  range.first_page = first;
  range.last_page = last;
  range.granularity = default_granularity_;
  range.access = xnack_ ? supported_mask() : 0;
  return range;
}

uint64_t AmdCoreSvmRanges::lower_bound(uint64_t page) const {
  uint64_t low = 0, high = ranges_.count();
  while (low < high) {
    uint64_t mid = low + (high - low) / 2;
    if (ranges_[mid].last_page < page) {
      low = mid + 1;
    } else {
      high = mid;
    }
  }
  return low;
}

bool AmdCoreSvmRanges::split_at(uint64_t page) {
  uint64_t index = lower_bound(page);
  if (index >= ranges_.count() || ranges_[index].first_page >= page) {
    return true;   // already a boundary there
  }
  SvmRange upper = ranges_[index];
  upper.id = next_id_++;
  upper.first_page = page;
  ranges_[index].last_page = page - 1;
  if (!ranges_.insert(index + 1, upper)) [[unlikely]] {
    ranges_[index].last_page = upper.last_page;   // put back as it was
    return false;
  }
  return true;
}

SvmRange* AmdCoreSvmRanges::by_id(uint64_t id) {
  for (SvmRange& range : ranges_) {
    if (range.id == id) {
      return &range;
    }
  }
  return nullptr;
}

int AmdCoreSvmRanges::check_set(ArrayView<const SvmAttribute> attributes) const {
  uint64_t supported = supported_mask();
  for (const SvmAttribute& a : attributes) {
    switch (a.type) {
      case attr::kKfdIoctlSvmAttrPreferredLoc:
      case attr::kKfdIoctlSvmAttrPrefetchLoc:
        if (a.value != kSvmLocationSystem && a.value != kSvmLocationUndefined && gpu_index(a.value) < 0) [[unlikely]] {
          return kEinval;
        }
        break;
      case attr::kKfdIoctlSvmAttrAccess:
      case attr::kKfdIoctlSvmAttrAccessInPlace:
      case attr::kKfdIoctlSvmAttrNoAccess: {
        int index = gpu_index(a.value);
        if (index < 0 || (supported & bit(index)) == 0) [[unlikely]] {
          return kEinval;
        }
        break;
      }
      case attr::kKfdIoctlSvmAttrSetFlags:
      case attr::kKfdIoctlSvmAttrClrFlags:
      case attr::kKfdIoctlSvmAttrGranularity:
        break;
      default:
        return kEinval;
    }
  }
  return 0;
}

int AmdCoreSvmRanges::set_attributes(uint64_t first_page, uint64_t pages, ArrayView<const SvmAttribute> attributes) {
  if (svm_disabled_) [[unlikely]] {
    return kEperm;
  }
  uint64_t page_limit = 1ull << (64 - page_shift_);
  if (pages == 0 || first_page >= page_limit || pages > page_limit - first_page) [[unlikely]] {
    return kEinval;
  }
  uint64_t last_page = first_page + pages - 1;
  if (int r = check_set(attributes); r != 0) [[unlikely]] {
    return r;
  }
  if (!memory_.cpu_range_valid(first_page, last_page)) [[unlikely]] {
    return kEfault;
  }
  kernel::ScopedMutex hold(lock_);
  // Room for everything first, so that the list is never left half updated: two splits and a gap around every overlapped range.
  uint64_t overlapped = 0;
  for (uint64_t i = lower_bound(first_page); i < ranges_.count() && ranges_[i].first_page <= last_page; ++i) {
    ++overlapped;
  }
  if (!ranges_.reserve(ranges_.count() + overlapped + 3)) [[unlikely]] {
    return kEnomem;
  }
  if (!split_at(first_page) || !split_at(last_page + 1)) [[unlikely]] {
    return kEnomem;
  }
  uint64_t index = lower_bound(first_page);
  uint64_t begin = index;
  uint64_t cursor = first_page;
  while (cursor <= last_page) {
    if (index < ranges_.count() && ranges_[index].first_page == cursor) {
      cursor = ranges_[index].last_page + 1;
      ++index;
      continue;
    }
    uint64_t gap_end = index < ranges_.count() && ranges_[index].first_page <= last_page ? ranges_[index].first_page - 1 : last_page;
    if (!ranges_.insert(index, default_range(cursor, gap_end))) [[unlikely]] {
      return kEnomem;   // not reached: the room was reserved
    }
    ++index;
    cursor = gap_end + 1;
  }
  uint64_t end = index;

  int result = 0;
  for (uint64_t i = begin; i < end; ++i) {
    SvmRange& range = ranges_[i];
    uint64_t before = range.access | range.access_in_place;
    bool update_mapping = false;
    for (const SvmAttribute& a : attributes) {
      switch (a.type) {
        case attr::kKfdIoctlSvmAttrPreferredLoc: range.preferred = a.value; break;
        case attr::kKfdIoctlSvmAttrPrefetchLoc: range.prefetch = a.value; break;
        case attr::kKfdIoctlSvmAttrAccess: {
          uint64_t b = bit(gpu_index(a.value));
          range.access |= b;
          range.access_in_place &= ~b;
          update_mapping = true;
          break;
        }
        case attr::kKfdIoctlSvmAttrAccessInPlace: {
          uint64_t b = bit(gpu_index(a.value));
          range.access_in_place |= b;
          range.access &= ~b;
          update_mapping = true;
          break;
        }
        case attr::kKfdIoctlSvmAttrNoAccess: {
          uint64_t b = bit(gpu_index(a.value));
          range.access &= ~b;
          range.access_in_place &= ~b;
          update_mapping = true;
          break;
        }
        case attr::kKfdIoctlSvmAttrSetFlags:
          range.flags |= a.value;
          update_mapping = true;
          break;
        case attr::kKfdIoctlSvmAttrClrFlags:
          range.flags &= ~a.value;
          update_mapping = true;
          break;
        case attr::kKfdIoctlSvmAttrGranularity:
          range.granularity = uint8_t(a.value < kSvmMaxGranularity ? a.value : kSvmMaxGranularity);
          break;
        default:
          break;   // refused by check_set
      }
    }
    // PREFETCH_LOC migrates at once when the pages are elsewhere.
    bool migrated = false;
    if (range.prefetch != kSvmLocationUndefined && range.prefetch != range.actual) {
      int r = memory_.migrate(range.id, range.first_page, range.last_page, range.prefetch);
      if (r == 0) {
        range.actual = range.prefetch;
        migrated = true;
      } else if (result == 0) [[unlikely]] {
        result = r;
      }
    }
    uint64_t now = range.access | range.access_in_place;
    uint64_t lost = before & ~now;
    if (lost != 0) {
      memory_.unmap(range.id, range.first_page, range.last_page, lost);
    }
    bool up_front = !xnack_ || (range.flags & uapi::kfd::kKfdIoctlSvmFlagGpuAlwaysMapped) != 0;
    if ((migrated || update_mapping) && up_front && now != 0) {
      int r = memory_.map(range.id, range.first_page, range.last_page, now, range.flags);
      if (r != 0 && result == 0) [[unlikely]] {
        result = r;
      }
    }
  }
  return result;
}

int AmdCoreSvmRanges::get_attributes(uint64_t first_page, uint64_t pages, ArrayView<SvmAttribute> attributes) {
  if (svm_disabled_) [[unlikely]] {
    return kEperm;
  }
  uint64_t page_limit = 1ull << (64 - page_shift_);
  if (pages == 0 || first_page >= page_limit || pages > page_limit - first_page) [[unlikely]] {
    return kEinval;
  }
  uint64_t last_page = first_page + pages - 1;
  for (const SvmAttribute& a : attributes) {
    if (a.type > attr::kKfdIoctlSvmAttrGranularity) [[unlikely]] {
      return kEinval;
    }
    bool access = a.type == attr::kKfdIoctlSvmAttrAccess || a.type == attr::kKfdIoctlSvmAttrAccessInPlace ||
                  a.type == attr::kKfdIoctlSvmAttrNoAccess;
    if (access && gpu_index(a.value) < 0) [[unlikely]] {
      return kEinval;
    }
  }
  if (!memory_.cpu_range_valid(first_page, last_page)) [[unlikely]] {
    return kEfault;
  }
  kernel::ScopedMutex hold(lock_);
  uint32_t location = kSvmLocationUndefined, prefetch = kSvmLocationUndefined;
  uint32_t flags_and = kSvmDefaultFlags, flags_or = kSvmDefaultFlags;
  uint32_t granularity = default_granularity_;
  uint64_t access = 0, in_place = 0;
  uint64_t i = lower_bound(first_page);
  if (i >= ranges_.count() || ranges_[i].first_page > last_page) {
    access = xnack_ ? supported_mask() : 0;   // no range: the defaults
  } else {
    access = in_place = supported_mask();
    flags_and = ~0u;
    flags_or = 0;
    granularity = 0xFF;
    bool first = true, location_open = true, prefetch_open = true;
    for (; i < ranges_.count() && ranges_[i].first_page <= last_page; ++i) {
      const SvmRange& range = ranges_[i];
      // A location that differs between ranges, or is undefined in one of them, is undefined.
      if (location_open) {
        if (range.preferred == kSvmLocationUndefined || (!first && location != range.preferred)) {
          location = kSvmLocationUndefined;
          location_open = false;
        } else {
          location = range.preferred;
        }
      }
      if (prefetch_open) {
        if (range.prefetch == kSvmLocationUndefined || (!first && prefetch != range.prefetch)) {
          prefetch = kSvmLocationUndefined;
          prefetch_open = false;
        } else {
          prefetch = range.prefetch;
        }
      }
      access &= range.access;
      in_place &= range.access_in_place;
      flags_and &= range.flags;
      flags_or |= range.flags;
      granularity = range.granularity < granularity ? range.granularity : granularity;
      first = false;
    }
  }
  for (SvmAttribute& a : attributes) {
    switch (a.type) {
      case attr::kKfdIoctlSvmAttrPreferredLoc: a.value = location; break;
      case attr::kKfdIoctlSvmAttrPrefetchLoc: a.value = prefetch; break;
      case attr::kKfdIoctlSvmAttrAccess:
      case attr::kKfdIoctlSvmAttrAccessInPlace:
      case attr::kKfdIoctlSvmAttrNoAccess: {
        uint64_t b = bit(gpu_index(a.value));
        a.type = (access & b) ? attr::kKfdIoctlSvmAttrAccess
                              : ((in_place & b) ? attr::kKfdIoctlSvmAttrAccessInPlace : attr::kKfdIoctlSvmAttrNoAccess);
        break;
      }
      case attr::kKfdIoctlSvmAttrSetFlags: a.value = flags_and; break;
      case attr::kKfdIoctlSvmAttrClrFlags: a.value = ~flags_or; break;
      case attr::kKfdIoctlSvmAttrGranularity: a.value = granularity; break;
      default: break;
    }
  }
  return 0;
}

int AmdCoreSvmRanges::set_xnack_mode(int32_t requested, bool has_queues, int32_t* current) {
  kernel::ScopedMutex hold(lock_);
  if (requested >= 0) {
    if (has_queues) [[unlikely]] {
      return kEbusy;
    }
    bool want = requested != 0;
    if (want != xnack_) {
      for (uint32_t i = 0; i < gpu_count_; ++i) {
        if (!svm_gpu_allows_xnack(gpus_[i], want)) [[unlikely]] {
          return kEperm;
        }
      }
      xnack_ = want;
    }
  }
  if (current) {
    *current = xnack_ ? 1 : 0;
  }
  return 0;
}

bool AmdCoreSvmRanges::xnack_enabled() const {
  kernel::ScopedMutex hold(lock_);
  return xnack_;
}

int AmdCoreSvmRanges::ioctl_svm(ByteView args) {
  namespace f = uapi::kfd::kfd_ioctl_svm_args;
  namespace fa = uapi::kfd::kfd_ioctl_svm_attribute;
  if (args.size() < f::kSize) [[unlikely]] {
    return kEinval;
  }
  ConstByteView in = args;
  uint64_t start = uapi_get(in, f::start_addr).value_or(0);
  uint64_t size = uapi_get(in, f::size_).value_or(0);
  uint32_t op = uint32_t(uapi_get(in, f::op).value_or(~0u));
  uint32_t nattr = uint32_t(uapi_get(in, f::nattr).value_or(0));
  uint64_t page_mask = (1ull << page_shift_) - 1;
  if ((start & page_mask) != 0 || (size & page_mask) != 0 || size == 0 || size > ~0ull - start) [[unlikely]] {
    return kEinval;
  }
  if (nattr > (args.size() - f::kSize) / fa::kSize) [[unlikely]] {
    return kEinval;   // the attributes must lie inside the copied buffer
  }
  if (op != uapi::kfd::kfd_ioctl_svm_op::kKfdIoctlSvmOpSetAttr && op != uapi::kfd::kfd_ioctl_svm_op::kKfdIoctlSvmOpGetAttr) [[unlikely]] {
    return kEinval;
  }
  List<SvmAttribute> attributes(allocator_);
  if (nattr != 0 && !attributes.reserve(nattr)) [[unlikely]] {
    return kEnomem;
  }
  for (uint32_t i = 0; i < nattr; ++i) {
    ConstByteView entry = in.subview(f::kSize + uint64_t(i) * fa::kSize, fa::kSize);
    SvmAttribute a;
    a.type = uint32_t(uapi_get(entry, fa::type).value_or(0));
    a.value = uint32_t(uapi_get(entry, fa::value).value_or(0));
    if (!attributes.push_back(a)) [[unlikely]] {
      return kEnomem;
    }
  }
  uint64_t first = start >> page_shift_, pages = size >> page_shift_;
  if (op == uapi::kfd::kfd_ioctl_svm_op::kKfdIoctlSvmOpSetAttr) {
    return set_attributes(first, pages, attributes.view());
  }
  int r = get_attributes(first, pages, attributes.view());
  if (r != 0) [[unlikely]] {
    return r;
  }
  for (uint32_t i = 0; i < nattr; ++i) {
    ByteView entry = args.subview(f::kSize + uint64_t(i) * fa::kSize, fa::kSize);
    (void)uapi_put(entry, fa::type, attributes[i].type);
    (void)uapi_put(entry, fa::value, attributes[i].value);
  }
  return 0;
}

int AmdCoreSvmRanges::ioctl_set_xnack_mode(ByteView args, bool has_queues) {
  namespace f = uapi::kfd::kfd_ioctl_set_xnack_mode_args;
  if (args.size() < f::kSize) [[unlikely]] {
    return kEinval;
  }
  int32_t requested = int32_t(uapi_get(ConstByteView(args), f::xnack_enabled).value_or(0));
  int32_t current = 0;
  int r = set_xnack_mode(requested, has_queues, &current);
  if (r == 0 && requested < 0) {
    (void)uapi_put(args, f::xnack_enabled, uint64_t(uint32_t(current)));
  }
  return r;
}

int AmdCoreSvmRanges::remove(uint64_t first_page, uint64_t last_page) {
  if (first_page > last_page) [[unlikely]] {
    return kEinval;
  }
  kernel::ScopedMutex hold(lock_);
  if (!ranges_.reserve(ranges_.count() + 2)) [[unlikely]] {
    return kEnomem;
  }
  if (!split_at(first_page) || (last_page != ~0ull && !split_at(last_page + 1))) [[unlikely]] {
    return kEnomem;
  }
  uint64_t i = lower_bound(first_page);
  while (i < ranges_.count() && ranges_[i].first_page <= last_page) {
    const SvmRange& range = ranges_[i];
    uint64_t gpus = range.access | range.access_in_place;
    if (gpus != 0) {
      memory_.unmap(range.id, range.first_page, range.last_page, gpus);
    }
    (void)ranges_.remove_at(i);
  }
  return 0;
}

void AmdCoreSvmRanges::fill_info(const SvmRange& range, uint32_t gpu_id, SvmRangeInfo* out) const {
  int index = gpu_index(gpu_id);
  uint64_t b = index < 0 ? 0 : bit(index);
  out->id = range.id;
  out->first_page = range.first_page;
  out->last_page = range.last_page;
  out->skip_recovery = range.skip_recovery;
  out->validated_us = range.validated_us;
  out->preferred = range.preferred;
  out->actual = range.actual;
  out->access = (range.access & b) != 0;
  out->access_in_place = (range.access_in_place & b) != 0;
  out->granularity = range.granularity;
}

bool AmdCoreSvmRanges::find(uint64_t page, uint32_t gpu_id, SvmRangeInfo* out) const {
  kernel::ScopedMutex hold(lock_);
  uint64_t i = lower_bound(page);
  if (i >= ranges_.count() || ranges_[i].first_page > page) {
    return false;
  }
  if (out) {
    fill_info(ranges_[i], gpu_id, out);
  }
  return true;
}

int AmdCoreSvmRanges::create_unregistered(uint64_t vma_first, uint64_t vma_last, uint64_t page, uint32_t gpu_id, SvmRangeInfo* out) {
  if (vma_first > vma_last || page < vma_first || page > vma_last) [[unlikely]] {
    return kEinval;
  }
  kernel::ScopedMutex hold(lock_);
  uint64_t i = lower_bound(page);
  if (i < ranges_.count() && ranges_[i].first_page <= page) [[unlikely]] {
    return kEexist;
  }
  uint64_t first = vma_first, last = vma_last;
  if (i > 0 && ranges_[i - 1].last_page >= first) {
    first = ranges_[i - 1].last_page + 1;
  }
  if (i < ranges_.count() && ranges_[i].first_page <= last) {
    last = ranges_[i].first_page - 1;
  }
  SvmRange range = default_range(first, last);
  if (!ranges_.insert(i, range)) [[unlikely]] {
    return kEnomem;
  }
  if (out) {
    fill_info(range, gpu_id, out);
  }
  return 0;
}

void AmdCoreSvmRanges::set_actual(uint64_t range_id, uint32_t location) {
  kernel::ScopedMutex hold(lock_);
  if (SvmRange* range = by_id(range_id)) {
    range->actual = location;
  }
}

void AmdCoreSvmRanges::set_validated(uint64_t range_id, uint64_t now_us) {
  kernel::ScopedMutex hold(lock_);
  if (SvmRange* range = by_id(range_id)) {
    range->validated_us = now_us;
  }
}

void AmdCoreSvmRanges::set_skip_recovery(uint64_t range_id, bool skip) {
  kernel::ScopedMutex hold(lock_);
  if (SvmRange* range = by_id(range_id)) {
    range->skip_recovery = skip;
  }
}

uint64_t AmdCoreSvmRanges::count() const {
  kernel::ScopedMutex hold(lock_);
  return ranges_.count();
}

Optional<SvmRange> AmdCoreSvmRanges::range_at(uint64_t page) const {
  kernel::ScopedMutex hold(lock_);
  uint64_t i = lower_bound(page);
  if (i >= ranges_.count() || ranges_[i].first_page > page) {
    return {};
  }
  return ranges_[i];
}

}  // namespace hardware::amd_core
