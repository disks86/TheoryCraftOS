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

#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacySdvo.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyDpPort.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyVblank.hpp"

namespace hardware::intel_display_legacy {

// --- Byte images

uint32_t byte_field_get(ConstByteView image, const ByteField& field) {
  if (field.bits == 0 || field.bits > 32) [[unlikely]] return 0;
  const uint32_t last_bit = uint32_t{field.bit} + field.bits;   // bits counted from bit 0 of field.byte
  const uint32_t bytes = (last_bit + 7) / 8;
  if (field.byte > image.size() || bytes > image.size() - field.byte) [[unlikely]] return 0;
  uint64_t raw = 0;
  for (uint32_t i = 0; i < bytes; ++i) raw |= uint64_t{image[field.byte + i]} << (8 * i);
  const uint64_t mask = (uint64_t{1} << field.bits) - 1;
  return static_cast<uint32_t>((raw >> field.bit) & mask);
}

bool byte_field_set(ByteView image, const ByteField& field, uint32_t value) {
  if (field.bits == 0 || field.bits > 32) [[unlikely]] return false;
  const uint32_t last_bit = uint32_t{field.bit} + field.bits;
  const uint32_t bytes = (last_bit + 7) / 8;
  if (field.byte > image.size() || bytes > image.size() - field.byte) [[unlikely]] return false;
  const uint64_t mask = ((uint64_t{1} << field.bits) - 1) << field.bit;
  uint64_t raw = 0;
  for (uint32_t i = 0; i < bytes; ++i) raw |= uint64_t{image[field.byte + i]} << (8 * i);
  raw = (raw & ~mask) | ((uint64_t{value} << field.bit) & mask);
  for (uint32_t i = 0; i < bytes; ++i) image[field.byte + i] = static_cast<uint8_t>(raw >> (8 * i));
  return true;
}

// --- Results

const char* sdvo_result_name(SdvoResult result) {
  switch (result) {
    case SdvoResult::Ok: return "ok";
    case SdvoResult::NoDevice: return "no device";
    case SdvoResult::PowerOn: return "power on";
    case SdvoResult::NotSupported: return "not supported";
    case SdvoResult::InvalidArgument: return "invalid argument";
    case SdvoResult::Pending: return "pending";
    case SdvoResult::ScalingNotSupported: return "scaling not supported";
    case SdvoResult::UnknownStatus: return "unknown status";
    case SdvoResult::BadRequest: return "bad request";
    case SdvoResult::BadReply: return "bad reply";
  }
  return "unknown";
}

DisplayStatus sdvo_display_status(SdvoResult result) {
  switch (result) {
    case SdvoResult::Ok: return DisplayStatus::Ok;
    case SdvoResult::Pending: return DisplayStatus::Timeout;
    case SdvoResult::NotSupported:
    case SdvoResult::ScalingNotSupported: return DisplayStatus::Refused;
    case SdvoResult::InvalidArgument:
    case SdvoResult::BadRequest: return DisplayStatus::InvalidArgument;
    case SdvoResult::NoDevice:
    case SdvoResult::PowerOn:
    case SdvoResult::UnknownStatus:
    case SdvoResult::BadReply: return DisplayStatus::LinkFailed;
  }
  return DisplayStatus::LinkFailed;
}

SdvoCaps sdvo_caps_from_reply(ConstByteView reply) {
  namespace l = sdvo::layout_caps;
  SdvoCaps c;
  c.vendor_id = static_cast<uint8_t>(byte_field_get(reply, l::kVendorId));
  c.device_id = static_cast<uint8_t>(byte_field_get(reply, l::kDeviceId));
  c.device_rev_id = static_cast<uint8_t>(byte_field_get(reply, l::kDeviceRevId));
  c.version_major = static_cast<uint8_t>(byte_field_get(reply, l::kSdvoVersionMajor));
  c.version_minor = static_cast<uint8_t>(byte_field_get(reply, l::kSdvoVersionMinor));
  c.num_inputs = static_cast<uint8_t>(byte_field_get(reply, l::kSdvoNumInputs));
  c.smooth_scaling = byte_field_get(reply, l::kSmoothScaling) != 0;
  c.sharp_scaling = byte_field_get(reply, l::kSharpScaling) != 0;
  c.up_scaling = byte_field_get(reply, l::kUpScaling) != 0;
  c.down_scaling = byte_field_get(reply, l::kDownScaling) != 0;
  c.stall_support = byte_field_get(reply, l::kStallSupport) != 0;
  c.output_flags = static_cast<uint16_t>(byte_field_get(reply, l::kOutputFlags));
  return c;
}

Optional<SdvoInterruptEvents> sdvo_interrupt_events_from_reply(ConstByteView reply) {
  namespace l = sdvo::layout_get_interrupt_event_source_response;
  if (reply.size() < l::kSize) [[unlikely]] return {};
  SdvoInterruptEvents e;
  e.outputs = static_cast<uint16_t>(byte_field_get(reply, l::kInterruptStatus));
  e.ambient_light = byte_field_get(reply, l::kAmbientLightInterrupt) != 0;
  e.hdmi_audio_encrypt_change = byte_field_get(reply, l::kHdmiAudioEncryptChange) != 0;
  return e;
}

SdvoOutputKind sdvo_output_kind(uint16_t output) {
  if (output == 0 || (output & (output - 1)) != 0) [[unlikely]] return SdvoOutputKind::None;
  constexpr uint16_t kTmds = sdvo::kOutputTmds0 | sdvo::kOutputTmds1;
  constexpr uint16_t kRgb = sdvo::kOutputRgb0 | sdvo::kOutputRgb1;
  constexpr uint16_t kTv = sdvo::kOutputCvbs0 | sdvo::kOutputSvid0 | sdvo::kOutputYprpb0 | sdvo::kOutputScart0 | sdvo::kOutputCvbs1 |
                           sdvo::kOutputSvid1 | sdvo::kOutputYprpb1 | sdvo::kOutputScart1;
  constexpr uint16_t kLvds = sdvo::kOutputLvds0 | sdvo::kOutputLvds1;
  if (output & kTmds) return SdvoOutputKind::Tmds;
  if (output & kRgb) return SdvoOutputKind::Rgb;
  if (output & kTv) return SdvoOutputKind::Tv;
  if (output & kLvds) return SdvoOutputKind::Lvds;
  return SdvoOutputKind::None;
}

// --- DTD

Optional<SdvoDtd> sdvo_dtd_from_mode(const DisplayMode& m, uint8_t sdvo_flags) {
  const bool ordered = m.hdisplay != 0 && m.vdisplay != 0 && m.hdisplay <= m.hsync_start && m.hsync_start <= m.hsync_end &&
                       m.hsync_end <= m.htotal && m.vdisplay <= m.vsync_start && m.vsync_start <= m.vsync_end && m.vsync_end <= m.vtotal;
  if (!ordered) [[unlikely]] return {};
  const uint32_t clock = m.clock_khz / 10;
  const uint32_t h_blank = m.htotal - m.hdisplay, v_blank = m.vtotal - m.vdisplay;
  const uint32_t h_off = m.hsync_start - m.hdisplay, h_width = m.hsync_end - m.hsync_start;
  const uint32_t v_off = m.vsync_start - m.vdisplay, v_width = m.vsync_end - m.vsync_start;
  const bool fits = clock != 0 && clock <= 0xFFFFu && m.hdisplay <= 0xFFFu && h_blank <= 0xFFFu && m.vdisplay <= 0xFFFu &&
                    v_blank <= 0xFFFu && h_off <= 0x3FFu && h_width <= 0x3FFu && v_off <= 0xFFu && v_width <= 0x3Fu;
  if (!fits) [[unlikely]] return {};
  SdvoDtd d;
  d.part1[0] = static_cast<uint8_t>(clock);
  d.part1[1] = static_cast<uint8_t>(clock >> 8);
  d.part1[2] = static_cast<uint8_t>(m.hdisplay);
  d.part1[3] = static_cast<uint8_t>(h_blank);
  d.part1[4] = static_cast<uint8_t>(((m.hdisplay >> 8) & 0xFu) << 4 | ((h_blank >> 8) & 0xFu));
  d.part1[5] = static_cast<uint8_t>(m.vdisplay);
  d.part1[6] = static_cast<uint8_t>(v_blank);
  d.part1[7] = static_cast<uint8_t>(((m.vdisplay >> 8) & 0xFu) << 4 | ((v_blank >> 8) & 0xFu));
  d.part2[0] = static_cast<uint8_t>(h_off);
  d.part2[1] = static_cast<uint8_t>(h_width);
  d.part2[2] = static_cast<uint8_t>((v_off & 0xFu) << 4 | (v_width & 0xFu));
  d.part2[3] = static_cast<uint8_t>(((h_off >> 8) & 3u) << 6 | ((h_width >> 8) & 3u) << 4 | ((v_off >> 4) & 3u) << 2 | ((v_width >> 4) & 3u));
  d.part2[4] = static_cast<uint8_t>(sdvo::kDtdFlagSeparateSync | (m.interlace ? sdvo::kDtdFlagInterlaced : 0u) |
                                    (m.hsync_positive ? sdvo::kDtdFlagHsyncPositive : 0u) | (m.vsync_positive ? sdvo::kDtdFlagVsyncPositive : 0u));
  d.part2[5] = sdvo_flags;
  d.part2[6] = static_cast<uint8_t>(v_off & 0xC0u);
  d.part2[7] = 0;
  return d;
}

DisplayMode sdvo_mode_from_dtd(const SdvoDtd& d) {
  DisplayMode m;
  m.clock_khz = (uint32_t{d.part1[0]} | uint32_t{d.part1[1]} << 8) * 10;
  const uint32_t h_active = d.part1[2] | (uint32_t{d.part1[4]} >> 4) << 8;
  const uint32_t h_blank = d.part1[3] | (uint32_t{d.part1[4]} & 0xFu) << 8;
  const uint32_t v_active = d.part1[5] | (uint32_t{d.part1[7]} >> 4) << 8;
  const uint32_t v_blank = d.part1[6] | (uint32_t{d.part1[7]} & 0xFu) << 8;
  const uint32_t h_off = d.part2[0] | ((uint32_t{d.part2[3]} >> 6) & 3u) << 8;
  const uint32_t h_width = d.part2[1] | ((uint32_t{d.part2[3]} >> 4) & 3u) << 8;
  const uint32_t v_off = (uint32_t{d.part2[2]} >> 4) | ((uint32_t{d.part2[3]} >> 2) & 3u) << 4 | (d.part2[6] & 0xC0u);
  const uint32_t v_width = (d.part2[2] & 0xFu) | (d.part2[3] & 3u) << 4;
  m.hdisplay = static_cast<uint16_t>(h_active);
  m.hsync_start = static_cast<uint16_t>(h_active + h_off);
  m.hsync_end = static_cast<uint16_t>(h_active + h_off + h_width);
  m.htotal = static_cast<uint16_t>(h_active + h_blank);
  m.vdisplay = static_cast<uint16_t>(v_active);
  m.vsync_start = static_cast<uint16_t>(v_active + v_off);
  m.vsync_end = static_cast<uint16_t>(v_active + v_off + v_width);
  m.vtotal = static_cast<uint16_t>(v_active + v_blank);
  m.interlace = (d.part2[4] & sdvo::kDtdFlagInterlaced) != 0;
  m.hsync_positive = (d.part2[4] & sdvo::kDtdFlagHsyncPositive) != 0;
  m.vsync_positive = (d.part2[4] & sdvo::kDtdFlagVsyncPositive) != 0;
  return m;
}

// --- TV formats

bool SdvoTvFormat::has(SdvoTvStandard standard) const {
  const uint32_t i = static_cast<uint32_t>(standard);
  if (i >= kSdvoTvStandards) [[unlikely]] return false;
  return (bytes[i / 8] >> (i % 8)) & 1u;
}

void SdvoTvFormat::set(SdvoTvStandard standard, bool on) {
  const uint32_t i = static_cast<uint32_t>(standard);
  if (i >= kSdvoTvStandards) [[unlikely]] return;
  const uint8_t bit = static_cast<uint8_t>(1u << (i % 8));
  bytes[i / 8] = static_cast<uint8_t>(on ? (bytes[i / 8] | bit) : (bytes[i / 8] & ~bit));
}

SdvoTvFormat SdvoTvFormat::only(SdvoTvStandard standard) {
  SdvoTvFormat f;
  f.set(standard, true);
  return f;
}

bool SdvoTvFormat::empty() const {
  uint8_t any = 0;
  for (const uint8_t b : bytes) any |= b;
  return any == 0;
}

// The one-hot standards share their bit positions with the generated layout (first SDTV, first and last HDTV standard).
static_assert(sdvo::layout_tv_format::kNtscM.byte * 8 + sdvo::layout_tv_format::kNtscM.bit == static_cast<uint32_t>(SdvoTvStandard::NtscM));
static_assert(sdvo::layout_tv_format::kSecam60.byte * 8 + sdvo::layout_tv_format::kSecam60.bit ==
              static_cast<uint32_t>(SdvoTvStandard::Secam60));
static_assert(sdvo::layout_tv_format::kHdtvStdSmpte240m1080i59.byte * 8 + sdvo::layout_tv_format::kHdtvStdSmpte240m1080i59.bit ==
              static_cast<uint32_t>(SdvoTvStandard::Smpte240m1080i59));
static_assert(sdvo::layout_tv_format::kHdtvStdEia7702a480p60.byte * 8 + sdvo::layout_tv_format::kHdtvStdEia7702a480p60.bit ==
              static_cast<uint32_t>(SdvoTvStandard::Eia7702a480p60));
static_assert(static_cast<uint32_t>(SdvoTvStandard::Eia7702a480p60) + 1 == kSdvoTvStandards);
static_assert(static_cast<uint32_t>(SdvoTvStandard::Secam60) + 1 == kSdvoSdtvStandards);

namespace {

struct SdtvResolutionEntry {
  ByteField field;
  SdvoResolution resolution;
};
namespace sr = sdvo::layout_sdtv_resolution_reply;
// The sizes are the field names of intel_sdvo_sdtv_resolution_reply; the bit of each comes from the generated layout.
constexpr SdtvResolutionEntry kSdtvResolutions[kSdvoSdtvResolutions] = {
    {sr::kRes320x200, {320, 200}},   {sr::kRes320x240, {320, 240}},   {sr::kRes400x300, {400, 300}},   {sr::kRes640x350, {640, 350}},
    {sr::kRes640x400, {640, 400}},   {sr::kRes640x480, {640, 480}},   {sr::kRes704x480, {704, 480}},   {sr::kRes704x576, {704, 576}},
    {sr::kRes720x350, {720, 350}},   {sr::kRes720x400, {720, 400}},   {sr::kRes720x480, {720, 480}},   {sr::kRes720x540, {720, 540}},
    {sr::kRes720x576, {720, 576}},   {sr::kRes768x576, {768, 576}},   {sr::kRes800x600, {800, 600}},   {sr::kRes832x624, {832, 624}},
    {sr::kRes920x766, {920, 766}},   {sr::kRes1024x768, {1024, 768}}, {sr::kRes1280x1024, {1280, 1024}},
};
constexpr bool sdtv_table_in_bit_order() {
  for (uint32_t i = 0; i < kSdvoSdtvResolutions; ++i) {
    if (kSdtvResolutions[i].field.byte * 8u + kSdtvResolutions[i].field.bit != i) return false;
  }
  return true;
}
static_assert(sdtv_table_in_bit_order());

}  // namespace

SdvoResolution sdvo_sdtv_resolution(uint32_t index) {
  if (index >= kSdvoSdtvResolutions) [[unlikely]] return {0, 0};
  return kSdtvResolutions[index].resolution;
}

// --- The chip

IntelDisplayLegacySdvoChip::IntelDisplayLegacySdvoChip(II2cBus& bus, driver::ITimeSource& time, uint8_t address8)
    : bus_(bus), time_(time), address7_(static_cast<uint8_t>(address8 >> 1)) {}

bool IntelDisplayLegacySdvoChip::write_register(uint8_t reg, uint8_t value) {
  uint8_t bytes[2] = {reg, value};
  II2cBus::Message message{address7_, false, ByteView(bytes)};
  return bus_.transfer(ArrayView<II2cBus::Message>(&message, 1));
}

bool IntelDisplayLegacySdvoChip::read_register(uint8_t reg, uint8_t* value) {
  uint8_t index[1] = {reg};
  uint8_t data[1] = {0};
  II2cBus::Message messages[2] = {{address7_, false, ByteView(index)}, {address7_, true, ByteView(data)}};
  if (!bus_.transfer(ArrayView<II2cBus::Message>(messages))) [[unlikely]] return false;
  *value = data[0];
  return true;
}

SdvoResult IntelDisplayLegacySdvoChip::post_command(uint8_t opcode, ConstByteView args) {
  if (args.size() > sdvo::kMaxArgs) [[unlikely]] return SdvoResult::BadRequest;
  uint8_t bytes[sdvo::kMaxArgs + 1][2] = {};
  II2cBus::Message messages[sdvo::kMaxArgs + 1];
  uint32_t count = 0;
  for (const uint8_t value : args) {
    bytes[count][0] = static_cast<uint8_t>(sdvo::kI2cArg0 - count);   // argument 0 at 0x07, downward
    bytes[count][1] = value;
    messages[count] = {address7_, false, ByteView(bytes[count])};
    ++count;
  }
  bytes[count][0] = static_cast<uint8_t>(sdvo::kI2cOpcode);
  bytes[count][1] = opcode;
  messages[count] = {address7_, false, ByteView(bytes[count])};
  ++count;
  return bus_.transfer(ArrayView<II2cBus::Message>(messages, count)) ? SdvoResult::Ok : SdvoResult::NoDevice;
}

SdvoResult IntelDisplayLegacySdvoChip::read_status() {
  // 15 reads at most: 5 polls 15 us apart, then 9 more 15 ms apart.
  constexpr uint32_t kReads = 1 + sdvo::kFastPolls + sdvo::kSlowPolls;
  for (uint32_t read = 0; read < kReads; ++read) {
    uint8_t status = 0;
    if (!read_register(static_cast<uint8_t>(sdvo::kI2cCmdStatus), &status)) [[unlikely]] return SdvoResult::NoDevice;
    switch (status) {
      case sdvo::kCmdStatusSuccess: return SdvoResult::Ok;
      case sdvo::kCmdStatusPending:
      case sdvo::kCmdStatusTargetNotSpecified: break;
      case sdvo::kCmdStatusPowerOn: return SdvoResult::PowerOn;
      case sdvo::kCmdStatusNotsupp: return SdvoResult::NotSupported;
      case sdvo::kCmdStatusInvalidArg: return SdvoResult::InvalidArgument;
      case sdvo::kCmdStatusScalingNotSupp: return SdvoResult::ScalingNotSupported;
      default: return SdvoResult::UnknownStatus;
    }
    if (read + 1 < kReads) time_.delay_us(read < sdvo::kFastPolls ? sdvo::kFastPollUs : sdvo::kSlowPollUs);
  }
  return SdvoResult::Pending;
}

SdvoResult IntelDisplayLegacySdvoChip::command(uint8_t opcode, ConstByteView args, ByteView reply) {
  if (reply.size() > sdvo::kMaxReply) [[unlikely]] return SdvoResult::BadRequest;
  if (const SdvoResult r = post_command(opcode, args); r != SdvoResult::Ok) [[unlikely]] return r;
  if (const SdvoResult r = read_status(); r != SdvoResult::Ok) [[unlikely]] return r;
  for (uint32_t i = 0; i < reply.size(); ++i) {
    if (!read_register(static_cast<uint8_t>(sdvo::kI2cReturn0 + i), &reply[i])) [[unlikely]] return SdvoResult::NoDevice;
  }
  return SdvoResult::Ok;
}

SdvoResult IntelDisplayLegacySdvoChip::command_u8(uint8_t opcode, uint8_t value) {
  const uint8_t args[1] = {value};
  return command(opcode, ConstByteView(args), ByteView());
}

SdvoResult IntelDisplayLegacySdvoChip::command_u16(uint8_t opcode, uint16_t value) {
  const uint8_t args[2] = {static_cast<uint8_t>(value), static_cast<uint8_t>(value >> 8)};
  return command(opcode, ConstByteView(args), ByteView());
}

SdvoResult IntelDisplayLegacySdvoChip::query_u8(uint8_t opcode, uint8_t* value) {
  uint8_t reply[1] = {};
  const SdvoResult r = command(opcode, ConstByteView(), ByteView(reply));
  if (r == SdvoResult::Ok) *value = reply[0];
  return r;
}

SdvoResult IntelDisplayLegacySdvoChip::query_u16(uint8_t opcode, uint16_t* value) {
  uint8_t reply[2] = {};
  const SdvoResult r = command(opcode, ConstByteView(), ByteView(reply));
  if (r == SdvoResult::Ok) *value = static_cast<uint16_t>(reply[0] | reply[1] << 8);
  return r;
}

SdvoResult IntelDisplayLegacySdvoChip::get_caps(SdvoCaps* caps) {
  uint8_t reply[sdvo::layout_caps::kSize] = {};
  const SdvoResult r = command(sdvo::kCmdGetDeviceCaps, ConstByteView(), ByteView(reply));
  if (r == SdvoResult::Ok) *caps = sdvo_caps_from_reply(ConstByteView(reply));
  return r;
}

SdvoResult IntelDisplayLegacySdvoChip::get_attached_displays(uint16_t* outputs) { return query_u16(sdvo::kCmdGetAttachedDisplays, outputs); }
SdvoResult IntelDisplayLegacySdvoChip::get_active_outputs(uint16_t* outputs) { return query_u16(sdvo::kCmdGetActiveOutputs, outputs); }
SdvoResult IntelDisplayLegacySdvoChip::set_active_outputs(uint16_t outputs) { return command_u16(sdvo::kCmdSetActiveOutputs, outputs); }
SdvoResult IntelDisplayLegacySdvoChip::get_hot_plug_support(uint16_t* outputs) { return query_u16(sdvo::kCmdGetHotPlugSupport, outputs); }
SdvoResult IntelDisplayLegacySdvoChip::set_active_hot_plug(uint16_t outputs) { return command_u16(sdvo::kCmdSetActiveHotPlug, outputs); }
SdvoResult IntelDisplayLegacySdvoChip::get_active_hot_plug(uint16_t* outputs) { return query_u16(sdvo::kCmdGetActiveHotPlug, outputs); }

SdvoResult IntelDisplayLegacySdvoChip::get_interrupt_event_source(SdvoInterruptEvents* events) {
  uint8_t reply[sdvo::layout_get_interrupt_event_source_response::kSize] = {};
  const SdvoResult r = command(sdvo::kCmdGetInterruptEventSource, ConstByteView(), ByteView(reply));
  if (r != SdvoResult::Ok) [[unlikely]] return r;
  const Optional<SdvoInterruptEvents> e = sdvo_interrupt_events_from_reply(ConstByteView(reply));
  if (!e.has_value()) [[unlikely]] return SdvoResult::BadReply;
  *events = e.value();
  return SdvoResult::Ok;
}

SdvoResult IntelDisplayLegacySdvoChip::get_clock_range(uint8_t opcode, uint32_t* min_khz, uint32_t* max_khz) {
  uint8_t reply[sdvo::layout_pixel_clock_range::kSize] = {};
  const SdvoResult r = command(opcode, ConstByteView(), ByteView(reply));
  if (r != SdvoResult::Ok) [[unlikely]] return r;
  const uint32_t lo = byte_field_get(ConstByteView(reply), sdvo::layout_pixel_clock_range::kMin) * 10;
  const uint32_t hi = byte_field_get(ConstByteView(reply), sdvo::layout_pixel_clock_range::kMax) * 10;
  if (lo > hi) [[unlikely]] return SdvoResult::BadReply;
  *min_khz = lo;
  *max_khz = hi;
  return SdvoResult::Ok;
}

SdvoResult IntelDisplayLegacySdvoChip::get_input_pixel_clock_range(uint32_t* min_khz, uint32_t* max_khz) {
  return get_clock_range(sdvo::kCmdGetInputPixelClockRange, min_khz, max_khz);
}
SdvoResult IntelDisplayLegacySdvoChip::get_output_pixel_clock_range(uint32_t* min_khz, uint32_t* max_khz) {
  return get_clock_range(sdvo::kCmdGetOutputPixelClockRange, min_khz, max_khz);
}

SdvoResult IntelDisplayLegacySdvoChip::set_in_out_map(uint16_t input0, uint16_t input1) {
  uint8_t args[sdvo::layout_in_out_map::kSize] = {};
  (void)byte_field_set(ByteView(args), sdvo::layout_in_out_map::kIn0, input0);
  (void)byte_field_set(ByteView(args), sdvo::layout_in_out_map::kIn1, input1);
  return command(sdvo::kCmdSetInOutMap, ConstByteView(args), ByteView());
}

SdvoResult IntelDisplayLegacySdvoChip::set_target_input(bool input1) {
  uint8_t args[sdvo::layout_set_target_input_args::kSize] = {};
  (void)byte_field_set(ByteView(args), sdvo::layout_set_target_input_args::kTarget1, input1 ? 1u : 0u);
  return command(sdvo::kCmdSetTargetInput, ConstByteView(args), ByteView());
}

SdvoResult IntelDisplayLegacySdvoChip::set_target_output(uint16_t output) { return command_u16(sdvo::kCmdSetTargetOutput, output); }

SdvoResult IntelDisplayLegacySdvoChip::set_dtd(uint8_t part1_opcode, uint8_t part2_opcode, const SdvoDtd& dtd) {
  if (const SdvoResult r = command(part1_opcode, ConstByteView(dtd.part1), ByteView()); r != SdvoResult::Ok) [[unlikely]] return r;
  return command(part2_opcode, ConstByteView(dtd.part2), ByteView());
}

SdvoResult IntelDisplayLegacySdvoChip::get_dtd(uint8_t part1_opcode, uint8_t part2_opcode, SdvoDtd* dtd) {
  SdvoDtd out;
  if (const SdvoResult r = command(part1_opcode, ConstByteView(), ByteView(out.part1)); r != SdvoResult::Ok) [[unlikely]] return r;
  if (const SdvoResult r = command(part2_opcode, ConstByteView(), ByteView(out.part2)); r != SdvoResult::Ok) [[unlikely]] return r;
  *dtd = out;
  return SdvoResult::Ok;
}

SdvoResult IntelDisplayLegacySdvoChip::set_output_timings(const SdvoDtd& dtd) {
  return set_dtd(sdvo::kCmdSetOutputTimingsPart1, sdvo::kCmdSetOutputTimingsPart2, dtd);
}
SdvoResult IntelDisplayLegacySdvoChip::set_input_timings(const SdvoDtd& dtd) {
  return set_dtd(sdvo::kCmdSetInputTimingsPart1, sdvo::kCmdSetInputTimingsPart2, dtd);
}
SdvoResult IntelDisplayLegacySdvoChip::get_input_timings(SdvoDtd* dtd) {
  return get_dtd(sdvo::kCmdGetInputTimingsPart1, sdvo::kCmdGetInputTimingsPart2, dtd);
}
SdvoResult IntelDisplayLegacySdvoChip::get_output_timings(SdvoDtd* dtd) {
  return get_dtd(sdvo::kCmdGetOutputTimingsPart1, sdvo::kCmdGetOutputTimingsPart2, dtd);
}

SdvoResult IntelDisplayLegacySdvoChip::preferred_input_timing(const SdvoPreferredTimingRequest& request, SdvoDtd* dtd) {
  namespace l = sdvo::layout_preferred_input_timing_args;
  const uint32_t clock = request.clock_khz / 10;
  if (clock == 0 || clock > 0xFFFFu || request.width == 0 || request.height == 0) [[unlikely]] return SdvoResult::BadRequest;
  uint8_t args[l::kSize] = {};
  const ByteView a(args);
  (void)byte_field_set(a, l::kClock, clock);
  (void)byte_field_set(a, l::kWidth, request.width);
  (void)byte_field_set(a, l::kHeight, request.height);
  (void)byte_field_set(a, l::kInterlace, request.interlace ? 1u : 0u);
  (void)byte_field_set(a, l::kScaled, request.scaled ? 1u : 0u);
  if (const SdvoResult r = command(sdvo::kCmdCreatePreferredInputTiming, ConstByteView(args), ByteView()); r != SdvoResult::Ok) [[unlikely]] {
    return r;
  }
  return get_dtd(sdvo::kCmdGetPreferredInputTimingPart1, sdvo::kCmdGetPreferredInputTimingPart2, dtd);
}

SdvoResult IntelDisplayLegacySdvoChip::get_supported_clock_rate_mults(uint8_t* mults) { return query_u8(sdvo::kCmdGetSupportedClockRateMults, mults); }

SdvoResult IntelDisplayLegacySdvoChip::set_clock_rate_mult(uint8_t mult) {
  if (mult != sdvo::kClockRateMult1X && mult != sdvo::kClockRateMult2X && mult != sdvo::kClockRateMult4X) [[unlikely]] return SdvoResult::BadRequest;
  return command_u8(sdvo::kCmdSetClockRateMult, mult);
}

SdvoResult IntelDisplayLegacySdvoChip::get_clock_rate_mult(uint8_t* mult) { return query_u8(sdvo::kCmdGetClockRateMult, mult); }

SdvoResult IntelDisplayLegacySdvoChip::get_trained_inputs(bool* input0, bool* input1) {
  uint8_t reply[sdvo::layout_get_trained_inputs_response::kSize] = {};
  const SdvoResult r = command(sdvo::kCmdGetTrainedInputs, ConstByteView(), ByteView(reply));
  if (r != SdvoResult::Ok) [[unlikely]] return r;
  *input0 = byte_field_get(ConstByteView(reply), sdvo::layout_get_trained_inputs_response::kInput0Trained) != 0;
  *input1 = byte_field_get(ConstByteView(reply), sdvo::layout_get_trained_inputs_response::kInput1Trained) != 0;
  return SdvoResult::Ok;
}

SdvoResult IntelDisplayLegacySdvoChip::set_control_bus_switch(uint8_t bus) { return command_u8(sdvo::kCmdSetControlBusSwitch, bus); }

SdvoResult IntelDisplayLegacySdvoChip::get_supported_encode(uint8_t* dvi_rev, uint8_t* hdmi_rev) {
  uint8_t reply[sdvo::layout_encode::kSize] = {};
  const SdvoResult r = command(sdvo::kCmdGetSuppEncode, ConstByteView(), ByteView(reply));
  if (r != SdvoResult::Ok) [[unlikely]] return r;
  *dvi_rev = static_cast<uint8_t>(byte_field_get(ConstByteView(reply), sdvo::layout_encode::kDviRev));
  *hdmi_rev = static_cast<uint8_t>(byte_field_get(ConstByteView(reply), sdvo::layout_encode::kHdmiRev));
  return SdvoResult::Ok;
}

SdvoResult IntelDisplayLegacySdvoChip::set_encode(uint8_t mode) {
  if (mode != sdvo::kEncodeDvi && mode != sdvo::kEncodeHdmi) [[unlikely]] return SdvoResult::BadRequest;
  return command_u8(sdvo::kCmdSetEncode, mode);
}

SdvoResult IntelDisplayLegacySdvoChip::get_colorimetry_cap(uint8_t* caps) { return query_u8(sdvo::kCmdGetColorimetryCap, caps); }
SdvoResult IntelDisplayLegacySdvoChip::set_colorimetry(uint8_t colorimetry) { return command_u8(sdvo::kCmdSetColorimetry, colorimetry); }
SdvoResult IntelDisplayLegacySdvoChip::set_pixel_replication(uint8_t repeat) { return command_u8(sdvo::kCmdSetPixelRepli, repeat); }
SdvoResult IntelDisplayLegacySdvoChip::set_audio_state(uint8_t state) { return command_u8(sdvo::kCmdSetAudioStat, state); }
SdvoResult IntelDisplayLegacySdvoChip::get_audio_state(uint8_t* state) { return query_u8(sdvo::kCmdGetAudioStat, state); }

SdvoResult IntelDisplayLegacySdvoChip::write_hbuf(uint8_t index, ConstByteView data, uint8_t tx_rate) {
  if (data.size() > sdvo::kHbufMax) [[unlikely]] return SdvoResult::BadRequest;
  const uint8_t select[2] = {index, 0};
  if (const SdvoResult r = command(sdvo::kCmdSetHbufIndex, ConstByteView(select), ByteView()); r != SdvoResult::Ok) [[unlikely]] return r;
  uint8_t info = 0;
  if (const SdvoResult r = query_u8(sdvo::kCmdGetHbufInfo, &info); r != SdvoResult::Ok) [[unlikely]] return r;
  // The size is counted from 0, except that 0 means an empty buffer.
  const uint32_t size = info == 0 ? 0u : uint32_t{info} + 1;
  if (data.size() > size) [[unlikely]] return SdvoResult::BadReply;
  for (uint32_t offset = 0; offset < size; offset += sdvo::kHbufChunk) {
    uint8_t chunk[sdvo::kHbufChunk] = {};
    if (offset < data.size()) {
      const uint64_t take = data.size() - offset < sdvo::kHbufChunk ? data.size() - offset : sdvo::kHbufChunk;
      (void)ByteView(chunk).copy_from(data.subview(offset, take));
    }
    if (const SdvoResult r = command(sdvo::kCmdSetHbufData, ConstByteView(chunk), ByteView()); r != SdvoResult::Ok) [[unlikely]] return r;
  }
  return command_u8(sdvo::kCmdSetHbufTxrate, tx_rate);
}

SdvoResult IntelDisplayLegacySdvoChip::read_hbuf(uint8_t index, ByteView out, uint32_t* size) {
  const uint8_t select[2] = {index, 0};
  if (const SdvoResult r = command(sdvo::kCmdSetHbufIndex, ConstByteView(select), ByteView()); r != SdvoResult::Ok) [[unlikely]] return r;
  uint8_t info = 0;
  if (const SdvoResult r = query_u8(sdvo::kCmdGetHbufInfo, &info); r != SdvoResult::Ok) [[unlikely]] return r;
  const uint32_t total = info == 0 ? 0u : uint32_t{info} + 1;
  const uint64_t wanted = out.size() < total ? out.size() : total;
  for (uint64_t offset = 0; offset < wanted; offset += sdvo::kHbufChunk) {
    uint8_t chunk[sdvo::kHbufChunk] = {};
    if (const SdvoResult r = command(sdvo::kCmdGetHbufData, ConstByteView(), ByteView(chunk)); r != SdvoResult::Ok) [[unlikely]] return r;
    const uint64_t take = wanted - offset < sdvo::kHbufChunk ? wanted - offset : sdvo::kHbufChunk;
    (void)out.subview(offset, take).copy_from(ConstByteView(chunk).first(take));
  }
  *size = total;
  return SdvoResult::Ok;
}

SdvoResult IntelDisplayLegacySdvoChip::get_supported_tv_formats(SdvoTvFormat* formats) {
  SdvoTvFormat f;
  const SdvoResult r = command(sdvo::kCmdGetSupportedTvFormats, ConstByteView(), ByteView(f.bytes));
  if (r == SdvoResult::Ok) *formats = f;
  return r;
}

SdvoResult IntelDisplayLegacySdvoChip::set_tv_format(const SdvoTvFormat& format) {
  return command(sdvo::kCmdSetTvFormat, ConstByteView(format.bytes), ByteView());
}

SdvoResult IntelDisplayLegacySdvoChip::get_tv_format(SdvoTvFormat* format) {
  SdvoTvFormat f;
  const SdvoResult r = command(sdvo::kCmdGetTvFormat, ConstByteView(), ByteView(f.bytes));
  if (r == SdvoResult::Ok) *format = f;
  return r;
}

SdvoResult IntelDisplayLegacySdvoChip::get_sdtv_resolutions(SdvoTvStandard standard, uint32_t* resolutions) {
  const uint32_t i = static_cast<uint32_t>(standard);
  if (i >= kSdvoSdtvStandards) [[unlikely]] return SdvoResult::BadRequest;
  uint8_t request[sdvo::layout_sdtv_resolution_request::kSize] = {};
  request[i / 8] = static_cast<uint8_t>(1u << (i % 8));
  uint8_t reply[sdvo::layout_sdtv_resolution_reply::kSize] = {};
  const SdvoResult r = command(sdvo::kCmdGetSdtvResolutionSupport, ConstByteView(request), ByteView(reply));
  if (r != SdvoResult::Ok) [[unlikely]] return r;
  uint32_t bits = 0;
  for (uint32_t k = 0; k < kSdvoSdtvResolutions; ++k) bits |= byte_field_get(ConstByteView(reply), kSdtvResolutions[k].field) << k;
  *resolutions = bits;
  return SdvoResult::Ok;
}

bool IntelDisplayLegacySdvoDdc::transfer(ArrayView<Message> messages) {
  const uint8_t args[1] = {ddc_bus_};
  if (chip_.post_command(sdvo::kCmdSetControlBusSwitch, ConstByteView(args)) != SdvoResult::Ok) [[unlikely]] return false;
  return chip_.bus().transfer(messages);
}

uint8_t sdvo_pixel_multiplier(uint32_t pixel_clock_khz) {
  return pixel_clock_khz >= 100000 ? 1 : (pixel_clock_khz >= 50000 ? 2 : 4);
}

uint8_t sdvo_clock_rate_mult_code(uint8_t multiplier) {
  return multiplier == 1 ? sdvo::kClockRateMult1X : (multiplier == 2 ? sdvo::kClockRateMult2X : (multiplier == 4 ? sdvo::kClockRateMult4X : 0));
}

// --- The port register

Optional<SdvoPortLayout> sdvo_port_layout(const Chip& chip, uint8_t port) {
  if (port < 1 || port > 2 || (capabilities(chip).outputs & (kOutputSdvoB << (port - 1))) == 0) [[unlikely]] return {};
  if (chip.pch == Pch::IbexPeak) return SdvoPortLayout::Ibx;
  if (chip.pch == Pch::CougarPoint) return SdvoPortLayout::Cpt;
  if (is_gmch(chip.platform) && !is_vlv_or_chv(chip.platform)) return SdvoPortLayout::Gmch;
  return {};
}

Optional<reg::Reg> sdvo_port_register(const Chip& chip, uint8_t port) {
  const Optional<SdvoPortLayout> layout = sdvo_port_layout(chip, port);
  if (!layout) [[unlikely]] return {};
  if (*layout == SdvoPortLayout::Gmch) return port == 1 ? reg::kGen3Sdvob : reg::kGen3Sdvoc;
  if (port != 1) [[unlikely]] return {};
  return reg::kPchSdvob;
}

Optional<uint32_t> sdvo_port_value(const Chip& chip, uint8_t port, const SdvoPortSettings& s, uint32_t current) {
  const Optional<SdvoPortLayout> layout = sdvo_port_layout(chip, port);
  if (!layout) [[unlikely]] return {};
  if (s.pixel_multiplier < 1 || s.pixel_multiplier > 6) [[unlikely]] return {};
  const uint32_t sync = (s.hsync_high ? reg::kSdvoHsyncActiveHigh : 0u) | (s.vsync_high ? reg::kSdvoVsyncActiveHigh : 0u);
  switch (*layout) {
    case SdvoPortLayout::Gmch: {
      if (s.pipe > 1) [[unlikely]] return {};
      const Platform p = chip.platform;
      uint32_t value = current & (port == 1 ? reg::kSdvobPreserveMask : reg::kSdvocPreserveMask);
      value |= reg::kSdvoEncodingSdvo | reg::kSdvoBorderEnable;
      value |= s.pipe != 0 ? reg::kSdvoPipeSelMask : 0u;
      value |= s.stall ? reg::kSdvoStallSelect : 0u;
      if (display_generation(p) >= 4) {
        value |= sync;
      } else {
        value |= reg::kSdvoPhaseSelectMask.place(9);   // Gen3: phase 9 (section 12.13)
      }
      if (p == Platform::I915G || p == Platform::I915GM) value |= reg::kSdvoPortMultiplyMask.place(s.pixel_multiplier - 1u);
      return value;
    }
    case SdvoPortLayout::Ibx:
      if (s.pipe > 1) [[unlikely]] return {};
      return reg::kSdvoEncodingSdvo | reg::kSdvoColorFormat8bpc | sync | (s.pipe != 0 ? reg::kSdvoPipeSelMask : 0u);
    case SdvoPortLayout::Cpt:
      if (s.pipe > 2) [[unlikely]] return {};
      return reg::kSdvoEncodingSdvo | reg::kSdvoColorFormat8bpc | sync | reg::kSdvoPipeSelMaskCpt.place(s.pipe);
  }
  return {};
}

IntelDisplayLegacySdvoPort::IntelDisplayLegacySdvoPort(const DisplayIo& io, uint8_t port) : io_(io), port_(port) {
  const Optional<SdvoPortLayout> layout = sdvo_port_layout(io.chip(), port);
  const Optional<reg::Reg> r = sdvo_port_register(io.chip(), port);
  if (layout && r) {
    exists_ = true;
    layout_ = *layout;
    reg_ = *r;
  }
}

bool IntelDisplayLegacySdvoPort::detected() const { return exists_ && (io_.read(reg_) & reg::kSdvoDetected) != 0; }
bool IntelDisplayLegacySdvoPort::enabled() const { return exists_ && (io_.read(reg_) & reg::kSdvoEnable) != 0; }

void IntelDisplayLegacySdvoPort::write_value(uint32_t value) {
  switch (layout_) {
    case SdvoPortLayout::Gmch: {
      // Writes to SDVOB and SDVOC interfere: the target, then both twice, each with its own value.
      const uint32_t b = port_ == 1 ? value : io_.read(reg::kGen3Sdvob);
      const uint32_t c = port_ == 2 ? value : io_.read(reg::kGen3Sdvoc);
      io_.write(reg_, value);
      io_.post(reg_);
      for (int i = 0; i < 2; ++i) {
        io_.write(reg::kGen3Sdvob, b);
        io_.post(reg::kGen3Sdvob);
        io_.write(reg::kGen3Sdvoc, c);
        io_.post(reg::kGen3Sdvoc);
      }
      break;
    }
    case SdvoPortLayout::Ibx:
      // The first write may be lost.
      io_.write(reg_, value);
      io_.post(reg_);
      io_.write(reg_, value);
      io_.post(reg_);
      break;
    case SdvoPortLayout::Cpt:
      io_.write(reg_, value);
      io_.post(reg_);
      break;
  }
  value_ = value;
}

DisplayStatus IntelDisplayLegacySdvoPort::prepare(const SdvoPortSettings& settings) {
  if (!exists_) [[unlikely]] return DisplayStatus::WrongPlatform;
  if (settings.pipe >= io_.map().pipes()) [[unlikely]] return DisplayStatus::InvalidArgument;
  const uint32_t current = io_.read(reg_);
  if ((current & reg::kSdvoEnable) != 0) [[unlikely]] return DisplayStatus::WrongState;
  const Optional<uint32_t> value = sdvo_port_value(io_.chip(), port_, settings, current);
  if (!value) [[unlikely]] return DisplayStatus::InvalidArgument;
  settings_ = settings;
  write_value(*value);
  prepared_ = true;
  return DisplayStatus::Ok;
}

DisplayStatus IntelDisplayLegacySdvoPort::enable() {
  if (!exists_) [[unlikely]] return DisplayStatus::WrongPlatform;
  if (!prepared_) [[unlikely]] return DisplayStatus::WrongState;
  write_value(value_ | reg::kSdvoEnable | (settings_.audio ? reg::kHdmiAudioEnable : 0u));
  return DisplayStatus::Ok;
}

DisplayStatus IntelDisplayLegacySdvoPort::disable(DisplayInterrupts* irq) {
  if (!exists_) [[unlikely]] return DisplayStatus::WrongPlatform;
  uint32_t value = io_.read(reg_) & ~(reg::kSdvoEnable | reg::kHdmiAudioEnable);
  write_value(value);
  // Ibex Peak (section 16): a port left selecting pipe B blocks transcoder A from using it until it was enabled on pipe A once.
  if (layout_ != SdvoPortLayout::Ibx || (value & reg::kSdvoPipeSelMask) == 0) return DisplayStatus::Ok;
  const bool reported = irq != nullptr && irq->underrun_reporting(kPipeA);
  if (irq) {
    (void)irq->set_underrun_reporting(kPipeA, false);
    (void)irq->set_pch_underrun_reporting(kTranscoderA, false);
  }
  value = (value & ~reg::kSdvoPipeSelMask) | reg::kSdvoEnable;
  write_value(value);   // twice, as every Ibex Peak write
  value &= ~reg::kSdvoEnable;
  write_value(value);
  const DisplayStatus result = wait_vblank_if_active(io_, kPipeA);
  if (reported) {
    (void)irq->set_underrun_reporting(kPipeA, true);
    (void)irq->set_pch_underrun_reporting(kTranscoderA, true);
  }
  return result;
}

// --- The encoder

DisplayStatus IntelDisplayLegacySdvoEncoder::fail(SdvoResult result) {
  last_ = result;
  return sdvo_display_status(result);
}

DisplayStatus IntelDisplayLegacySdvoEncoder::compute(const DisplayMode& output_mode, DisplayMode* pipe_mode) {
  computed_ = false;
  last_ = SdvoResult::Ok;
  const SdvoOutputKind kind = sdvo_output_kind(settings_.output);
  if (kind == SdvoOutputKind::None || !port_.exists()) [[unlikely]] return DisplayStatus::InvalidArgument;
  if (kind == SdvoOutputKind::Tv && settings_.tv_format.empty()) [[unlikely]] return DisplayStatus::InvalidArgument;
  const Optional<SdvoDtd> out = sdvo_dtd_from_mode(output_mode);
  if (!out) [[unlikely]] return DisplayStatus::InvalidArgument;
  output_dtd_ = *out;
  if (kind == SdvoOutputKind::Tmds || kind == SdvoOutputKind::Rgb) {
    input_dtd_ = *out;
    pipe_mode_ = output_mode;
  } else {
    // Section 12.13.2 steps 1 and 2: the chip proposes the pipe timing for the output mode.
    if (const SdvoResult r = chip_.set_target_output(settings_.output); r != SdvoResult::Ok) [[unlikely]] return fail(r);
    if (const SdvoResult r = chip_.set_output_timings(output_dtd_); r != SdvoResult::Ok) [[unlikely]] return fail(r);
    SdvoPreferredTimingRequest request;
    request.clock_khz = output_mode.clock_khz;
    request.width = output_mode.hdisplay;
    request.height = output_mode.vdisplay;
    request.interlace = output_mode.interlace;
    request.scaled = settings_.scaled;
    if (const SdvoResult r = chip_.preferred_input_timing(request, &input_dtd_); r != SdvoResult::Ok) [[unlikely]] return fail(r);
    pipe_mode_ = sdvo_mode_from_dtd(input_dtd_);
    if (!sdvo_dtd_from_mode(pipe_mode_)) [[unlikely]] return fail(SdvoResult::BadReply);   // a DTD out of order
  }
  multiplier_ = sdvo_pixel_multiplier(pipe_mode_.clock_khz);
  computed_ = true;
  *pipe_mode = pipe_mode_;
  return DisplayStatus::Ok;
}

DisplayStatus IntelDisplayLegacySdvoEncoder::hdmi_steps() {
  if (!settings_.hdmi) {
    // A DVI sink: the chip sends plain TMDS. A chip without the encode commands sends nothing else anyway.
    const SdvoResult r = chip_.set_encode(sdvo::kEncodeDvi);
    if (r != SdvoResult::Ok && r != SdvoResult::NotSupported) [[unlikely]] return fail(r);
    return DisplayStatus::Ok;
  }
  if (const SdvoResult r = chip_.set_encode(sdvo::kEncodeHdmi); r != SdvoResult::Ok) [[unlikely]] return fail(r);
  uint8_t caps = 0;
  const SdvoResult cap = chip_.get_colorimetry_cap(&caps);
  if (cap != SdvoResult::Ok && cap != SdvoResult::NotSupported) [[unlikely]] return fail(cap);
  const bool rgb220 = cap == SdvoResult::Ok && settings_.limited_range && (caps & sdvo::kColorimetryRgb220) != 0;
  if (const SdvoResult r = chip_.set_colorimetry(rgb220 ? sdvo::kColorimetryRgb220 : sdvo::kColorimetryRgb256); r != SdvoResult::Ok) [[unlikely]] {
    return fail(r);
  }
  if (settings_.avi.size() != 0) {
    if (const SdvoResult r = chip_.write_hbuf(sdvo::kHbufIndexAvi, settings_.avi, sdvo::kHbufTxVsync); r != SdvoResult::Ok) [[unlikely]] {
      return fail(r);
    }
  }
  if (const SdvoResult r = chip_.set_pixel_replication(settings_.pixel_replication ? 1 : 0); r != SdvoResult::Ok) [[unlikely]] return fail(r);
  if (settings_.eld.size() != 0) {
    // Audio: invalidate, the ELD to buffer 0 (passed to the chip's audio function, not transmitted), then ELD valid and presence.
    if (const SdvoResult r = chip_.set_audio_state(0); r != SdvoResult::Ok) [[unlikely]] return fail(r);
    if (const SdvoResult r = chip_.write_hbuf(sdvo::kHbufIndexEld, settings_.eld, sdvo::kHbufTxDisabled); r != SdvoResult::Ok) [[unlikely]] {
      return fail(r);
    }
    if (const SdvoResult r = chip_.set_audio_state(sdvo::kAudioEldValid | sdvo::kAudioPresenceDetect); r != SdvoResult::Ok) [[unlikely]] {
      return fail(r);
    }
    audio_on_ = true;
  }
  return DisplayStatus::Ok;
}

DisplayStatus IntelDisplayLegacySdvoEncoder::pre_enable(const EncoderContext& context) {
  last_ = SdvoResult::Ok;
  const SdvoOutputKind kind = sdvo_output_kind(settings_.output);
  if (kind == SdvoOutputKind::None) [[unlikely]] return DisplayStatus::InvalidArgument;
  if (!computed_ && (kind == SdvoOutputKind::Tmds || kind == SdvoOutputKind::Rgb)) {
    DisplayMode pipe;
    if (const DisplayStatus s = compute(context.mode, &pipe); s != DisplayStatus::Ok) [[unlikely]] return s;
  }
  if (!computed_) [[unlikely]] return DisplayStatus::WrongState;
  const DisplayMode& m = context.mode;
  const bool same = m.clock_khz == pipe_mode_.clock_khz && m.hdisplay == pipe_mode_.hdisplay && m.vdisplay == pipe_mode_.vdisplay &&
                    m.htotal == pipe_mode_.htotal && m.vtotal == pipe_mode_.vtotal;
  if (!same) [[unlikely]] return DisplayStatus::WrongState;
  audio_on_ = false;

  if (const SdvoResult r = chip_.set_in_out_map(settings_.output, 0); r != SdvoResult::Ok) [[unlikely]] return fail(r);
  if (const SdvoResult r = chip_.set_target_output(settings_.output); r != SdvoResult::Ok) [[unlikely]] return fail(r);
  if (const SdvoResult r = chip_.set_output_timings(output_dtd_); r != SdvoResult::Ok) [[unlikely]] return fail(r);
  if (const SdvoResult r = chip_.set_target_input(false); r != SdvoResult::Ok) [[unlikely]] return fail(r);
  if (kind == SdvoOutputKind::Tmds) {
    if (const DisplayStatus s = hdmi_steps(); s != DisplayStatus::Ok) [[unlikely]] return s;
  }
  if (kind == SdvoOutputKind::Tv) {
    if (const SdvoResult r = chip_.set_tv_format(settings_.tv_format); r != SdvoResult::Ok) [[unlikely]] return fail(r);
  }
  if (const SdvoResult r = chip_.set_input_timings(input_dtd_); r != SdvoResult::Ok) [[unlikely]] return fail(r);
  if (const SdvoResult r = chip_.set_clock_rate_mult(sdvo_clock_rate_mult_code(multiplier_)); r != SdvoResult::Ok) [[unlikely]] return fail(r);

  SdvoPortSettings port;
  port.pipe = context.pipe;
  port.hsync_high = m.hsync_positive;
  port.vsync_high = m.vsync_positive;
  port.stall = display_generation(io_.platform()) < 5 && (input_dtd_.sdvo_flags() & sdvo::kNeedToStall) != 0;
  port.pixel_multiplier = multiplier_;
  port.audio = audio_on_;
  return port_.prepare(port);
}

DisplayStatus IntelDisplayLegacySdvoEncoder::enable(const EncoderContext& context) {
  last_ = SdvoResult::Ok;
  if (const DisplayStatus s = port_.enable(); s != DisplayStatus::Ok) [[unlikely]] return s;
  DisplayStatus result = wait_vblanks(io_, context.pipe, context.mode, 2);
  if (result == DisplayStatus::Ok) {
    bool input0 = false, input1 = false;
    const SdvoResult r = chip_.get_trained_inputs(&input0, &input1);
    if (r == SdvoResult::Ok && !input0) [[unlikely]] {
      last_ = r;
      result = DisplayStatus::LinkFailed;   // the chip did not lock to the port's stream
    } else if (r == SdvoResult::NoDevice) [[unlikely]] {
      result = fail(r);
    }
    // Any other answer: a chip without the command, trusted.
  }
  if (result == DisplayStatus::Ok) {
    if (const SdvoResult r = chip_.set_active_outputs(settings_.output); r != SdvoResult::Ok) [[unlikely]] result = fail(r);
  }
  if (result != DisplayStatus::Ok) [[unlikely]] (void)port_.disable(interrupts_);
  return result;
}

DisplayStatus IntelDisplayLegacySdvoEncoder::disable(const EncoderContext&) {
  DisplayStatus result = DisplayStatus::Ok;
  if (const SdvoResult r = chip_.set_active_outputs(0); r != SdvoResult::Ok) [[unlikely]] result = fail(r);
  if (audio_on_) {
    if (const SdvoResult r = chip_.set_audio_state(0); r != SdvoResult::Ok && result == DisplayStatus::Ok) [[unlikely]] result = fail(r);
    audio_on_ = false;
  }
  const DisplayStatus s = port_.disable(interrupts_);
  return result == DisplayStatus::Ok ? s : result;
}

DisplayStatus IntelDisplayLegacySdvoEncoder::post_disable(const EncoderContext&) { return DisplayStatus::Ok; }

}  // namespace hardware::intel_display_legacy
