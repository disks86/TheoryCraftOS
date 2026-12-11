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

#include "Network/RemoteDesktop/Rdp/RdpDisplayControl.hpp"
#include "Utility/ByteStream.hpp"

namespace network::remote::rdp {

bool DisplayControl::dvc_opened(DynamicChannels&, uint32_t channel_id) {
  if (open_) return false;   // (one at a time)
  open_ = true;
  channel_ = channel_id;
  return true;
}

void DisplayControl::dvc_closed(DynamicChannels&, uint32_t channel_id) {
  if (!open_ || channel_id != channel_) return;
  open_ = false;
  __atomic_store_n(&available_, false, __ATOMIC_RELEASE);
  pending_ = outstanding_ = false;
}

bool DisplayControl::dvc_message(DynamicChannels&, uint32_t channel_id, ConstByteView message) {
  if (channel_id != channel_) return true;
  // DISPLAYCONTROL_HEADER (2.2.1.1): Type, Length (of the whole PDU).
  ByteReader r(message);
  const uint32_t type = r.le32();
  const uint32_t length = r.le32();
  if (!r.ok() || length != message.size()) [[unlikely]] return host_.channel_fail(SessionError::Protocol, "a display control PDU of the wrong length");
  if (type != kPduCapabilities) return true;   // (the client sends the other PDUs; nothing else comes from the server)
  // DISPLAYCONTROL_CAPS_PDU (2.2.2.1): MaxNumMonitors, MaxMonitorAreaFactorA, MaxMonitorAreaFactorB.
  const uint32_t monitors = r.le32(), a = r.le32(), b = r.le32();
  if (!r.ok() || monitors == 0 || a == 0 || b == 0) [[unlikely]] return host_.channel_fail(SessionError::Protocol, "the display control capabilities are not valid");
  max_monitors_ = monitors;
  factor_a_ = a;
  factor_b_ = b;
  __atomic_store_n(&available_, true, __ATOMIC_RELEASE);
  return true;
}

void DisplayControl::clamp(uint32_t* width, uint32_t* height) const {
  uint32_t w = *width < kMinSide ? kMinSide : *width > kMaxSide ? kMaxSide : *width;
  uint32_t h = *height < kMinSide ? kMinSide : *height > kMaxSide ? kMaxSide : *height;
  w &= ~1u;   // (the width MUST be even, 2.2.2.2.1)
  const uint64_t area = max_area();
  if (area && uint64_t{w} * h > area) {
    // Smaller, keeping the shape as far as the limits let it: the height first, then the width.
    uint64_t fit = area / w;
    if (fit < kMinSide) {
      h = kMinSide;
      const uint64_t wide = area / kMinSide;
      w = static_cast<uint32_t>(wide < kMinSide ? kMinSide : wide) & ~1u;
    } else {
      h = static_cast<uint32_t>(fit);
    }
  }
  *width = w;
  *height = h;
}

bool DisplayControl::request(uint32_t width, uint32_t height, uint64_t now_ms) {
  if (!open_ || !available()) return false;
  if (!pending_ || width != want_width_ || height != want_height_) asked_at_ = now_ms;   // (the same size again does not restart the wait)
  pending_ = true;
  want_width_ = width;
  want_height_ = height;
  return true;
}

bool DisplayControl::poll(DynamicChannels& channels, uint64_t now_ms, bool activated, uint32_t width, uint32_t height) {
  if (outstanding_) {
    if (!activated) saw_deactivation_ = true;
    else if (saw_deactivation_ || (width == sent_width_ && height == sent_height_)) outstanding_ = false;
    if (outstanding_ && now_ms - sent_at_ >= kAnswerTimeoutMs) outstanding_ = false;   // (the server kept its size)
  }
  if (!pending_ || outstanding_ || !activated || !open_ || !available() || now_ms - asked_at_ < kSettleMs) return true;
  pending_ = false;
  uint32_t w = want_width_, h = want_height_;
  clamp(&w, &h);
  if (w == width && h == height) return true;   // (the desktop is that size already)
  // DISPLAYCONTROL_MONITOR_LAYOUT_PDU (2.2.2.2): the header, MonitorLayoutSize (40), NumMonitors, then one
  // DISPLAYCONTROL_MONITOR_LAYOUT: Flags, Left, Top, Width, Height, PhysicalWidth, PhysicalHeight (0: not known, ignored), Orientation
  // (landscape), DesktopScaleFactor and DeviceScaleFactor (100%).
  uint8_t pdu[56];
  ByteWriter out{ByteView(pdu, sizeof pdu)};
  out.le32(kPduMonitorLayout);
  out.le32(sizeof pdu);
  out.le32(40);
  out.le32(1);
  out.le32(kMonitorPrimary);
  out.le32(0);
  out.le32(0);
  out.le32(w);
  out.le32(h);
  out.le32(0);
  out.le32(0);
  out.le32(0);
  out.le32(100);
  out.le32(100);
  if (!out.ok() || out.position() != sizeof pdu) [[unlikely]] return host_.channel_fail(SessionError::OutOfMemory, StringView());
  outstanding_ = true;
  saw_deactivation_ = false;
  sent_at_ = now_ms;
  sent_width_ = w;
  sent_height_ = h;
  return channels.send(channel_, out.written());
}

}  // namespace network::remote::rdp
