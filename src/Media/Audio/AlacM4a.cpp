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

// Writes an M4A (MP4) file with one ALAC track: 'ftyp', 'mdat' with one ALAC packet per 4096-frame block, then 'moov'.
#include "Media/Audio/Alac.hpp"
#include "Media/AudioCodecs.hpp"
#include "ObjectContainer/List.hpp"

namespace media {

namespace {

void put16(ByteBuffer* b, uint32_t v) {
  (void)b->put8(static_cast<uint8_t>(v >> 8));
  (void)b->put8(static_cast<uint8_t>(v));
}
void put32(ByteBuffer* b, uint32_t v) {
  put16(b, v >> 16);
  put16(b, v & 0xFFFF);
}
uint64_t open_box(ByteBuffer* b, const char* type) {
  const uint64_t at = b->size();
  (void)b->put32(0);
  (void)b->put_tag(type);
  return at;
}
uint64_t open_full(ByteBuffer* b, const char* type, uint32_t version, uint32_t flags) {
  const uint64_t at = open_box(b, type);
  (void)b->put32(version << 24 | (flags & 0xFFFFFF));
  return at;
}
void close_box(ByteBuffer* b, uint64_t at) {
  const uint64_t size = b->size() - at;
  for (uint32_t i = 0; i < 4; ++i) (void)b->patch8(at + i, static_cast<uint8_t>(size >> (24 - 8 * i)));
}
void matrix(ByteBuffer* b) {
  static constexpr uint32_t kMatrix[9] = {0x00010000, 0, 0, 0, 0x00010000, 0, 0, 0, 0x40000000};
  for (uint32_t v : kMatrix) put32(b, v);
}

}  // namespace

bool encode_alac_m4a(const AudioData& audio, ByteBuffer* out) {
  if (audio.empty() || !out) return false;
  const uint32_t channels = audio.format().channels, rate = audio.format().sample_rate;
  const uint64_t frames = audio.frame_count();
  if ((channels != 1 && channels != 2) || rate == 0 || rate > 0xFFFF) return false;
  allocators::IAllocator& allocator = audio.allocator();
  AlacConfig config;
  config.frame_length = 4096;
  config.bit_depth = 16;
  config.channels = static_cast<uint8_t>(channels);
  config.sample_rate = rate;
  config.max_run = 255;
  config.max_frame_bytes = config.frame_length * channels * 2 + 64;
  config.avg_bitrate = rate * channels * 16;
  ByteBuffer cookie(allocator);
  if (!make_alac_config(config, &cookie) || cookie.size() != 24) return false;

  ByteBuffer mdat(allocator);
  List<uint32_t> sizes(allocator), durations(allocator);
  for (uint64_t start = 0; start < frames; start += config.frame_length) {
    const uint32_t n = static_cast<uint32_t>(frames - start < config.frame_length ? frames - start : config.frame_length);
    const uint64_t from = mdat.size();
    const ConstByteView pcm = audio.bytes().subview(start * channels * 2, uint64_t{n} * channels * 2);
    if (!encode_alac_frame(config, pcm, n, &mdat)) return false;
    const uint64_t size = mdat.size() - from;
    if (size == 0 || size > UINT32_MAX) return false;
    if (!sizes.push_back(static_cast<uint32_t>(size)) || !durations.push_back(n)) return false;
  }
  const uint32_t packets = static_cast<uint32_t>(sizes.count());
  const uint64_t duration_ms = frames * 1000 / rate;

  ByteBuffer file(allocator);
  // ftyp
  uint64_t ftyp = open_box(&file, "ftyp");
  (void)file.put_tag("M4A ");
  put32(&file, 0x200);
  (void)file.put_tag("M4A ");
  (void)file.put_tag("isom");
  (void)file.put_tag("iso2");
  close_box(&file, ftyp);
  const uint64_t mdat_body = file.size() + 8;
  put32(&file, static_cast<uint32_t>(8 + mdat.size()));
  (void)file.put_tag("mdat");
  if (!file.append(mdat.view())) return false;

  // moov
  uint64_t moov = open_box(&file, "moov");
  uint64_t mvhd = open_full(&file, "mvhd", 0, 0);
  put32(&file, 0);
  put32(&file, 0);
  put32(&file, 1000);
  put32(&file, static_cast<uint32_t>(duration_ms));
  put32(&file, 0x00010000);
  put16(&file, 0x0100);
  file.put_zeros(10);
  matrix(&file);
  file.put_zeros(24);
  put32(&file, 2);
  close_box(&file, mvhd);

  uint64_t trak = open_box(&file, "trak");
  uint64_t tkhd = open_full(&file, "tkhd", 0, 3);
  put32(&file, 0);
  put32(&file, 0);
  put32(&file, 1);
  put32(&file, 0);
  put32(&file, static_cast<uint32_t>(duration_ms));
  file.put_zeros(8);
  put16(&file, 0);
  put16(&file, 1);
  put16(&file, 0x0100);
  put16(&file, 0);
  matrix(&file);
  put32(&file, 0);
  put32(&file, 0);
  close_box(&file, tkhd);

  uint64_t mdia = open_box(&file, "mdia");
  uint64_t mdhd = open_full(&file, "mdhd", 0, 0);
  put32(&file, 0);
  put32(&file, 0);
  put32(&file, rate);
  put32(&file, static_cast<uint32_t>(frames));
  put16(&file, 0x55C4);
  put16(&file, 0);
  close_box(&file, mdhd);
  uint64_t hdlr = open_full(&file, "hdlr", 0, 0);
  put32(&file, 0);
  (void)file.put_tag("soun");
  file.put_zeros(12);
  (void)file.append(ConstByteView(reinterpret_cast<const uint8_t*>("SoundHandler"), 12));
  (void)file.put8(0);
  close_box(&file, hdlr);

  uint64_t minf = open_box(&file, "minf");
  uint64_t smhd = open_full(&file, "smhd", 0, 0);
  put16(&file, 0);
  put16(&file, 0);
  close_box(&file, smhd);
  uint64_t dinf = open_box(&file, "dinf");
  uint64_t dref = open_full(&file, "dref", 0, 0);
  put32(&file, 1);
  uint64_t url = open_full(&file, "url ", 0, 1);
  close_box(&file, url);
  close_box(&file, dref);
  close_box(&file, dinf);

  uint64_t stbl = open_box(&file, "stbl");
  uint64_t stsd = open_full(&file, "stsd", 0, 0);
  put32(&file, 1);
  uint64_t entry = open_box(&file, "alac");
  file.put_zeros(6);
  put16(&file, 1);
  file.put_zeros(8);
  put16(&file, channels);
  put16(&file, 16);
  put16(&file, 0);
  put16(&file, 0);
  put32(&file, rate << 16);
  uint64_t codec = open_full(&file, "alac", 0, 0);
  (void)file.append(cookie.view());
  close_box(&file, codec);
  close_box(&file, entry);
  close_box(&file, stsd);

  // stts: one run for each group of equal packet durations.
  uint64_t stts = open_full(&file, "stts", 0, 0);
  uint32_t runs = 0;
  for (uint32_t i = 0; i < packets;) {
    const uint32_t d = durations[i];
    uint32_t j = i + 1;
    while (j < packets && durations[j] == d) ++j;
    ++runs;
    i = j;
  }
  put32(&file, runs);
  for (uint32_t i = 0; i < packets;) {
    const uint32_t d = durations[i];
    uint32_t j = i + 1;
    while (j < packets && durations[j] == d) ++j;
    put32(&file, j - i);
    put32(&file, d);
    i = j;
  }
  close_box(&file, stts);

  uint64_t stsc = open_full(&file, "stsc", 0, 0);
  put32(&file, 1);
  put32(&file, 1);
  put32(&file, 1);
  put32(&file, 1);
  close_box(&file, stsc);

  uint64_t stsz = open_full(&file, "stsz", 0, 0);
  put32(&file, 0);
  put32(&file, packets);
  for (const uint32_t size : sizes) put32(&file, size);
  close_box(&file, stsz);

  uint64_t stco = open_full(&file, "stco", 0, 0);
  put32(&file, packets);
  uint64_t offset = mdat_body;
  for (const uint32_t size : sizes) {
    if (offset > UINT32_MAX) return false;
    put32(&file, static_cast<uint32_t>(offset));
    offset += size;
  }
  close_box(&file, stco);
  close_box(&file, stbl);
  close_box(&file, minf);
  close_box(&file, mdia);
  close_box(&file, trak);
  close_box(&file, moov);
  return out->append(file.view());
}

}  // namespace media
