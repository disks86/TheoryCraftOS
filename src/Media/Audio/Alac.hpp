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

// Apple Lossless Audio Codec (ALAC), clean-room implementation of the open Apache-2.0 format.
// One frame is one ALAC packet (all samples of one channel element or channel pair). The
// ALACSpecificConfig magic cookie is the 24-byte big-endian structure that CAF and MP4 store.
#pragma once
#include "Utility/ByteBuffer.hpp"

namespace media {

struct AlacConfig {
  uint32_t frame_length = 4096;
  uint8_t compatible_version = 0;
  uint8_t bit_depth = 16;
  uint8_t pb = 40;
  uint8_t mb = 10;
  uint8_t kb = 14;
  uint8_t channels = 2;
  uint16_t max_run = 255;
  uint32_t max_frame_bytes = 0;
  uint32_t avg_bitrate = 0;
  uint32_t sample_rate = 0;
};

// Reads the 24-byte ALACSpecificConfig at the start of `cookie` (larger cookies may carry a
// channel layout after it). False if the cookie is too short, `out` is null or a field is invalid.
bool parse_alac_config(ConstByteView cookie, AlacConfig* out);
// Appends the 24-byte ALACSpecificConfig to `out`. False if the config is invalid or memory ran out.
bool make_alac_config(const AlacConfig& config, ByteBuffer* out);

// Decodes one ALAC packet into interleaved 16-bit samples. `max_frames` is the capacity in frames
// (the buffer must hold max_frames * config.channels samples). Returns the decoded frame count, or
// 0 if the packet is damaged or the capacity is too small. 20-bit, 24-bit and 32-bit sources are
// converted to 16 bits.
uint32_t decode_alac_frame(const AlacConfig& config, ConstByteView packet, int16_t* out, uint32_t max_frames);

// Appends one complete standard ALAC packet for interleaved 16-bit mono or stereo PCM. The config
// must describe 16-bit 1- or 2-channel audio and `frames` must be 1 .. frame_length. The packet
// uses ALAC's uncompressed (escape) element, so every ALAC decoder reads it and this codec's
// decoder returns the input unchanged. False if the arguments are invalid or memory ran out.
bool encode_alac_frame(const AlacConfig& config, ConstByteView interleaved_pcm, uint32_t frames, ByteBuffer* out);

}  // namespace media
