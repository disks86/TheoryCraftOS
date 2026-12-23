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

// The display side of HD audio (docs/Hardware/Intel/DisplayLegacy.md section 12.25): per platform family the enable and disable
// sequences that tell the codec a sink is present, carry its ELD, and set the audio clock recovery of AUD_CONFIG.
//   - G4x: one audio function; the ELD goes into the hardware buffer (G4X_AUD_CNTL_ST, G4X_HDMIW_HDMIEDID).
//   - Ibex Peak, Cougar/Panther Point, Valleyview/Cherryview: AUD_CFG per pipe, the ELD-valid bit of the port in AUD_CNTL_ST2. The ELD
//     itself is handed to the HD-audio driver directly (no source describes the hardware buffer write for these parts: section 19).
//   - Haswell, Broadwell: per transcoder A to C; presence detect (output enable), ELD valid, AUD_CFG with the hardware Maud/Naud for DP
//     and, for HDMI, the pixel clock index and the N value of the tables (IntelDisplayLegacyAudioTables.hpp) for the sample rate the
//     audio driver reports; the Broadwell PRM hardware ELD buffer (HSW_AUD_DIP_ELD_CTRL, HSW_AUD_EDID_DATA) when an ELD is given.
// The port's own audio enable bit (HDMI bit 6, DP bit 6) is set by the port sequences (IntelDisplayLegacyHdmi, IntelDisplayLegacyDpPort).
// The audio CDCLK minimum is part of the CDCLK choice. Used under the mode-set lock, one thread at a time.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyIo.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::intel_display_legacy {

enum class AudioSink : uint8_t { Hdmi, DisplayPort };

// The register family of section 12.25.
enum class AudioLayout : uint8_t { None, G4x, Ibx, Cpt, Vlv, Hsw };
[[nodiscard]] AudioLayout audio_layout(const Chip& chip);

// AUD_CONFIG bits 19:16 for an HDMI pixel clock (kHz): the table index of an exact match, index 1 otherwise; on these generations
// every clock above 148500 kHz also takes index 1.
[[nodiscard]] uint8_t audio_pixel_clock_index(uint32_t pixel_clock_khz);
// The HDMI N for a TMDS clock (kHz), pipe depth (24, 30, 36 bpp) and sample rate (Hz); empty when the tables have none (the hardware
// then chooses N from the pixel clock index).
[[nodiscard]] Optional<uint32_t> audio_hdmi_n(uint32_t tmds_khz, uint32_t bpp, uint32_t sample_rate_hz);

// Haswell/Broadwell: the AUD_CONFIG value for an enable, from the value read (`current`): DP: bit 29, N fields, bit 28 and the index
// cleared then bit 29 set; HDMI: bits 29, 28 and the index cleared, the index set, and when `n` is given the N fields with bit 28.
[[nodiscard]] uint32_t audio_config_enable_value(uint32_t current, AudioSink sink, uint8_t pixel_clock_index, const Optional<uint32_t>& n);
// The AUD_CONFIG value for a disable: bit 29 and the N fields cleared, bit 28 set, bit 29 set again for DP.
[[nodiscard]] uint32_t audio_config_disable_value(uint32_t current, AudioSink sink);

struct AudioEnable {
  uint8_t pipe = 0;                // the CPU pipe feeding the port (vblank waits; AUD_CFG on IBX/CPT/VLV)
  uint8_t transcoder = 0;          // Haswell/Broadwell: the transcoder, A to C (kTranscoderEdp has no audio)
  uint8_t port = 1;                // IBX/CPT/VLV: the digital port, 1 = B, 2 = C, 3 = D (port A has no audio)
  AudioSink sink = AudioSink::Hdmi;
  uint32_t pixel_clock_khz = 0;    // HDMI: the mode clock (pixel clock index)
  uint32_t pipe_bpp = 24;          // HDMI: 24, 30 or 36 (the TMDS clock is pixel_clock_khz * pipe_bpp / 24)
  uint32_t sample_rate_hz = 0;     // Haswell/Broadwell HDMI: the stream's rate when the audio driver has told it (0: unknown)
  ConstByteView eld{};             // G4x: required; Haswell/Broadwell: written to the hardware ELD buffer when not empty
};

class IntelDisplayLegacyAudio {
 public:
  explicit IntelDisplayLegacyAudio(const DisplayIo& io) : io_(io), layout_(audio_layout(io.chip())) {}
  IntelDisplayLegacyAudio(const IntelDisplayLegacyAudio&) = delete;
  IntelDisplayLegacyAudio& operator=(const IntelDisplayLegacyAudio&) = delete;

  AudioLayout layout() const { return layout_; }

  // After the port is running. WrongPlatform without audio; InvalidArgument for a pipe, transcoder or port without audio, an HDMI sink
  // without a pixel clock or with a depth other than 24/30/36 bpp, a G4x enable without an ELD, or an ELD longer than the hardware
  // buffer (nothing written: a cut ELD would describe capabilities it no longer carries); Timeout when the pipe has no vblank. An ELD
  // that does not end on a dword boundary is padded with zeros.
  [[nodiscard]] DisplayStatus enable(const AudioEnable& settings);
  // Before the port goes off (the pipe still runs; `pipe_running` false skips the vblank waits).
  [[nodiscard]] DisplayStatus disable(const AudioEnable& settings, bool pipe_running = true);
  // Haswell/Broadwell HDMI: the audio driver reports a new sample rate; AUD_CFG gets the N of the table (or the hardware N) again.
  // WrongPlatform elsewhere, InvalidArgument for a DP sink (DP uses the hardware Maud/Naud).
  [[nodiscard]] DisplayStatus update_sample_rate(const AudioEnable& settings, uint32_t sample_rate_hz);
  // Haswell/Broadwell: reads the hardware ELD buffer of `transcoder` into `out` (whole dwords, at most the buffer size); returns the bytes
  // read in `count`.
  [[nodiscard]] DisplayStatus read_eld(uint8_t transcoder, ByteView out, uint32_t* count) const;

 private:
  [[nodiscard]] DisplayStatus check_target(const AudioEnable& s) const;
  [[nodiscard]] DisplayStatus check(const AudioEnable& s) const;
  void write_eld_g4x(ConstByteView eld);
  void write_eld_hsw(uint8_t transcoder, ConstByteView eld);
  [[nodiscard]] const reg::Reg& aud_cfg() const;
  [[nodiscard]] const reg::Reg& aud_cntl_st2() const;
  [[nodiscard]] uint32_t aud_cfg_index(const AudioEnable& s) const;
  [[nodiscard]] Optional<uint32_t> hdmi_n(const AudioEnable& s, uint32_t sample_rate_hz) const;

  const DisplayIo& io_;
  AudioLayout layout_;
};

}  // namespace hardware::intel_display_legacy
