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

#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcAds.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcFeatures.hpp"

namespace hardware::intel_uc {

namespace {

constexpr uint32_t page_align(uint32_t bytes) { return (bytes + (kUcAdsPage - 1)) & ~(kUcAdsPage - 1); }
constexpr uint32_t list_align(uint32_t bytes) { return (bytes + 63) & ~uint32_t{63}; }
constexpr uint32_t capture_list_bytes(uint32_t entries) { return list_align(4 + entries * uint32_t{sizeof(UcGucMmioReg)}); }

// Adds entries to a list being built; counts past the end so the caller learns the size it needs.
class RegList {
 public:
  explicit RegList(ArrayView<UcMmioReg> out) : out_(out) {}
  void add(uint32_t offset, uint32_t flags = 0) {
    if (count_ < out_.size()) out_[count_] = UcMmioReg{offset, flags};
    ++count_;
  }
  void add64(uint32_t low, uint32_t high) {
    add(low);
    add(high);
  }
  uint32_t count() const { return count_; }

 private:
  ArrayView<UcMmioReg> out_;
  uint32_t count_ = 0;
};

bool xe_lp(const UcPlatform& p) { return uc_graphics_in(p, 1200, 1210); }

}  // namespace

const char* uc_ads_status_name(UcAdsStatus status) {
  switch (status) {
    case UcAdsStatus::Ok: return "ok";
    case UcAdsStatus::BadConfig: return "bad configuration";
    case UcAdsStatus::TooManyRegisters: return "too many registers";
    case UcAdsStatus::OutOfMemory: return "out of memory";
    case UcAdsStatus::NotCreated: return "not created";
    case UcAdsStatus::KlvListTooLong: return "workaround KLV list too long";
  }
  return "?";
}

// --- generic_gt_sysinfo

UcMediaEngineMasks uc_media_engine_masks(const UcPlatform& p, uint32_t fuse) {
  UcMediaEngineMasks masks;
  masks.vdbox = fuse & 0xFF;
  masks.vebox = (fuse >> 16) & 0xF;
  if (p.media_ip < 1255) {
    masks.vdbox = ~masks.vdbox & 0xFF;
    masks.vebox = ~masks.vebox & 0xF;
  }
  return masks;
}

uint32_t uc_vdbox_sfc_mask(const UcPlatform& p, uint32_t vdbox_mask, uint32_t sfc_fuse) {
  uint32_t out = 0;
  if (p.graphics_ip < 1100) return 0;   // Gen9: no rule in 8.4
  if (p.graphics_ip < 1200) {
    // Gen11: every even logical VDBOX instance (logical = position among the present physical ones).
    uint32_t logical = 0;
    for (uint32_t physical = 0; physical < 8; ++physical) {
      if (!(vdbox_mask & (1u << physical))) continue;
      out |= (logical % 2 == 0 ? 1u : 0u) << physical;
      ++logical;
    }
    return out;
  }
  const uint32_t sfc_enable = (sfc_fuse >> 24) & 0xF;
  for (uint32_t physical = 0; physical < 8; ++physical) {
    if (!(vdbox_mask & (1u << physical))) continue;
    // Even instances own their pair's SFC; an odd one takes it when the even one before it is fused off.
    bool has = (physical % 2 == 0) || !(vdbox_mask & (1u << (physical - 1)));
    if (p.media_ip >= 1255) has = has && (sfc_enable & (1u << (physical / 2)));
    out |= uint32_t{has} << physical;
  }
  return out;
}

// --- Capture lists (15.5)

uint32_t uc_capture_global_list(ArrayView<UcMmioReg> out) {
  RegList list(out);
  list.add(ads_reg::kForcewakeGt);
  return list.count();
}

uint32_t uc_capture_class_list(const UcPlatform& p, uint8_t capture_class, ArrayView<const UcMmioReg> steered, ArrayView<UcMmioReg> out) {
  RegList list(out);
  if (capture_class == kUcCaptureRenderCompute) {
    list.add(ads_reg::kRcuMode);
    if (xe_lp(p)) {
      list.add(ads_reg::kScInstdone);
      list.add(ads_reg::kScInstdoneExtra);
      list.add(ads_reg::kScInstdoneExtra2);
    }
    for (const UcMmioReg& reg : steered) list.add(reg.offset, reg.flags);
  } else if (capture_class == kUcCaptureVideoEnhance) {
    for (uint32_t n = 0; n < 4; ++n) list.add(ads_reg::kSfcDone0 + n * ads_reg::kSfcDoneStride);
  }
  return list.count();
}

uint32_t uc_capture_instance_list(const UcPlatform& p, uint8_t capture_class, ArrayView<UcMmioReg> out) {
  using namespace ads_reg;
  RegList list(out);
  static constexpr uint32_t kSingles[] = {kRingHwstam, kRingHwsPga, kRingHead, kRingTail, kRingCtl, kRingMiMode, kGfxMode, kRingEsr,
                                         kRingEmr, kRingEir, kRingImr, kRingIpehr, kRingInstdone, kIndirectRingState, kRingCurrentLrca};
  for (const uint32_t offset : kSingles) list.add(offset);
  list.add64(kRingActhd, kRingActhdUdw);
  list.add64(kRingBbaddr, kRingBbaddrUdw);
  list.add64(kRingStart, kRingStartUdw);
  list.add64(kRingDmaFadd, kRingDmaFaddUdw);
  list.add64(kRingExeclistStatusLo, kRingExeclistStatusHi);
  list.add64(kRingExeclistSqContentsLo, kRingExeclistSqContentsHi);
  if (capture_class == kUcCaptureRenderCompute && p.graphics_ip >= 3500) list.add(kRingCsmqdebug);   // Xe3p
  return list.count();
}

// --- UcAds

uint32_t UcAds::engine_register_bound(const UcAdsEngine& engine) const {
  uint32_t bound = static_cast<uint32_t>(engine.registers.size()) + 2;   // + RING_HWS_PGA, RING_IMR
  bound += engine.holds_ccs_mode;
  if (engine.guc_class == kUcClassRender && uc_wa_1607983814(platform_)) bound += ads_reg::kLncfcmocsCount;
  bound += uc_wants_ring_idledly(platform_);
  return bound;
}

UcAdsStatus UcAds::create_minimal(IUcGgtt& ggtt, uint64_t ggtt_floor, uint64_t ggtt_top, const UcAdsConfig& config) {
  for (const UcAdsGolden& golden : config.golden)
    if (golden.context_bytes != 0 || golden.register_state_bytes != 0) [[unlikely]] return UcAdsStatus::BadConfig;
  if (!config.engines.empty() || config.page_faults || !config.capture_steered.empty()) [[unlikely]] return UcAdsStatus::BadConfig;
  if (config.private_data_size > 64u * 1024 * 1024) [[unlikely]] return UcAdsStatus::BadConfig;
  platform_ = *config.platform;
  minimal_ = true;
  UcAdsLayout layout;
  layout.regset = kUcAdsRegsetOffset;
  layout.regset_bytes = 0;
  uint32_t cursor = page_align(layout.regset);
  layout.minimal_golden = cursor;
  cursor += kUcAdsPage;
  layout.private_bytes = page_align(config.private_data_size);
  layout.private_data = layout.private_bytes ? cursor : 0;
  cursor += layout.private_bytes;
  layout.total = cursor;
  layout_ = layout;
  if (!memory_.allocate(ggtt, layout_.total, UcMemoryPlace::System, ggtt_floor, ggtt_top)) [[unlikely]] {
    layout_ = UcAdsLayout();
    minimal_ = false;
    return UcAdsStatus::OutOfMemory;
  }
  return UcAdsStatus::Ok;
}

UcAdsStatus UcAds::create(IUcGgtt& ggtt, uint64_t ggtt_floor, uint64_t ggtt_top, const UcAdsConfig& config) {
  release();
  if (!config.platform) [[unlikely]] return UcAdsStatus::BadConfig;
  if (config.minimal) return create_minimal(ggtt, ggtt_floor, ggtt_top, config);
  if (config.engines.empty()) [[unlikely]] return UcAdsStatus::BadConfig;
  platform_ = *config.platform;
  engines_ = config.engines;
  capture_steered_ = config.capture_steered;
  page_faults_ = config.page_faults;

  // Engines: classes and instances in range, no physical or logical instance twice in a class.
  uint32_t physical_seen[kUcEngineClasses] = {}, logical_seen[kUcEngineClasses] = {};
  uint64_t regset_entries = 0;
  for (const UcAdsEngine& engine : engines_) {
    if (engine.guc_class > kUcClassPaging || engine.physical >= kUcMaxEngineInstances || engine.logical >= kUcMaxEngineInstances) [[unlikely]]
      return UcAdsStatus::BadConfig;
    const uint32_t physical_bit = 1u << engine.physical, logical_bit = 1u << engine.logical;
    if ((physical_seen[engine.guc_class] & physical_bit) || (logical_seen[engine.guc_class] & logical_bit)) [[unlikely]] return UcAdsStatus::BadConfig;
    physical_seen[engine.guc_class] |= physical_bit;
    logical_seen[engine.guc_class] |= logical_bit;
    const uint32_t bound = engine_register_bound(engine);
    if (bound > kUcAdsMaxRegsPerEngine) [[unlikely]] return UcAdsStatus::TooManyRegisters;
    regset_entries += bound;
  }
  if (capture_steered_.size() > kUcAdsMaxRegsPerEngine) [[unlikely]] return UcAdsStatus::TooManyRegisters;

  UcAdsLayout layout;
  layout.regset = kUcAdsRegsetOffset;
  layout.regset_bytes = static_cast<uint32_t>(regset_entries * sizeof(UcGucMmioReg));
  uint32_t cursor = page_align(layout.regset + layout.regset_bytes);
  for (uint32_t cls = 0; cls < kUcEngineClasses; ++cls) {
    const UcAdsGolden& golden = config.golden[cls];
    golden_[cls] = golden;
    if (golden.context_bytes == 0) {
      if (golden.register_state_bytes != 0) [[unlikely]] return UcAdsStatus::BadConfig;
      continue;
    }
    if (physical_seen[cls] == 0 || golden.register_state_bytes > golden.context_bytes || golden.context_bytes > 16u * 1024 * 1024) [[unlikely]]
      return UcAdsStatus::BadConfig;
    layout.golden[cls] = cursor;
    cursor += page_align(golden.context_bytes);
  }
  layout.wa_klv = cursor;
  cursor += kUcAdsPage;

  // Capture: the null page, then the PF global list and each present capture class's class and instance lists.
  layout.capture = cursor;
  uint32_t capture = kUcAdsPage + capture_list_bytes(uc_capture_global_list(ArrayView<UcMmioReg>()));
  bool capture_present[kUcCaptureClasses] = {};
  for (uint32_t cls = 0; cls <= kUcClassPaging; ++cls)
    if (physical_seen[cls]) capture_present[uc_capture_class(static_cast<uint8_t>(cls))] = true;
  for (uint32_t cap = 0; cap < kUcCaptureClasses; ++cap) {
    if (!capture_present[cap]) continue;
    capture += capture_list_bytes(uc_capture_class_list(platform_, static_cast<uint8_t>(cap), capture_steered_, ArrayView<UcMmioReg>()));
    capture += capture_list_bytes(uc_capture_instance_list(platform_, static_cast<uint8_t>(cap), ArrayView<UcMmioReg>()));
  }
  layout.capture_bytes = page_align(capture);
  cursor += layout.capture_bytes;

  if (config.private_data_size > 64u * 1024 * 1024) [[unlikely]] return UcAdsStatus::BadConfig;
  layout.private_bytes = page_align(config.private_data_size);
  layout.private_data = layout.private_bytes ? cursor : 0;
  cursor += layout.private_bytes;
  layout.total = cursor;
  layout_ = layout;

  if (!memory_.allocate(ggtt, layout_.total, UcMemoryPlace::System, ggtt_floor, ggtt_top)) [[unlikely]] return UcAdsStatus::OutOfMemory;
  if (page_faults_ && !um_queues_.allocate(ggtt, uint64_t{kUcAdsUmQueueBytes} * kUcAdsUmQueues, UcMemoryPlace::System, ggtt_floor, ggtt_top))
      [[unlikely]] {
    memory_.release();
    return UcAdsStatus::OutOfMemory;
  }
  return UcAdsStatus::Ok;
}

void UcAds::release() {
  memory_.release();
  um_queues_.release();
  layout_ = UcAdsLayout();
  engines_ = ArrayView<const UcAdsEngine>();
  capture_steered_ = ArrayView<const UcMmioReg>();
  for (UcAdsGolden& golden : golden_) golden = UcAdsGolden();
  page_faults_ = false;
  minimal_ = false;
}

ByteView UcAds::golden_context(uint8_t guc_class) const {
  if (!memory_.valid() || guc_class >= kUcEngineClasses || layout_.golden[guc_class] == 0) return ByteView();
  return memory_.cpu().subview(layout_.golden[guc_class], golden_[guc_class].context_bytes);
}

void UcAds::golden_written(uint8_t guc_class) const {
  const ByteView image = golden_context(guc_class);
  if (!image.empty()) memory_.cpu_wrote(image);
}

bool UcAds::write_regsets(const UcSharedDwords& words) {
  ArrayView<UcGucMmioReg> area;
  if (!memory_.cpu().subview(layout_.regset, layout_.regset_bytes).try_cast<UcGucMmioReg>(&area)) [[unlikely]] return false;
  uint32_t used = 0;
  for (const UcAdsEngine& engine : engines_) {
    const uint32_t bound = engine_register_bound(engine);
    const ArrayView<UcGucMmioReg> list = area.subview(used, bound);
    uint32_t count = 0;
    // Insert keeping the list sorted by offset; a second entry for an offset must agree with the first.
    auto add = [&](uint32_t offset, uint32_t flags) -> bool {
      uint32_t at = 0;
      while (at < count && list[at].offset < offset) ++at;
      if (at < count && list[at].offset == offset) return list[at].flags == flags;
      for (uint32_t i = count; i > at; --i) list[i] = list[i - 1];
      list[at] = UcGucMmioReg{offset, 0, flags, 0};
      ++count;
      return true;
    };
    bool ok = true;
    for (const UcMmioReg& reg : engine.registers) ok = ok && add(reg.offset, reg.flags);
    ok = ok && add(engine.mmio_base + ads_reg::kRingHwsPga, 0);
    ok = ok && add(engine.mmio_base + ads_reg::kRingImr, 0);
    if (engine.holds_ccs_mode) ok = ok && add(ads_reg::kCcsMode, 0);
    if (engine.guc_class == kUcClassRender && uc_wa_1607983814(platform_))
      for (uint32_t i = 0; i < ads_reg::kLncfcmocsCount; ++i) ok = ok && add(ads_reg::kLncfcmocs0 + 4 * i, 0);
    if (uc_wants_ring_idledly(platform_)) ok = ok && add(engine.mmio_base + ads_reg::kRingIdledly, 0);
    if (!ok) [[unlikely]] return false;
    const uint32_t slot = (kAdsRegStateList + (uint32_t{engine.guc_class} * kUcMaxEngineInstances + engine.physical) * 8) / 4;
    words.store(slot, static_cast<uint32_t>(memory_.ggtt() + layout_.regset + uint64_t{used} * sizeof(UcGucMmioReg)));
    words.store(slot + 1, count);   // u16 count, u16 reserved
    used += count;
  }
  return true;
}

void UcAds::write_system_info(const UcSharedDwords& words, const UcAdsFill& fill) {
  const uint32_t base = kUcAdsSystemInfoOffset / 4;
  // mapping_table[class][logical] = physical, 32 where unused: four bytes per dword, little-endian.
  uint8_t table[kUcEngineClasses][kUcMaxEngineInstances];
  for (auto& row : table)
    for (uint8_t& entry : row) entry = kUcAdsUnusedMapping;
  uint32_t masks[kUcEngineClasses] = {};
  for (const UcAdsEngine& engine : engines_) {
    table[engine.guc_class][engine.logical] = engine.physical;
    masks[engine.guc_class] |= 1u << engine.physical;
  }
  for (uint32_t cls = 0; cls < kUcEngineClasses; ++cls) {
    for (uint32_t i = 0; i < kUcMaxEngineInstances; i += 4) {
      const uint32_t word = uint32_t{table[cls][i]} | uint32_t{table[cls][i + 1]} << 8 | uint32_t{table[cls][i + 2]} << 16 |
                            uint32_t{table[cls][i + 3]} << 24;
      words.store(base + (kSysInfoMappingTable + cls * kUcMaxEngineInstances + i) / 4, word);
    }
    words.store(base + kSysInfoEnabledMasks / 4 + cls, masks[cls]);
  }
  const uint32_t generic = base + kSysInfoGeneric / 4;
  if (uc_follows_i915(platform_)) {
    words.store(generic + kSysInfoGenericSlices, fill.slice_count);
    words.store(generic + kSysInfoGenericVdboxSfc, fill.vdbox_sfc_mask);
  }
  if (platform_.graphics_ip >= 1200 && !platform_.discrete)
    words.store(generic + kSysInfoGenericDoorbellsPerSqidi, ((fill.dist_dbs_populated >> 16) & 0xFF) + 1);
}

void UcAds::write_capture(const UcSharedDwords& words) {
  const uint64_t base_ggtt = memory_.ggtt() + layout_.capture;
  const uint32_t null_ggtt = static_cast<uint32_t>(base_ggtt);   // the null list: info = 0
  // Every slot first points at the null list.
  for (uint32_t owner = 0; owner < kUcCaptureOwners; ++owner) {
    for (uint32_t cap = 0; cap < kUcCaptureClasses; ++cap) {
      words.store(kAdsCaptureInstance / 4 + owner * kUcCaptureClasses + cap, null_ggtt);
      words.store(kAdsCaptureClass / 4 + owner * kUcCaptureClasses + cap, null_ggtt);
    }
    words.store(kAdsCaptureGlobal / 4 + owner, null_ggtt);
  }
  uint32_t cursor = kUcAdsPage;
  UcMmioReg scratch[32];
  // Writes one list (info, entries) at the cursor and returns its GGTT address.
  auto put = [&](ArrayView<const UcMmioReg> fixed, ArrayView<const UcMmioReg> extra) -> uint32_t {
    const uint32_t at = layout_.capture + cursor;
    const uint32_t count = static_cast<uint32_t>(fixed.size() + extra.size());
    words.store(at / 4, count & 0xFFFF);
    uint32_t dword = at / 4 + 1;
    const ArrayView<const UcMmioReg> parts[2] = {fixed, extra};
    for (const ArrayView<const UcMmioReg>& part : parts) {
      for (const UcMmioReg& reg : part) {
        words.store(dword, reg.offset);
        words.store(dword + 2, reg.flags);
        dword += 4;
      }
    }
    cursor += capture_list_bytes(count);
    return static_cast<uint32_t>(memory_.ggtt() + at);
  };
  const ArrayView<UcMmioReg> scratch_view(scratch, 32);
  const uint32_t global = uc_capture_global_list(scratch_view);
  words.store(kAdsCaptureGlobal / 4, put(ArrayView<const UcMmioReg>(scratch, global), ArrayView<const UcMmioReg>()));
  bool present[kUcCaptureClasses] = {};
  for (const UcAdsEngine& engine : engines_) present[uc_capture_class(engine.guc_class)] = true;
  for (uint32_t cap = 0; cap < kUcCaptureClasses; ++cap) {
    if (!present[cap]) continue;
    const uint8_t capture_class = static_cast<uint8_t>(cap);
    // The class list: the fixed registers from the scratch list, the steered ones straight from the caller's view.
    const uint32_t fixed = uc_capture_class_list(platform_, capture_class, ArrayView<const UcMmioReg>(), scratch_view);
    const bool steered = capture_class == kUcCaptureRenderCompute;
    words.store(kAdsCaptureClass / 4 + cap,
                put(ArrayView<const UcMmioReg>(scratch, fixed), steered ? capture_steered_ : ArrayView<const UcMmioReg>()));
    const uint32_t instance = uc_capture_instance_list(platform_, capture_class, scratch_view);
    words.store(kAdsCaptureInstance / 4 + cap, put(ArrayView<const UcMmioReg>(scratch, instance), ArrayView<const UcMmioReg>()));
  }
}

UcAdsStatus UcAds::fill(const UcAdsFill& fill) {
  if (!memory_.valid()) [[unlikely]] return UcAdsStatus::NotCreated;
  const ByteView all = memory_.cpu();
  const UcSharedDwords words(all.first(layout_.total));
  if (!words.valid()) [[unlikely]] return UcAdsStatus::OutOfMemory;
  // Zero everything but the golden images.
  uint32_t zero_from = 0;
  for (uint32_t cls = 0; cls < kUcEngineClasses; ++cls) {
    if (layout_.golden[cls] == 0) continue;
    words.fill(zero_from / 4, (layout_.golden[cls] - zero_from) / 4, 0);
    zero_from = layout_.golden[cls] + page_align(golden_[cls].context_bytes);
  }
  words.fill(zero_from / 4, (layout_.total - zero_from) / 4, 0);

  const uint32_t ads_ggtt = static_cast<uint32_t>(memory_.ggtt());
  if (!uc_write_policies(all.subview(kUcAdsPoliciesOffset, kUcPoliciesBytes), fill.disable_engine_reset)) [[unlikely]] return UcAdsStatus::OutOfMemory;
  words.store(kAdsSchedulerPolicies / 4, ads_ggtt + kUcAdsPoliciesOffset);
  words.store(kAdsGtSystemInfo / 4, ads_ggtt + kUcAdsSystemInfoOffset);
  words.store(kAdsControlData / 4, 0);
  write_system_info(words, fill);
  if (minimal_) {
    // Every class's golden context at the one zeroed page, engine-state size 0 (already zero); then the private data area.
    for (uint32_t cls = 0; cls < kUcEngineClasses; ++cls) words.store(kAdsGoldenContextLrca / 4 + cls, ads_ggtt + layout_.minimal_golden);
    if (layout_.private_data) words.store(kAdsPrivateData / 4, ads_ggtt + layout_.private_data);
    UcSharedDwords::publish_fence();
    memory_.cpu_wrote(all.first(layout_.total));
    return UcAdsStatus::Ok;
  }
  if (!write_regsets(words)) [[unlikely]] return UcAdsStatus::BadConfig;

  for (uint32_t cls = 0; cls < kUcEngineClasses; ++cls) {
    if (layout_.golden[cls] == 0) continue;
    words.store(kAdsGoldenContextLrca / 4 + cls, ads_ggtt + layout_.golden[cls]);
    words.store(kAdsEngStateSize / 4 + cls, golden_[cls].context_bytes - golden_[cls].register_state_bytes);
  }
  if (layout_.private_data) words.store(kAdsPrivateData / 4, ads_ggtt + layout_.private_data);

  if (page_faults_) {
    words.store(kAdsUmInitData / 4, ads_ggtt + kUcAdsUmInitOffset);
    const uint32_t um = kUcAdsUmInitOffset / 4;
    words.store(um + 0, 0xFFFFFFFF);   // page_response_timeout_in_us: no timeout
    words.store(um + 1, 0xFFFFFFFF);
    for (uint32_t q = 0; q < kUcAdsUmQueues; ++q) {
      const uint32_t d = um + 8 + q * 8;   // after the u64 and six reserved dwords; base_dpa (d, d + 1) stays 0
      words.store(d + 2, static_cast<uint32_t>(um_queues_.ggtt() + uint64_t{q} * kUcAdsUmQueueBytes));
      words.store(d + 3, kUcAdsUmQueueBytes);
    }
  }

  uint32_t klv_dwords = 0;
  ArrayView<uint32_t> klv_area;
  if (!all.subview(layout_.wa_klv, kUcAdsPage).try_cast<uint32_t>(&klv_area)) [[unlikely]] return UcAdsStatus::OutOfMemory;
  if (!uc_build_workaround_klvs(platform_, fill.guc_release, fill.wa_options, klv_area, &klv_dwords)) [[unlikely]] {
    klv_area.fill(0);
    return UcAdsStatus::KlvListTooLong;
  }
  if (klv_dwords) {
    const uint64_t klv_ggtt = memory_.ggtt() + layout_.wa_klv;
    words.store(kAdsWaKlvLo / 4, static_cast<uint32_t>(klv_ggtt));
    words.store(kAdsWaKlvHi / 4, static_cast<uint32_t>(klv_ggtt >> 32));
    words.store(kAdsWaKlvSize / 4, klv_dwords * 4);
  }

  write_capture(words);
  UcSharedDwords::publish_fence();
  memory_.cpu_wrote(all.first(layout_.total));
  return UcAdsStatus::Ok;
}

}  // namespace hardware::intel_uc
