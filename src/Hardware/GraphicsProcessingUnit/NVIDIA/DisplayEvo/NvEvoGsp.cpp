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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoGsp.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoSupervisor.hpp"

namespace hardware::nv_evo {

namespace {

constexpr uint32_t kCtxDmaBytes = 32;   // one ctxdma object in display instance memory (12.3 step 4)

bool rm_display(const NvEvoChip& chip) {
  return chip.family == NvEvoFamily::NvDisplay && chip.display >= NvEvoDisplayImpl::Tu102 && chip.classes.root != 0;
}

uint32_t channel_class(const NvEvoChip& chip, NvEvoChannelKind kind) {
  switch (kind) {
    case NvEvoChannelKind::Core: return chip.classes.core;
    case NvEvoChannelKind::Window: return chip.classes.overlay;        // NVDisplay: the window class
    case NvEvoChannelKind::WindowImm: return chip.classes.overlay_imm; // the window-immediate class
    case NvEvoChannelKind::Cursor: return chip.classes.cursor;
    default: return 0;
  }
}

}  // namespace

// ---------------------------------------------------------------------------------------------------------------------------------------
// Channels

NvEvoStatus nv_evo_rm_user_channel(NvEvoChannelKind kind, uint32_t index, uint32_t& out) {
  out = 0;
  switch (kind) {
    case NvEvoChannelKind::Core:
      if (index != 0) [[unlikely]] return NvEvoStatus::BadArgument;
      out = 0;
      return NvEvoStatus::Ok;
    case NvEvoChannelKind::Window:
    case NvEvoChannelKind::WindowImm:
      if (index >= nvd::kMaxWindows) [[unlikely]] return NvEvoStatus::BadArgument;
      out = (kind == NvEvoChannelKind::Window ? 1u : 33u) + index;
      return NvEvoStatus::Ok;
    case NvEvoChannelKind::Cursor:
      if (index >= nvd::kMaxHeads) [[unlikely]] return NvEvoStatus::BadArgument;
      out = 73u + index;
      return NvEvoStatus::Ok;
    default: return NvEvoStatus::BadArgument;   // base, overlay and overlay-immediate are EVO channels
  }
}

NvEvoStatus nv_evo_rm_push_buffer(const NvEvoChip& chip, NvEvoRmVersion version, NvEvoChannelKind kind, uint32_t index, NvEvoMemory memory,
                                  uint64_t address, uint64_t bytes, NvEvoRmPushBuffer& out) {
  out = NvEvoRmPushBuffer{};
  if (!rm_display(chip)) [[unlikely]] return NvEvoStatus::Unsupported;
  uint32_t user = 0;
  if (const NvEvoStatus s = nv_evo_rm_user_channel(kind, index, user); s != NvEvoStatus::Ok) [[unlikely]] return s;
  const uint32_t hclass = channel_class(chip, kind);
  if (hclass == 0) [[unlikely]] return NvEvoStatus::BadArgument;
  NvEvoRmPushBuffer p;
  p.hclass = hclass;
  p.channel_instance = index;
  p.has_r570_fields = version == NvEvoRmVersion::R570;
  p.subdevice_id = p.has_r570_fields ? 1u : 0u;
  if (kind == NvEvoChannelKind::Cursor) {   // no push buffer: address, limit and valid 0
    out = p;
    return NvEvoStatus::Ok;
  }
  if (bytes == 0 || bytes > (uint64_t{1} << 32)) [[unlikely]] return NvEvoStatus::BadArgument;
  switch (memory) {
    case NvEvoMemory::Vram:
      p.address_space = rm_address_space::kFbmem;
      p.target_aperture = rm_target_aperture::kPhysNvm;
      break;
    case NvEvoMemory::SysNonCoherent:
      p.address_space = rm_address_space::kSysmem;
      p.target_aperture = rm_target_aperture::kPhysPci;
      break;
    case NvEvoMemory::SysCoherent:
      p.address_space = rm_address_space::kSysmem;
      p.cache_snoop = true;
      p.target_aperture = rm_target_aperture::kPhysPciCoherent;
      break;
    default: return NvEvoStatus::Unsupported;   // RM is told a physical address
  }
  if (!p.has_r570_fields) p.target_aperture = 0;
  p.physical = address;
  p.limit = static_cast<uint32_t>(bytes - 1u);
  p.valid = true;
  out = p;
  return NvEvoStatus::Ok;
}

NvEvoStatus nv_evo_rm_channel_alloc(const NvEvoChip& chip, NvEvoRmVersion version, NvEvoChannelKind kind, uint32_t index, uint32_t put,
                                    NvEvoRmChannelAlloc& out) {
  out = NvEvoRmChannelAlloc{};
  if (!rm_display(chip)) [[unlikely]] return NvEvoStatus::Unsupported;
  uint32_t user = 0;
  if (const NvEvoStatus s = nv_evo_rm_user_channel(kind, index, user); s != NvEvoStatus::Ok) [[unlikely]] return s;
  const uint32_t hclass = channel_class(chip, kind);
  if (hclass == 0) [[unlikely]] return NvEvoStatus::BadArgument;
  NvEvoRmChannelAlloc a;
  a.hclass = hclass;
  a.handle = nv_evo_rm_object_handle(hclass, index);
  a.channel_instance = index;
  a.pio = kind == NvEvoChannelKind::Cursor;
  if (!a.pio) {
    a.offset = put;
    a.has_subdevice = version == NvEvoRmVersion::R570;
    a.subdevice_id = a.has_subdevice ? 1u : 0u;
  }
  out = a;
  return NvEvoStatus::Ok;
}

NvEvoStatus nv_evo_rm_read_put(driver::IRegisterSpace& bar0, NvEvoChannelKind kind, uint32_t index, uint32_t& put) {
  put = 0;
  if (kind == NvEvoChannelKind::Cursor) [[unlikely]] return NvEvoStatus::Unsupported;
  uint32_t user = 0;
  if (const NvEvoStatus s = nv_evo_rm_user_channel(kind, index, user); s != NvEvoStatus::Ok) [[unlikely]] return s;
  const uint32_t value = bar0.read32(nv_evo_rm_user_area(user));
  if (value == 0xffffffffu) [[unlikely]] return NvEvoStatus::DeviceLost;
  put = value;
  return NvEvoStatus::Ok;
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// RAMHT

NvEvoStatus nv_evo_rm_ramht_context(uint32_t client, uint32_t object_offset, uint32_t channel, uint32_t& out) {
  out = 0;
  if ((object_offset & (kCtxDmaBytes - 1u)) != 0 || object_offset < kNvEvoRmRamhtBytes || object_offset > kNvEvoRmInstanceBytes - kCtxDmaBytes ||
      channel > 0x7fu) [[unlikely]] {
    return NvEvoStatus::BadArgument;
  }
  out = channel << 25 | (object_offset / kCtxDmaBytes) << 14 | (client & 0x3fffu);
  return NvEvoStatus::Ok;
}

uint32_t NvEvoRmRamht::find(uint32_t handle, uint32_t client, uint32_t channel) const {
  if (!usable() || handle == 0) return ~0u;
  const uint32_t first = nv_evo_rm_ramht_hash(handle, client, channel);
  // Every slot from the hash on: a freed entry leaves a hole that a probe must step over.
  for (uint32_t n = 0; n < kNvEvoRmRamhtEntries; ++n) {
    const uint32_t slot = (first + n) & (kNvEvoRmRamhtEntries - 1u);
    const uint32_t h = table_[slot * 2u], ctx = table_[slot * 2u + 1u];
    if (h == handle && (ctx >> 25) == channel && (ctx & 0x3fffu) == (client & 0x3fffu) && ctx != 0) return slot;
  }
  return ~0u;
}

NvEvoStatus NvEvoRmRamht::insert(uint32_t handle, uint32_t client, uint32_t channel, uint32_t object_offset) {
  if (!usable() || handle == 0) [[unlikely]] return NvEvoStatus::BadArgument;
  uint32_t context = 0;
  if (const NvEvoStatus s = nv_evo_rm_ramht_context(client, object_offset, channel, context); s != NvEvoStatus::Ok) [[unlikely]] return s;
  if (find(handle, client, channel) != ~0u) [[unlikely]] return NvEvoStatus::BadArgument;
  const uint32_t first = nv_evo_rm_ramht_hash(handle, client, channel);
  for (uint32_t n = 0; n < kNvEvoRmRamhtEntries; ++n) {
    const uint32_t slot = (first + n) & (kNvEvoRmRamhtEntries - 1u);
    if (table_[slot * 2u] != 0 || table_[slot * 2u + 1u] != 0) continue;
    table_[slot * 2u + 1u] = context;   // the context first: an entry is valid once its handle is there
    table_[slot * 2u] = handle;
    return NvEvoStatus::Ok;
  }
  return NvEvoStatus::NoSpace;
}

NvEvoStatus NvEvoRmRamht::remove(uint32_t handle, uint32_t client, uint32_t channel) {
  const uint32_t slot = find(handle, client, channel);
  if (slot == ~0u) [[unlikely]] return NvEvoStatus::NotFound;
  table_[slot * 2u] = 0;
  table_[slot * 2u + 1u] = 0;
  return NvEvoStatus::Ok;
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// Bring-up and displays

NvEvoStatus NvEvoRmDisplay::bring_up(const NvEvoRmBringUp& params) {
  count_ = 0;
  head_mask_ = 0;
  window_mask_ = 0;
  rm_backlight_ = false;
  if (!rm_display(chip_)) [[unlikely]] return NvEvoStatus::Unsupported;
  if (const NvEvoStatus s = rm_.write_instance_memory(params.instance_address, kNvEvoRmInstanceBytes); s != NvEvoStatus::Ok) [[unlikely]] return s;
  if (const NvEvoStatus s = rm_.alloc_object(kNvEvoRmDisplayCommonHandle, kNvEvoRmDisplayCommonClass); s != NvEvoStatus::Ok) [[unlikely]] return s;
  const NvEvoStatus s = bring_up_displays();
  if (s != NvEvoStatus::Ok) [[unlikely]] {
    // Nothing of a failed bring-up stays: the display list is empty and the common object is freed again. The free's own failure
    // cannot be handled better than reporting the first one (RM drops the object with the client at teardown anyway).
    count_ = 0;
    head_mask_ = 0;
    window_mask_ = 0;
    rm_backlight_ = false;
    static_cast<void>(rm_.free_object(kNvEvoRmDisplayCommonHandle));
    return s;
  }
  return NvEvoStatus::Ok;
}

NvEvoStatus NvEvoRmDisplay::bring_up_displays() {
  if (const NvEvoStatus s = rm_.static_info(window_mask_); s != NvEvoStatus::Ok) [[unlikely]] return s;
  const NvEvoStatus backlight = rm_.load_backlight();
  if (backlight != NvEvoStatus::Ok && backlight != NvEvoStatus::Unsupported) [[unlikely]] return backlight;
  rm_backlight_ = backlight == NvEvoStatus::Ok;   // NV_ERR_NOT_SUPPORTED: the platform has no RM-managed backlight
  if (const NvEvoStatus s = rm_.set_manual_displayport(); s != NvEvoStatus::Ok) [[unlikely]] return s;
  uint32_t heads = 0;
  if (const NvEvoStatus s = rm_.heads(heads, head_mask_); s != NvEvoStatus::Ok) [[unlikely]] return s;
  if (heads > nvd::kMaxHeads || (head_mask_ >> nvd::kMaxHeads) != 0) [[unlikely]] return NvEvoStatus::BadArgument;
  uint32_t ids = 0;
  if (const NvEvoStatus s = rm_.supported_displays(ids); s != NvEvoStatus::Ok) [[unlikely]] return s;
  for (uint32_t mask = ids; mask != 0; mask &= mask - 1u) {
    NvEvoRmDisplayInfo d;
    d.id = mask & (0u - mask);
    if (const NvEvoStatus s = rm_.or_info(d.id, d.or_info); s != NvEvoStatus::Ok) [[unlikely]] return s;
    if (const NvEvoStatus s = rm_.connector(d.id, d.connector); s != NvEvoStatus::Ok) [[unlikely]] return s;
    displays_[count_++] = d;   // at most 32: one per bit
  }
  if (const NvEvoStatus s = rm_.enable_events(); s != NvEvoStatus::Ok) [[unlikely]] return s;
  return rm_.alloc_object(root_handle(), chip_.classes.root);
}

NvEvoStatus NvEvoRmDisplay::create_channel(NvEvoChannelKind kind, uint32_t index, NvEvoMemory memory, uint64_t address, uint64_t bytes, uint32_t put) {
  NvEvoRmPushBuffer push;
  if (const NvEvoStatus s = nv_evo_rm_push_buffer(chip_, version_, kind, index, memory, address, bytes, push); s != NvEvoStatus::Ok) [[unlikely]] {
    return s;
  }
  NvEvoRmChannelAlloc alloc;
  if (const NvEvoStatus s = nv_evo_rm_channel_alloc(chip_, version_, kind, index, put, alloc); s != NvEvoStatus::Ok) [[unlikely]] return s;
  if (const NvEvoStatus s = rm_.register_push_buffer(push); s != NvEvoStatus::Ok) [[unlikely]] return s;
  return rm_.alloc_channel(alloc);
}

NvEvoStatus NvEvoRmDisplay::destroy_channel(driver::IRegisterSpace& bar0, NvEvoChannelKind kind, uint32_t index, uint32_t& put) {
  put = 0;
  NvEvoRmChannelAlloc alloc;
  if (const NvEvoStatus s = nv_evo_rm_channel_alloc(chip_, version_, kind, index, 0, alloc); s != NvEvoStatus::Ok) [[unlikely]] return s;
  if (!alloc.pio) {
    if (const NvEvoStatus s = nv_evo_rm_read_put(bar0, kind, index, put); s != NvEvoStatus::Ok) [[unlikely]] return s;
  }
  return rm_.free_object(alloc.handle);
}

NvEvoStatus NvEvoRmDisplay::connected(uint32_t& mask) {
  mask = 0;
  uint32_t all = 0;
  for (uint32_t i = 0; i < count_; ++i) all |= displays_[i].id;
  if (all == 0) return NvEvoStatus::Ok;
  uint32_t got = 0;
  if (const NvEvoStatus s = rm_.connect_state(all, got); s != NvEvoStatus::Ok) [[unlikely]] return s;
  mask = got & all;
  return NvEvoStatus::Ok;
}

bool NvEvoRmDisplay::output(uint32_t index, NvEvoDcbOutput& out) const {
  if (index >= count_) return false;
  const NvEvoRmDisplayInfo& d = displays_[index];
  NvEvoDcbOutput o;
  o.heads = static_cast<uint8_t>(head_mask_ & 0xffu);
  o.connector = static_cast<uint8_t>(d.connector.location & 0xffu);
  o.or_mask = d.or_info.index < 8 ? static_cast<uint8_t>(1u << d.or_info.index) : 0;
  o.location = static_cast<uint8_t>(d.or_info.location != 0 ? 1 : 0);
  switch (d.or_info.type) {
    case rm_or_type::kDac: o.type = dcb_type::kCrt; break;
    case rm_or_type::kPior: o.type = dcb_type::kTmds; break;   // PIOR_EXT_TMDS_ENC
    case rm_or_type::kSor:
      switch (d.or_info.protocol) {
        case sor_protocol::kLvdsCustom: o.type = dcb_type::kLvds; break;
        case sor_protocol::kTmdsA:
        case sor_protocol::kTmdsB:
        case sor_protocol::kTmdsDual: o.type = dcb_type::kTmds, o.link = nv_evo_sor_link_mask(static_cast<uint8_t>(d.or_info.protocol)); break;
        case sor_protocol::kDpA:
        case sor_protocol::kDpB: o.type = dcb_type::kDp, o.link = nv_evo_sor_link_mask(static_cast<uint8_t>(d.or_info.protocol)); break;
        default: o.type = dcb_type::kUnused; break;   // DSI and unknown protocols: no connector this device can show
      }
      break;
    default: o.type = dcb_type::kUnused; break;
  }
  out = o;
  return true;
}

uint32_t NvEvoRmDisplay::read_edid(uint32_t index, const NvEvoDcbOutput& output, ByteView out) {
  (void)output;
  if (index >= count_) return 0;
  const uint32_t bytes = rm_.edid(displays_[index].id, out);
  return bytes < out.size() ? bytes : static_cast<uint32_t>(out.size());
}

}  // namespace hardware::nv_evo
