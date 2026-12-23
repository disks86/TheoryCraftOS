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

// HDMI audio of an R600/R700 (docs/Hardware/AMD/R600R700.md section 12.3): the audio source status, the codec enable, the audio
// clock (DCCG audio DTOs), clock regeneration (N and CTS from RadeonKmsCore's audio_acr, the HDMI table and formula), the VBI and
// audio packets, the IEC 60958 channel status, the AVI and audio infoframes, AV mute, the block enable with its stream routing before
// DCE3, and the format-change update.
//
// Engines. DCE2 (R600 to RV670) and DCE3.0 (RV620, RV635, RS780, RS880, RV770) are programmed here. DCE3.2 (RV730, RV710, RV740) has
// the speaker, descriptor and DTO registers of RadeonKmsCore's AmdRadeonAudio (RadeonKmsCore.Platform.md 3.2), which this class uses
// (reused, not copied) for the codec, the mode set and the pin; the format-change update of 12.3 (audio infoframe and channel status
// from the source) is done here for every engine, since the HDMI blocks share the layout.
//
// HDMI blocks: two, HDMI0 at 0x7400 and HDMI1 at 0x7700 (DCE2) or 0x7800 (DCE3, DCE3.2). The clock regeneration packet control is
// HDMI0_ACR_PACKET_CONTROL (0x74DC) on DCE2 and DCE3_HDMI0_ACR_PACKET_CONTROL (0x740C) from DCE3 on.
//
// Locking: one kernel::Mutex serialises every call (the codec register and the per-block state are shared). Thread context only:
// the format-change interrupt reaches format_changed() through RadeonKmsCore's deferred IRQ events.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/EdidAudio.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Mmio.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonAudio.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonIrq.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_r600 {

// 12.3 "Audio source status": R600_AUDIO_RATE_BPS_CHANNEL and R600_AUDIO_STATUS_BITS decoded.
struct AmdR600AudioSource {
  uint32_t channels = 0;          // (v & 7) + 1
  uint32_t bits_per_sample = 0;   // 8, 16, 20, 24, 32; 0 for a code above 4
  uint32_t rate_hz = 0;           // 44100 or 48000 times the multiplier over the divider
  uint8_t status_bits = 0;        // the HD Audio digital converter bits (bits 7:0 of STATUS_BITS)
  uint8_t category_code = 0;      // bits 15:8 of STATUS_BITS
  bool operator==(const AmdR600AudioSource&) const = default;
};
AmdR600AudioSource decode_audio_source(uint32_t rate_bps_channel, uint32_t status_bits);

// The status bits of R600_AUDIO_STATUS_BITS (the HD Audio digital converter control byte).
namespace audio_status_bit {
inline constexpr uint8_t kDigitalEnable = 0x01, kValidity = 0x02, kValidityConfig = 0x04, kEmphasis = 0x08, kCopyright = 0x10,
                         kNonAudio = 0x20, kProfessional = 0x40, kLevel = 0x80;
}

// The IEC 60958 fields of HDMI0_60958_0 that come from the source: CS_A (professional), CS_B (non-audio), CS_C (copying permitted),
// CS_D (pre-emphasis 50/15 us), CS_CATEGORY_CODE (the category code with the generation level in bit 7). The other fields are 0.
uint32_t iec60958_status_word(const AmdR600AudioSource& source);

// The audio infoframe (CEA-861: type 0x84, version 1, length 10, checksum, 10 data bytes) for `channels` (1 to 8; the coding type,
// sample rate and size "refer to the stream header", speaker allocation 0, no level shift, down-mix permitted). False for a channel
// count outside 1 to 8 or an `out` shorter than kAudioInfoframeBytes.
inline constexpr uint32_t kAudioInfoframeBytes = 14;
[[nodiscard]] bool audio_infoframe(uint32_t channels, ByteView out);

// The encoder an HDMI block's stream comes from (DCE2: HDMI0_STREAM).
enum class AmdR600HdmiStream : uint8_t { Tmdsa = 0, Lvtma = 1, Dvoa = 2, Ddia = 3 };

enum class AmdR600AudioStatus : uint8_t {
  Ok,
  BadBlock,       // not HDMI block 0 or 1
  BadCrtc,        // not CRTC 0 or 1
  BadClock,       // a pixel clock of 0
  BadInfoframe,   // the AVI infoframe is shorter than 17 bytes or not an AVI frame
  BadStream,      // not one of the four DCE2 streams
  NoDpAudio,      // DisplayPort audio on DCE2 or DCE3.0 (it has none)
  NoSink,         // DCE3.2 needs the sink's EDID audio facts
  NotStarted,     // a call before start() or after stop()
  CoreFailed,     // RadeonKmsCore's AmdRadeonAudio refused (core_status() says why)
};
const char* audio_status_name(AmdR600AudioStatus status);

