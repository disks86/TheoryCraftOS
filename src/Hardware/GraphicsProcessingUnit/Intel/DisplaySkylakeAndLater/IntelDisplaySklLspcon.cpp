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
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklLspcon.hpp"

namespace hardware::intel_display_skl {
namespace {

constexpr uint8_t kHdmiId[16] = {'D', 'P', '-', 'H', 'D', 'M', 'I', ' ', 'A', 'D', 'A', 'P', 'T', 'O', 'R', 0x04};
constexpr uint32_t kMaxInfoframe = 31;   // MCA: 0x5C0..0x5DE; Parade: 32 bytes with the token

bool aux_read(IDpcdAux& aux, uint32_t address, uint8_t* out, uint32_t count) { return aux.dpcd_read(address, ByteView(out, count)); }
bool aux_write(IDpcdAux& aux, uint32_t address, const uint8_t* data, uint32_t count) {
  return aux.dpcd_write(address, ConstByteView(data, count));
}

}  // namespace

const char* lspcon_status_name(LspconStatus status) {
  constexpr const char* kNames[] = {"ok", "not an LSPCON", "I2C error", "AUX error", "mode time-out", "unknown vendor", "not probed",
                                    "bad infoframe length", "infoframe time-out", "hot-plug time-out"};
  return uint32_t(status) < sizeof(kNames) / sizeof(kNames[0]) ? kNames[uint32_t(status)] : "?";
}

DualModeType dual_mode_type(ConstByteView hdmi_id, uint8_t adaptor_id) {
  bool id = hdmi_id.size() == sizeof(kHdmiId);
  for (uint32_t i = 0; id && i < sizeof(kHdmiId); ++i) id &= hdmi_id[i] == kHdmiId[i];
  if (id && adaptor_id == IntelDisplaySklLspcon::kAdaptorLspcon) return DualModeType::Lspcon;
  if (id && (adaptor_id & 0xF0u) == IntelDisplaySklLspcon::kAdaptorType2) return DualModeType::Type2;
  if (adaptor_id == 0x00 || adaptor_id == 0xFF) return id ? DualModeType::Type1 : DualModeType::None;
  return DualModeType::None;
}

bool IntelDisplaySklLspcon::dual_mode_read(uint8_t offset, ByteView out) {
  uint8_t index = offset;
  II2cBus::Message messages[2];
  messages[0].address = kAddress, messages[0].read = false, messages[0].data = ByteView(&index, 1);
  messages[1].address = kAddress, messages[1].read = true, messages[1].data = out;
  return i2c_.transfer(ArrayView<II2cBus::Message>(messages, 2));
}

bool IntelDisplaySklLspcon::dual_mode_write(uint8_t offset, uint8_t value) {
  uint8_t bytes[2] = {offset, value};
  II2cBus::Message message;
  message.address = kAddress, message.read = false, message.data = ByteView(bytes, 2);
  return i2c_.transfer(ArrayView<II2cBus::Message>(&message, 1));
}

LspconStatus IntelDisplaySklLspcon::read_mode(LspconMode* mode) {
  uint8_t value = 0;
  if (!dual_mode_read(kCurrentMode, ByteView(&value, 1))) [[unlikely]] return LspconStatus::I2cError;
  *mode = (value & 1u) ? LspconMode::Pcon : LspconMode::Ls;
  return LspconStatus::Ok;
}

LspconStatus IntelDisplaySklLspcon::wait_mode(LspconMode mode, uint64_t timeout_us, uint64_t poll_us) {
  LspconMode now = LspconMode::Ls;
  const bool ok = driver::IRegisterSpace::poll(time_, timeout_us, poll_us, [&] { return read_mode(&now) == LspconStatus::Ok && now == mode; });
  return ok ? LspconStatus::Ok : LspconStatus::ModeTimeout;
}

LspconStatus IntelDisplaySklLspcon::set_mode(LspconMode mode) {
  LspconMode now = LspconMode::Ls;
  const LspconStatus s = read_mode(&now);
  if (s != LspconStatus::Ok) [[unlikely]] return s;
  if (now == mode) return LspconStatus::Ok;
  if (!dual_mode_write(kModeChange, mode == LspconMode::Pcon ? 1 : 0)) [[unlikely]] return LspconStatus::I2cError;
  return wait_mode(mode, settle_us(), kModeChangePollUs);
}

LspconStatus IntelDisplaySklLspcon::probe() {
  probed_ = false;
  vendor_ = LspconVendor::Unknown;
  uint8_t rev = 0;
  const LspconMode expected = aux_read(aux_, 0x000, &rev, 1) ? LspconMode::Pcon : LspconMode::Ls;
  // The dual-mode ID, up to six reads.
  DualModeType type = DualModeType::None;
  bool any_read = false;
  for (uint32_t i = 0; i < kIdTries && type != DualModeType::Lspcon; ++i) {
    if (i != 0) time_.delay_us(kIdRetryUs);
    uint8_t id[16] = {}, adaptor = 0;
    if (!dual_mode_read(kHdmiIdOffset, ByteView(id, 16)) || !dual_mode_read(kAdaptorIdOffset, ByteView(&adaptor, 1))) continue;
    any_read = true;
    type = dual_mode_type(ConstByteView(id, 16), adaptor);
  }
  if (type != DualModeType::Lspcon) [[unlikely]] return any_read ? LspconStatus::NotLspcon : LspconStatus::I2cError;
  // The expected mode (the chip may still be switching), then PCON.
  (void)wait_mode(expected, settle_us(), kModePollUs);
  const LspconStatus m = set_mode(LspconMode::Pcon);
  if (m != LspconStatus::Ok) [[unlikely]] return m;
  // The DPCD and the branch OUI.
  uint8_t caps[16] = {}, oui[3] = {};
  if (!aux_read(aux_, 0x000, caps, sizeof caps) || !aux_read(aux_, 0x500, oui, sizeof oui)) [[unlikely]] return LspconStatus::AuxError;
  const uint32_t value = uint32_t(oui[0]) << 16 | uint32_t(oui[1]) << 8 | oui[2];
  if (value == kOuiMca) vendor_ = LspconVendor::Mca;
  else if (value == kOuiParade) vendor_ = LspconVendor::Parade;
  else [[unlikely]] return LspconStatus::UnknownVendor;
  probed_ = true;
  return LspconStatus::Ok;
}

LspconStatus IntelDisplaySklLspcon::resume(IHotplugLive& hotplug) {
  if (!probed_) return probe();
  uint8_t rev = 0;
  LspconMode expected = LspconMode::Ls;
  if (aux_read(aux_, 0x000, &rev, 1)) {
    expected = LspconMode::Pcon;
    if (!driver::IRegisterSpace::poll(time_, kHotplugTimeoutUs, kHotplugPollUs, [&] { return hotplug.live(); })) [[unlikely]]
      return LspconStatus::HotplugTimeout;
  }
  (void)wait_mode(expected, settle_us(), kModePollUs);
  return set_mode(LspconMode::Pcon);
}

LspconStatus IntelDisplaySklLspcon::hdr_capable(bool* capable) {
  if (!probed_) [[unlikely]] return LspconStatus::NotProbed;
  uint8_t value = 0;
  if (!aux_read(aux_, vendor_ == LspconVendor::Mca ? kMcaHdrCaps : kParadeHdrCaps, &value, 1)) [[unlikely]] return LspconStatus::AuxError;
  *capable = (value & 1u) != 0;
  return LspconStatus::Ok;
}

LspconStatus IntelDisplaySklLspcon::write_avi_mca(ConstByteView frame) {
  for (uint32_t i = 0; i < frame.size(); ++i) {
    bool written = false;
    for (uint32_t t = 0; t < kMcaWriteTries && !written; ++t) {
      if (t != 0) time_.delay_us(kMcaRetryUs);
      written = aux_write(aux_, kMcaAvi + i, &frame[i], 1);
    }
    if (!written) [[unlikely]] return LspconStatus::AuxError;
  }
  uint8_t control = 0;
  if (!aux_read(aux_, kMcaAviControl, &control, 1)) [[unlikely]] return LspconStatus::AuxError;
  control = uint8_t((control & ~0x02u) | 0x01u);   // clear "handled", set "kick off"
  return aux_write(aux_, kMcaAviControl, &control, 1) ? LspconStatus::Ok : LspconStatus::AuxError;
}

LspconStatus IntelDisplaySklLspcon::write_avi_parade(ConstByteView frame) {
  uint8_t buffer[32] = {};
  buffer[0] = 1;   // the token: any non-zero byte
  for (uint32_t i = 0; i < frame.size(); ++i) buffer[1 + i] = frame[i];
  for (uint32_t block = 0; block < 4; ++block) {
    uint8_t control = 0x80;
    for (uint32_t t = 0; t < 5 && (control & 0x80u); ++t) {
      if (t != 0) time_.delay_us(kParadeBusyPollUs);
      if (!aux_read(aux_, kParadeAviControl, &control, 1)) [[unlikely]] return LspconStatus::AuxError;
    }
    if (control & 0x80u) [[unlikely]] return LspconStatus::InfoframeTimeout;
    if (!aux_write(aux_, kParadeAviData, &buffer[block * 8], 8)) [[unlikely]] return LspconStatus::AuxError;
    const uint8_t kick = uint8_t(0x80u | block);
    if (!aux_write(aux_, kParadeAviControl, &kick, 1)) [[unlikely]] return LspconStatus::AuxError;
  }
  return LspconStatus::Ok;
}

LspconStatus IntelDisplaySklLspcon::write_avi(ConstByteView frame) {
  if (!probed_) [[unlikely]] return LspconStatus::NotProbed;
  if (frame.size() > kMaxInfoframe || frame.size() < 4) [[unlikely]] return LspconStatus::InfoframeLength;
  return vendor_ == LspconVendor::Mca ? write_avi_mca(frame) : write_avi_parade(frame);
}

LspconStatus IntelDisplaySklLspcon::avi_enabled(bool* enabled) {
  if (!probed_) [[unlikely]] return LspconStatus::NotProbed;
  uint8_t control = 0;
  const bool mca = vendor_ == LspconVendor::Mca;
  if (!aux_read(aux_, mca ? kMcaAviControl : kParadeAviControl, &control, 1)) [[unlikely]] return LspconStatus::AuxError;
  *enabled = (control & (mca ? 0x01u : 0x80u)) != 0;
  return LspconStatus::Ok;
}

}  // namespace hardware::intel_display_skl
