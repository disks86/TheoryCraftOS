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

// The HDMI audio block of RS600, RS690 and RS740 (docs/Hardware/AMD/R300.md 7.2 step 12, 7.7, 13 and 14.2). R300.md sends the block
// to DisplayCore, which does not describe it; it is the pre-DCE3 HDMI block that R600R700.md 12.3 describes (one block, HDMI0 at
// 0x7400, register fields in R600R700.Registers.md), and this class follows that section for the DCE2 form:
//
//   - the audio source status (R600_AUDIO_RATE_BPS_CHANNEL, R600_AUDIO_STATUS_BITS),
//   - the codec enable (AZ_HOT_PLUG_CONTROL AUDIO_ENABLED and the four pin bits) while the block drives a sink with audio,
//   - the audio clock (DCCG_AUDIO_DTOn phase 24000 * 100, module = pixel clock * 100, DTO_SELECT = the CRTC),
//   - clock regeneration (N and CTS of RadeonKmsCore's audio_acr) with ACR_SOURCE | ACR_AUTO_SEND,
//   - the VBI and audio packets, the IEC 60958 channel numbers and status bits,
//   - the AVI infoframe (from the mode, Hdmi::avi_infoframe) and the audio infoframe (from the source), the generic packets off,
//   - AV mute around the update, the block enable (HDMI0_CONTROL with the stream code and the encoder's own HDMI bit),
//   - the format-change interrupt reference and the update that follows a format change, and the shutdown of 7.7.
//
// HDMI0_AUDIO_PACKET_CONTROL also holds the format-change interrupt enable and acknowledge, which AmdR300Irq writes from the interrupt
// routine; every write of it from here goes through AmdR300Irq::update_hdmi_packet_control so that neither side loses the other's bits.
//
// Thread context. All calls are serialised by one lock; the IRQ reference is taken and dropped under it (lock order: this lock, then
// the AmdRadeonIrq counts, then the AmdR300Irq control lock).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/HdmiInfoframe.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Access.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Display.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Irq.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonIrq.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_r300 {

