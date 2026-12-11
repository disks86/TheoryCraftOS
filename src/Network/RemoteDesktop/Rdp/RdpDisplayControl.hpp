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

// Display control (MS-RDPEDISP) on the dynamic channel "Microsoft::Windows::RDS::DisplayControl": the remote desktop follows the size of
// the window's view. The server opens the channel and sends its Capabilities PDU (how many monitors and how large an area it allows); from
// then on a size the view asks for (request()) is sent as a Monitor Layout PDU with one primary monitor once it has stayed the same for
// kSettleMs (a window being dragged larger asks for many sizes), brought within what the server allows (200 to 8192 pixels each way, an even
// width, at most the server's area). The server then resizes its desktop: without the graphics pipeline that is a Deactivate All and a new
// Demand Active at the new size, which RdpSession carries out as at any reactivation. Only one layout is outstanding at a time: the next is
// sent after the reactivation (or after kAnswerTimeoutMs, for a server that kept its size).
#pragma once
#include "Network/RemoteDesktop/Rdp/RdpDynamicChannels.hpp"

namespace network::remote::rdp {

class DisplayControl final : public IDynamicChannelListener {
 public:
  static constexpr const char* kName = "Microsoft::Windows::RDS::DisplayControl";
  static constexpr uint32_t kSettleMs = 500;
  static constexpr uint32_t kAnswerTimeoutMs = 5000;
  static constexpr uint32_t kMinSide = 200, kMaxSide = 8192;
  // PDU types (2.2.1.1).
  static constexpr uint32_t kPduMonitorLayout = 0x00000002, kPduCapabilities = 0x00000005;
  static constexpr uint32_t kMonitorPrimary = 0x00000001;

  explicit DisplayControl(IChannelHost& host) : host_(host) {}

  // The capabilities came: sizes can be asked for (from any thread).
  bool available() const { return __atomic_load_n(&available_, __ATOMIC_ACQUIRE); }
  uint32_t max_monitors() const { return max_monitors_; }
  uint64_t max_area() const { return uint64_t{factor_a_} * factor_b_ * max_monitors_; }

  // The view is `width` x `height` now (at `now_ms`). False if display control is not available.
  bool request(uint32_t width, uint32_t height, uint64_t now_ms);
  // Sends the layout once the size has settled and the session is `activated` at `width` x `height`. False ends the session.
  bool poll(DynamicChannels& channels, uint64_t now_ms, bool activated, uint32_t width, uint32_t height);
  // A size is waiting to settle or to be sent.
  bool pending() const { return pending_; }

  // The size `width` x `height` brought within the server's limits.
  void clamp(uint32_t* width, uint32_t* height) const;

  // IDynamicChannelListener
  bool dvc_opened(DynamicChannels& channels, uint32_t channel_id) override;
  bool dvc_message(DynamicChannels& channels, uint32_t channel_id, ConstByteView message) override;
  void dvc_closed(DynamicChannels& channels, uint32_t channel_id) override;

 private:
  IChannelHost& host_;
  uint32_t channel_ = 0;
  bool open_ = false;
  bool available_ = false;   // (atomic)
  uint32_t max_monitors_ = 0, factor_a_ = 0, factor_b_ = 0;
  bool pending_ = false;
  uint32_t want_width_ = 0, want_height_ = 0;
  uint64_t asked_at_ = 0;
  bool outstanding_ = false;   // a layout was sent and the server has not reactivated since
  uint64_t sent_at_ = 0;
  uint32_t sent_width_ = 0, sent_height_ = 0;
  bool saw_deactivation_ = false;
};

}  // namespace network::remote::rdp
