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

#include "Network/RemoteDesktop/Rdp/RdpSound.hpp"
#include "Network/RemoteDesktop/Rdp/RdpMultitransport.hpp"
#include "Audio/AudioMixer.hpp"
#include "Media/Audio/Pcm.hpp"

namespace network::remote::rdp {

namespace {

constexpr uint32_t kCapsAlive = 0x00000001, kCapsVolume = 0x00000002;
constexpr uint16_t kHighQuality = 0x0002;

}  // namespace

bool read_sound_format(ByteReader& r, SoundFormat* out) {
  out->tag = r.le16();
  out->channels = r.le16();
  out->rate = r.le32();
  out->bytes_per_second = r.le32();
  out->block_align = r.le16();
  out->bits = r.le16();
  out->extra_size = r.le16();
  if (!r.ok() || out->extra_size > SoundFormat::kMaxExtra) [[unlikely]] return false;
  return r.read_into(ByteView(out->extra, out->extra_size));
}

bool write_sound_format(ByteBuffer* out, const SoundFormat& f) {
  return out->put16(f.tag) && out->put16(f.channels) && out->put32(f.rate) && out->put32(f.bytes_per_second) && out->put16(f.block_align) && out->put16(f.bits) &&
         out->put16(f.extra_size) && out->append(ConstByteView(f.extra, f.extra_size));
}

bool sound_format_playable(const SoundFormat& f) {
  if ((f.channels != 1 && f.channels != 2) || f.rate < audio::StreamFormat::kMinRate || f.rate > audio::StreamFormat::kMaxRate || f.block_align == 0) return false;
  switch (f.tag) {
    case kWaveFormatPcm: return (f.bits == 8 || f.bits == 16) && f.block_align == f.channels * f.bits / 8;
    case kWaveFormatALaw:
    case kWaveFormatMuLaw: return f.bits == 8 && f.block_align == f.channels;
    case kWaveFormatImaAdpcm: return f.bits == 4 && f.block_align > 4u * f.channels;
    case kWaveFormatAdpcm: return f.bits == 4 && f.block_align > 7u * f.channels;
    default: return false;   // (MP3, AAC, GSM, WMA and the others: no decoder for them here takes RDP's blocks)
  }
}

RdpSound::RdpSound(allocators::IAllocator& allocator, IChannelHost& host, audio::AudioMixer& mixer)
    : allocator_(allocator), host_(host), mixer_(mixer), pcm_(allocator) {}

RdpSound::~RdpSound() { close_stream(); }

void RdpSound::close_stream() {
  if (stream_) stream_->close();   // (what is queued still plays)
  stream_ = SharedPointer<audio::AudioStream>();
}

bool RdpSound::fail(const char* why) {
  if (lossy_input_) {   // (a lost datagram on the lossy tunnel: what does not fit is dropped, and the next PDU starts afresh)
    wave_waiting_ = false;
    return true;
  }
  return host_.channel_fail(SessionError::Protocol, why);
}

bool RdpSound::send(uint8_t type, ConstByteView body) {
  // SNDPROLOG (2.2.1): msgType, bPad, BodySize.
  ByteBuffer pdu(allocator_);
  if (body.size() > 0xFFFF || !pdu.put8(type) || !pdu.put8(0) || !pdu.put16(static_cast<uint32_t>(body.size())) || !pdu.append(body)) [[unlikely]]
    return host_.channel_fail(SessionError::OutOfMemory, StringView());
  if (via_dynamic_ && dynamic_) return dynamic_->send(dynamic_id_, pdu.view());
  if (!static_id_) return true;
  return host_.send_channel(static_id_, pdu.view());
}

bool RdpSound::channel_message(ConstByteView message) {
  via_dynamic_ = false;
  return handle(message);
}

bool RdpSound::dvc_opened(DynamicChannels& channels, uint32_t channel_id) {
  dynamic_ = &channels;
  dynamic_id_ = channel_id;
  return true;
}

bool RdpSound::dvc_message(DynamicChannels& channels, uint32_t channel_id, ConstByteView message) {
  dynamic_ = &channels;
  dynamic_id_ = channel_id;
  via_dynamic_ = true;
  lossy_input_ = channels.tunnel_of(channel_id) == Multitransport::kTunnelUdpFecL;
  const bool ok = handle(message);
  lossy_input_ = false;
  return ok;
}

void RdpSound::dvc_closed(DynamicChannels&, uint32_t channel_id) {
  if (channel_id != dynamic_id_) return;
  if (via_dynamic_) {
    via_dynamic_ = false;
    wave_waiting_ = false;
  }
  dynamic_id_ = 0;
}

bool RdpSound::handle(ConstByteView message) {
  if (wave_waiting_) return handle_wave_data(message);   // (a Wave PDU has no header: it is whatever follows a Wave Info PDU)
  ByteReader r(message);
  const uint8_t type = r.u8();
  r.u8();
  const uint16_t body_size = r.le16();
  if (!r.ok()) [[unlikely]] return fail("a sound PDU that is too short");
  if (type == kWave) return handle_wave_info(r.rest(), body_size);   // (its BodySize counts the Wave PDU after it)
  if (body_size > r.remaining()) [[unlikely]] return fail("a sound PDU that is cut short");
  const ConstByteView body = r.take(body_size);
  switch (type) {
    case kFormats: return handle_formats(body);
    case kTraining: return handle_training(body);
    case kWave2: return handle_wave2(body);
    case kSetVolume: return handle_volume(body);
    case kSetPitch: return true;   // (MS-RDPEA 2.2.3.6: the client MUST ignore the pitch)
    case kClose:
      close_stream();
      return true;
    case kCryptKey:
    case kWaveEncrypt:
    case kUdpWave:
    case kUdpWaveLast:
      return fail("sound for the UDP transport, which was not offered");
    default:
      return fail("an unknown sound PDU");
  }
}

bool RdpSound::handle_formats(ConstByteView body) {
  // SERVER_AUDIO_VERSION_AND_FORMATS (2.2.2.1): dwFlags, dwVolume, dwPitch, wDGramPort, wNumberOfFormats, cLastBlockConfirmed, wVersion, bPad,
  // then the formats.
  ByteReader r(body);
  r.le32();
  r.le32();
  r.le32();
  r.le16();
  const uint16_t count = r.le16();
  r.u8();
  const uint16_t version = r.le16();
  r.u8();
  if (!r.ok()) [[unlikely]] return fail("the server's sound formats are cut short");
  close_stream();
  wave_waiting_ = false;
  server_version_ = version;
  format_count_ = 0;
  for (uint16_t i = 0; i < count; ++i) {
    SoundFormat f;
    if (!read_sound_format(r, &f)) [[unlikely]] return fail("the server's sound formats are not valid");
    if (sound_format_playable(f) && format_count_ < kMaxFormats) formats_[format_count_++] = f;
  }
  // CLIENT_AUDIO_VERSION_AND_FORMATS (2.2.2.2): the formats this end plays, in the server's order (a wave's wFormatNo is an index into it).
  ByteBuffer reply(allocator_);
  bool ok = reply.put32(kCapsAlive | kCapsVolume) && reply.put32(volume_) && reply.put32(0) && reply.put16(0) /* no UDP */ && reply.put16(format_count_) &&
            reply.put8(0) && reply.put16(kVersion) && reply.put8(0);
  for (uint32_t i = 0; i < format_count_; ++i) ok = ok && write_sound_format(&reply, formats_[i]);
  if (!ok) [[unlikely]] return host_.channel_fail(SessionError::OutOfMemory, StringView());
  if (!send(kFormats, reply.view())) return false;
  if (version >= 6) {   // Quality Mode PDU (2.2.2.3): high quality (a LAN connection was announced)
    const uint8_t quality[] = {static_cast<uint8_t>(kHighQuality), 0, 0, 0};
    if (!send(kQualityMode, ConstByteView(quality, sizeof quality))) return false;
  }
  return true;
}

bool RdpSound::handle_training(ConstByteView body) {
  // SNDTRAINING (2.2.3.1): wTimeStamp, wPackSize, data; SNDTRAININGCONFIRM (2.2.3.2) gives both back.
  ByteReader r(body);
  const uint16_t time_stamp = r.le16();
  const uint16_t pack_size = r.le16();
  if (!r.ok()) [[unlikely]] return fail("a sound Training PDU that is too short");
  const uint8_t confirm[] = {static_cast<uint8_t>(time_stamp), static_cast<uint8_t>(time_stamp >> 8), static_cast<uint8_t>(pack_size), static_cast<uint8_t>(pack_size >> 8)};
  return send(kTraining, ConstByteView(confirm, sizeof confirm));
}

bool RdpSound::handle_wave_info(ConstByteView body, uint16_t body_size) {
  // SNDWAVINFO (2.2.3.3): wTimeStamp, wFormatNo, cBlockNo, bPad (3), Data (the wave's first four bytes). BodySize counts these 12 bytes and
  // the Wave PDU that follows, which is as long as the audio: four bytes of padding (in place of the four here) and the rest.
  ByteReader r(body);
  const uint16_t time_stamp = r.le16();
  const uint16_t format_no = r.le16();
  const uint8_t block = r.u8();
  r.skip(3);
  const ConstByteView first = r.take(4);
  if (!r.ok() || body_size < 16) [[unlikely]] return fail("a sound Wave Info PDU that is not valid");
  if (format_no >= format_count_) [[unlikely]] return fail("a wave in a format that was not agreed");
  wave_time_ = time_stamp;
  wave_format_ = format_no;
  wave_block_ = block;
  for (uint32_t i = 0; i < 4; ++i) wave_first_[i] = first[i];
  wave_size_ = body_size - 12u;
  wave_arrived_ = host_.channel_now_ms();
  wave_waiting_ = true;
  return true;
}

bool RdpSound::handle_wave_data(ConstByteView message) {
  // SNDWAV (2.2.3.4): bPad (4), then the rest of the audio.
  wave_waiting_ = false;
  if (message.size() < wave_size_) [[unlikely]] return fail("a sound Wave PDU shorter than its Wave Info said");
  ByteBuffer audio(allocator_);
  if (!audio.append(ConstByteView(wave_first_, 4)) || !audio.append(message.subview(4, wave_size_ - 4))) [[unlikely]]
    return host_.channel_fail(SessionError::OutOfMemory, StringView());
  return play(wave_format_, wave_time_, wave_block_, audio.view(), wave_arrived_);
}

bool RdpSound::handle_wave2(ConstByteView body) {
  // SNDWAVE2 (2.2.3.10): wTimeStamp, wFormatNo, cBlockNo, bPad (3), dwAudioTimeStamp, Data.
  ByteReader r(body);
  const uint16_t time_stamp = r.le16();
  const uint16_t format_no = r.le16();
  const uint8_t block = r.u8();
  r.skip(3);
  r.le32();   // dwAudioTimeStamp: when the server captured it (for A/V sync on its side; nothing for the client to do)
  if (!r.ok()) [[unlikely]] return fail("a sound Wave2 PDU that is too short");
  if (format_no >= format_count_) [[unlikely]] return fail("a wave in a format that was not agreed");
  return play(format_no, time_stamp, block, r.rest(), host_.channel_now_ms());
}

bool RdpSound::handle_volume(ConstByteView body) {
  // SNDVOL (2.2.3.7): Volume, the left channel in the low word and the right in the high, each 0 to 0xFFFF.
  ByteReader r(body);
  const uint32_t volume = r.le32();
  if (!r.ok()) [[unlikely]] return fail("a sound Volume PDU that is too short");
  volume_ = volume;
  apply_volume();
  return true;
}

void RdpSound::apply_volume() {
  if (!stream_) return;
  const uint32_t left = volume_ & 0xFFFF, right = volume_ >> 16;
  const uint32_t loudest = left > right ? left : right;
  stream_->set_volume(static_cast<uint8_t>((loudest * hardware::kAudioMaxVolume + 0x7FFF) / 0xFFFF));
  // The balance: the quieter side as a share of the louder one.
  const int pan = loudest == 0 ? 0 : static_cast<int>((static_cast<int64_t>(right) - static_cast<int64_t>(left)) * 100 / static_cast<int64_t>(loudest));
  stream_->set_pan(pan);
}

bool RdpSound::play(uint16_t format_no, uint16_t time_stamp, uint8_t block, ConstByteView audio, uint64_t arrived_ms) {
  const SoundFormat& f = formats_[format_no];
  // Decoded to what a stream takes: 8- or 16-bit PCM as it is, the rest to 16 bits.
  const uint16_t bits = f.tag == kWaveFormatPcm ? f.bits : 16;
  ConstByteView pcm;
  media::AudioData decoded(allocator_);
  bool ok = true;
  switch (f.tag) {
    case kWaveFormatPcm: pcm = audio; break;
    case kWaveFormatALaw: ok = media::pcm::convert(audio, media::pcm::Encoding::ALaw, false, f.channels, f.rate, &decoded); break;
    case kWaveFormatMuLaw: ok = media::pcm::convert(audio, media::pcm::Encoding::ULaw, false, f.channels, f.rate, &decoded); break;
    case kWaveFormatImaAdpcm: ok = media::pcm::decode_ima_adpcm(audio, f.channels, f.block_align, f.rate, &decoded); break;
    case kWaveFormatAdpcm: ok = media::pcm::decode_ms_adpcm(audio, f.channels, f.block_align, f.rate, ConstByteView(f.extra, f.extra_size), &decoded); break;
    default: ok = false; break;
  }
  if (f.tag != kWaveFormatPcm && ok) pcm = decoded.bytes();
  // (a wave that does not decode - a damaged ADPCM block - is not heard, but still confirmed: the server goes on with the next)
  if (ok && !pcm.empty()) {
    if (!stream_ || stream_rate_ != f.rate || stream_channels_ != f.channels || stream_bits_ != bits) {
      close_stream();
      audio::StreamFormat format;
      format.sample_rate = f.rate;
      format.channels = static_cast<uint8_t>(f.channels);
      format.type = bits == 8 ? audio::SampleType::U8 : audio::SampleType::S16;
      stream_ = mixer_.open_stream(format, kRingBytes);
      if (stream_) {
        stream_->set_label("Remote Desktop");
        stream_rate_ = f.rate;
        stream_channels_ = f.channels;
        stream_bits_ = bits;
        apply_volume();
      }
    }
    if (stream_) {
      const uint32_t frame = f.channels * (bits / 8u);
      const uint32_t taken = stream_->write(pcm);   // (a ring that is full - a server far ahead of the sound - drops the rest)
      frames_ += taken / frame;
      ++waves_;
    }
  }
  // SNDWAV_CONFIRM (2.2.3.8): the time stamp moved on by the time the wave spent here and the sound queued before it is heard, and the block.
  uint64_t latency = host_.channel_now_ms() - arrived_ms + uint64_t{audio::AudioMixer::kTargetDelayFrames} * 1000 / hardware::kAudioSampleRate;
  if (stream_) {
    const uint64_t per_second = uint64_t{stream_rate_} * stream_channels_ * (stream_bits_ / 8u);
    if (per_second) latency += uint64_t{stream_->queued_bytes()} * 1000 / per_second;
  }
  const uint16_t confirmed = static_cast<uint16_t>(time_stamp + latency);
  const uint8_t confirm[] = {static_cast<uint8_t>(confirmed), static_cast<uint8_t>(confirmed >> 8), block, 0};
  return send(kWaveConfirm, ConstByteView(confirm, sizeof confirm));
}

}  // namespace network::remote::rdp
