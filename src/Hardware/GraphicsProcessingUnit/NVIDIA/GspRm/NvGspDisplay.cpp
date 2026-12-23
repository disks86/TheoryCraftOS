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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspDisplay.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspBytes.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspConstants.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspLayouts.hpp"

namespace hardware::nv_gsp {

namespace {

// backLightData[4096] of NV2080_CTRL_INTERNAL_INIT_BRIGHTC_STATE_LOAD_PARAMS.
constexpr uint64_t kBacklightTableMaxBytes = 4096;
static_assert(r535::NV2080_CTRL_INTERNAL_INIT_BRIGHTC_STATE_LOAD_PARAMS::kBackLightData + kBacklightTableMaxBytes <=
              r535::NV2080_CTRL_INTERNAL_INIT_BRIGHTC_STATE_LOAD_PARAMS::kBytes);

using S = NvGspRpcStatus;

NvGspRmResult rm_fail(S status) {
  NvGspRmResult result;
  result.status = status;
  return result;
}

uint32_t u32(uint64_t value) { return static_cast<uint32_t>(value); }

// 12.3 step 1, 570.144: PBTARGETAPERTURE values (1 PHYS_NVM, 2 PHYS_PCI, 3 PHYS_PCI_COHERENT) and the one-hot subdevice mask.
constexpr uint32_t kPbTargetVidmem = 1, kPbTargetPci = 2, kPbTargetPciCoherent = 3;
constexpr uint32_t kSubDeviceMask = 1;

// The user areas of 12.3 step 3.
constexpr uint64_t kUserCore = 0x680000, kUserWindow = 0x690000, kUserWindowImmediate = 0x6b0000, kUserCursor = 0x6d8000, kUserStride = 0x1000;

constexpr uint32_t kChannelCore = 0, kChannelWindowBase = 1, kChannelImmediateBase = 33, kChannelCursorBase = 73, kMaxChannelNumber = 127;

}  // namespace

// --- 12.2 decoding

bool nv_gsp_parse_display_static_info(NvGspVersion version, ConstByteView reply, NvGspDisplayStaticInfo* out) {
  *out = NvGspDisplayStaticInfo{};
  if (version == NvGspVersion::R535) {
    namespace P = r535::NV2080_CTRL_INTERNAL_DISPLAY_GET_STATIC_INFO_PARAMS;
    if (reply.size() < P::kBytes) [[unlikely]] return false;
    out->fe_hw_sys_cap = get32(reply, P::kFeHwSysCap);
    out->window_present_mask = get32(reply, P::kWindowPresentMask);
    out->fb_remapper = get8(reply, P::kBFbRemapperEnabled) != 0;
    out->num_heads = get32(reply, P::kNumHeads);
    out->primary_vga = get8(reply, P::kBPrimaryVga) != 0;
    out->i2c_port = get32(reply, P::kI2cPort);
    out->internal_disp_active_mask = get32(reply, P::kInternalDispActiveMask);
    return true;
  }
  namespace P = r570::NV2080_CTRL_INTERNAL_DISPLAY_GET_STATIC_INFO_PARAMS;
  if (reply.size() < P::kBytes) [[unlikely]] return false;
  out->fe_hw_sys_cap = get32(reply, P::kFeHwSysCap);
  out->window_present_mask = get32(reply, P::kWindowPresentMask);
  out->fb_remapper = get8(reply, P::kBFbRemapperEnabled) != 0;
  out->num_heads = get32(reply, P::kNumHeads);
  out->i2c_port = get32(reply, P::kI2cPort);
  out->internal_disp_active_mask = get32(reply, P::kInternalDispActiveMask);
  out->embedded_dp_mask = get32(reply, P::kEmbeddedDisplayPortMask);
  out->external_mux = get8(reply, P::kBExternalMuxSupported) != 0;
  out->internal_mux = get8(reply, P::kBInternalMuxSupported) != 0;
  out->num_disp_channels = get32(reply, P::kNumDispChannels);
  return true;
}

bool NvGspOrInfo::is_dp() const {
  return type == r535::NV0073_CTRL_SPECIFIC_OR_TYPE_SOR &&
         (protocol == r535::NV0073_CTRL_SPECIFIC_OR_PROTOCOL_SOR_DP_A || protocol == r535::NV0073_CTRL_SPECIFIC_OR_PROTOCOL_SOR_DP_B);
}

uint32_t nv_gsp_dp_link_bw_of_rate(uint32_t max_link_rate) {
  // MAX_LINK_RATE 1..4 to the DPCD codes of 12.4 (1.62, 2.70, 5.40, 8.10 Gbps).
  static constexpr uint8_t kBw[5] = {0, 0x06, 0x0a, 0x14, 0x1e};
  return max_link_rate < 5 ? kBw[max_link_rate] : 0;
}

bool nv_gsp_parse_dp_caps(NvGspVersion version, ConstByteView reply, NvGspDpCaps* out) {
  *out = NvGspDpCaps{};
  namespace D = r535::NV0073_CTRL_CMD_DSC_CAP_PARAMS;   // the same in 570.144
  uint64_t dsc = 0;
  if (version == NvGspVersion::R535) {
    namespace C = r535::NV0073_CTRL_CMD_DP_GET_CAPS_PARAMS;
    if (reply.size() < C::kBytes) [[unlikely]] return false;
    out->max_link_rate = r535::NV0073_CTRL_CMD_DP_GET_CAPS_MAX_LINK_RATE.take(get32(reply, C::kMaxLinkRate));
    out->dp_versions = get32(reply, C::kDpVersionsSupported);
    out->uhbr = get32(reply, C::kUHBRSupported);
    out->multistream = get8(reply, C::kBIsMultistreamSupported) != 0;
    out->sc_enabled = get8(reply, C::kBIsSCEnabled) != 0;
    out->increased_watermark_limits = get8(reply, C::kBHasIncreasedWatermarkLimits) != 0;
    out->pc2_disabled = get8(reply, C::kBIsPC2Disabled) != 0;
    out->single_head_mst = get8(reply, C::kIsSingleHeadMSTSupported) != 0;
    out->fec = get8(reply, C::kBFECSupported) != 0;
    out->train_phy_repeater = get8(reply, C::kBIsTrainPhyRepeater) != 0;
    out->override_link_bw = get8(reply, C::kBOverrideLinkBw) != 0;
    dsc = C::kDSC;
  } else {
    namespace C = r570::NV0073_CTRL_CMD_DP_GET_CAPS_PARAMS;
    if (reply.size() < C::kBytes) [[unlikely]] return false;
    out->max_link_rate = r570::NV0073_CTRL_CMD_DP_GET_CAPS_MAX_LINK_RATE.take(get32(reply, C::kMaxLinkRate));
    out->dp_versions = get32(reply, C::kDpVersionsSupported);
    out->uhbr = get32(reply, C::kUHBRSupportedByGpu);
    out->min_pclk_compressed = get32(reply, C::kMinPClkForCompressed);
    out->multistream = get8(reply, C::kBIsMultistreamSupported) != 0;
    out->sc_enabled = get8(reply, C::kBIsSCEnabled) != 0;
    out->increased_watermark_limits = get8(reply, C::kBHasIncreasedWatermarkLimits) != 0;
    out->pc2_disabled = get8(reply, C::kBIsPC2Disabled) != 0;
    out->single_head_mst = get8(reply, C::kIsSingleHeadMSTSupported) != 0;
    out->fec = get8(reply, C::kBFECSupported) != 0;
    out->train_phy_repeater = get8(reply, C::kBIsTrainPhyRepeater) != 0;
    out->override_link_bw = get8(reply, C::kBOverrideLinkBw) != 0;
    out->rg_flush = get8(reply, C::kBUseRgFlushSequence) != 0;
    out->downspread = get8(reply, C::kBSupportDPDownSpread) != 0;
    dsc = C::kDSC;
  }
  out->max_link_bw = nv_gsp_dp_link_bw_of_rate(out->max_link_rate);
  const ConstByteView d = reply.subview(dsc, D::kBytes);
  out->dsc.supported = get8(d, D::kBDscSupported) != 0;
  out->dsc.encoder_color_formats = get32(d, D::kEncoderColorFormatMask);
  out->dsc.line_buffer_kb = get32(d, D::kLineBufferSizeKB);
  out->dsc.rate_buffer_kb = get32(d, D::kRateBufferSizeKB);
  out->dsc.bpp_precision = get32(d, D::kBitsPerPixelPrecision);
  out->dsc.max_slices = get32(d, D::kMaxNumHztSlices);
  out->dsc.line_buffer_bit_depth = get32(d, D::kLineBufferBitDepth);
  return true;
}

bool nv_gsp_find_display_vectors(NvGspVersion version, NvGspFamily family, const NvGspIntrTable& table, NvGspDisplayVectors* out) {
  *out = NvGspDisplayVectors{};
  const uint64_t disp = version == NvGspVersion::R535 ? r535::MC_ENGINE_IDX_DISP : r570::MC_ENGINE_IDX_DISP;
  const bool want_low = family == NvGspFamily::Gb20x && version == NvGspVersion::R570;
  bool found = false;
  for (uint32_t i = 0; i < table.count && i < kMaxIntrEntries; ++i) {
    const NvGspIntrEntry& entry = table.entries[i];
    if (entry.engine == disp && !found) {
      out->stall = entry.stall;
      found = true;
    } else if (want_low && entry.engine == r570::MC_ENGINE_IDX_DISP_LOW && !out->low_latency_valid) {
      out->low_latency = entry.stall;
      out->low_latency_valid = true;
    }
  }
  return found;
}

// --- 12.3

bool nv_gsp_display_channel_number(NvGspDisplayChannelKind kind, uint32_t instance, uint32_t* number) {
  switch (kind) {
    case NvGspDisplayChannelKind::Core:
      if (instance != 0) [[unlikely]] return false;
      *number = kChannelCore;
      return true;
    case NvGspDisplayChannelKind::Window:
      if (instance >= kMaxDisplayWindows) [[unlikely]] return false;
      *number = kChannelWindowBase + instance;
      return true;
    case NvGspDisplayChannelKind::WindowImmediate:
      if (instance >= kMaxDisplayWindows) [[unlikely]] return false;
      *number = kChannelImmediateBase + instance;
      return true;
    case NvGspDisplayChannelKind::Cursor:
      if (instance >= kMaxDisplayHeads) [[unlikely]] return false;
      *number = kChannelCursorBase + instance;
      return true;
  }
  return false;
}

bool nv_gsp_display_user_area(NvGspDisplayChannelKind kind, uint32_t instance, uint64_t* offset) {
  uint32_t number = 0;
  if (!nv_gsp_display_channel_number(kind, instance, &number)) [[unlikely]] return false;
  switch (kind) {
    case NvGspDisplayChannelKind::Core: *offset = kUserCore; return true;
    // Windows and window-immediate channels: 0x690000 + 0x1000 x (user channel ID - 1), the same as 0x690000 / 0x6b0000 + 0x1000 x window.
    case NvGspDisplayChannelKind::Window: *offset = kUserWindow + kUserStride * instance; return true;
    case NvGspDisplayChannelKind::WindowImmediate: *offset = kUserWindowImmediate + kUserStride * instance; return true;
    case NvGspDisplayChannelKind::Cursor: *offset = kUserCursor + kUserStride * instance; return true;
  }
  return false;
}

uint32_t nv_gsp_display_channel_class(NvGspFamily family, NvGspDisplayChannelKind kind) {
  const NvGspClasses& c = nv_gsp_classes(family);
  switch (kind) {
    case NvGspDisplayChannelKind::Core: return c.disp_core;
    case NvGspDisplayChannelKind::Window: return c.disp_window;
    case NvGspDisplayChannelKind::WindowImmediate: return c.disp_window_immediate;
    case NvGspDisplayChannelKind::Cursor: return c.disp_cursor;
  }
  return 0;
}

bool nv_gsp_display_pushbuffer_params(NvGspVersion version, NvGspDisplayChannelKind kind, uint32_t class_id, uint32_t instance,
                                      const NvGspPushBuffer& pb, ByteBuffer* out) {
  namespace P = r535::NV2080_CTRL_INTERNAL_DISPLAY_CHANNEL_PUSHBUFFER_PARAMS;   // 570.144 appends three fields
  namespace P570 = r570::NV2080_CTRL_INTERNAL_DISPLAY_CHANNEL_PUSHBUFFER_PARAMS;
  static_assert(P::kValid == P570::kValid && P::kHclass == P570::kHclass && P::kLimit == P570::kLimit);
  out->clear();
  const bool cursor = kind == NvGspDisplayChannelKind::Cursor;
  if (!cursor && (pb.bytes == 0 || pb.bytes % 4 != 0 || pb.address % 4 != 0)) [[unlikely]] return false;
  if (!out->put_zeros(version == NvGspVersion::R535 ? P::kBytes : P570::kBytes)) [[unlikely]] return false;
  const ByteView p = out->writable_view();
  const bool vram = pb.aperture == NvGspPushBufferAperture::Vidmem;
  put32(p, P::kAddressSpace, u32(vram ? r535::ADDR_FBMEM : r535::ADDR_SYSMEM));
  put32(p, P::kCacheSnoop, pb.aperture == NvGspPushBufferAperture::SysmemCoherent ? 1u : 0u);
  if (!cursor) {
    put64(p, P::kPhysicalAddr, pb.address);
    put64(p, P::kLimit, pb.bytes - 1);
  }
  put32(p, P::kHclass, class_id);
  put32(p, P::kChannelInstance, instance);
  put8(p, P::kValid, cursor ? 0 : 1);
  if (version == NvGspVersion::R570) {
    const uint32_t target = vram ? kPbTargetVidmem : pb.aperture == NvGspPushBufferAperture::SysmemCoherent ? kPbTargetPciCoherent : kPbTargetPci;
    put32(p, P570::kPbTargetAperture, target);
    put32(p, P570::kSubDeviceId, kSubDeviceMask);
  }
  return true;
}

bool nv_gsp_display_channel_params(NvGspVersion version, NvGspDisplayChannelKind kind, uint32_t instance, uint32_t put, ByteBuffer* out) {
  out->clear();
  if (kind == NvGspDisplayChannelKind::Cursor) {
    namespace P = r535::NV50VAIO_CHANNELPIO_ALLOCATION_PARAMETERS;
    if (!out->put_zeros(P::kBytes)) [[unlikely]] return false;
    put32(out->writable_view(), P::kChannelInstance, instance);
    return true;
  }
  namespace D = r535::NV50VAIO_CHANNELDMA_ALLOCATION_PARAMETERS;
  namespace D570 = r570::NV50VAIO_CHANNELDMA_ALLOCATION_PARAMETERS;
  static_assert(D::kChannelInstance == D570::kChannelInstance && D::kOffset == D570::kOffset);
  if (!out->put_zeros(version == NvGspVersion::R535 ? D::kBytes : D570::kBytes)) [[unlikely]] return false;
  const ByteView p = out->writable_view();
  put32(p, D::kChannelInstance, instance);
  put32(p, D::kOffset, put);
  if (version == NvGspVersion::R570) put32(p, D570::kSubDeviceId, kSubDeviceMask);
  return true;
}

// --- 12.3 step 4

uint32_t nv_gsp_ramht_hash(uint32_t handle, uint32_t client, uint32_t channel) {
  constexpr uint32_t kMask = 0x3ff;
  uint32_t hash = handle & kMask;
  hash ^= (handle >> 10) & kMask;
  hash ^= (handle >> 20) & kMask;
  hash ^= (((client & 0xff) << 2) | (handle >> 30)) & kMask;
  hash ^= (((channel & 0xf) << 6) | ((client >> 8) & 0x3f)) & kMask;
  hash ^= (channel >> 4) & 0x7;
  return hash & kMask;
}

bool nv_gsp_ramht_context(uint32_t client, uint32_t channel, uint32_t object_offset, uint32_t* context) {
  if (channel > kMaxChannelNumber) [[unlikely]] return false;
  if (object_offset < kRamhtBytes || object_offset >= kDisplayInstanceBytes || object_offset % kDisplayObjectBytes != 0) [[unlikely]] return false;
  *context = (channel << 25) | ((object_offset / kDisplayObjectBytes) << 14) | (client & 0x3fff);
  return true;
}

NvGspDisplayRamht::NvGspDisplayRamht(ByteView instance) : instance_(instance) {
  if (instance.size() < kDisplayInstanceBytes) [[unlikely]] return;
  instance_ = instance.subview(0, kDisplayInstanceBytes);
  instance_.subview(0, kRamhtBytes).fill(0);
  valid_ = true;
}

bool NvGspDisplayRamht::empty(uint32_t slot) const {
  const ConstByteView v(instance_.data(), instance_.size());
  return get32(v, uint64_t{slot} * 8) == 0 && get32(v, uint64_t{slot} * 8 + 4) == 0;
}

bool NvGspDisplayRamht::matches(uint32_t slot, uint32_t handle, uint32_t client, uint32_t channel) const {
  const ConstByteView v(instance_.data(), instance_.size());
  const uint32_t context = get32(v, uint64_t{slot} * 8 + 4);
  // An entry is the handle with the owner's client ID and the channel; the instance field is what it points at.
  return get32(v, uint64_t{slot} * 8) == handle && (context >> 25) == channel && (context & 0x3fff) == (client & 0x3fff);
}

void NvGspDisplayRamht::write(uint32_t slot, uint32_t handle, uint32_t context) {
  put32(instance_, uint64_t{slot} * 8, handle);
  put32(instance_, uint64_t{slot} * 8 + 4, context);
}

NvGspDisplayRamht::Status NvGspDisplayRamht::find(uint32_t handle, uint32_t client, uint32_t channel, uint32_t* slot) const {
  if (!valid_ || handle == 0 || channel > kMaxChannelNumber) [[unlikely]] return Status::Invalid;
  uint32_t at = nv_gsp_ramht_hash(handle, client, channel);
  for (uint32_t probe = 0; probe < kRamhtEntries; ++probe, at = (at + 1) % kRamhtEntries) {
    if (empty(at)) return Status::NotFound;
    if (matches(at, handle, client, channel)) {
      *slot = at;
      return Status::Ok;
    }
  }
  return Status::NotFound;
}

NvGspDisplayRamht::Status NvGspDisplayRamht::insert(uint32_t handle, uint32_t client, uint32_t channel, uint32_t object_offset) {
  uint32_t context = 0;
  if (!valid_ || handle == 0 || !nv_gsp_ramht_context(client, channel, object_offset, &context)) [[unlikely]] return Status::Invalid;
  uint32_t existing = 0;
  if (find(handle, client, channel, &existing) == Status::Ok) [[unlikely]] return Status::Exists;
  if (used_ >= kRamhtEntries) [[unlikely]] return Status::Full;
  uint32_t at = nv_gsp_ramht_hash(handle, client, channel);
  while (!empty(at)) at = (at + 1) % kRamhtEntries;   // a free slot exists: used_ < entries
  write(at, handle, context);
  ++used_;
  return Status::Ok;
}

NvGspDisplayRamht::Status NvGspDisplayRamht::remove(uint32_t handle, uint32_t client, uint32_t channel) {
  uint32_t slot = 0;
  const Status found = find(handle, client, channel, &slot);
  if (found != Status::Ok) return found;
  write(slot, 0, 0);
  --used_;
  // Re-place every entry of the rest of the probe run: one whose hash lies at or before the hole (cyclically) moves into it.
  const ConstByteView v(instance_.data(), instance_.size());
  uint32_t hole = slot;
  for (uint32_t next = (slot + 1) % kRamhtEntries; !empty(next); next = (next + 1) % kRamhtEntries) {
    const uint32_t h = get32(v, uint64_t{next} * 8);
    const uint32_t c = get32(v, uint64_t{next} * 8 + 4);
    const uint32_t home = nv_gsp_ramht_hash(h, c & 0x3fff, c >> 25);
    // Distances from home: the entry may move to the hole if the hole is not farther from home than its current slot is.
    const uint32_t to_hole = (hole - home + kRamhtEntries) % kRamhtEntries;
    const uint32_t to_next = (next - home + kRamhtEntries) % kRamhtEntries;
    if (to_hole <= to_next) {
      write(hole, h, c);
      write(next, 0, 0);
      hole = next;
    }
  }
  return Status::Ok;
}

bool NvGspDisplayRamht::allocate_object(uint32_t* offset) {
  if (!valid_) [[unlikely]] return false;
  for (uint32_t word = 0; word < sizeof(object_bitmap_) / sizeof(object_bitmap_[0]); ++word) {
    const uint64_t free_bits = ~object_bitmap_[word];
    if (free_bits == 0) continue;
    const uint32_t bit = static_cast<uint32_t>(__builtin_ctzll(free_bits));
    const uint32_t index = word * 64 + bit;
    if (index >= kDisplayObjectSlots) break;
    object_bitmap_[word] |= 1ull << bit;
    *offset = kRamhtBytes + index * kDisplayObjectBytes;
    instance_.subview(*offset, kDisplayObjectBytes).fill(0);
    return true;
  }
  return false;
}

bool NvGspDisplayRamht::free_object(uint32_t offset) {
  if (!valid_ || offset < kRamhtBytes || offset >= kDisplayInstanceBytes || offset % kDisplayObjectBytes != 0) [[unlikely]] return false;
  const uint32_t index = (offset - kRamhtBytes) / kDisplayObjectBytes;
  uint64_t& word = object_bitmap_[index / 64];
  const uint64_t bit = 1ull << (index % 64);
  if ((word & bit) == 0) [[unlikely]] return false;
  word &= ~bit;
  return true;
}

// --- the display

const char* nv_gsp_display_step_name(NvGspDisplayStep step) {
  switch (step) {
    case NvGspDisplayStep::None: return "none";
    case NvGspDisplayStep::AlreadyUp: return "already up";
    case NvGspDisplayStep::Unsupported: return "no display engine";
    case NvGspDisplayStep::InstanceMemory: return "instance memory";
    case NvGspDisplayStep::WriteInstMem: return "WRITE_INST_MEM";
    case NvGspDisplayStep::Common: return "NV04_DISPLAY_COMMON";
    case NvGspDisplayStep::StaticInfo: return "display static info";
    case NvGspDisplayStep::Backlight: return "backlight table";
    case NvGspDisplayStep::ManualDp: return "SET_MANUAL_DISPLAYPORT";
    case NvGspDisplayStep::NumHeads: return "GET_NUM_HEADS";
    case NvGspDisplayStep::HeadMask: return "GET_ALL_HEAD_MASK";
    case NvGspDisplayStep::Supported: return "GET_SUPPORTED";
    case NvGspDisplayStep::OrInfo: return "OR_GET_INFO";
    case NvGspDisplayStep::Connector: return "GET_CONNECTOR_DATA";
    case NvGspDisplayStep::DpCaps: return "DP_GET_CAPS";
    case NvGspDisplayStep::Events: return "event objects";
    case NvGspDisplayStep::Root: return "root display object";
  }
  return "?";
}

NvGspDisplayResult NvGspDisplay::fail(NvGspDisplayStep step, const NvGspRmResult& rm, uint32_t display_id) {
  NvGspDisplayResult result;
  result.failed = step;
  result.rm = rm;
  result.display_id = display_id;
  (void)tear_down();
  return result;
}

const NvGspDisplayOutput* NvGspDisplay::output(uint32_t display_id) const {
  for (uint32_t i = 0; i < output_count_; ++i) {
    if (outputs_[i].display_id == display_id) return &outputs_[i];
  }
  return nullptr;
}

NvGspDisplayResult NvGspDisplay::bring_up(bool display_present, const NvGspDisplayConfig& config) {
  const NvGspVersion version = client_.rpc().version();
  root_class_ = nv_gsp_classes(family_).disp_root;
  if (up_ || inst_allocated_ || root_up_ || common_up_ || hotplug_event_ != 0 || dp_irq_event_ != 0) [[unlikely]] {
    return NvGspDisplayResult{rm_fail(S::InvalidArgument), NvGspDisplayStep::AlreadyUp, 0};   // or a refused teardown not yet retried
  }
  if (!display_present || root_class_ == 0) [[unlikely]] return NvGspDisplayResult{rm_fail(S::NotInVersion), NvGspDisplayStep::Unsupported, 0};
  if (config.backlight_table.size() > kBacklightTableMaxBytes) [[unlikely]] {
    return NvGspDisplayResult{rm_fail(S::InvalidArgument), NvGspDisplayStep::Backlight, 0};
  }

  // Step 1: instance memory, told to RM.
  if (!memory_.allocate_vram(kDisplayInstanceBytes, kDisplayInstanceBytes, &inst_address_)) [[unlikely]] {
    return fail(NvGspDisplayStep::InstanceMemory, rm_fail(S::OutOfMemory));
  }
  inst_allocated_ = true;
  {
    namespace W = r535::NV2080_CTRL_INTERNAL_DISPLAY_WRITE_INST_MEM_PARAMS;
    uint8_t params[W::kBytes] = {};
    const ByteView p(params, sizeof(params));
    put64(p, W::kInstMemPhysAddr, inst_address_);
    put64(p, W::kInstMemSize, kDisplayInstanceBytes);
    put32(p, W::kInstMemAddrSpace, u32(r535::ADDR_FBMEM));
    put32(p, W::kInstMemCpuCacheAttr, u32(r535::NV_MEMORY_WRITECOMBINED));
    const NvGspRmResult r = nv_gsp_rm_control(client_.rpc(), internal_.client, internal_.subdevice,
                                              u32(r535::NV2080_CTRL_CMD_INTERNAL_DISPLAY_WRITE_INST_MEM), p);
    if (!r.ok()) [[unlikely]] return fail(NvGspDisplayStep::WriteInstMem, r);
  }

  // Step 2: NV04_DISPLAY_COMMON under the device.
  NvGspRmResult r = client_.alloc(client_.device(), kDisplayCommonHandle, u32(r535::NV04_DISPLAY_COMMON), ConstByteView());
  if (!r.ok()) [[unlikely]] return fail(NvGspDisplayStep::Common, r);
  common_up_ = true;

  // Step 3: static info.
  {
    uint8_t params[r570::NV2080_CTRL_INTERNAL_DISPLAY_GET_STATIC_INFO_PARAMS::kBytes] = {};
    static_assert(r570::NV2080_CTRL_INTERNAL_DISPLAY_GET_STATIC_INFO_PARAMS::kBytes >= r535::NV2080_CTRL_INTERNAL_DISPLAY_GET_STATIC_INFO_PARAMS::kBytes);
    const uint32_t bytes = version == NvGspVersion::R535 ? r535::NV2080_CTRL_INTERNAL_DISPLAY_GET_STATIC_INFO_PARAMS::kBytes
                                                         : r570::NV2080_CTRL_INTERNAL_DISPLAY_GET_STATIC_INFO_PARAMS::kBytes;
    const ByteView p(params, bytes);
    r = nv_gsp_rm_control(client_.rpc(), internal_.client, internal_.subdevice, u32(r535::NV2080_CTRL_CMD_INTERNAL_DISPLAY_GET_STATIC_INFO), p);
    if (!r.ok()) [[unlikely]] return fail(NvGspDisplayStep::StaticInfo, r);
    if (!nv_gsp_parse_display_static_info(version, ConstByteView(params, bytes), &static_info_)) [[unlikely]] {
      return fail(NvGspDisplayStep::StaticInfo, rm_fail(S::BadReply));
    }
  }

  // Step 4: the backlight table, when the platform has one. NV_ERR_NOT_SUPPORTED means RM does not manage the backlight.
  rm_backlight_ = false;
  if (config.backlight_table.size() != 0) {
    namespace B = r535::NV2080_CTRL_INTERNAL_INIT_BRIGHTC_STATE_LOAD_PARAMS;
    ByteBuffer params(client_.rpc().allocator());
    if (!params.put_zeros(B::kBytes)) [[unlikely]] return fail(NvGspDisplayStep::Backlight, rm_fail(S::OutOfMemory));
    const ByteView p = params.writable_view();
    put16(p, B::kBackLightDataSize, static_cast<uint16_t>(config.backlight_table.size()));
    (void)p.subview(B::kBackLightData, config.backlight_table.size()).copy_from(config.backlight_table);
    r = nv_gsp_rm_control(client_.rpc(), internal_.client, internal_.subdevice, u32(r535::NV2080_CTRL_CMD_INTERNAL_INIT_BRIGHTC_STATE_LOAD), p);
    if (r.ok()) {
      rm_backlight_ = true;
    } else if (r.rm_status != kRmStatusNotSupported) [[unlikely]] {
      return fail(NvGspDisplayStep::Backlight, r);
    }
  }

  // Step 5: the host drives DP link policy.
  {
    uint8_t params[r535::NV0073_CTRL_CMD_DP_SET_MANUAL_DISPLAYPORT_PARAMS::kBytes] = {};   // subDeviceInstance 0
    r = display_control(u32(r535::NV0073_CTRL_CMD_DP_SET_MANUAL_DISPLAYPORT), ByteView(params, sizeof(params)));
    if (!r.ok()) [[unlikely]] return fail(NvGspDisplayStep::ManualDp, r);
  }

  // Step 6: heads.
  {
    namespace H = r535::NV0073_CTRL_SYSTEM_GET_NUM_HEADS_PARAMS;
    uint8_t params[H::kBytes] = {};
    r = display_control(u32(r535::NV0073_CTRL_CMD_SYSTEM_GET_NUM_HEADS), ByteView(params, sizeof(params)));
    if (!r.ok()) [[unlikely]] return fail(NvGspDisplayStep::NumHeads, r);
    num_heads_ = get32(ConstByteView(params, sizeof(params)), H::kNumHeads);
    if (num_heads_ == 0 || num_heads_ > kMaxDisplayHeads) [[unlikely]] return fail(NvGspDisplayStep::NumHeads, rm_fail(S::BadReply));
  }
  {
    namespace M = r535::NV0073_CTRL_SPECIFIC_GET_ALL_HEAD_MASK_PARAMS;
    uint8_t params[M::kBytes] = {};
    r = display_control(u32(r535::NV0073_CTRL_CMD_SPECIFIC_GET_ALL_HEAD_MASK), ByteView(params, sizeof(params)));
    if (!r.ok()) [[unlikely]] return fail(NvGspDisplayStep::HeadMask, r);
    head_mask_ = get32(ConstByteView(params, sizeof(params)), M::kHeadMask);
    if (head_mask_ == 0 || head_mask_ >> kMaxDisplayHeads != 0) [[unlikely]] return fail(NvGspDisplayStep::HeadMask, rm_fail(S::BadReply));
  }

  // Steps 7 and 8: four SORs (sor_mask()); every supported display.
  const NvGspDisplayResult outputs = query_outputs();
  if (!outputs.ok()) [[unlikely]] return fail(outputs.failed, outputs.rm, outputs.display_id);

  // Step 9: hotplug and DP IRQ events.
  r = client_.alloc_event(kNotifierHotplug, config.hotplug_cookie, &hotplug_event_);
  if (!r.ok()) [[unlikely]] return fail(NvGspDisplayStep::Events, r);
  r = client_.alloc_event(kNotifierDpIrq, config.dp_irq_cookie, &dp_irq_event_);
  if (!r.ok()) [[unlikely]] return fail(NvGspDisplayStep::Events, r);

  // Step 10: the root display object, handle class << 16, under the device.
  r = client_.alloc(client_.device(), root_handle(), root_class_, ConstByteView());
  if (!r.ok()) [[unlikely]] return fail(NvGspDisplayStep::Root, r);
  root_up_ = true;
  up_ = true;
  return NvGspDisplayResult{};
}

NvGspDisplayResult NvGspDisplay::query_outputs() {
  const NvGspVersion version = client_.rpc().version();
  NvGspDisplayResult result;
  const auto failed = [&](NvGspDisplayStep step, const NvGspRmResult& rm, uint32_t id) {
    result.failed = step;
    result.rm = rm;
    result.display_id = id;
    return result;
  };
  {
    namespace G = r535::NV0073_CTRL_SYSTEM_GET_SUPPORTED_PARAMS;   // the same layout in 570.144, renumbered
    uint8_t params[G::kBytes] = {};
    const uint32_t cmd = u32(version == NvGspVersion::R535 ? r535::NV0073_CTRL_CMD_SYSTEM_GET_SUPPORTED : r570::NV0073_CTRL_CMD_SYSTEM_GET_SUPPORTED);
    const NvGspRmResult r = display_control(cmd, ByteView(params, sizeof(params)));
    if (!r.ok()) [[unlikely]] return failed(NvGspDisplayStep::Supported, r, 0);
    supported_mask_ = get32(ConstByteView(params, sizeof(params)), G::kDisplayMask);
  }
  output_count_ = 0;
  for (uint32_t bit = 0; bit < kMaxDisplayIds; ++bit) {
    const uint32_t id = 1u << bit;
    if ((supported_mask_ & id) == 0) continue;
    NvGspDisplayOutput& out = outputs_[output_count_];
    out = NvGspDisplayOutput{};
    out.display_id = id;
    {
      namespace O = r535::NV0073_CTRL_SPECIFIC_OR_GET_INFO_PARAMS;
      uint8_t params[O::kBytes] = {};
      put32(ByteView(params, sizeof(params)), O::kDisplayId, id);
      const NvGspRmResult r = display_control(u32(r535::NV0073_CTRL_CMD_SPECIFIC_OR_GET_INFO), ByteView(params, sizeof(params)));
      if (!r.ok()) [[unlikely]] return failed(NvGspDisplayStep::OrInfo, r, id);
      const ConstByteView p(params, sizeof(params));
      out.or_info.index = get32(p, O::kIndex);
      out.or_info.type = get32(p, O::kType);
      out.or_info.protocol = get32(p, O::kProtocol);
      out.or_info.dither_type = get32(p, O::kDitherType);
      out.or_info.dither_algo = get32(p, O::kDitherAlgo);
      out.or_info.location = get32(p, O::kLocation);
      out.or_info.root_port = get32(p, O::kRootPortId);
      out.or_info.dcb_index = get32(p, O::kDcbIndex);
      out.or_info.vbios_address = get64(p, O::kVbiosAddress);
      out.or_info.lit_by_vbios = get8(p, O::kBIsLitByVbios) != 0;
      out.or_info.dynamic = get8(p, O::kBIsDispDynamic) != 0;
    }
    {
      namespace C = r535::NV0073_CTRL_SPECIFIC_GET_CONNECTOR_DATA_PARAMS;   // the same in 570.144
      uint8_t params[C::kBytes] = {};
      put32(ByteView(params, sizeof(params)), C::kDisplayId, id);
      const NvGspRmResult r = display_control(u32(r535::NV0073_CTRL_CMD_SPECIFIC_GET_CONNECTOR_DATA), ByteView(params, sizeof(params)));
      if (!r.ok()) [[unlikely]] return failed(NvGspDisplayStep::Connector, r, id);
      const ConstByteView p(params, sizeof(params));
      out.connector.flags = get32(p, C::kFlags);
      out.connector.ddc_partners = get32(p, C::kDDCPartners);
      out.connector.count = get32(p, C::kCount);
      out.connector.platform = get32(p, C::kPlatform);
      if (out.connector.count > kMaxConnectorEntries) [[unlikely]] return failed(NvGspDisplayStep::Connector, rm_fail(S::BadReply), id);
      constexpr uint64_t kEntryBytes = 12;
      for (uint32_t i = 0; i < out.connector.count; ++i) {
        const uint64_t at = C::kData + i * kEntryBytes;
        out.connector.entries[i] = NvGspConnectorEntry{get32(p, at), get32(p, at + 4), get32(p, at + 8)};
      }
    }
    if (out.or_info.is_dp()) {
      uint8_t params[r570::NV0073_CTRL_CMD_DP_GET_CAPS_PARAMS::kBytes] = {};
      static_assert(r570::NV0073_CTRL_CMD_DP_GET_CAPS_PARAMS::kBytes >= r535::NV0073_CTRL_CMD_DP_GET_CAPS_PARAMS::kBytes);
      const uint32_t bytes = version == NvGspVersion::R535 ? r535::NV0073_CTRL_CMD_DP_GET_CAPS_PARAMS::kBytes
                                                           : r570::NV0073_CTRL_CMD_DP_GET_CAPS_PARAMS::kBytes;
      put32(ByteView(params, bytes), r535::NV0073_CTRL_CMD_DP_GET_CAPS_PARAMS::kSorIndex, out.or_info.index);
      const NvGspRmResult r = display_control(u32(r535::NV0073_CTRL_CMD_DP_GET_CAPS), ByteView(params, bytes));
      if (!r.ok()) [[unlikely]] return failed(NvGspDisplayStep::DpCaps, r, id);
      if (!nv_gsp_parse_dp_caps(version, ConstByteView(params, bytes), &out.dp)) [[unlikely]] {
        return failed(NvGspDisplayStep::DpCaps, rm_fail(S::BadReply), id);
      }
      out.has_dp_caps = true;
    }
    ++output_count_;
  }
  return result;
}

NvGspRmResult NvGspDisplay::tear_down() {
  NvGspRmResult first;
  const auto note = [&](const NvGspRmResult& r) {
    if (!r.ok() && first.ok()) first = r;
  };
  // Each object is forgotten only once RM has freed it, so a refused free can be retried by calling tear_down() again. The root object
  // takes its channels with it (RM frees descendants).
  if (root_up_) {
    const NvGspRmResult r = client_.free(root_handle());
    note(r);
    if (r.ok()) {
      root_up_ = false;
      core_.allocated = false;
      for (ChannelState& c : windows_) c.allocated = false;
      for (ChannelState& c : immediates_) c.allocated = false;
      for (ChannelState& c : cursors_) c.allocated = false;
    }
  }
  if (dp_irq_event_ != 0) {
    const NvGspRmResult r = client_.free_event(dp_irq_event_);
    note(r);
    if (r.ok()) dp_irq_event_ = 0;
  }
  if (hotplug_event_ != 0) {
    const NvGspRmResult r = client_.free_event(hotplug_event_);
    note(r);
    if (r.ok()) hotplug_event_ = 0;
  }
  if (common_up_) {
    const NvGspRmResult r = client_.free(kDisplayCommonHandle);
    note(r);
    if (r.ok()) common_up_ = false;
  }
  // The display engine reads the instance memory while RM's display objects live: it goes back only when both are gone.
  if (inst_allocated_ && !root_up_ && !common_up_) {
    memory_.free_vram(inst_address_, kDisplayInstanceBytes);
    inst_allocated_ = false;
    inst_address_ = 0;
  }
  up_ = false;
  output_count_ = 0;
  return first;
}

NvGspDisplay::ChannelState* NvGspDisplay::channel(NvGspDisplayChannelKind kind, uint32_t instance) {
  uint32_t number = 0;
  if (!nv_gsp_display_channel_number(kind, instance, &number)) [[unlikely]] return nullptr;
  switch (kind) {
    case NvGspDisplayChannelKind::Core: return &core_;
    case NvGspDisplayChannelKind::Window: return &windows_[instance];
    case NvGspDisplayChannelKind::WindowImmediate: return &immediates_[instance];
    case NvGspDisplayChannelKind::Cursor: return &cursors_[instance];
  }
  return nullptr;
}

const NvGspDisplay::ChannelState* NvGspDisplay::channel(NvGspDisplayChannelKind kind, uint32_t instance) const {
  uint32_t number = 0;
  if (!nv_gsp_display_channel_number(kind, instance, &number)) [[unlikely]] return nullptr;
  switch (kind) {
    case NvGspDisplayChannelKind::Core: return &core_;
    case NvGspDisplayChannelKind::Window: return &windows_[instance];
    case NvGspDisplayChannelKind::WindowImmediate: return &immediates_[instance];
    case NvGspDisplayChannelKind::Cursor: return &cursors_[instance];
  }
  return nullptr;
}

bool NvGspDisplay::channel_allocated(NvGspDisplayChannelKind kind, uint32_t instance) const {
  const ChannelState* c = channel(kind, instance);
  return c != nullptr && c->allocated;
}

uint32_t NvGspDisplay::saved_put(NvGspDisplayChannelKind kind, uint32_t instance) const {
  const ChannelState* c = channel(kind, instance);
  return c != nullptr ? c->saved_put : 0;
}

void NvGspDisplay::forget_saved_puts() {
  core_.saved_put = 0;
  for (ChannelState& c : windows_) c.saved_put = 0;
  for (ChannelState& c : immediates_) c.saved_put = 0;
  for (ChannelState& c : cursors_) c.saved_put = 0;
}

NvGspRmResult NvGspDisplay::alloc_channel(NvGspDisplayChannelKind kind, uint32_t instance, const NvGspPushBuffer& pb) {
  const NvGspVersion version = client_.rpc().version();
  ChannelState* state = channel(kind, instance);
  if (!up_ || state == nullptr || state->allocated) [[unlikely]] return rm_fail(S::InvalidArgument);
  // A head or window the hardware does not have.
  const bool head_kind = kind == NvGspDisplayChannelKind::Cursor;
  const bool window_kind = kind == NvGspDisplayChannelKind::Window || kind == NvGspDisplayChannelKind::WindowImmediate;
  if (head_kind && (head_mask_ >> instance & 1u) == 0) [[unlikely]] return rm_fail(S::InvalidArgument);
  if (window_kind && (static_info_.window_present_mask >> instance & 1u) == 0) [[unlikely]] return rm_fail(S::InvalidArgument);
  const uint32_t class_id = nv_gsp_display_channel_class(family_, kind);
  ByteBuffer params(client_.rpc().allocator());
  // Step 1: the push buffer.
  if (!head_kind && (pb.bytes == 0 || pb.bytes % 4 != 0 || pb.address % 4 != 0)) [[unlikely]] return rm_fail(S::InvalidArgument);
  if (!nv_gsp_display_pushbuffer_params(version, kind, class_id, instance, pb, &params)) [[unlikely]] return rm_fail(S::OutOfMemory);
  NvGspRmResult r = nv_gsp_rm_control(client_.rpc(), internal_.client, internal_.subdevice, u32(r535::NV2080_CTRL_CMD_INTERNAL_DISPLAY_CHANNEL_PUSHBUFFER),
                                      params.writable_view());
  if (!r.ok()) [[unlikely]] return r;
  // Step 2: the channel object, PUT where it was left.
  const uint32_t put = state->saved_put < pb.bytes ? state->saved_put : 0;
  if (!nv_gsp_display_channel_params(version, kind, instance, put, &params)) [[unlikely]] return rm_fail(S::OutOfMemory);
  r = client_.alloc(root_handle(), (class_id << 16) | instance, class_id, params.view());
  if (!r.ok()) [[unlikely]] return r;
  state->allocated = true;
  state->pb_bytes = pb.bytes;
  return r;
}

NvGspRmResult NvGspDisplay::free_channel(NvGspDisplayChannelKind kind, uint32_t instance, driver::IRegisterSpace& bar0) {
  ChannelState* state = channel(kind, instance);
  if (state == nullptr || !state->allocated) [[unlikely]] return rm_fail(S::InvalidArgument);
  if (kind != NvGspDisplayChannelKind::Cursor) {
    uint64_t user = 0;
    (void)nv_gsp_display_user_area(kind, instance, &user);   // valid: the channel exists
    const uint32_t put = bar0.read32(user);
    // PUT is a byte offset into the push buffer: anything else (all-ones from a dead device) is not kept.
    state->saved_put = (put < state->pb_bytes && put % 4 == 0) ? put : 0;
  }
  const uint32_t class_id = nv_gsp_display_channel_class(family_, kind);
  const NvGspRmResult r = client_.free((class_id << 16) | instance);
  if (!r.ok()) [[unlikely]] return r;
  state->allocated = false;
  return r;
}

}  // namespace hardware::nv_gsp
