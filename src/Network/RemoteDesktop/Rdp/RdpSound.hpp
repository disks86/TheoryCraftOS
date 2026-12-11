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

// The remote computer's sound, played here (MS-RDPEA, audio output), over the static channel "rdpsnd" or the dynamic channels
// "AUDIO_PLAYBACK_DVC" and "AUDIO_PLAYBACK_LOSSY_DVC" (the same PDUs; the answers go back the way the server's last PDU came).
//
// The server lists its formats (Server Audio Formats and Version); this end answers with those it can play (Client Audio Formats and
// Version, version 8): PCM at 8 and 16 bits, A-law, mu-law, IMA ADPCM and Microsoft ADPCM, mono or stereo, 4 to 192 kHz (Media/Audio/Pcm.hpp
// decodes them), and with a Quality Mode PDU (high quality) for a server of version 6 or later. Training is confirmed with the server's own
// time stamp and size. A wave comes as Wave Info and Wave PDUs (its first four bytes in the first), or as one Wave2 PDU; it is decoded and
// written to an audio::AudioStream of the mixer in the wave's format, and confirmed (Wave Confirm) with the block number and the server's time
// stamp moved on by the time it took here and the sound queued ahead of it, so that the server paces itself to what is heard. Volume sets the
// stream's volume and balance; Pitch is ignored, as MS-RDPEA 2.2.3.6 says a client must; Close lets the stream play out.
//
// AUDIO_PLAYBACK_LOSSY_DVC moves to the multitransport's lossy UDP tunnel when the server switches it there with Soft-Sync
// (Rdp/RdpMultitransport.hpp); messages whose pieces were lost there are dropped by the dynamic channels before they reach this.
// Not used: MS-RDPEA's own UDP transport (wDGramPort is 0), and with it the encrypted waves (SNDC_CRYPTKEY, SNDC_WAVEENCRYPT, SNDC_UDPWAVE).
#pragma once
#include "Network/RemoteDesktop/Rdp/RdpDynamicChannels.hpp"
#include "Utility/ByteStream.hpp"
#include "Utility/SharedPointer.hpp"

namespace audio {
class AudioMixer;
class AudioStream;
}  // namespace audio

namespace network::remote::rdp {

// One AUDIO_FORMAT (MS-RDPEA 2.2.2.1.1): the WAVEFORMATEX fields and up to kMaxExtra bytes of extra data.
struct SoundFormat {
  static constexpr uint32_t kMaxExtra = 64;
  uint16_t tag = 0, channels = 0;
  uint32_t rate = 0, bytes_per_second = 0;
  uint16_t block_align = 0, bits = 0;
  uint16_t extra_size = 0;
  uint8_t extra[kMaxExtra] = {};
};

// The formats this end can play (the WAVE_FORMAT_* tags).
constexpr uint16_t kWaveFormatPcm = 0x0001, kWaveFormatAdpcm = 0x0002, kWaveFormatALaw = 0x0006, kWaveFormatMuLaw = 0x0007, kWaveFormatImaAdpcm = 0x0011;
// Whether a format can be played here (and so is offered).
bool sound_format_playable(const SoundFormat& format);
// Reads an AUDIO_FORMAT; false if it is cut short or its extra data is longer than kMaxExtra.
bool read_sound_format(ByteReader& r, SoundFormat* out);
bool write_sound_format(ByteBuffer* out, const SoundFormat& format);

class RdpSound final : public IStaticChannel, public IDynamicChannelListener {
 public:
  static constexpr const char* kDvcName = "AUDIO_PLAYBACK_DVC";
  static constexpr const char* kLossyDvcName = "AUDIO_PLAYBACK_LOSSY_DVC";
  static constexpr uint16_t kVersion = 8;
  static constexpr uint32_t kMaxFormats = 64;
  static constexpr uint32_t kRingBytes = 384 * 1024;   // two seconds in the mixer's format
  // SNDPROLOG msgType values (2.2.1).
  enum : uint8_t {
    kClose = 0x01, kWave = 0x02, kSetVolume = 0x03, kSetPitch = 0x04, kWaveConfirm = 0x05, kTraining = 0x06, kFormats = 0x07, kCryptKey = 0x08,
    kWaveEncrypt = 0x09, kUdpWave = 0x0A, kUdpWaveLast = 0x0B, kQualityMode = 0x0C, kWave2 = 0x0D,
  };