namespace audio_reg {
// Codec and source (R600R700.Registers.md).
inline constexpr uint32_t kAzHotPlugControl = 0x7300, kAudioEnabled = 1u << 31, kPinAudioEnabled = 0xFu << 24;
inline constexpr uint32_t kCodecBits = kAudioEnabled | kPinAudioEnabled;
inline constexpr uint32_t kAudioRateBpsChannel = 0x73C0, kAudioStatusBits = 0x73D8;
// Audio clock.
inline constexpr uint32_t kDccgAudioDto0Phase = 0x0514, kDccgAudioDto0Module = 0x0518;
inline constexpr uint32_t kDccgAudioDto1Phase = 0x0524, kDccgAudioDto1Module = 0x0528, kDccgAudioDtoSelect = 0x0534;
inline constexpr uint32_t kDtoPhase = 24000 * 100;
// HDMI0.
inline constexpr uint32_t kHdmi0Control = 0x7400, kHdmiEnable = 1u << 0, kHdmiStreamShift = 2, kHdmiErrorAck = 1u << 8;
inline constexpr uint32_t kHdmiStreamMask = 3u << kHdmiStreamShift;
inline constexpr uint32_t kHdmi0AudioPacketControl = 0x7408;
inline constexpr uint32_t kAudioSampleSend = 1u << 0, kAudioDelayEn1 = 1u << 4, kAudioPacketsPerLine3 = 3u << 16;
inline constexpr uint32_t kCsUpdate = 1u << 26;
inline constexpr uint32_t kPacketFields = 0x3u << 4 | 1u << 0 | 1u << 8 | 1u << 12 | 0x1Fu << 16 | 1u << 24 | 1u << 26;
inline constexpr uint32_t kHdmi0VbiPacketControl = 0x7410, kNullSend = 1u << 0, kGcSend = 1u << 4, kGcCont = 1u << 5;
inline constexpr uint32_t kHdmi0InfoframeControl0 = 0x7414;
inline constexpr uint32_t kAviInfoSend = 1u << 0, kAviInfoCont = 1u << 1, kAudioInfoSend = 1u << 4, kAudioInfoCont = 1u << 5;
inline constexpr uint32_t kHdmi0InfoframeControl1 = 0x7418, kAviInfoLineShift = 0, kAudioInfoLineShift = 8, kInfoLine = 2;
inline constexpr uint32_t kHdmi0GenericPacketControl = 0x741C;
inline constexpr uint32_t kHdmi0Gc = 0x7428, kAvMute = 1u << 0;
inline constexpr uint32_t kHdmi0AviInfo0 = 0x7454;   // INFO0..INFO3 at +0, +4, +8, +0xC
inline constexpr uint32_t kHdmi0Acr32_0 = 0x74AC;    // 32_0, 32_1, 44_0, 44_1, 48_0, 48_1 at +0 .. +0x14
inline constexpr uint32_t kAcrCtsShift = 12, kAcrNMask = 0xFFFFF;
inline constexpr uint32_t kHdmi0AudioInfo0 = 0x74CC, kHdmi0AudioInfo1 = 0x74D0;
inline constexpr uint32_t kHdmi0_60958_0 = 0x74D4, kHdmi0_60958_1 = 0x74D8;
inline constexpr uint32_t kCsStatusMask = 0xFFu, kCsCategoryShift = 8, kCsCategoryMask = 0xFFu << 8;
inline constexpr uint32_t kCsChannelShift = 20, kCsChannelMask = 0xFu << 20;
inline constexpr uint32_t kHdmi0AcrPacketControl = 0x74DC, kAcrSource = 1u << 8, kAcrAutoSend = 1u << 12;
// The encoders' own controls (HDMI bit 2).
inline constexpr uint32_t kTmdsaCntl = 0x7880, kLvtmaCntl = 0x7A80, kDdiaCntl = 0x7200, kEncoderHdmiEnable = 1u << 2;
}  // namespace audio_reg

enum class AudioStatus : uint8_t {
  Ok,
  NoHdmiBlock,   // not an RS600, RS690 or RS740: the chip has no HDMI audio block
  NotStarted,    // init() has not run, or shutdown() ran since
  BadEncoder,    // DVOA (no HDMI bit is documented for it) or a value outside the enum
  BadCrtc,       // not 0 or 1
  BadClock,      // 0 or above the 165 MHz single-link TMDS limit
  BadMode,       // no active size
  BadSource,     // the source reports a sample size code the block does not define (5 to 15)
  NotActive,     // format_changed() with the block not carrying audio
};
const char* audio_status_name(AudioStatus status);

// R600R700.md 12.3: what the audio source sends.
struct AudioSource {
  uint32_t channels = 0;          // 1 to 8
  uint32_t bits_per_sample = 0;   // 8, 16, 20, 24 or 32
  uint32_t rate_hz = 0;           // base (44100 or 48000) * multiplier / divider
  uint8_t status_bits = 0;        // IEC 60958 channel status, bits 7:0 of R600_AUDIO_STATUS_BITS
  uint8_t category = 0;           // the category code, bits 15:8
};
// Decodes the two source registers. False (out untouched) for a sample size code above 4.
[[nodiscard]] bool decode_audio_source(uint32_t rate_bps_channel, uint32_t status_bits, AudioSource* out);

