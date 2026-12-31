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

// Ogg Speex (RFC 5574): narrowband (8 kHz), wideband (16 kHz) and ultra-wideband (32 kHz), mono or stereo. The codec is the
// fixed-point reference implementation of libspeex (BSD-3-Clause) ported in Media/Audio/Speex: each encoder or decoder state
// has its own bump arena, so creation and destruction need no shared state. The Ogg headers and granule positions follow
// the Speex mapping: an 80-byte header, a Vorbis-comment packet, then audio packets. Decoding trims the output to the last
// page's granule position; encoding writes one packet per page at quality 8.
#include "Media/Audio/Speex/speex.h"
#include "Media/Audio/Speex/speex_bits.h"
#include "Media/Audio/Speex/speex_callbacks.h"
#include "Media/Audio/Speex/speex_stereo.h"
#include "Media/Audio/Speex/speex_arena.h"
#include "Media/AudioCodecs.hpp"
#include "Media/OggWriter.hpp"
#include "Utility/AllocatedView.hpp"
#include "Utility/ByteBuffer.hpp"

namespace media {
namespace {

constexpr uint64_t kArenaBytes = 256 * 1024;
constexpr uint64_t kBitsBytes = 8192;
constexpr uint32_t kSerial = 0x54435350u;  // "TCSP"

uint32_t le32(const uint8_t* p) { return p[0] | (uint32_t{p[1]} << 8) | (uint32_t{p[2]} << 16) | (uint32_t{p[3]} << 24); }
uint32_t nominalFrameSize(uint32_t mode) { return mode == 0 ? 160 : mode == 1 ? 320 : 640; }

struct OggPage {
  uint64_t header_size = 0, body_size = 0;
  int64_t granule = -1;
  uint32_t serial = 0;
  uint8_t flags = 0, segments = 0;
  uint8_t lacing[255] = {};
  uint64_t size() const { return header_size + body_size; }
};

// Reads one Ogg page header and validates that its whole body is inside `data`.
bool read_page(ConstByteView data, uint64_t pos, OggPage* page) {
  if (pos > data.size() || data.size() - pos < 27) return false;
  const uint8_t* p = data.data() + pos;
  if (p[0] != 'O' || p[1] != 'g' || p[2] != 'g' || p[3] != 'S' || p[4] != 0) return false;
  page->flags = p[5];
  const uint64_t g = le32(p + 6) | (uint64_t{le32(p + 10)} << 32);
  page->granule = g == 0xFFFFFFFFFFFFFFFFull ? -1 : static_cast<int64_t>(g);
  page->serial = le32(p + 14);
  page->segments = p[26];
  page->header_size = 27u + page->segments;
  if (data.size() - pos < page->header_size) return false;
  uint64_t body = 0;
  for (uint32_t i = 0; i < page->segments; ++i) {
    page->lacing[i] = p[27 + i];
    body += page->lacing[i];
  }
  page->body_size = body;
  return page->size() <= data.size() - pos;
}

struct SpeexHeader {
  uint32_t rate = 0, mode = 0, channels = 0, frame_size = 0, frames_per_packet = 0, extra_headers = 0;
};

bool parse_header(ConstByteView p, SpeexHeader* h) {
  if (p.size() < 80) return false;
  static const char kMagic[8] = {'S', 'p', 'e', 'e', 'x', ' ', ' ', ' '};
  for (int i = 0; i < 8; ++i)
    if (p[i] != static_cast<uint8_t>(kMagic[i])) return false;
  const uint8_t* b = p.data();
  if (le32(b + 28) != 0 && le32(b + 28) != 1) return false;   // version id 0 (draft) or 1
  if (le32(b + 32) < 80) return false;
  h->rate = le32(b + 36);
  h->mode = le32(b + 40);
  h->channels = le32(b + 48);
  h->frame_size = le32(b + 56);
  h->frames_per_packet = le32(b + 64);
  h->extra_headers = le32(b + 68);
  if (h->rate < 1000 || h->rate > 192000 || h->mode > 2) return false;
  if (h->channels != 1 && h->channels != 2) return false;
  if (h->frame_size != nominalFrameSize(h->mode)) return false;
  if (h->frames_per_packet < 1 || h->frames_per_packet > 10) return false;
  if (h->extra_headers > 16) return false;
  return true;
}

// One encoder or decoder state plus the memory the reference implementation allocates during init.
class SpeexState {
 public:
  explicit SpeexState(allocators::IAllocator& allocator) : allocator_(allocator) {}
  ~SpeexState() { release_view(allocator_, arena_); }
  SpeexState(const SpeexState&) = delete;
  SpeexState& operator=(const SpeexState&) = delete;