struct AmdR600AudioMode {
  uint32_t block = 0;              // HDMI block 0 or 1
  uint32_t crtc = 0;               // the CRTC driving it (the audio DTO of that CRTC)
  uint32_t clock_khz = 0;          // the mode's pixel clock
  bool sink_audio = false;         // the sink's EDID reports audio
  bool dp = false;                 // DisplayPort (DCE3.2 only)
  uint32_t dp_vco_frequency = 0;   // DisplayPort: the VCO frequency of the clock info (DCE3.2)
  bool interlaced = false;
  ConstByteView avi;               // the packed AVI infoframe: type, version, length, checksum, 13 data bytes
  const EdidAudio::Info* sink = nullptr;   // the sink's audio facts (needed on DCE3.2, unused before)
};

// What the sequence driver calls (7.2 step 14, the suspend order, the IRQ events).
class IAmdR600Audio {
 public:
  // `irq` (optional) takes the format-change interrupt reference of a block while it is enabled.
  virtual AmdR600AudioStatus start(amd_radeon::AmdRadeonIrq* irq) = 0;
  virtual void stop() = 0;
  virtual void format_changed(uint32_t blocks) = 0;

 protected:
  IAmdR600Audio() = default;
  ~IAmdR600Audio() = default;
};

class AmdR600Audio final : public IAmdR600Audio {
 public:
  static constexpr uint32_t kBlocks = 2;

  explicit AmdR600Audio(AmdR600Mmio& mmio);
  AmdR600Audio(const AmdR600Audio&) = delete;
  AmdR600Audio& operator=(const AmdR600Audio&) = delete;

  bool core_engine() const { return dce32_; }   // DCE3.2: the codec, DTO and packets are RadeonKmsCore's
  amd_radeon::AudioStatus core_status() const { return core_status_; }

  // 7.2 step 14: the codec starts disabled (AZ_HOT_PLUG_CONTROL without AUDIO_ENABLED and the pins); a sink with audio enables it.
  AmdR600AudioStatus start(amd_radeon::AmdRadeonIrq* irq = nullptr) override;
  // 7.2 suspend "stop audio" and 7.7: every enabled block off (its interrupt reference given back), the codec disabled.
  void stop() override;
  bool started() const;

  // Hot-plug: whether block `block` now drives a sink with audio. The codec is enabled (AUDIO_ENABLED and the four pin bits) while any
  // block has one and disabled when none has.
  [[nodiscard]] AmdR600AudioStatus detect(uint32_t block, bool sink_with_audio);
  // 12.3 mode set: with audio: mute, DTO, VBI packets, ACR, audio packet and channel numbers, AVI infoframe, the audio settings from the
  // source, unmute; without: the AVI infoframe only.
  [[nodiscard]] AmdR600AudioStatus mode_set(const AmdR600AudioMode& mode);
  // 12.3 "Enabling the block" (DPMS of the HDMI interface): DCE2 writes HDMI0_CONTROL with the error acknowledge, the enable and the
  // stream, and sets or clears the HDMI bit of that encoder (TMDSA, LVTMA, DDIA; DVOA has none); DCE3 and DCE3.2 set or clear
  // HDMI0_ENABLE only (the ATOM encoder table does the rest).
  [[nodiscard]] AmdR600AudioStatus enable(uint32_t block, AmdR600HdmiStream stream, bool on);
  bool block_enabled(uint32_t block) const;

  // The format-change interrupt (source 21, data 4 and 5): every enabled block of the mask that drives a sink with audio gets the audio
  // settings of the source again (audio infoframe, channel status).
  void format_changed(uint32_t blocks) override;
  // Reads the source status now.
  AmdR600AudioSource source();
  AmdR600AudioSource last_source() const;

  uint32_t block_base(uint32_t block) const;   // HDMI0_CONTROL of the block

 private:
  void set_codec(bool on);
  void update_settings_locked(uint32_t block, const AmdR600AudioSource& source);
  void write_dto(uint32_t crtc, uint32_t clock_khz);
  void write_acr(uint32_t offset, uint32_t clock_khz);
  void write_audio_packet(uint32_t offset);
  void write_avi(uint32_t offset, ConstByteView avi);
  void set_mute(uint32_t offset, bool mute);

  AmdR600Mmio& mmio_;
  amd_radeon::AmdRadeonIrq* irq_ = nullptr;
  bool dce2_, dce32_;
  amd_radeon::AmdRadeonAudio core_;
  mutable kernel::Mutex lock_;
  bool started_ = false;
  bool sink_audio_[kBlocks] = {};
  bool enabled_[kBlocks] = {};
  AmdR600HdmiStream stream_[kBlocks] = {};
  bool codec_on_ = false;
  AmdR600AudioSource last_{};
  amd_radeon::AudioStatus core_status_ = amd_radeon::AudioStatus::Ok;
};

}  // namespace hardware::amd_r600
