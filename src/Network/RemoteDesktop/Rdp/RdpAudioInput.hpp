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

// This computer's microphone on the remote computer (MS-RDPEAI, audio input), on the dynamic channel "AUDIO_INPUT". Offered only when the
// user turns it on (SessionSettings::microphone) and there is a capture hub.
//
// The server sends its version (this end answers with version 1) and its formats; this end answers with the ones it records in: PCM at 8 or
// 16 bits, mono or stereo, 4 to 192 kHz (the capture hub converts). The server opens recording (Open PDU: the format and the frames per
// packet); this end opens a stream of the capture hub in that format, says which format it records in (Format Change) and that it is open
// (Open Reply), then sends every FramesPerPacket frames as an Incoming Data PDU and a Data PDU. A Format Change from the server switches the
// stream; the channel closing (or the session ending) stops recording.
#pragma once
#include "Network/RemoteDesktop/Rdp/RdpSound.hpp"

namespace audio {
class AudioCaptureHub;
class CaptureStream;
}  // namespace audio

namespace network::remote::rdp {

class RdpAudioInput final : public IDynamicChannelListener {
 public:
  static constexpr const char* kName = "AUDIO_INPUT";
  static constexpr uint32_t kVersion = 1;
  static constexpr uint32_t kMaxFormats = 64;
  static constexpr uint32_t kMaxFramesPerPacket = 48000;   // a second at 48 kHz
  static constexpr uint32_t kPollMs = 10;
  // MessageId values (MS-RDPEAI 2.2.1).
  enum : uint8_t {
    kMsgVersion = 0x01, kMsgFormats = 0x02, kMsgOpen = 0x03, kMsgOpenReply = 0x04, kMsgIncomingData = 0x05, kMsgData = 0x06, kMsgFormatChange = 0x07,
  };

  RdpAudioInput(allocators::IAllocator& allocator, IChannelHost& host, audio::AudioCaptureHub& capture);
  ~RdpAudioInput();
  RdpAudioInput(const RdpAudioInput&) = delete;
  RdpAudioInput& operator=(const RdpAudioInput&) = delete;

  // Sends what has been recorded, a packet at a time. False ends the session.
  bool poll(uint64_t now_ms);
  bool recording() const { return bool(stream_); }
  uint32_t format_count() const { return format_count_; }
  uint64_t packets_sent() const { return packets_; }

  // IDynamicChannelListener
  bool dvc_opened(DynamicChannels& channels, uint32_t channel_id) override;
  bool dvc_message(DynamicChannels& channels, uint32_t channel_id, ConstByteView message) override;
  void dvc_closed(DynamicChannels& channels, uint32_t channel_id) override;

 private:
  bool handle_formats(ConstByteView body);
  bool handle_open(ConstByteView body);
  bool start(uint32_t format_index);
  void stop();
  bool send(ConstByteView pdu);
  bool fail(const char* why);

  allocators::IAllocator& allocator_;
  IChannelHost& host_;
  audio::AudioCaptureHub& capture_;
  SharedPointer<audio::CaptureStream> stream_;
  DynamicChannels* channels_ = nullptr;
  uint32_t channel_ = 0;
  bool open_ = false;
  SoundFormat formats_[kMaxFormats];   // the ones this end answered with (the server's indices into them)
  uint32_t format_count_ = 0;
  uint32_t frames_per_packet_ = 0;
  uint32_t format_ = 0;
  uint64_t packets_ = 0;
  ByteBuffer packet_;
};

}  // namespace network::remote::rdp
