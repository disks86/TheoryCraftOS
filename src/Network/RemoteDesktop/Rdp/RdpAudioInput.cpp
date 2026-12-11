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

#include "Network/RemoteDesktop/Rdp/RdpAudioInput.hpp"
#include "Audio/AudioCaptureHub.hpp"

namespace network::remote::rdp {

namespace {

bool recordable(const SoundFormat& f) {
  return f.tag == kWaveFormatPcm && (f.bits == 8 || f.bits == 16) && (f.channels == 1 || f.channels == 2) && f.rate >= audio::StreamFormat::kMinRate &&
         f.rate <= audio::StreamFormat::kMaxRate && f.block_align == f.channels * f.bits / 8;
}

}  // namespace

RdpAudioInput::RdpAudioInput(allocators::IAllocator& allocator, IChannelHost& host, audio::AudioCaptureHub& capture)
    : allocator_(allocator), host_(host), capture_(capture), packet_(allocator) {}

RdpAudioInput::~RdpAudioInput() { stop(); }

bool RdpAudioInput::fail(const char* why) { return host_.channel_fail(SessionError::Protocol, why); }

bool RdpAudioInput::send(ConstByteView pdu) { return channels_ && open_ ? channels_->send(channel_, pdu) : true; }

bool RdpAudioInput::dvc_opened(DynamicChannels& channels, uint32_t channel_id) {
  if (open_) return false;   // (one recording channel at a time)
  channels_ = &channels;
  channel_ = channel_id;
  open_ = true;
  format_count_ = 0;
  return true;
}

void RdpAudioInput::dvc_closed(DynamicChannels&, uint32_t channel_id) {
  if (!open_ || channel_id != channel_) return;
  open_ = false;
  stop();
}

void RdpAudioInput::stop() {
  if (stream_) stream_->close();
  stream_ = SharedPointer<audio::CaptureStream>();
}

bool RdpAudioInput::dvc_message(DynamicChannels&, uint32_t channel_id, ConstByteView message) {
  if (!open_ || channel_id != channel_) return true;
  ByteReader r(message);
  const uint8_t id = r.u8();
  if (!r.ok()) [[unlikely]] return fail("an empty audio input PDU");
  switch (id) {
    case kMsgVersion: {   // MSG_SNDIN_VERSION (2.2.2.1): Version; this end answers with its own
      const uint32_t version = r.le32();
      if (!r.ok() || version == 0) [[unlikely]] return fail("an audio input Version PDU that is not valid");
      const uint8_t reply[] = {kMsgVersion, static_cast<uint8_t>(kVersion), 0, 0, 0};
      return send(ConstByteView(reply, sizeof reply));
    }
    case kMsgFormats: return handle_formats(r.rest());
    case kMsgOpen: return handle_open(r.rest());
    case kMsgFormatChange: {   // MSG_SNDIN_FORMATCHANGE (2.2.2.7): NewFormat, an index into this end's formats
      const uint32_t format = r.le32();
      if (!r.ok() || format >= format_count_) [[unlikely]] return fail("an audio input Format Change to a format that was not agreed");
      if (!stream_) {
        format_ = format;
        return true;
      }
      return start(format);
    }
    default:
      return fail("an unknown audio input PDU");
  }
}

bool RdpAudioInput::handle_formats(ConstByteView body) {
  // MSG_SNDIN_FORMATS (2.2.2.2): NumFormats, cbSizeFormatsPacket, the AUDIO_FORMATs, ExtraData.
  ByteReader r(body);
  const uint32_t count = r.le32();
  r.le32();
  if (!r.ok()) [[unlikely]] return fail("the audio input formats are cut short");
  stop();
  format_count_ = 0;
  for (uint32_t i = 0; i < count; ++i) {
    SoundFormat f;
    if (!read_sound_format(r, &f)) [[unlikely]] return fail("the audio input formats are not valid");
    if (recordable(f) && format_count_ < kMaxFormats) formats_[format_count_++] = f;
  }
  // The answer: the formats this end records in. cbSizeFormatsPacket is the size of the whole PDU.
  ByteBuffer reply(allocator_);
  bool ok = reply.put8(kMsgFormats) && reply.put32(format_count_) && reply.put32(0);
  for (uint32_t i = 0; i < format_count_; ++i) ok = ok && write_sound_format(&reply, formats_[i]);
  if (!ok || !reply.patch32(5, static_cast<uint32_t>(reply.size()))) [[unlikely]] return host_.channel_fail(SessionError::OutOfMemory, StringView());
  return send(reply.view());
}

bool RdpAudioInput::handle_open(ConstByteView body) {
  // MSG_SNDIN_OPEN (2.2.2.3): FramesPerPacket, initialFormat (an index into this end's formats), and the WAVEFORMATEX of the capture format.
  ByteReader r(body);
  const uint32_t frames = r.le32();
  const uint32_t initial = r.le32();
  SoundFormat capture;
  if (!r.ok() || !read_sound_format(r, &capture)) [[unlikely]] return fail("an audio input Open PDU that is not valid");
  if (frames == 0 || frames > kMaxFramesPerPacket || initial >= format_count_) [[unlikely]] return fail("an audio input Open PDU that is not valid");
  frames_per_packet_ = frames;
  if (!start(initial)) return false;
  // MSG_SNDIN_OPEN_REPLY (2.2.2.4): Result, an HRESULT (0: opened; E_FAIL when no stream could be had).
  const uint32_t result = stream_ ? 0u : 0x80004005u;
  const uint8_t reply[] = {kMsgOpenReply, static_cast<uint8_t>(result), static_cast<uint8_t>(result >> 8), static_cast<uint8_t>(result >> 16), static_cast<uint8_t>(result >> 24)};
  return send(ConstByteView(reply, sizeof reply));
}

bool RdpAudioInput::start(uint32_t format_index) {
  stop();
  format_ = format_index;
  const SoundFormat& f = formats_[format_index];
  audio::StreamFormat format;
  format.sample_rate = f.rate;
  format.channels = static_cast<uint8_t>(f.channels);
  format.type = f.bits == 8 ? audio::SampleType::U8 : audio::SampleType::S16;
  // A ring of at least four packets (and the hub's default), so a slow network round does not lose sound.
  const uint64_t packet = uint64_t{frames_per_packet_ ? frames_per_packet_ : 1} * f.block_align;
  const uint64_t ring = packet * 4 > audio::CaptureStream::kDefaultRingBytes ? packet * 4 : audio::CaptureStream::kDefaultRingBytes;
  stream_ = capture_.open_stream(format, static_cast<uint32_t>(ring));
  if (!stream_) return true;   // (the Open Reply says it failed)
  stream_->set_label("Remote Desktop");
  // MSG_SNDIN_FORMATCHANGE: the format recording is in.
  const uint8_t change[] = {kMsgFormatChange, static_cast<uint8_t>(format_index), static_cast<uint8_t>(format_index >> 8), static_cast<uint8_t>(format_index >> 16),
                            static_cast<uint8_t>(format_index >> 24)};
  return send(ConstByteView(change, sizeof change));
}

bool RdpAudioInput::poll(uint64_t) {
  if (!stream_ || !open_ || frames_per_packet_ == 0) return true;
  const uint32_t bytes = frames_per_packet_ * formats_[format_].block_align;
  for (uint32_t round = 0; round < 8 && stream_->available_bytes() >= bytes; ++round) {
    packet_.clear();
    if (!packet_.put8(kMsgData) || !packet_.append_unwritten(bytes)) [[unlikely]] return host_.channel_fail(SessionError::OutOfMemory, StringView());
    const uint32_t got = stream_->read(packet_.writable_view().subview(1, bytes));
    if (got != bytes) [[unlikely]] return true;   // (the stream was flushed meanwhile)
    // MSG_SNDIN_DATA_INCOMING (2.2.2.5), then MSG_SNDIN_DATA (2.2.2.6) with the packet.
    const uint8_t incoming[] = {kMsgIncomingData};
    if (!send(ConstByteView(incoming, 1)) || !send(packet_.view())) return false;
    ++packets_;
  }
  return true;
}

}  // namespace network::remote::rdp