  bool allocate() {
    arena_ = allocate_view<uint8_t>(allocator_, kArenaBytes, 16);
    if (arena_.empty()) return false;
    arena_state_ = SpeexArena{arena_.data(), static_cast<uint32_t>(arena_.size()), 0};
    return true;
  }
  SpeexArena* arena() { return &arena_state_; }

 private:
  allocators::IAllocator& allocator_;
  ArrayView<uint8_t> arena_;
  SpeexArena arena_state_{};
};

bool output_too_large(uint64_t frames, uint32_t channels) {
  return frames > (uint64_t{1} << 31) / channels;
}

}  // namespace

bool decode_speex(ConstByteView data, AudioData* out) {
  if (!out) return false;
  out->clear();
  allocators::IAllocator& allocator = out->allocator();

  struct Decoder {
    SpeexState state;
    ByteBuffer bits_buffer;
    SpeexBits bits{};
    SpeexStereoState stereo{};
    void* decoder = nullptr;
    uint32_t mode = 0, frame_size = 640, channels = 2;
    bool stereo_mode = false;
    explicit Decoder(allocators::IAllocator& a) : state(a), bits_buffer(a) {}
  } d(allocator);

  ByteBuffer partial(allocator), pcm(allocator);
  SpeexHeader header;
  uint32_t header_packets = 0;
  int64_t last_granule = -1;
  bool header_ready = false, have_serial = false, any_audio = false;
  uint32_t serial = 0;
  uint64_t pos = 0;

  auto init_decoder = [&]() -> bool {
    if (!d.state.allocate()) [[unlikely]] return false;
    const SpeexMode* mode = speex_lib_get_mode(static_cast<int>(header.mode));
    d.decoder = speex_decoder_init_arena(mode, d.state.arena());
    if (!d.decoder) [[unlikely]] return false;
    int enh = 1, rate = static_cast<int>(header.rate);
    (void)speex_decoder_ctl(d.decoder, SPEEX_SET_ENH, &enh);
    (void)speex_decoder_ctl(d.decoder, SPEEX_SET_SAMPLING_RATE, &rate);
    d.mode = header.mode;
    d.frame_size = nominalFrameSize(header.mode);
    d.channels = header.channels;
    d.stereo_mode = header.channels == 2;
    speex_stereo_state_reset(&d.stereo);
    if (d.stereo_mode) {
      SpeexCallback callback{};
      callback.callback_id = SPEEX_INBAND_STEREO;
      callback.func = speex_std_stereo_request_handler;
      callback.data = &d.stereo;
      (void)speex_decoder_ctl(d.decoder, SPEEX_SET_HANDLER, &callback);
    }
    if (!d.bits_buffer.put_zeros(kBitsBytes)) [[unlikely]] return false;
    speex_bits_init_buffer(&d.bits, d.bits_buffer.writable_view().data(), static_cast<int>(kBitsBytes));
    header_ready = true;
    return true;
  };

  auto decode_packet = [&](ConstByteView packet) -> bool {
    if (packet.empty() || packet.size() > kBitsBytes) return true;
    speex_bits_read_from(&d.bits, reinterpret_cast<const char*>(packet.data()), static_cast<int>(packet.size()));
    int16_t frame[640 * 2];
    for (uint32_t f = 0; f < header.frames_per_packet; ++f) {
      if (speex_bits_remaining(&d.bits) <= 0) break;
      const int result = speex_decode_int(d.decoder, &d.bits, frame);
      if (result != 0) break;
      if (d.stereo_mode) speex_decode_stereo_int(frame, static_cast<int>(d.frame_size), &d.stereo);
      const uint64_t bytes = uint64_t{d.frame_size} * d.channels * 2;
      const uint64_t current_frames = pcm.size() / (uint64_t{d.channels} * 2);
      if (output_too_large(current_frames + d.frame_size, d.channels)) [[unlikely]] return false;
      if (!pcm.append(ConstByteView(reinterpret_cast<const uint8_t*>(frame), bytes))) [[unlikely]] return false;
      any_audio = true;
    }
    return true;
  };

  OggPage page;
  while (read_page(data, pos, &page)) {
    const uint64_t next = pos + page.size();
    if (!have_serial) {
      if (!(page.flags & 2)) return false;   // the first page must begin a stream
      serial = page.serial;
      have_serial = true;
    }
    if (page.serial != serial) {
      pos = next;
      continue;
    }
    uint64_t at = pos + page.header_size;
    for (uint32_t s = 0; s < page.segments; ++s) {
      const uint32_t len = page.lacing[s];
      if (len > (1u << 20) || partial.size() > (1u << 20) - len) [[unlikely]] return false;
      if (len && !partial.append(data.subview(at, len))) [[unlikely]] return false;
      at += len;
      if (len < 255) {
        const ConstByteView packet = partial.view();
        if (header_packets == 0) {
          if (!parse_header(packet, &header) || !init_decoder()) [[unlikely]] return false;
          ++header_packets;
        } else if (header_packets < 2 + header.extra_headers) {
          ++header_packets;
        } else {
          if (header_ready && !decode_packet(packet)) [[unlikely]] return false;
          ++header_packets;
        }
        partial.clear();
      }
    }
    if (page.granule >= 0) last_granule = page.granule;
    pos = next;
    if (page.flags & 4) break;
  }
  if (!have_serial || !header_ready || !any_audio || pcm.size() == 0) return false;
  const uint64_t frame_bytes = uint64_t{header.channels} * 2;
  uint64_t frames = pcm.size() / frame_bytes;
  if (last_granule > 0 && static_cast<uint64_t>(last_granule) < frames) frames = static_cast<uint64_t>(last_granule);
  if (frames == 0 || output_too_large(frames, header.channels)) return false;
  audio::StreamFormat format;
  format.sample_rate = header.rate;
  format.channels = static_cast<uint8_t>(header.channels);
  format.type = audio::SampleType::S16;
  if (!out->create(format, frames)) [[unlikely]] return false;
  return out->samples().copy_from(pcm.view().subview(0, frames * frame_bytes).cast<const int16_t>());
}

bool encode_speex(const AudioData& audio, ByteBuffer* out) {
  if (!out) return false;
  out->clear();
  auto fail = [&]() {
    out->clear();
    return false;
  };
  if (audio.empty() || audio.frame_count() == 0 || audio.format().channels < 1 || audio.format().channels > 2) return fail();
  const uint32_t rate = audio.format().sample_rate;
  const uint32_t channels = audio.format().channels;
  if (rate < 1000 || rate > 192000) return fail();
  const uint32_t mode = rate <= 8000 ? 0 : rate <= 16000 ? 1 : 2;
  const uint32_t target_rate = mode == 0 ? 8000 : mode == 1 ? 16000 : 32000;
  const uint32_t frame_size = nominalFrameSize(mode);
  uint64_t total_out = audio.frame_count();
  if (rate != target_rate) total_out = (audio.frame_count() * target_rate + rate / 2) / rate;
  if (total_out == 0 || total_out > (uint64_t{1} << 31)) return fail();
  const uint64_t frame_count = (total_out + frame_size - 1) / frame_size;
  if (frame_count > (uint64_t{1} << 28)) return fail();

  SpeexState state(out->allocator());
  if (!state.allocate()) return fail();
  const SpeexMode* speex_mode = speex_lib_get_mode(static_cast<int>(mode));
  void* encoder = speex_encoder_init_arena(speex_mode, state.arena());
  if (!encoder) return fail();
  int quality = 8, complexity = 3, sampling_rate = static_cast<int>(target_rate);
  (void)speex_encoder_ctl(encoder, SPEEX_SET_QUALITY, &quality);
  (void)speex_encoder_ctl(encoder, SPEEX_SET_COMPLEXITY, &complexity);
  (void)speex_encoder_ctl(encoder, SPEEX_SET_SAMPLING_RATE, &sampling_rate);

  ByteBuffer bits_buffer(out->allocator());
  if (!bits_buffer.put_zeros(kBitsBytes)) return fail();
  SpeexBits bits;
  speex_bits_init_buffer(&bits, bits_buffer.writable_view().data(), static_cast<int>(kBitsBytes));

  ByteBuffer header(out->allocator()), comment(out->allocator());
  char version[20] = {};
  static const char kVersion[] = "TheoryCraftOS";
  for (uint32_t i = 0; i < sizeof kVersion - 1; ++i) version[i] = kVersion[i];
  if (!header.append(ConstByteView(reinterpret_cast<const uint8_t*>("Speex   "), 8)) ||
      !header.append(ConstByteView(reinterpret_cast<const uint8_t*>(version), sizeof version)) || !header.put32(1) || !header.put32(80) ||
      !header.put32(target_rate) || !header.put32(mode) || !header.put32(4) || !header.put32(channels) || !header.put32(0xFFFFFFFFu) ||
      !header.put32(frame_size) || !header.put32(0) || !header.put32(1) || !header.put32(0) || !header.put32(0) || !header.put32(0))
    return fail();
  static const char kVendor[] = "TheoryCraftOS";
  if (!comment.put32(sizeof kVendor - 1) || !comment.append(ConstByteView(reinterpret_cast<const uint8_t*>(kVendor), sizeof kVendor - 1)) ||
      !comment.put32(0))
    return fail();

  uint32_t sequence = 0;
  {
    const ConstByteView packet = header.view();
    if (!ogg::page(out, ogg::kFirst, 0, kSerial, sequence++, &packet, 1)) return fail();
    const ConstByteView tags = comment.view();
    if (!ogg::page(out, 0, 0, kSerial, sequence++, &tags, 1)) return fail();
  }

  const ArrayView<int16_t> samples = audio.samples();
  const uint32_t source_channels = channels;
  auto sample_at = [&](uint32_t channel, uint64_t index) -> int16_t {
    if (rate == target_rate) {
      if (index >= audio.frame_count()) return 0;
      return samples[index * source_channels + channel];
    }
    const uint64_t num = index * rate;
    const uint64_t i0 = num / target_rate;
    if (i0 >= audio.frame_count()) return 0;
    const uint64_t frac = num % target_rate;
    const uint64_t i1 = i0 + 1 < audio.frame_count() ? i0 + 1 : i0;
    const int64_t a = samples[i0 * source_channels + channel];
    const int64_t b = samples[i1 * source_channels + channel];
    const int64_t value = (a * static_cast<int64_t>(target_rate - frac) + b * static_cast<int64_t>(frac) +
                           (a < 0 ? -static_cast<int64_t>(target_rate / 2) : static_cast<int64_t>(target_rate / 2))) /
                          static_cast<int64_t>(target_rate);
    return static_cast<int16_t>(value);
  };

  int16_t frame[640 * 2];
  char packet_bytes[8192];
  for (uint64_t f = 0; f < frame_count; ++f) {
    const uint64_t base = f * frame_size;
    for (uint32_t i = 0; i < frame_size; ++i) {
      const uint64_t pos = base + i;
      if (channels == 1) {
        frame[i] = pos < total_out ? sample_at(0, pos) : 0;
      } else {
        frame[2 * i] = pos < total_out ? sample_at(0, pos) : 0;
        frame[2 * i + 1] = pos < total_out ? sample_at(1, pos) : 0;
      }
    }
    speex_bits_reset(&bits);
    if (channels == 2) speex_encode_stereo_int(frame, static_cast<int>(frame_size), &bits);
    if (speex_encode_int(encoder, frame, &bits) <= 0) return fail();
    speex_bits_insert_terminator(&bits);
    const int bytes = speex_bits_write(&bits, packet_bytes, static_cast<int>(sizeof packet_bytes));
    if (bytes <= 0 || bytes > static_cast<int>(sizeof packet_bytes)) return fail();
    const bool last = f + 1 == frame_count;
    uint64_t granule = base + frame_size;
    if (granule > total_out) granule = total_out;
    const ConstByteView packet(reinterpret_cast<const uint8_t*>(packet_bytes), static_cast<uint64_t>(bytes));
    if (!ogg::page(out, last ? ogg::kLast : 0, static_cast<int64_t>(granule), kSerial, sequence++, &packet, 1)) return fail();
  }
  return true;
}

}  // namespace media