  RdpSound(allocators::IAllocator& allocator, IChannelHost& host, audio::AudioMixer& mixer);
  ~RdpSound();
  RdpSound(const RdpSound&) = delete;
  RdpSound& operator=(const RdpSound&) = delete;

  // For the tests and the status: what was agreed and played.
  uint32_t format_count() const { return format_count_; }
  const SoundFormat* format(uint32_t index) const { return index < format_count_ ? &formats_[index] : nullptr; }
  uint16_t server_version() const { return server_version_; }
  uint64_t waves_played() const { return waves_; }
  uint64_t frames_written() const { return frames_; }
  uint32_t volume() const { return volume_; }   // the server's last Volume PDU (left in the low word, right in the high)

  // IStaticChannel ("rdpsnd")
  const char* channel_name() const override { return "rdpsnd"; }
  uint32_t channel_options() const override { return kChannelOptionInitialized | kChannelOptionEncryptRdp; }
  void channel_joined(uint16_t id) override { static_id_ = id; }
  bool channel_message(ConstByteView message) override;

  // IDynamicChannelListener (AUDIO_PLAYBACK_DVC, AUDIO_PLAYBACK_LOSSY_DVC)
  bool dvc_opened(DynamicChannels& channels, uint32_t channel_id) override;
  bool dvc_message(DynamicChannels& channels, uint32_t channel_id, ConstByteView message) override;
  void dvc_closed(DynamicChannels& channels, uint32_t channel_id) override;

 private:
  bool handle(ConstByteView message);
  bool handle_formats(ConstByteView body);
  bool handle_training(ConstByteView body);
  bool handle_wave_info(ConstByteView body, uint16_t body_size);
  bool handle_wave_data(ConstByteView message);
  bool handle_wave2(ConstByteView body);
  bool handle_volume(ConstByteView body);
  // Decodes and plays a wave in the client format `format_no`, then confirms it.
  bool play(uint16_t format_no, uint16_t time_stamp, uint8_t block, ConstByteView audio, uint64_t arrived_ms);
  bool send(uint8_t type, ConstByteView body);
  bool fail(const char* why);
  void apply_volume();
  void close_stream();

  allocators::IAllocator& allocator_;
  IChannelHost& host_;
  audio::AudioMixer& mixer_;
  SharedPointer<audio::AudioStream> stream_;
  uint16_t stream_rate_ = 0, stream_channels_ = 0, stream_bits_ = 0;
  uint16_t static_id_ = 0;
  // Where the answers go: the static channel, or the dynamic channel the last PDU came on.
  DynamicChannels* dynamic_ = nullptr;
  uint32_t dynamic_id_ = 0;
  bool via_dynamic_ = false;
  bool lossy_input_ = false;   // the message came on the lossy UDP tunnel: one that does not fit (a piece was lost) is dropped
  SoundFormat formats_[kMaxFormats];
  uint32_t format_count_ = 0;
  uint16_t server_version_ = 0;
  uint32_t volume_ = 0xFFFFFFFFu;
  // A Wave Info PDU waiting for its Wave PDU.
  bool wave_waiting_ = false;
  uint16_t wave_time_ = 0, wave_format_ = 0;
  uint8_t wave_block_ = 0;
  uint8_t wave_first_[4] = {};
  uint32_t wave_size_ = 0;
  uint64_t wave_arrived_ = 0;
  uint64_t waves_ = 0, frames_ = 0;
  ByteBuffer pcm_;   // a wave as the stream takes it
};

}  // namespace network::remote::rdp