// The CEA-861 audio infoframe for a source: type 0x84, version 1, length 10, the checksum, coding type and sample size and rate "refer
// to the stream header" (0), the channel count, and the speaker allocation of speaker_allocation().
inline constexpr uint32_t kAudioInfoframeBytes = 14;   // HB0..HB2, PB0..PB10
inline constexpr uint8_t kAudioInfoframeType = 0x84, kAudioInfoframeVersion = 1, kAudioInfoframeLength = 10;
// False (out untouched) when `out` is shorter than kAudioInfoframeBytes or the channel count is not 1 to 8.
[[nodiscard]] bool audio_infoframe(const AudioSource& source, ByteView out);
// CEA-861 channel allocation (CA) for a channel count: the front pair, then LFE, centre, the rear pair, rear centre, the rear-centre
// pair. 0 for 1 and 2 channels and for counts outside 1 to 8.
uint8_t speaker_allocation(uint32_t channels);

// HDMI0_STREAM code of an encoder (TMDSA 0, LVTMA 1, DVOA 2, DDIA 3) and the control register with its HDMI bit (0 for DVOA).
uint32_t hdmi_stream_code(AvivoEncoder encoder);
uint32_t encoder_control_register(AvivoEncoder encoder);

// One HDMI output: the encoder the block is routed to, its CRTC and mode, and whether the sink takes audio (from its EDID).
struct HdmiOutput {
  AvivoEncoder encoder = AvivoEncoder::Tmdsa;
  uint32_t crtc = 0;
  HdmiMode mode;
  bool audio = false;
};

class AmdR300Audio {
 public:
  static constexpr uint32_t kMaxClockKhz = 165000;

  AmdR300Audio(AmdR300Access& access, AmdR300Irq& irq) : access_(access), irq_(irq), present_(access.chip().has_hdmi_block()) {}
  AmdR300Audio(const AmdR300Audio&) = delete;
  AmdR300Audio& operator=(const AmdR300Audio&) = delete;

  // Where the format-change reference goes (null: none is taken). Set before init().
  void connect(amd_radeon::AmdRadeonIrq* common) { common_ = common; }
  bool present() const { return present_; }

  // 7.2 step 12: the block is taken over with the codec off and nothing routed (a reference left from before a recovery is dropped).
  // The HDMI block itself is left as the firmware set it until the first mode_set() or disable().
  [[nodiscard]] AudioStatus init();
  // 7.7: the block shut down before the CP stops: block and encoder HDMI bit off, codec off, the reference dropped. Safe at any time.
  void shutdown();

  // 12.3 for one output, in this order: AV mute on; with audio the DTO of the CRTC; VBI packets; ACR (with audio, else ACR packets
  // off); the audio packets (with audio sample send, else off); with audio the IEC 60958 words; the AVI infoframe and with audio the
  // audio infoframe; the infoframe lines and enables; generic packets off; the block enable with the stream code and the encoder's
  // HDMI bit (taken off a previous encoder first); the codec; the interrupt reference; AV mute off. Nothing written unless Ok.
  [[nodiscard]] AudioStatus mode_set(const HdmiOutput& output);
  // The block off: audio packets and infoframes off, HDMI0_ENABLE and the encoder's HDMI bit cleared, codec off, the reference dropped.
  [[nodiscard]] AudioStatus disable();
  // After a format-change interrupt: the source read again, the IEC 60958 status and the audio infoframe rewritten, and the channel
  // status update bit set in the audio packet control.
  [[nodiscard]] AudioStatus format_changed();

  bool started() const;
  bool active() const;           // the block is enabled on an encoder
  bool carrying_audio() const;   // and sends audio
  bool holds_irq_reference() const;
  AudioSource source() const;
  uint64_t format_changes() const;

 private:
  void write_source_locked(const AudioSource& source);
  void disable_locked();
  void drop_reference_locked();

  AmdR300Access& access_;
  AmdR300Irq& irq_;
  amd_radeon::AmdRadeonIrq* common_ = nullptr;
  const bool present_;
  mutable kernel::Mutex lock_;
  bool started_ = false;
  bool active_ = false;
  bool audio_ = false;
  bool irq_reference_ = false;
  AvivoEncoder encoder_ = AvivoEncoder::Tmdsa;
  AudioSource source_;
  uint64_t format_changes_ = 0;
};

}  // namespace hardware::amd_r300
