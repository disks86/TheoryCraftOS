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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringGspDisplay.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoCoreInit.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoInstance.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspBytes.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspConstants.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspDisplayControl.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspLayouts.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringGspHost.hpp"

namespace hardware::nv_turing {

namespace ev = nv_evo;
namespace gsp = nv_gsp;
using ES = ev::NvEvoStatus;
using RS = gsp::NvGspRpcStatus;

namespace {

constexpr uint32_t kRmNotSupported = 0x56;            // NV_ERR_NOT_SUPPORTED
constexpr uint64_t kBacklightTableMaxBytes = 4096;    // backLightData[4096]
constexpr uint32_t kAllOnes = 0xffffffffu;
constexpr uint32_t kHeadsOfStaticMapping = 4;         // window 2h of heads 0 to 3
constexpr uint32_t kCtxDmaSlotWords = 8;              // 32-byte object slots (12.3 step 4)

uint32_t u32(uint64_t value) { return static_cast<uint32_t>(value); }

gsp::NvGspRmResult rm_fail(RS status) {
  gsp::NvGspRmResult r;
  r.status = status;
  return r;
}

// The CPU's word view of a 4-byte aligned byte range: DMA blocks and ByteBuffer storage come from the allocator, which aligns them to the
// cache line, and every offset taken here is a multiple of 4, so the cast never makes a misaligned or out-of-bounds view.
ArrayView<uint32_t> words_of(ByteView bytes) {
  const uintptr_t at = reinterpret_cast<uintptr_t>(bytes.data());
  if (bytes.empty() || (bytes.size() & 3u) != 0 || (at & (alignof(uint32_t) - 1)) != 0) [[unlikely]] return {};
  return ArrayView<uint32_t>(reinterpret_cast<uint32_t*>(bytes.data()), bytes.size() / 4);
}

bool one_bit(uint32_t v) { return v != 0 && (v & (v - 1)) == 0; }

}  // namespace

ES nv_turing_rm_display_status(const gsp::NvGspRmResult& r) {
  switch (r.status) {
    case RS::Ok: return ES::Ok;
    case RS::Timeout: return ES::Timeout;
    case RS::NotInVersion: return ES::Unsupported;
    case RS::OutOfMemory:
    case RS::RmNoMemory: return ES::NoSpace;
    case RS::InvalidArgument:
    case RS::TooLarge: return ES::BadArgument;
    case RS::RmInvalid: return r.rm_status == kRmNotSupported ? ES::Unsupported : ES::BusError;
    default: return ES::BusError;
  }
}

// --- NvTuringRmDisplayCalls -----------------------------------------------------------------------------------------------------------

ev::NvEvoRmVersion NvTuringRmDisplayCalls::version() const {
  return client_.rpc().version() == gsp::NvGspVersion::R535 ? ev::NvEvoRmVersion::R535 : ev::NvEvoRmVersion::R570;
}

ES NvTuringRmDisplayCalls::result(const gsp::NvGspRmResult& r) {
  if (!r.ok()) [[unlikely]] last_error_ = r;
  return nv_turing_rm_display_status(r);
}

ES NvTuringRmDisplayCalls::display_control(uint32_t cmd, ByteView params) { return result(client_.control(gsp::kDisplayCommonHandle, cmd, params)); }

ES NvTuringRmDisplayCalls::internal_control(uint32_t cmd, ByteView params) {
  return result(gsp::nv_gsp_rm_control(client_.rpc(), internal_.client, internal_.subdevice, cmd, params));
}

ES NvTuringRmDisplayCalls::write_instance_memory(uint64_t address, uint64_t bytes) {
  // 12.2 step 1: FBMEM, write-combined.
  namespace W = gsp::r535::NV2080_CTRL_INTERNAL_DISPLAY_WRITE_INST_MEM_PARAMS;   // the same in 570.144
  uint8_t params[W::kBytes] = {};
  const ByteView p(params, sizeof(params));
  gsp::put64(p, W::kInstMemPhysAddr, address);
  gsp::put64(p, W::kInstMemSize, bytes);
  gsp::put32(p, W::kInstMemAddrSpace, u32(gsp::r535::ADDR_FBMEM));
  gsp::put32(p, W::kInstMemCpuCacheAttr, u32(gsp::r535::NV_MEMORY_WRITECOMBINED));
  return internal_control(u32(gsp::r535::NV2080_CTRL_CMD_INTERNAL_DISPLAY_WRITE_INST_MEM), p);
}

ES NvTuringRmDisplayCalls::alloc_object(uint32_t handle, uint32_t object_class) {
  // NV04_DISPLAY_COMMON (12.2 step 2) and the root display object (step 10) both live under the device; neither takes parameters.
  if (handle == 0 || object_class == 0) [[unlikely]] return ES::BadArgument;
  return result(client_.alloc(client_.device(), handle, object_class, ConstByteView()));
}

ES NvTuringRmDisplayCalls::free_object(uint32_t handle) {
  if (handle == 0) [[unlikely]] return ES::BadArgument;
  return result(client_.free(handle));
}

ES NvTuringRmDisplayCalls::static_info(uint32_t& window_present_mask) {
  window_present_mask = 0;
  const gsp::NvGspVersion v = client_.rpc().version();
  uint8_t params[gsp::r570::NV2080_CTRL_INTERNAL_DISPLAY_GET_STATIC_INFO_PARAMS::kBytes] = {};
  static_assert(gsp::r570::NV2080_CTRL_INTERNAL_DISPLAY_GET_STATIC_INFO_PARAMS::kBytes >= gsp::r535::NV2080_CTRL_INTERNAL_DISPLAY_GET_STATIC_INFO_PARAMS::kBytes);
  const uint32_t bytes = v == gsp::NvGspVersion::R535 ? gsp::r535::NV2080_CTRL_INTERNAL_DISPLAY_GET_STATIC_INFO_PARAMS::kBytes
                                                      : gsp::r570::NV2080_CTRL_INTERNAL_DISPLAY_GET_STATIC_INFO_PARAMS::kBytes;
  const ByteView p(params, bytes);
  if (const ES s = internal_control(u32(gsp::r535::NV2080_CTRL_CMD_INTERNAL_DISPLAY_GET_STATIC_INFO), p); s != ES::Ok) [[unlikely]] return s;
  gsp::NvGspDisplayStaticInfo info;
  if (!gsp::nv_gsp_parse_display_static_info(v, ConstByteView(params, bytes), &info)) [[unlikely]] return result(rm_fail(RS::BadReply));
  window_present_mask = info.window_present_mask;
  return ES::Ok;
}

ES NvTuringRmDisplayCalls::load_backlight() {
  // 12.2 step 4: only with a platform table; NV_ERR_NOT_SUPPORTED means RM does not manage the backlight (Unsupported, not a failure).
  if (backlight_.empty()) return ES::Unsupported;
  if (backlight_.size() > kBacklightTableMaxBytes) [[unlikely]] return ES::BadArgument;
  namespace B = gsp::r535::NV2080_CTRL_INTERNAL_INIT_BRIGHTC_STATE_LOAD_PARAMS;   // the same in 570.144
  ByteBuffer params(client_.rpc().allocator());
  if (!params.put_zeros(B::kBytes)) [[unlikely]] return ES::NoSpace;
  const ByteView p = params.writable_view();
  gsp::put16(p, B::kBackLightDataSize, static_cast<uint16_t>(backlight_.size()));
  (void)p.subview(B::kBackLightData, backlight_.size()).copy_from(backlight_);
  return internal_control(u32(gsp::r535::NV2080_CTRL_CMD_INTERNAL_INIT_BRIGHTC_STATE_LOAD), p);
}

ES NvTuringRmDisplayCalls::set_manual_displayport() {
  uint8_t params[gsp::r535::NV0073_CTRL_CMD_DP_SET_MANUAL_DISPLAYPORT_PARAMS::kBytes] = {};   // subDeviceInstance 0
  return display_control(u32(gsp::r535::NV0073_CTRL_CMD_DP_SET_MANUAL_DISPLAYPORT), ByteView(params, sizeof(params)));
}

ES NvTuringRmDisplayCalls::heads(uint32_t& count, uint32_t& mask) {
  count = 0;
  mask = 0;
  {
    namespace H = gsp::r535::NV0073_CTRL_SYSTEM_GET_NUM_HEADS_PARAMS;   // flags 0: every head
    uint8_t params[H::kBytes] = {};
    if (const ES s = display_control(u32(gsp::r535::NV0073_CTRL_CMD_SYSTEM_GET_NUM_HEADS), ByteView(params, sizeof(params))); s != ES::Ok) [[unlikely]] {
      return s;
    }
    count = gsp::get32(ConstByteView(params, sizeof(params)), H::kNumHeads);
  }
  namespace M = gsp::r535::NV0073_CTRL_SPECIFIC_GET_ALL_HEAD_MASK_PARAMS;
  uint8_t params[M::kBytes] = {};
  if (const ES s = display_control(u32(gsp::r535::NV0073_CTRL_CMD_SPECIFIC_GET_ALL_HEAD_MASK), ByteView(params, sizeof(params))); s != ES::Ok) [[unlikely]] {
    count = 0;
    return s;
  }
  mask = gsp::get32(ConstByteView(params, sizeof(params)), M::kHeadMask);
  return ES::Ok;
}

ES NvTuringRmDisplayCalls::supported_displays(uint32_t& mask) {
  mask = 0;
  namespace G = gsp::r535::NV0073_CTRL_SYSTEM_GET_SUPPORTED_PARAMS;   // the same layout in 570.144, renumbered
  uint8_t params[G::kBytes] = {};
  const uint32_t cmd = u32(client_.rpc().version() == gsp::NvGspVersion::R535 ? gsp::r535::NV0073_CTRL_CMD_SYSTEM_GET_SUPPORTED
                                                                            : gsp::r570::NV0073_CTRL_CMD_SYSTEM_GET_SUPPORTED);
  if (const ES s = display_control(cmd, ByteView(params, sizeof(params))); s != ES::Ok) [[unlikely]] return s;
  mask = gsp::get32(ConstByteView(params, sizeof(params)), G::kDisplayMask);
  return ES::Ok;
}

ES NvTuringRmDisplayCalls::or_info(uint32_t display, ev::NvEvoRmOrInfo& out) {
  out = ev::NvEvoRmOrInfo{};
  if (!one_bit(display)) [[unlikely]] return ES::BadArgument;
  namespace O = gsp::r535::NV0073_CTRL_SPECIFIC_OR_GET_INFO_PARAMS;   // the same in 570.144
  uint8_t params[O::kBytes] = {};
  gsp::put32(ByteView(params, sizeof(params)), O::kDisplayId, display);
  if (const ES s = display_control(u32(gsp::r535::NV0073_CTRL_CMD_SPECIFIC_OR_GET_INFO), ByteView(params, sizeof(params))); s != ES::Ok) [[unlikely]] {
    return s;
  }
  const ConstByteView p(params, sizeof(params));
  out.type = gsp::get32(p, O::kType);
  out.index = gsp::get32(p, O::kIndex);
  out.protocol = gsp::get32(p, O::kProtocol);
  out.location = gsp::get32(p, O::kLocation);
  return ES::Ok;
}

ES NvTuringRmDisplayCalls::connector(uint32_t display, ev::NvEvoRmConnector& out) {
  out = ev::NvEvoRmConnector{};
  if (!one_bit(display)) [[unlikely]] return ES::BadArgument;
  namespace C = gsp::r535::NV0073_CTRL_SPECIFIC_GET_CONNECTOR_DATA_PARAMS;   // the same in 570.144
  uint8_t params[C::kBytes] = {};
  gsp::put32(ByteView(params, sizeof(params)), C::kDisplayId, display);
  if (const ES s = display_control(u32(gsp::r535::NV0073_CTRL_CMD_SPECIFIC_GET_CONNECTOR_DATA), ByteView(params, sizeof(params))); s != ES::Ok)
      [[unlikely]] {
    return s;
  }
  const ConstByteView p(params, sizeof(params));
  const uint32_t count = gsp::get32(p, C::kCount);
  if (count > gsp::kMaxConnectorEntries) [[unlikely]] return result(rm_fail(RS::BadReply));
  if (count == 0) {
    // RM knows no connector for the display: it is a connector of its own, named by its display-ID bit (status file, display decisions).
    out.type = 0;
    out.location = static_cast<uint32_t>(__builtin_ctz(display));
    return ES::Ok;
  }
  // The first entry of the 12-byte records {index, type, location} (GspRm's reading, its status file): the connector this display is on.
  out.type = gsp::get32(p, C::kData + 4);
  out.location = gsp::get32(p, C::kData + 8);
  return ES::Ok;
}

ES NvTuringRmDisplayCalls::enable_events() {
  // 12.2 step 9 / 14.3: HOTPLUG (1) and DP_IRQ (7) on the subdevice, each enabled with action REPEAT by the client.
  if (hotplug_event_ != 0 || dp_irq_event_ != 0) [[unlikely]] return ES::BadArgument;   // a refused free of an earlier start is still held
  uint32_t handle = 0;
  gsp::NvGspRmResult r = client_.alloc_event(gsp::kNotifierHotplug, hotplug_cookie_, &handle);
  hotplug_event_ = handle;
  if (!r.ok()) [[unlikely]] return result(r);
  handle = 0;
  r = client_.alloc_event(gsp::kNotifierDpIrq, dp_irq_cookie_, &handle);
  dp_irq_event_ = handle;
  return result(r);
}

ES NvTuringRmDisplayCalls::free_events() {
  ES first = ES::Ok;
  if (dp_irq_event_ != 0) {
    const ES s = result(client_.free_event(dp_irq_event_));
    if (s == ES::Ok) dp_irq_event_ = 0;
    else first = s;
  }
  if (hotplug_event_ != 0) {
    const ES s = result(client_.free_event(hotplug_event_));
    if (s == ES::Ok) hotplug_event_ = 0;
    else if (first == ES::Ok) first = s;
  }
  return first;
}

ES NvTuringRmDisplayCalls::register_push_buffer(const ev::NvEvoRmPushBuffer& push) {
  // 12.3 step 1 through GspRm's encoding of both versions.
  gsp::NvGspDisplayChannelKind kind;
  switch (push.hclass & 0xffu) {
    case 0x7d: kind = gsp::NvGspDisplayChannelKind::Core; break;
    case 0x7e: kind = gsp::NvGspDisplayChannelKind::Window; break;
    case 0x7b: kind = gsp::NvGspDisplayChannelKind::WindowImmediate; break;
    case 0x7a: kind = gsp::NvGspDisplayChannelKind::Cursor; break;
    default: return ES::BadArgument;
  }
  gsp::NvGspPushBuffer pb;
  if (push.address_space == ev::rm_address_space::kFbmem) {
    pb.aperture = gsp::NvGspPushBufferAperture::Vidmem;
  } else if (push.address_space == ev::rm_address_space::kSysmem) {
    pb.aperture = push.cache_snoop ? gsp::NvGspPushBufferAperture::SysmemCoherent : gsp::NvGspPushBufferAperture::SysmemNoncoherent;
  } else if (kind != gsp::NvGspDisplayChannelKind::Cursor) [[unlikely]] {
    return ES::BadArgument;
  }
  pb.address = push.physical;
  pb.bytes = push.valid ? uint64_t{push.limit} + 1u : 0u;
  ByteBuffer params(client_.rpc().allocator());
  if (!gsp::nv_gsp_display_pushbuffer_params(client_.rpc().version(), kind, push.hclass, push.channel_instance, pb, &params)) [[unlikely]] {
    return ES::BadArgument;
  }
  return internal_control(u32(gsp::r535::NV2080_CTRL_CMD_INTERNAL_DISPLAY_CHANNEL_PUSHBUFFER), params.writable_view());
}

ES NvTuringRmDisplayCalls::alloc_channel(const ev::NvEvoRmChannelAlloc& channel) {
  // 12.3 step 2: the channel object under the root display object, through GspRm's encoding of NV50VAIO_CHANNELDMA / _CHANNELPIO.
  const gsp::NvGspDisplayChannelKind kind = channel.pio ? gsp::NvGspDisplayChannelKind::Cursor
                                            : (channel.hclass & 0xffu) == 0x7d ? gsp::NvGspDisplayChannelKind::Core
                                            : (channel.hclass & 0xffu) == 0x7b ? gsp::NvGspDisplayChannelKind::WindowImmediate
                                                                               : gsp::NvGspDisplayChannelKind::Window;
  ByteBuffer params(client_.rpc().allocator());
  if (!gsp::nv_gsp_display_channel_params(client_.rpc().version(), kind, channel.channel_instance, channel.offset, &params)) [[unlikely]] {
    return ES::BadArgument;
  }
  return result(client_.alloc(root_class_ << 16, channel.handle, channel.hclass, params.view()));
}

ES NvTuringRmDisplayCalls::connect_state(uint32_t mask, uint32_t& connected) {
  connected = 0;
  return result(gsp::nv_gsp_display_connect_state(client_, mask, &connected));
}

uint32_t NvTuringRmDisplayCalls::edid(uint32_t display, ByteView out) {
  ByteBuffer edid(client_.rpc().allocator());
  if (result(gsp::nv_gsp_display_get_edid(client_, display, &edid)) != ES::Ok) [[unlikely]] return 0;
  const ConstByteView bytes = edid.view();
  const uint64_t n = bytes.size() < out.size() ? bytes.size() : out.size();
  if (n != 0) (void)out.first(n).copy_from(bytes.first(n));
  return static_cast<uint32_t>(bytes.size());
}

ES NvTuringRmDisplayCalls::dfp_assign_sor(uint32_t display, uint32_t exclude_mask, bool audio, uint32_t& sor) {
  sor = 0;
  gsp::NvGspSorAssignment assignment;
  const ES s = result(gsp::nv_gsp_dfp_assign_sor(client_, display, static_cast<uint8_t>(exclude_mask & 0xffu), audio, &assignment));
  if (s != ES::Ok) [[unlikely]] return s;
  sor = assignment.sor;
  return ES::Ok;
}

ES NvTuringRmDisplayCalls::dp_aux(uint32_t display, uint32_t cmd, uint32_t address, ByteView data, uint32_t& size, uint32_t& reply) {
  reply = 0;
  if (size > data.size() || size > gsp::kDpAuxMaxBytes) [[unlikely]] {
    size = 0;
    return ES::BadArgument;
  }
  gsp::NvGspAuxTransfer t;
  t.display_id = display;
  t.cmd = cmd;
  t.addr = address;
  t.data = data.first(size);
  const ES s = result(gsp::nv_gsp_dp_aux(client_, time_, &t));
  if (s != ES::Ok) [[unlikely]] {
    size = 0;
    return s;
  }
  reply = t.reply_type;
  // RM's size field after the transfer is the bytes it moved (as the Linux driver reads it back; status file, display decisions), never
  // more than were asked for.
  size = t.reply_size < size ? t.reply_size : size;
  return ES::Ok;
}

ES NvTuringRmDisplayCalls::dp_ctrl(uint32_t display, ev::NvEvoRmDpCtrl& io) {
  // One NV0073_CTRL_CMD_DP_CTRL: the output engine walks the LTTPRs and does the three tries itself (12.4).
  if (!one_bit(display)) [[unlikely]] return ES::BadArgument;
  namespace D = gsp::r535::NV0073_CTRL_DP_CTRL_PARAMS;   // the same in 570.144
  uint8_t params[D::kBytes] = {};
  const ByteView p(params, sizeof(params));
  gsp::put32(p, D::kDisplayId, display);
  gsp::put32(p, D::kCmd, io.cmd);
  gsp::put32(p, D::kData, io.data);
  const ES s = display_control(u32(gsp::r535::NV0073_CTRL_CMD_DP_CTRL), p);
  if (s != ES::Ok) [[unlikely]] return s;
  const ConstByteView c(params, sizeof(params));
  io.data = gsp::get32(c, D::kData);
  io.err = gsp::get32(c, D::kErr);
  io.retry_time_ms = gsp::get32(c, D::kRetryTimeMs);
  return ES::Ok;
}

ES NvTuringRmDisplayCalls::dp_caps(uint32_t sor, bool& increased_watermark) {
  increased_watermark = false;
  const gsp::NvGspVersion v = client_.rpc().version();
  uint8_t params[gsp::r570::NV0073_CTRL_CMD_DP_GET_CAPS_PARAMS::kBytes] = {};
  static_assert(gsp::r570::NV0073_CTRL_CMD_DP_GET_CAPS_PARAMS::kBytes >= gsp::r535::NV0073_CTRL_CMD_DP_GET_CAPS_PARAMS::kBytes);
  const uint32_t bytes = v == gsp::NvGspVersion::R535 ? gsp::r535::NV0073_CTRL_CMD_DP_GET_CAPS_PARAMS::kBytes
                                                      : gsp::r570::NV0073_CTRL_CMD_DP_GET_CAPS_PARAMS::kBytes;
  gsp::put32(ByteView(params, bytes), gsp::r535::NV0073_CTRL_CMD_DP_GET_CAPS_PARAMS::kSorIndex, sor);
  if (const ES s = display_control(u32(gsp::r535::NV0073_CTRL_CMD_DP_GET_CAPS), ByteView(params, bytes)); s != ES::Ok) [[unlikely]] return s;
  gsp::NvGspDpCaps caps;
  if (!gsp::nv_gsp_parse_dp_caps(v, ConstByteView(params, bytes), &caps)) [[unlikely]] return result(rm_fail(RS::BadReply));
  increased_watermark = caps.increased_watermark_limits;
  return ES::Ok;
}

ES NvTuringRmDisplayCalls::dp_config_stream(const ev::NvEvoRmDpStream& stream) {
  // SST (bMST 0). 535.113.01's actualPclkHz and linkClkFreqHz are not part of DisplayEvo's request and are sent as 0 (status file).
  gsp::NvGspStreamConfig c;
  c.head = stream.head;
  c.sor = stream.sor;
  c.dp_link = stream.link;
  c.mst = false;
  c.hblank_sym = stream.h_blank_symbols;
  c.vblank_sym = stream.v_blank_symbols;
  c.enhanced_framing = stream.enhanced_framing;
  c.tu_size = stream.tu_size;
  c.watermark = stream.watermark;
  return result(gsp::nv_gsp_dp_config_stream(client_, c));
}

ES NvTuringRmDisplayCalls::hdmi_enable(uint32_t display, bool enable) { return result(gsp::nv_gsp_hdmi_enable(client_, display, enable)); }

ES NvTuringRmDisplayCalls::eld_audio_caps(uint32_t display, ConstByteView eld, bool present) {
  if (eld.size() > gsp::kEldMaxBytes) [[unlikely]] return ES::BadArgument;
  gsp::NvGspEld e;
  e.display_id = display;
  e.eld = eld;
  e.present = present;
  e.eld_valid = !eld.empty();
  return result(gsp::nv_gsp_dfp_set_eld(client_, e));
}

ES NvTuringRmDisplayCalls::audio_enable(uint32_t display, bool enable) { return result(gsp::nv_gsp_dfp_set_audio_enable(client_, display, enable)); }

// --- NvTuringGspHostDisplayMemory -----------------------------------------------------------------------------------------------------

bool NvTuringGspHostDisplayMemory::allocate_instance(uint64_t* address) {
  if (!host_.running()) [[unlikely]] return false;
  // 12.2 step 1: 64 KiB, 64 KiB aligned (the page size is the alignment of GpuMemory's blocks), zeroed through PRAMIN.
  return host_.gpu_memory().allocate_vram(gsp::kDisplayInstanceBytes, gsp::kDisplayInstanceBytes, address);
}

void NvTuringGspHostDisplayMemory::free_instance(uint64_t address) { host_.gpu_memory().free_vram(address, gsp::kDisplayInstanceBytes); }

bool NvTuringGspHostDisplayMemory::write_instance(uint64_t address, ConstByteView bytes) {
  if (!host_.running()) [[unlikely]] return false;
  return host_.instmem().write_words(address, bytes) == NvTuringMemStatus::Ok;
}

// --- NvTuringGspDisplay -----------------------------------------------------------------------------------------------------------------

const char* nv_turing_gsp_display_step_name(NvTuringGspDisplayStep step) {
  switch (step) {
    case NvTuringGspDisplayStep::None: return "none";
    case NvTuringGspDisplayStep::Identify: return "identify";
    case NvTuringGspDisplayStep::Memory: return "memory";
    case NvTuringGspDisplayStep::BringUp: return "RM bring-up";
    case NvTuringGspDisplayStep::Instance: return "instance memory";
    case NvTuringGspDisplayStep::CoreChannel: return "core channel";
    case NvTuringGspDisplayStep::CoreInit: return "core init";
    case NvTuringGspDisplayStep::Windows: return "window channels";
    case NvTuringGspDisplayStep::Interrupt: return "interrupt";
    case NvTuringGspDisplayStep::Scanout: return "display device";
    case NvTuringGspDisplayStep::Events: return "hot-plug events";
  }
  return "unknown";
}

ES NvTuringGspDisplay::fail(NvTuringGspDisplayStep step, ES status) {
  teardown(true);
  step_ = step;
  return status;
}

ES NvTuringGspDisplay::start(const NvTuringGspDisplayConfig& config) {
  if (running()) [[unlikely]] return ES::BadArgument;
  step_ = NvTuringGspDisplayStep::None;
  const NvTuringGspDisplayConfig& c = config;
  if (!c.allocator || !c.bar0 || !c.time || !c.chip || !c.client || !c.client->created() || !c.memory || !c.irq) [[unlikely]] {
    step_ = NvTuringGspDisplayStep::Identify;
    return ES::BadArgument;
  }
  // What a refused free of the last stop still holds is retried first: a new start must not build on objects RM may still use.
  if (common_up_ || root_up_ || instance_allocated_ || (calls_.has_value() && (calls_->hotplug_event() | calls_->dp_irq_event()) != 0)) {
    config_ = c;
    teardown(true);
    if (common_up_ || root_up_ || instance_allocated_ || calls_.has_value()) [[unlikely]] {
      step_ = NvTuringGspDisplayStep::BringUp;
      return ES::BadArgument;
    }
  }
  config_ = c;
  if (c.bar0->read32(0) == kAllOnes) [[unlikely]] {
    step_ = NvTuringGspDisplayStep::Identify;
    return ES::DeviceLost;
  }
  ES s = identify();
  if (s == ES::Ok) s = memory();
  if (s == ES::Ok) s = bring_up();
  if (s == ES::Ok) s = instance();
  if (s == ES::Ok) s = core();
  if (s == ES::Ok) s = windows();
  if (s == ES::Ok) s = interrupt();
  if (s == ES::Ok) s = device();
  if (s == ES::Ok) s = events();
  if (s != ES::Ok) [[unlikely]] return s;
  __atomic_store_n(&running_, true, __ATOMIC_RELEASE);
  return ES::Ok;
}

ES NvTuringGspDisplay::identify() {
  const NvTuringChip& chip = *config_.chip;
  const NvTuringDisplayClasses& classes = chip.display_classes;
  // Hopper and Blackwell have no host on the GSP-RM path (NvTuringGspHost), GA100 no display (12).
  if (!chip.display || !classes.present() || chip.hopper_or_later()) [[unlikely]] return fail(NvTuringGspDisplayStep::Identify, ES::Unsupported);
  const Optional<ev::NvEvoChip> evo = ev::nv_evo_identify_chipset(chip.chipset);
  if (!evo.has_value()) [[unlikely]] return fail(NvTuringGspDisplayStep::Identify, ES::Unsupported);
  const ev::NvEvoChip& e = evo.value();
  // Both documents must agree: an NVDisplay with ctxdmas that GSP-RM may drive, with section 12's root, core, window, window-immediate and
  // cursor classes (the capability class is not compared: section 12 names GV100_DISP_CAPS for every chip, DisplayEvo 1.2 the chip's own).
  const bool same = e.family == ev::NvEvoFamily::NvDisplay && e.has_ctxdma && e.gsp != ev::NvEvoGsp::Never && e.classes.root == classes.display &&
                    e.classes.core == classes.core && e.classes.base == 0 && e.classes.overlay == classes.window &&
                    e.classes.overlay_imm == classes.window_immediate && e.classes.cursor == classes.cursor;
  if (!same) [[unlikely]] return fail(NvTuringGspDisplayStep::Identify, ES::Unsupported);
  evo_ = e;
  pmc_bits_ = ev::nv_evo_pmc_bits(evo_);
  return ES::Ok;
}

ES NvTuringGspDisplay::memory() {
  const NvTuringGspDisplayConfig& c = config_;
  if (!c.memory->allocate_instance(&instance_address_)) [[unlikely]] return fail(NvTuringGspDisplayStep::Memory, ES::NoSpace);
  instance_allocated_ = true;
  if ((instance_address_ & (gsp::kDisplayInstanceBytes - 1)) != 0) [[unlikely]] return fail(NvTuringGspDisplayStep::Memory, ES::BadArgument);
  if (!block_.allocate(*c.allocator, kNvTuringGspDisplayBlockBytes, 0x1000)) [[unlikely]] return fail(NvTuringGspDisplayStep::Memory, ES::NoSpace);
  const ByteView view = block_.view();
  sync_words_ = words_of(view.subview(kNvTuringGspDisplaySyncOffset, ev::sync::kBytes));
  core_words_ = words_of(view.subview(kNvTuringGspDisplayCorePushOffset, ev::kNvEvoPushBytes));
  bool ok = sync_words_.size() == ev::sync::kBytes / 4 && core_words_.size() == ev::kNvEvoPushBytes / 4;
  for (uint32_t n = 0; n < kNvTuringGspDisplayWindows; ++n) {
    window_words_[n] = words_of(view.subview(kNvTuringGspDisplayWindowPushOffset + n * ev::kNvEvoPushBytes, ev::kNvEvoPushBytes));
    ok &= window_words_[n].size() == ev::kNvEvoPushBytes / 4;
  }
  if (!ok) [[unlikely]] return fail(NvTuringGspDisplayStep::Memory, ES::BadArgument);
  // The largest power of two from 32 MiB down to 8 MiB the allocator can give in one piece (the ctxdma is one linear range).
  for (uint64_t bytes = kNvTuringGspScanoutBytes; bytes >= kNvTuringGspMinScanoutBytes; bytes /= 2) {
    if (scanout_.allocate(*c.allocator, bytes, kNvTuringGspScanoutAlign)) break;
  }
  if (scanout_.size() == 0) [[unlikely]] return fail(NvTuringGspDisplayStep::Memory, ES::NoSpace);
  return ES::Ok;
}

ES NvTuringGspDisplay::bring_up() {
  const NvTuringGspDisplayConfig& c = config_;
  calls_.emplace(*c.client, c.internal, *c.time, c.chip->display_classes.display);
  calls_->set_backlight_table(c.backlight_table);
  calls_->set_event_cookies(kNvTuringGspHotplugCookie, kNvTuringGspDpIrqCookie);
  rm_display_.emplace(calls_.value(), evo_, calls_->version());
  ev::NvEvoRmBringUp params;
  params.instance_address = instance_address_;
  const ES s = rm_display_->bring_up(params);
  if (s != ES::Ok) [[unlikely]] return fail(NvTuringGspDisplayStep::BringUp, s);   // NvEvoRmDisplay freed the common object itself
  common_up_ = true;
  root_up_ = true;
  // The window 2h of each head RM has (heads 0 to 3: the display device's static mapping) whose window is present.
  planned_windows_ = 0;
  for (uint32_t head = 0; head < kHeadsOfStaticMapping; ++head) {
    const uint32_t window = head * 2u;
    if ((rm_display_->head_mask() >> head & 1u) != 0 && (rm_display_->window_mask() >> window & 1u) != 0) planned_windows_ |= 1u << window;
  }
  if (planned_windows_ == 0) [[unlikely]] return fail(NvTuringGspDisplayStep::BringUp, ES::Unsupported);
  return ES::Ok;
}

ES NvTuringGspDisplay::instance() {
  // 12.3 step 4: the ctxdma objects and NVIDIA's RAMHT, built in a shadow and written through PRAMIN before any channel exists.
  ByteBuffer shadow(*config_.allocator);
  if (!shadow.put_zeros(gsp::kDisplayInstanceBytes)) [[unlikely]] return fail(NvTuringGspDisplayStep::Instance, ES::NoSpace);
  const ArrayView<uint32_t> words = words_of(shadow.writable_view());
  if (words.size() != gsp::kDisplayInstanceBytes / 4) [[unlikely]] return fail(NvTuringGspDisplayStep::Instance, ES::BadArgument);
  ev::NvEvoCtxDma sync;
  sync.memory = ev::NvEvoMemory::SysCoherent;
  sync.start = block_.bus() + kNvTuringGspDisplaySyncOffset;
  sync.limit = sync.start + ev::sync::kBytes - 1;
  ev::NvEvoCtxDma framebuffer;
  framebuffer.memory = ev::NvEvoMemory::SysCoherent;
  framebuffer.kind = 0;          // pitch
  framebuffer.small_pages = true;
  framebuffer.start = scanout_.bus();
  framebuffer.limit = scanout_.bus() + scanout_.size() - 1;
  ES e = ev::nv_evo_encode_ctxdma(evo_, sync, words.subview(kNvTuringGspSyncCtxDmaOffset / 4, kCtxDmaSlotWords));
  if (e == ES::Ok) e = ev::nv_evo_encode_ctxdma(evo_, framebuffer, words.subview(kNvTuringGspFramebufferCtxDmaOffset / 4, kCtxDmaSlotWords));
  if (e != ES::Ok) [[unlikely]] return fail(NvTuringGspDisplayStep::Instance, e);
  ev::NvEvoRmRamht ramht(words.first(ev::kNvEvoRmRamhtEntries * 2u));
  const uint32_t client = calls_->client_handle();
  const auto bind = [&](uint32_t channel) {
    ES s = ramht.insert(ev::kNvEvoHandleSyncBuffer, client, channel, kNvTuringGspSyncCtxDmaOffset);
    if (s == ES::Ok) s = ramht.insert(ev::nv_evo_handle_framebuffer(0x00), client, channel, kNvTuringGspFramebufferCtxDmaOffset);
    return s;
  };
  uint32_t user = 0;
  e = ev::nv_evo_rm_user_channel(ev::NvEvoChannelKind::Core, 0, user);
  if (e == ES::Ok) e = bind(user);
  for (uint32_t window = 0; window < kNvTuringGspDisplayWindows && e == ES::Ok; ++window) {
    if ((planned_windows_ >> window & 1u) == 0) continue;
    e = ev::nv_evo_rm_user_channel(ev::NvEvoChannelKind::Window, window, user);
    if (e == ES::Ok) e = bind(user);
  }
  if (e != ES::Ok) [[unlikely]] return fail(NvTuringGspDisplayStep::Instance, e);
  if (!config_.memory->write_instance(instance_address_, shadow.view())) [[unlikely]] return fail(NvTuringGspDisplayStep::Instance, ES::DeviceLost);
  return ES::Ok;
}

ES NvTuringGspDisplay::core() {
  const NvTuringGspDisplayConfig& c = config_;
  // 12.3 steps 1 and 2 with the PUT the channel stopped at (a byte offset in the 4 KiB buffer; anything else starts at 0).
  const uint32_t put = saved_core_put_ < ev::kNvEvoPushBytes && (saved_core_put_ & 3u) == 0 ? saved_core_put_ : 0;
  ES e = rm_display_->create_channel(ev::NvEvoChannelKind::Core, 0, ev::NvEvoMemory::SysCoherent, block_.bus() + kNvTuringGspDisplayCorePushOffset,
                                     ev::kNvEvoPushBytes, put);
  if (e != ES::Ok) [[unlikely]] return fail(NvTuringGspDisplayStep::CoreChannel, e);
  core_up_ = true;
  ev::NvEvoChannelId id;
  e = ev::nv_evo_channel(evo_, ev::NvEvoChannelKind::Core, 0, id);
  if (e != ES::Ok) [[unlikely]] return fail(NvTuringGspDisplayStep::CoreChannel, e);
  core_push_.emplace(evo_, *c.bar0, *c.time, ev::nv_evo_user_area(evo_, id), core_words_, ev::NvEvoMemory::SysCoherent);
  core_push_->restart(put);
  // 7.5 step 4: SET_CONTEXT_DMA_NOTIFIER = SYNCBUF and the usage bounds of the windows RM reports (the static mapping's eight at most).
  ev::NvEvoCoreInitParams params;
  params.window_mask = rm_display_->window_mask() & ((1u << kNvTuringGspDisplayWindows) - 1u);
  params.head_mask = rm_display_->head_mask();
  e = ev::nv_evo_core_init(evo_, params, *core_push_);
  if (e != ES::Ok) [[unlikely]] return fail(NvTuringGspDisplayStep::CoreInit, e);
  return ES::Ok;
}

ES NvTuringGspDisplay::windows() {
  const NvTuringGspDisplayConfig& c = config_;
  window_mask_ = 0;
  for (uint32_t window = 0; window < kNvTuringGspDisplayWindows; ++window) {
    if ((planned_windows_ >> window & 1u) == 0) continue;
    const uint32_t saved = saved_window_put_[window];
    const uint32_t put = saved < ev::kNvEvoPushBytes && (saved & 3u) == 0 ? saved : 0;
    const uint64_t push = block_.bus() + kNvTuringGspDisplayWindowPushOffset + window * ev::kNvEvoPushBytes;
    ES e = rm_display_->create_channel(ev::NvEvoChannelKind::Window, window, ev::NvEvoMemory::SysCoherent, push, ev::kNvEvoPushBytes, put);
    if (e != ES::Ok) [[unlikely]] return fail(NvTuringGspDisplayStep::Windows, e);
    window_mask_ |= 1u << window;
    ev::NvEvoChannelId id;
    e = ev::nv_evo_channel(evo_, ev::NvEvoChannelKind::Window, window, id);
    if (e != ES::Ok) [[unlikely]] return fail(NvTuringGspDisplayStep::Windows, e);
    window_push_[window].emplace(evo_, *c.bar0, *c.time, ev::nv_evo_user_area(evo_, id), window_words_[window], ev::NvEvoMemory::SysCoherent);
    window_push_[window]->restart(put);
    window_list_[window] = &window_push_[window].value();
  }
  return ES::Ok;
}

ES NvTuringGspDisplay::interrupt() {
  const NvTuringGspDisplayConfig& c = config_;
  // 12.2 step 11: the DISP leaf of RM's interrupt table. GB20x's low-latency vector is not reached here (no host on Blackwell).
  if (!c.vectors_valid) [[unlikely]] return fail(NvTuringGspDisplayStep::Interrupt, ES::Unsupported);
  irq_.emplace(*c.bar0, evo_, ev::NvEvoInterruptContext{rm_display_->head_mask(), true}, nullptr, nullptr, static_cast<ev::INvEvoEventSink&>(*this));
  (void)irq_->start("nv-turing-gsp-display");   // false: no thread, the work runs from the interrupt path's work and service()
  irq_started_ = true;
  if (!c.irq->add(c.vectors.stall, &NvTuringGspDisplay::fast_routine, &NvTuringGspDisplay::work_routine, this)) [[unlikely]] {
    return fail(NvTuringGspDisplayStep::Interrupt, ES::BadArgument);
  }
  vector_ = c.vectors.stall;
  routines_ |= 1u;
  return ES::Ok;
}

ES NvTuringGspDisplay::device() {
  const NvTuringGspDisplayConfig& c = config_;
  ev::NvEvoRmOutputParts parts;
  parts.bar0 = c.bar0;
  parts.time = c.time;
  output_engine_.emplace(calls_.value(), rm_display_.value(), evo_, parts);
  ev::NvEvoScanoutMemory memory;
  memory.cpu = scanout_.view();
  // The framebuffer ctxdma covers exactly the scanout area: the surface is at offset 0 of it.
  memory.image = ev::NvEvoSurfaceRef{ev::nv_evo_handle_framebuffer(0x00), 0, ev::surface_target::kPciCoherent};
  boot_ = ev::NvEvoBootState{};   // RM owns the heads: nothing of the VBIOS's is taken over on this path
  device_.emplace(*c.time, evo_, rm_display_.value(), rm_display_.value(), core_push_.value(),
                  ArrayView<ev::NvEvoPushBuffer* const>(window_list_, kNvTuringGspDisplayWindows), sync_words_, memory, boot_, c.name,
                  &output_engine_.value());
  // A board without a monitor is not a failure: a hot-plug event lights it later.
  __atomic_store_n(&lit_, device_->initialize(), __ATOMIC_RELAXED);
  return ES::Ok;
}

ES NvTuringGspDisplay::events() {
  // The event objects exist since the bring-up (12.2 step 9); from here on their events reach the refresh.
  (void)hotplug_work_.start("nv-turing-gsp-hotplug", &NvTuringGspDisplay::hotplug_routine, this);   // false: service() runs it
  work_started_ = true;
  __atomic_store_n(&accepting_, true, __ATOMIC_RELEASE);
  return ES::Ok;
}

// --- Running -------------------------------------------------------------------------------------------------------------------------------

bool NvTuringGspDisplay::on_rm_event(const gsp::NvGspRoutedEvent& event) {
  const bool hotplug = event.cookie == kNvTuringGspHotplugCookie && event.notifier == gsp::kNotifierHotplug;
  const bool dp_irq = event.cookie == kNvTuringGspDpIrqCookie && event.notifier == gsp::kNotifierDpIrq;
  if (!hotplug && !dp_irq) return false;
  if (hotplug) {
    __atomic_fetch_add(&hotplug_events_, 1u, __ATOMIC_RELAXED);
    // 14.3: the plug and unplug display-ID masks (two u32); a shorter payload says nothing about which displays changed.
    if (event.data.size() >= 8) {
      __atomic_store_n(&plugged_, gsp::get32(event.data, 0), __ATOMIC_RELAXED);
      __atomic_store_n(&unplugged_, gsp::get32(event.data, 4), __ATOMIC_RELAXED);
    }
  } else {
    // A DP sink's IRQ_HPD (link status or a sink request): the connector is looked at again, as on a plug.
    __atomic_fetch_add(&dp_irq_events_, 1u, __ATOMIC_RELAXED);
  }
  if (__atomic_load_n(&accepting_, __ATOMIC_ACQUIRE)) hotplug_work_.signal();
  return true;
}

void NvTuringGspDisplay::service() {
  if (!running()) return;
  if (irq_started_) (void)irq_->pump();
  if (!hotplug_work_.threaded()) (void)hotplug_work_.pump();
}

void NvTuringGspDisplay::hotplug_routine(void* self) {
  NvTuringGspDisplay& d = *static_cast<NvTuringGspDisplay*>(self);
  if (!d.running() || !d.device_.has_value()) return;
  __atomic_fetch_add(&d.refreshes_, 1u, __ATOMIC_RELAXED);
  if (__atomic_load_n(&d.lit_, __ATOMIC_RELAXED)) (void)d.device_->refresh_connectors();
  else __atomic_store_n(&d.lit_, d.device_->initialize(), __ATOMIC_RELAXED);
}

bool NvTuringGspDisplay::fast_routine(void* self, uint32_t) {
  NvTuringGspDisplay& d = *static_cast<NvTuringGspDisplay*>(self);
  // Interrupt context: NvEvoIrq's fast routine reads and acknowledges the vblank status (DisplayEvo.md 14.4) with registers and atomics.
  __atomic_fetch_add(&d.interrupts_, 1u, __ATOMIC_RELAXED);
  if (d.irq_started_) (void)d.irq_->fast(d.pmc_bits_.display);
  return true;
}

void NvTuringGspDisplay::work_routine(void* self, uint32_t) {
  NvTuringGspDisplay& d = *static_cast<NvTuringGspDisplay*>(self);
  if (d.irq_started_) (void)d.irq_->pump();
}

void NvTuringGspDisplay::on_display_events(const ev::NvEvoEvents& events) {
  if (events.vblank_heads != 0) __atomic_fetch_add(&vblanks_, static_cast<uint32_t>(__builtin_popcount(events.vblank_heads)), __ATOMIC_RELAXED);
}

// --- Teardown ------------------------------------------------------------------------------------------------------------------------------

void NvTuringGspDisplay::stop() {
  if (!running() && !core_up_ && !common_up_ && !root_up_ && !instance_allocated_ && block_.size() == 0) return;
  teardown(true);
  step_ = NvTuringGspDisplayStep::None;
}

void NvTuringGspDisplay::abandon() {
  teardown(false);
  saved_core_put_ = 0;
  for (uint32_t& put : saved_window_put_) put = 0;
  step_ = NvTuringGspDisplayStep::None;
}

void NvTuringGspDisplay::teardown(bool talk) {
  __atomic_store_n(&running_, false, __ATOMIC_RELEASE);
  __atomic_store_n(&accepting_, false, __ATOMIC_RELEASE);
  // The hot-plug work first (stop joins its thread, so no refresh is still using the device), then the interrupt routine (remove waits
  // until neither of its routines runs).
  if (work_started_) hotplug_work_.stop();
  work_started_ = false;
  if ((routines_ & 1u) != 0 && config_.irq != nullptr) config_.irq->remove(vector_);
  routines_ = 0;
  vector_ = 0;
  if (irq_started_) irq_->stop();
  irq_started_ = false;
  irq_.reset();
  __atomic_store_n(&lit_, false, __ATOMIC_RELAXED);
  device_.reset();
  output_engine_.reset();
  // The windows before the core (12.3 step 3: each PUT read back and kept for the next allocation, then the object freed).
  const bool rm = talk && rm_display_.has_value() && config_.bar0 != nullptr;
  for (uint32_t window = 0; window < kNvTuringGspDisplayWindows; ++window) {
    if ((window_mask_ >> window & 1u) != 0) {
      uint32_t put = 0;
      if (rm && rm_display_->destroy_channel(*config_.bar0, ev::NvEvoChannelKind::Window, window, put) == ES::Ok) {
        saved_window_put_[window] = put;
      } else {
        saved_window_put_[window] = 0;   // not read (a lost GPU, RM refused, or RM is gone): the root object's free takes the channel
        if (rm) ++refused_frees_;
      }
    }
    window_list_[window] = nullptr;
    window_push_[window].reset();
  }
  window_mask_ = 0;
  if (core_up_) {
    uint32_t put = 0;
    if (rm && rm_display_->destroy_channel(*config_.bar0, ev::NvEvoChannelKind::Core, 0, put) == ES::Ok) {
      saved_core_put_ = put;
    } else {
      saved_core_put_ = 0;
      if (rm) ++refused_frees_;
    }
  }
  core_up_ = false;
  core_push_.reset();
  // The root object (and with it any channel left), then the common object, then the event objects.
  if (calls_.has_value()) {
    if (talk) {
      if (root_up_) {
        if (calls_->free_object(rm_display_->root_handle()) == ES::Ok) root_up_ = false;
        else ++refused_frees_;
      }
      if (common_up_) {
        if (calls_->free_object(ev::kNvEvoRmDisplayCommonHandle) == ES::Ok) common_up_ = false;
        else ++refused_frees_;
      }
      if (calls_->free_events() != ES::Ok) [[unlikely]] ++refused_frees_;
    } else {
      root_up_ = false;
      common_up_ = false;
      calls_->forget_events();
    }
  } else {
    root_up_ = false;
    common_up_ = false;
  }
  // The engine reads the instance memory, the push buffers, the sync buffer and the picture while RM's display objects live: they are
  // given back only when both are gone (or RM is gone, which a GPU reset follows).
  release_memory(!root_up_ && !common_up_);
  if (!root_up_ && !common_up_ && (!calls_.has_value() || (calls_->hotplug_event() | calls_->dp_irq_event()) == 0)) {
    rm_display_.reset();
    calls_.reset();
  }
  planned_windows_ = 0;
}

void NvTuringGspDisplay::release_memory(bool instance_free) {
  if (!instance_free) return;
  sync_words_ = {};
  core_words_ = {};
  for (ArrayView<uint32_t>& w : window_words_) w = {};
  block_.release();
  scanout_.release();
  if (instance_allocated_ && config_.memory != nullptr) config_.memory->free_instance(instance_address_);
  instance_allocated_ = false;
  instance_address_ = 0;
}

}  // namespace hardware::nv_turing
