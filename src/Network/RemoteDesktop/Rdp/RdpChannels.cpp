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

#include "Network/RemoteDesktop/Rdp/RdpChannels.hpp"
#include "FileSystem/SystemLayout.hpp"
#include "Network/RemoteDesktop/Rdp/RdpAudioInput.hpp"
#include "Network/RemoteDesktop/Rdp/RdpDevices.hpp"
#include "Network/RemoteDesktop/Rdp/RdpDisplayControl.hpp"
#include "Network/RemoteDesktop/Rdp/RdpDynamicChannels.hpp"
#include "Network/RemoteDesktop/Rdp/RdpGfx.hpp"
#include "Network/RemoteDesktop/Rdp/RdpRail.hpp"
#include "Network/RemoteDesktop/Rdp/RdpSound.hpp"
#include "Utility/ByteStream.hpp"
#include "Utility/Move.hpp"

namespace network::remote::rdp {

namespace {

// CHANNEL_PDU_HEADER flags (MS-RDPBCGR 2.2.6.1.1).
constexpr uint32_t kFlagFirst = 0x00000001, kFlagLast = 0x00000002, kFlagSuspend = 0x00000020, kFlagResume = 0x00000040;
// The Client Info PDU's flags.
constexpr uint32_t kInfoNoAudioPlayback = 0x00080000, kInfoAudioCapture = 0x00200000, kInfoMaximizeShell = 0x00000020;

}  // namespace

RdpChannelSet::RdpChannelSet(allocators::IAllocator& allocator, IChannelHost& host, const SessionEnvironment& environment, const SessionSettings& settings,
                             IGraphicsOutput* graphics)
    : allocator_(allocator), host_(host), environment_(environment), settings_(settings), held_(allocator),
      graphics_output_(settings.color_depth == 32 ? graphics : nullptr) {}

RdpChannelSet::~RdpChannelSet() {
  // The dynamic channels first: their listeners hear that they closed while they still exist.
  if (dynamic_) dynamic_->close_all();
}

bool RdpChannelSet::add_static(IStaticChannel* channel) {
  if (static_count_ >= kMaxStatic) [[unlikely]] return false;
  Static& s = statics_[static_count_++];
  s.channel = channel;
  s.incoming = UniquePointer<ByteBuffer>::make(allocator_, allocator_);
  return bool(s.incoming);
}

bool RdpChannelSet::initialize() {
  IChannelHost& self = *this;
  const bool sound = settings_.sound && environment_.mixer;
  const bool microphone = settings_.microphone && environment_.capture;
  filesystem::IFileSystem* drive = settings_.share_desktop ? environment_.files : nullptr;
  IRedirectedPrinters* printers = settings_.printers ? environment_.printers : nullptr;
  smartcard::SmartCardManager* smart_cards = settings_.smart_cards ? environment_.smart_cards : nullptr;
  IRedirectedPorts* ports = settings_.ports ? environment_.ports : nullptr;
  // rdpdr first: Windows sends sound only to a client with device redirection.
  if (drive || printers || ports || sound || smart_cards) {
    devices_ = UniquePointer<RdpDevices>::make(allocator_, allocator_, self, drive, StringView(filesystem::layout::kDesktop), printers, settings_.client_name);
    if (devices_) devices_->set_smart_cards(smart_cards);
    if (devices_) devices_->set_ports(ports);
    if (devices_ && printers) devices_->set_easy_print(environment_.easy_print);
    if (!devices_ || !devices_->initialize() || !add_static(devices_.get())) [[unlikely]] return false;
  }
  if (sound) {
    sound_ = UniquePointer<RdpSound>::make(allocator_, allocator_, self, *environment_.mixer);
    if (!sound_ || !add_static(sound_.get())) [[unlikely]] return false;
  }
  dynamic_ = UniquePointer<DynamicChannels>::make(allocator_, allocator_, self);
  display_ = UniquePointer<DisplayControl>::make(allocator_, self);
  if (!dynamic_ || !display_ || !dynamic_->initialize() || !add_static(dynamic_.get()) || !dynamic_->add_listener(DisplayControl::kName, *display_)) [[unlikely]]
    return false;
  if (graphics_output_) {
    graphics_ = UniquePointer<GraphicsPipeline>::make(allocator_, allocator_, self, *graphics_output_);
    if (!graphics_ || !dynamic_->add_listener(GraphicsPipeline::kName, *graphics_)) [[unlikely]] return false;
  }
  if (sound_ && (!dynamic_->add_listener(RdpSound::kDvcName, *sound_) || !dynamic_->add_listener(RdpSound::kLossyDvcName, *sound_))) [[unlikely]] return false;
  if (microphone) {
    microphone_ = UniquePointer<RdpAudioInput>::make(allocator_, allocator_, self, *environment_.capture);
    if (!microphone_ || !dynamic_->add_listener(RdpAudioInput::kName, *microphone_)) [[unlikely]] return false;
  }
  if (devices_ && devices_->offers_xps()) {
    // Easy Print: the printers are announced for XPS only with both of its channels listened for.
    xps_ = UniquePointer<XpsPrinting>::make(allocator_, allocator_, self, *devices_, *environment_.easy_print, settings_.print_prompts);
    if (!xps_ || !dynamic_->add_listener(XpsPrinting::kTicketName, *xps_) || !dynamic_->add_listener(XpsPrinting::kDriverName, *xps_)) [[unlikely]] return false;
  }
  if (settings_.remote_apps) {
    rail_ = UniquePointer<RailChannel>::make(allocator_, self, *settings_.remote_apps);
    if (!rail_ || !add_static(rail_.get())) [[unlikely]] return false;
  }
  return true;
}

const char* RdpChannelSet::static_name(uint32_t index) const { return index < static_count_ ? statics_[index].channel->channel_name() : ""; }

uint32_t RdpChannelSet::static_options(uint32_t index) const { return index < static_count_ ? statics_[index].channel->channel_options() : 0; }

void RdpChannelSet::set_static_id(uint32_t index, uint16_t id) {
  if (index < static_count_) statics_[index].id = id;
}

uint16_t RdpChannelSet::static_id(uint32_t index) const { return index < static_count_ ? statics_[index].id : 0; }

RdpChannelSet::Static* RdpChannelSet::find(uint16_t id) {
  if (id == 0) return nullptr;
  for (uint32_t i = 0; i < static_count_; ++i)
    if (statics_[i].id == id) return &statics_[i];
  return nullptr;
}

bool RdpChannelSet::owns(uint16_t id) const {
  if (id == 0) return false;
  for (uint32_t i = 0; i < static_count_; ++i)
    if (statics_[i].id == id) return true;
  return false;
}

void RdpChannelSet::joined(uint16_t id, bool joined) {
  Static* s = find(id);
  if (!s) return;
  s->joined = joined;
  s->channel->channel_joined(joined ? id : 0);
}

uint32_t RdpChannelSet::info_flags(uint32_t flags) const {
  flags = sound_ ? flags & ~kInfoNoAudioPlayback : flags | kInfoNoAudioPlayback;
  flags = rail_ ? (flags | rail::kInfoRail) & ~kInfoMaximizeShell : flags;
  return microphone_ ? flags | kInfoAudioCapture : flags & ~kInfoAudioCapture;
}

bool RdpChannelSet::send_channel(uint16_t channel_id, ConstByteView message) {
  if (!suspended_) return host_.send_channel(channel_id, message);
  // (held until the server resumes the channels; at most what one reassembled message may be, in all)
  uint64_t held = 0;
  for (const Held& h : held_) held += h.message->size();
  if (message.size() > kMaxMessage - held) [[unlikely]] return host_.channel_fail(SessionError::OutOfMemory, "too much channel data while the channels are suspended");
  Held h;
  h.id = channel_id;
  h.message = UniquePointer<ByteBuffer>::make(allocator_, allocator_);
  if (!h.message || !h.message->append(message) || !held_.push_back(util::move(h))) [[unlikely]] return host_.channel_fail(SessionError::OutOfMemory, StringView());
  return true;
}

bool RdpChannelSet::receive(uint16_t id, uint32_t total, uint32_t flags, ConstByteView data) {
  Static* s = find(id);
  if (!s) return true;
  if (flags & kFlagSuspend) {
    suspended_ = true;
    return true;
  }
  if (flags & kFlagResume) {
    suspended_ = false;
    for (Held& h : held_)
      if (!host_.send_channel(h.id, h.message->view())) return false;
    held_.clear();
    if (data.empty()) return true;
  }
  if (flags & kFlagFirst) {
    if (total > kMaxMessage) [[unlikely]] return host_.channel_fail(SessionError::Protocol, "a virtual channel message that is too large");
    s->incoming->clear();
    s->in_message = true;
    s->total = total;
  } else if (!s->in_message) [[unlikely]] {
    return host_.channel_fail(SessionError::Protocol, "a virtual channel chunk without its first");
  }
  if (data.size() > s->total - s->incoming->size()) [[unlikely]] return host_.channel_fail(SessionError::Protocol, "a virtual channel message longer than it said");
  if (!s->incoming->append(data)) [[unlikely]] return host_.channel_fail(SessionError::OutOfMemory, StringView());
  if (!(flags & kFlagLast)) return true;
  s->in_message = false;
  if (s->incoming->size() != s->total) [[unlikely]] return host_.channel_fail(SessionError::Protocol, "a virtual channel message shorter than it said");
  const bool ok = s->channel->channel_message(s->incoming->view());
  s->incoming->clear();
  return ok;
}

bool RdpChannelSet::poll(uint64_t now_ms, bool activated, uint32_t width, uint32_t height) {
  if (graphics_active()) {   // (with the graphics pipeline the desktop's size is the one Reset Graphics gave)
    width = graphics_->output_width();
    height = graphics_->output_height();
  }
  if (display_ && dynamic_ && !display_->poll(*dynamic_, now_ms, activated, width, height)) return false;
  if (microphone_ && !microphone_->poll(now_ms)) return false;
  if (devices_ && !devices_->poll(now_ms)) return false;
  if (rail_ && !rail_->poll()) return false;
  if (xps_ && dynamic_ && !xps_->poll(*dynamic_, now_ms)) return false;
  return true;
}

uint32_t RdpChannelSet::poll_interval_ms() const {
  uint32_t interval = 0;
  auto sooner = [&](uint32_t ms) { interval = interval == 0 || ms < interval ? ms : interval; };
  if (microphone_ && microphone_->recording()) sooner(RdpAudioInput::kPollMs);
  if (display_ && display_->pending()) sooner(100);
  if (devices_ && devices_->drive() && devices_->drive()->watching()) sooner(devices_->drive()->notify_poll_ms());
  if (devices_ && devices_->ports_busy()) sooner(RedirectedPorts::kPollMs);
  if (devices_ && devices_->smart_card() && devices_->smart_card()->waiting()) sooner(RdpSmartCard::kWaitPollMs);
  if (rail_) sooner(RailChannel::kPollMs);   // (what the windows' frames ask - a move, a close - goes out this soon)
  if (xps_ && xps_->busy()) sooner(100);     // (a dialog's answer goes out this soon)
  return interval;
}

bool RdpChannelSet::request_resize(uint32_t width, uint32_t height) { return display_ && display_->request(width, height, host_.channel_now_ms()); }

bool RdpChannelSet::can_resize() const { return display_ && display_->available(); }

bool RdpChannelSet::graphics_active() const { return graphics_ && graphics_->active(); }

}  // namespace network::remote::rdp
