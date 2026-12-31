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

#include "Media/Audio/Caf.hpp"

#include "Media/Audio/Alac.hpp"
#include "Media/Audio/Pcm.hpp"

namespace media {

namespace {

uint32_t be32(ConstByteView v, uint64_t at) {
  return (uint32_t{v[at]} << 24) | (uint32_t{v[at + 1]} << 16) | (uint32_t{v[at + 2]} << 8) | v[at + 3];
}
uint64_t be64(ConstByteView v, uint64_t at) {
  return (uint64_t{be32(v, at)} << 32) | be32(v, at + 4);
}
bool tag_is(ConstByteView v, uint64_t at, const char* tag) {
  for (int i = 0; i < 4; ++i)
    if (v[at + i] != static_cast<uint8_t>(tag[i])) return false;
  return true;
}
void put_be32(ByteBuffer* b, uint32_t v) {
  (void)b->put8(static_cast<uint8_t>(v >> 24));
  (void)b->put8(static_cast<uint8_t>(v >> 16));
  (void)b->put8(static_cast<uint8_t>(v >> 8));
  (void)b->put8(static_cast<uint8_t>(v));
}
void put_be64(ByteBuffer* b, uint64_t v) {
  put_be32(b, static_cast<uint32_t>(v >> 32));
  put_be32(b, static_cast<uint32_t>(v));
}

// Reads a CAF variable-length integer: seven bits per byte, high bit means another byte follows.
bool read_varint(ConstByteView d, uint64_t* at, uint64_t end, uint64_t* out) {
  uint64_t v = 0;
  for (int i = 0; i < 10; ++i) {
    if (*at >= end) return false;
    const uint8_t b = d[(*at)++];
    if (v > (UINT64_MAX >> 7)) return false;
    v = (v << 7) | (b & 0x7F);
    if (!(b & 0x80)) {
      *out = v;
      return true;
    }
  }
  return false;
}

// The 24-byte ALACSpecificConfig inside a CAF kuki chunk (which commonly holds frma and alac atoms).
bool caf_alac_config(ConstByteView kuki, AlacConfig* out) {
  uint64_t p = 0;
  while (p + 12 <= kuki.size()) {
    const uint32_t size = be32(kuki, p);
    if (size < 12 || p + size > kuki.size()) break;
    if (tag_is(kuki, p + 4, "alac") && size >= 36 && parse_alac_config(kuki.subview(p + 12, 24), out)) return true;
    p += size;
  }
  if (kuki.size() >= 24 && parse_alac_config(kuki.first(24), out)) return true;
  if (kuki.size() >= 48 && parse_alac_config(kuki.subview(24, 24), out)) return true;
  return false;
}

}  // namespace

bool looks_like_caf(ConstByteView data) {
  return data.size() >= 8 && tag_is(data, 0, "caff") && data[4] == 0 && data[5] == 1 && data[6] == 0 && data[7] == 0;
}

bool decode_caf(ConstByteView data, AudioData* out) {
  out->clear();
  if (!looks_like_caf(data)) return false;

  uint64_t p = 8;
  bool have_desc = false, have_data = false;
  ConstByteView desc, kuki, pakt, sound;
  while (p + 12 <= data.size()) {
    const int64_t signed_size = static_cast<int64_t>(be64(data, p + 4));
    const uint64_t body = p + 12;
    const uint64_t available = data.size() - body;
    uint64_t length = 0;
    if (signed_size == -1) {
      length = available;
    } else if (signed_size < 0) {
      return false;
    } else {
      length = static_cast<uint64_t>(signed_size);
      if (length > available) length = available;  // (a cut-off file: decode the whole frames that are there)
    }
    const ConstByteView chunk = data.subview(body, length);
    if (tag_is(data, p, "desc")) {
      if (length < 32) return false;
      desc = chunk;
      have_desc = true;
    } else if (tag_is(data, p, "kuki")) {
      kuki = chunk;
    } else if (tag_is(data, p, "pakt")) {
      pakt = chunk;
    } else if (tag_is(data, p, "data")) {
      if (length < 4) return false;
      sound = chunk.subview(4);  // (the first four bytes are the edit count)
      have_data = true;
      if (signed_size == -1) break;
    }
    if (signed_size == -1) break;
    p = body + length;
  }
  if (!have_desc || !have_data || sound.empty()) return false;

  const uint32_t flags = be32(desc, 12);
  const uint32_t bytes_per_packet = be32(desc, 16), frames_per_packet = be32(desc, 20);
  const uint32_t channels = be32(desc, 24), bits = be32(desc, 28);
  double rate_double = 0;
  const uint64_t rate_bits = be64(desc, 0);
  __builtin_memcpy(&rate_double, &rate_bits, 8);
  if (!(rate_double >= 4000.0 && rate_double <= 192000.0)) return false;
  const uint32_t rate = static_cast<uint32_t>(rate_double + 0.5);
  if (rate == 0) return false;

  if (tag_is(desc, 8, "lpcm")) {
    if (channels == 0 || channels > 64 || bytes_per_packet == 0 || frames_per_packet != 1) return false;
    const bool is_float = (flags & 1) != 0;
    const bool little = (flags & 2) != 0;
    const bool non_interleaved = (flags & 32) != 0;
    if (non_interleaved) return false;
    pcm::Encoding encoding = pcm::Encoding::S16;
    if (is_float) {
      if (bits == 32) encoding = pcm::Encoding::F32;
      else if (bits == 64) encoding = pcm::Encoding::F64;
      else return false;
    } else if (bits == 8) {
      encoding = pcm::Encoding::S8;
    } else if (bits == 16) {
      encoding = pcm::Encoding::S16;
    } else if (bits == 24) {
      encoding = pcm::Encoding::S24;
    } else if (bits == 32) {
      encoding = pcm::Encoding::S32;
    } else {
      return false;
    }
    if (bytes_per_packet != channels * pcm::bytes_per_sample(encoding)) return false;
    return pcm::convert(sound, encoding, !little, channels, rate, out);
  }
  if (tag_is(desc, 8, "alaw") || tag_is(desc, 8, "ulaw")) {
    if (channels == 0 || channels > 64 || bytes_per_packet != channels || frames_per_packet != 1) return false;
    return pcm::convert(sound, tag_is(desc, 8, "alaw") ? pcm::Encoding::ALaw : pcm::Encoding::ULaw, false, channels, rate, out);
  }
  if (tag_is(desc, 8, "alac")) {
    AlacConfig config;
    if (!caf_alac_config(kuki, &config) || config.channels != channels) return false;
    if (config.sample_rate == 0) config.sample_rate = rate;
    if (channels < 1 || channels > 2) return false;  // (the editor and player keep one or two channels)
    if (pakt.size() < 24) return false;
    const uint64_t packet_count = be64(pakt, 0);
    const uint64_t valid_frames = be64(pakt, 8);
    const int32_t priming_signed = static_cast<int32_t>(be32(pakt, 16));
    if (priming_signed < 0 || packet_count == 0 || packet_count > (uint64_t{1} << 24)) return false;
    const uint32_t priming = static_cast<uint32_t>(priming_signed);
    allocators::IAllocator& allocator = out->allocator();
    ByteBuffer pcm_bytes(allocator);
    ArrayView<int16_t> decoded = allocate_view<int16_t>(allocator, uint64_t{config.frame_length} * channels);
    if (decoded.empty()) return false;
    uint64_t at = 24, sound_at = 0;
    uint64_t total = 0;
    bool ok = true;
    for (uint64_t i = 0; i < packet_count && ok; ++i) {
      uint64_t packet_size = 0;
      if (!read_varint(pakt, &at, pakt.size(), &packet_size)) { ok = false; break; }
      if (frames_per_packet == 0) {
        uint64_t packet_frames = 0;
        if (!read_varint(pakt, &at, pakt.size(), &packet_frames)) { ok = false; break; }
      }
      if (packet_size == 0 || packet_size > sound.size() - sound_at) { ok = false; break; }
      const uint32_t got = decode_alac_frame(config, sound.subview(sound_at, packet_size), decoded.data(), config.frame_length);
      sound_at += packet_size;
      if (got == 0) { ok = false; break; }
      const uint64_t samples = uint64_t{got} * channels;
      if (!pcm_bytes.append(ArrayView<const int16_t>(decoded.data(), samples).cast<const uint8_t>())) { ok = false; break; }
      total += got;
    }
    release_view(allocator, decoded);
    if (!ok || total == 0) return false;
    uint64_t frames = total;
    if (valid_frames != 0 && valid_frames < frames) frames = valid_frames;
    if (priming >= frames) return false;
    const uint64_t skip = priming;
    frames -= skip;
    audio::StreamFormat format;
    format.sample_rate = rate;
    format.channels = static_cast<uint8_t>(channels);
    format.type = audio::SampleType::S16;
    if (!out->create(format, frames)) return false;
    return out->samples().copy_from(pcm_bytes.view().subview(skip * channels * 2, frames * channels * 2).cast<const int16_t>());
  }
  return false;
}

bool encode_caf(const AudioData& audio, ByteBuffer* out) {
  if (audio.empty() || !out) return false;
  const uint32_t channels = audio.format().channels, rate = audio.format().sample_rate;
  if (channels != 1 && channels != 2) return false;
  const uint64_t bytes = audio.frame_count() * channels * 2;
  if (bytes > UINT64_MAX - 64) return false;
  bool ok = out->put_tag("caff") && out->put8(0) && out->put8(1) && out->put8(0) && out->put8(0);
  ok = ok && out->put_tag("desc");
  put_be64(out, 32);
  const uint64_t rate_bits = [&]() {
    uint64_t bits = 0;
    const double d = static_cast<double>(rate);
    __builtin_memcpy(&bits, &d, 8);
    return bits;
  }();
  put_be64(out, rate_bits);
  ok = ok && out->put_tag("lpcm");
  put_be32(out, 2);                       // little-endian integer PCM
  put_be32(out, channels * 2);            // bytes per packet
  put_be32(out, 1);                       // frames per packet
  put_be32(out, channels);
  put_be32(out, 16);
  ok = ok && out->put_tag("data");
  put_be64(out, 4 + bytes);
  put_be32(out, 0);                       // edit count
  for (int16_t s : audio.samples()) ok = ok && out->put16(static_cast<uint16_t>(s));
  return ok;
}

}  // namespace media
