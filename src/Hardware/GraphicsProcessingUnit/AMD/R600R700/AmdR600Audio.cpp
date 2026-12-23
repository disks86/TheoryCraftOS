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

#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Audio.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Registers.hpp"

namespace hardware::amd_r600 {

using namespace r6;

namespace {

constexpr uint32_t kCodecBits = kAzHotPlugControl_AudioEnabled.mask() | kAzHotPlugControl_Pin0AudioEnabled.mask() |
                                kAzHotPlugControl_Pin1AudioEnabled.mask() | kAzHotPlugControl_Pin2AudioEnabled.mask() |
                                kAzHotPlugControl_Pin3AudioEnabled.mask();

constexpr uint32_t kAviBytes = 17;
constexpr uint8_t kAviType = 0x82;
constexpr uint8_t kAudioType = 0x84, kAudioVersion = 1, kAudioLength = 10;

// 12.3: 24 MHz reference over the pixel clock, both in units of 10 Hz.
constexpr uint32_t kDtoPhase = 24000 * 100;

constexpr uint32_t kSampleSizes[] = {8, 16, 20, 24, 32};

uint32_t pack4(ConstByteView bytes, uint32_t first) {
  return uint32_t{bytes[first]} | uint32_t{bytes[first + 1]} << 8 | uint32_t{bytes[first + 2]} << 16 | uint32_t{bytes[first + 3]} << 24;
}

}  // namespace

AmdR600AudioSource decode_audio_source(uint32_t v, uint32_t status) {
  AmdR600AudioSource s;
  s.channels = (v & 7) + 1;
  const uint32_t size_code = (v >> 4) & 0xF;
  s.bits_per_sample = size_code < sizeof(kSampleSizes) / sizeof(kSampleSizes[0]) ? kSampleSizes[size_code] : 0;
  const uint32_t base = (v & (1u << 14)) ? 44100 : 48000;
  s.rate_hz = base * (((v >> 11) & 7) + 1) / (((v >> 8) & 7) + 1);
  s.status_bits = static_cast<uint8_t>(status & 0xFF);
  s.category_code = static_cast<uint8_t>((status >> 8) & 0xFF);
  return s;
}

uint32_t iec60958_status_word(const AmdR600AudioSource& source) {
  using namespace audio_status_bit;
  const uint32_t bits = source.status_bits;
  uint32_t word = 0;
  word |= (bits & kProfessional) ? kHdmi0_60958_0_Hdmi0_60958CsA.mask() : 0;
  word |= (bits & kNonAudio) ? kHdmi0_60958_0_Hdmi0_60958CsB.mask() : 0;
  word |= (bits & kCopyright) ? kHdmi0_60958_0_Hdmi0_60958CsC.mask() : 0;
  word |= (bits & kEmphasis) ? kHdmi0_60958_0_Hdmi0_60958CsD.place(1) : 0;
  const uint32_t category = (source.category_code & 0x7Fu) | ((bits & kLevel) ? 0x80u : 0u);
  word |= kHdmi0_60958_0_Hdmi0_60958CsCategoryCode.place(category);
  return word;
}

bool audio_infoframe(uint32_t channels, ByteView out) {
  if (channels < 1 || channels > 8 || out.size() < kAudioInfoframeBytes) [[unlikely]] return false;
  out.first(kAudioInfoframeBytes).fill(0);
  out[0] = kAudioType;
  out[1] = kAudioVersion;
  out[2] = kAudioLength;
  out[4] = static_cast<uint8_t>(channels - 1);   // CC; coding type 0: refer to the stream header
  uint32_t sum = 0;
  for (uint32_t i = 0; i < kAudioInfoframeBytes; ++i) sum += out[i];
  out[3] = static_cast<uint8_t>(0x100 - (sum & 0xFF));
  return true;
}

const char* audio_status_name(AmdR600AudioStatus status) {
  switch (status) {
    case AmdR600AudioStatus::Ok: return "ok";
    case AmdR600AudioStatus::BadBlock: return "no such HDMI block";
    case AmdR600AudioStatus::BadCrtc: return "bad CRTC";
    case AmdR600AudioStatus::BadClock: return "pixel clock 0";
    case AmdR600AudioStatus::BadInfoframe: return "bad AVI infoframe";
    case AmdR600AudioStatus::BadStream: return "bad HDMI stream";
    case AmdR600AudioStatus::NoDpAudio: return "no DisplayPort audio before DCE3.2";
    case AmdR600AudioStatus::NoSink: return "no sink audio facts";
    case AmdR600AudioStatus::NotStarted: return "audio not started";
    case AmdR600AudioStatus::CoreFailed: return "RadeonKmsCore audio refused";
  }
  return "unknown";
}

AmdR600Audio::AmdR600Audio(AmdR600Mmio& mmio)
    : mmio_(mmio),
      dce2_(mmio.chip().display() == AmdR600Display::Dce2),
      dce32_(mmio.chip().display() == AmdR600Display::Dce32),
      core_(mmio.radeon()) {}

uint32_t AmdR600Audio::block_base(uint32_t block) const {
  if (block == 0) return kHdmi0Control;
  return dce2_ ? kHdmi1Control : kDce3Hdmi1Control;
}

bool AmdR600Audio::started() const {
  kernel::ScopedMutex guard(lock_);
  return started_;
}

bool AmdR600Audio::block_enabled(uint32_t block) const {
  kernel::ScopedMutex guard(lock_);
  return block < kBlocks && enabled_[block];
}

AmdR600AudioSource AmdR600Audio::last_source() const {
  kernel::ScopedMutex guard(lock_);
  return last_;
}

AmdR600AudioSource AmdR600Audio::source() {
  return decode_audio_source(mmio_.read(legacy::kR600AudioRateBpsChannel), mmio_.read(legacy::kR600AudioStatusBits));
}

void AmdR600Audio::set_codec(bool on) {
  if (dce32_) return;   // the pin is RadeonKmsCore's (detect)
  const uint32_t value = mmio_.read(kAzHotPlugControl);
  mmio_.write(kAzHotPlugControl, on ? value | kCodecBits : value & ~kCodecBits);
  codec_on_ = on;
}

AmdR600AudioStatus AmdR600Audio::start(amd_radeon::AmdRadeonIrq* irq) {
  kernel::ScopedMutex guard(lock_);
  if (dce32_) {
    core_status_ = core_.init();
    if (core_status_ != amd_radeon::AudioStatus::Ok) [[unlikely]] return AmdR600AudioStatus::CoreFailed;
  } else {
    set_codec(false);
  }
  irq_ = irq;
  for (uint32_t b = 0; b < kBlocks; ++b) sink_audio_[b] = enabled_[b] = false;
  last_ = source();
  started_ = true;
  return AmdR600AudioStatus::Ok;
}

void AmdR600Audio::stop() {
  kernel::ScopedMutex guard(lock_);
  if (!started_) return;
  for (uint32_t b = 0; b < kBlocks; ++b) {
    if (!enabled_[b]) continue;
    const uint32_t base = block_base(b);
    if (dce2_) {
      mmio_.write(base, kHdmi0Control_Hdmi0ErrorAck.mask());
      if (stream_[b] == AmdR600HdmiStream::Tmdsa) mmio_.clear_bits(kTmdsaCntl, kTmdsaCntl_TmdsaHdmiEn.mask());
      if (stream_[b] == AmdR600HdmiStream::Lvtma) mmio_.clear_bits(kLvtmaCntl, kLvtmaCntl_LvtmaHdmiEn.mask());
      if (stream_[b] == AmdR600HdmiStream::Ddia) mmio_.clear_bits(kDdiaCntl, kDdiaCntl_DdiaHdmiEn.mask());
    } else {
      mmio_.clear_bits(base, kHdmi0Control_Hdmi0Enable.mask());
    }
    if (irq_) irq_->put(amd_radeon::irq_afmt(b));
    enabled_[b] = false;
  }
  if (dce32_) {
    for (uint32_t b = 0; b < kBlocks; ++b) (void)core_.detect(b, false);
  } else {
    set_codec(false);
  }
  for (bool& sink : sink_audio_) sink = false;
  irq_ = nullptr;
  started_ = false;
}

AmdR600AudioStatus AmdR600Audio::detect(uint32_t block, bool sink_with_audio) {
  kernel::ScopedMutex guard(lock_);
  if (!started_) [[unlikely]] return AmdR600AudioStatus::NotStarted;
  if (block >= kBlocks) [[unlikely]] return AmdR600AudioStatus::BadBlock;
  sink_audio_[block] = sink_with_audio;
  if (dce32_) {
    core_status_ = core_.detect(block, sink_with_audio);
    return core_status_ == amd_radeon::AudioStatus::Ok ? AmdR600AudioStatus::Ok : AmdR600AudioStatus::CoreFailed;
  }
  const bool any = sink_audio_[0] | sink_audio_[1];
  if (any != codec_on_) set_codec(any);
  return AmdR600AudioStatus::Ok;
}

void AmdR600Audio::write_dto(uint32_t crtc, uint32_t clock_khz) {
  // 12.3: one DTO per CRTC. DCE2 programs the DCCG DTOs as well (status file: the AUDIO_DTO pair has no units in the document).
  mmio_.write(crtc == 0 ? kDccgAudioDto0Phase : kDccgAudioDto1Phase, kDtoPhase);
  mmio_.write(crtc == 0 ? kDccgAudioDto0Module : kDccgAudioDto1Module, clock_khz * 100);
  mmio_.write(kDccgAudioDtoSelect, crtc);
}

void AmdR600Audio::write_acr(uint32_t offset, uint32_t clock_khz) {
  const uint32_t control = (dce2_ ? kHdmi0AcrPacketControl : kDce3Hdmi0AcrPacketControl) + offset;
  const uint32_t bits = kHdmi0AcrPacketControl_Hdmi0AcrSource.mask() | kHdmi0AcrPacketControl_Hdmi0AcrAutoSend.mask();
  (void)mmio_.update(control, bits, bits);
  const amd_radeon::AudioAcr acr = amd_radeon::audio_acr(clock_khz);
  static constexpr uint32_t kCts[] = {kHdmi0Acr_32_0, kHdmi0Acr_44_0, kHdmi0Acr_48_0};
  for (uint32_t i = 0; i < 3; ++i) {
    (void)mmio_.update(kCts[i] + offset, kHdmi0Acr_32_0_Hdmi0AcrCts_32.mask(), kHdmi0Acr_32_0_Hdmi0AcrCts_32.place(acr.cts[i]));
    (void)mmio_.update(kCts[i] + 4 + offset, kHdmi0Acr_32_1_Hdmi0AcrN_32.mask(), kHdmi0Acr_32_1_Hdmi0AcrN_32.place(acr.n[i]));
  }
}

void AmdR600Audio::write_audio_packet(uint32_t offset) {
  const uint32_t mask = kHdmi0AudioPacketControl_Hdmi0AudioSampleSend.mask() | kHdmi0AudioPacketControl_Hdmi0AudioDelayEn.mask() |
                        kHdmi0AudioPacketControl_Hdmi0AudioPacketsPerLine.mask() | kHdmi0AudioPacketControl_Hdmi0_60958CsUpdate.mask();
  const uint32_t value = kHdmi0AudioPacketControl_Hdmi0AudioSampleSend.mask() | kHdmi0AudioPacketControl_Hdmi0AudioDelayEn.place(1) |
                         kHdmi0AudioPacketControl_Hdmi0AudioPacketsPerLine.place(3) |
                         kHdmi0AudioPacketControl_Hdmi0_60958CsUpdate.mask();
  (void)mmio_.update(kHdmi0AudioPacketControl + offset, mask, value);
  mmio_.set_bits(kHdmi0InfoframeControl0 + offset,
                 kHdmi0InfoframeControl0_Hdmi0AudioInfoSend.mask() | kHdmi0InfoframeControl0_Hdmi0AudioInfoUpdate.mask());
  (void)mmio_.update(kHdmi0InfoframeControl1 + offset, kHdmi0InfoframeControl1_Hdmi0AudioInfoLine.mask(),
                     kHdmi0InfoframeControl1_Hdmi0AudioInfoLine.place(2));
  // The generic packets are not used: their send, continuous, update bits and line numbers are cleared.
  mmio_.clear_bits(kHdmi0GenericPacketControl + offset,
                   kHdmi0GenericPacketControl_Hdmi0Generic0Send.mask() | kHdmi0GenericPacketControl_Hdmi0Generic0Cont.mask() |
                       kHdmi0GenericPacketControl_Hdmi0Generic0Update.mask() | kHdmi0GenericPacketControl_Hdmi0Generic1Send.mask() |
                       kHdmi0GenericPacketControl_Hdmi0Generic1Cont.mask() | kHdmi0GenericPacketControl_Hdmi0Generic0Line.mask() |
                       kHdmi0GenericPacketControl_Hdmi0Generic1Line.mask());
  // Channel numbers: left 1, right 2; clock accuracy level II (0).
  (void)mmio_.update(kHdmi0_60958_0 + offset,
                     kHdmi0_60958_0_Hdmi0_60958CsChannelNumberL.mask() | kHdmi0_60958_0_Hdmi0_60958CsClockAccuracy.mask(),
                     kHdmi0_60958_0_Hdmi0_60958CsChannelNumberL.place(1));
  (void)mmio_.update(kHdmi0_60958_1 + offset, kHdmi0_60958_1_Hdmi0_60958CsChannelNumberR.mask(),
                     kHdmi0_60958_1_Hdmi0_60958CsChannelNumberR.place(2));
}

void AmdR600Audio::write_avi(uint32_t offset, ConstByteView avi) {
  // avi: [0] type, [1] version, [2] length, [3] PB0 (checksum), [4..16] PB1..PB13.
  const ConstByteView pb = avi.subview(3, 14);
  mmio_.write(kHdmi0AviInfo0 + offset, pack4(pb, 0));
  mmio_.write(kHdmi0AviInfo0 + 4 + offset, pack4(pb, 4));
  mmio_.write(kHdmi0AviInfo0 + 8 + offset, pack4(pb, 8));
  mmio_.write(kHdmi0AviInfo0 + 12 + offset, uint32_t{pb[12]} | uint32_t{pb[13]} << 8 | uint32_t{avi[1]} << 24);
  (void)mmio_.update(kHdmi0InfoframeControl1 + offset, kHdmi0InfoframeControl1_Hdmi0AviInfoLine.mask(),
                     kHdmi0InfoframeControl1_Hdmi0AviInfoLine.place(2));
  mmio_.set_bits(kHdmi0InfoframeControl0 + offset,
                 kHdmi0InfoframeControl0_Hdmi0AviInfoSend.mask() | kHdmi0InfoframeControl0_Hdmi0AviInfoCont.mask());
}

void AmdR600Audio::set_mute(uint32_t offset, bool mute) {
  (void)mmio_.update(kHdmi0Gc + offset, kHdmi0Gc_Hdmi0GcAvmute.mask(), mute ? kHdmi0Gc_Hdmi0GcAvmute.mask() : 0);
}

// 12.3: the audio settings from the source: the test mode off, the error acknowledged, the audio infoframe from the driver (not the
// codec), the frame sent every field and updated, the IEC 60958 status bits and category code.
void AmdR600Audio::update_settings_locked(uint32_t block, const AmdR600AudioSource& source) {
  const uint32_t offset = block_base(block) - kHdmi0Control;
  uint8_t frame[kAudioInfoframeBytes] = {};
  const uint32_t channels = source.channels;   // 1 to 8 by construction
  (void)audio_infoframe(channels, ByteView(frame, sizeof(frame)));
  const uint32_t packet = mmio_.read(kHdmi0AudioPacketControl + offset);
  if (packet & kHdmi0AudioPacketControl_Hdmi0AudioTestEn.mask()) {
    mmio_.write(kHdmi0AudioPacketControl + offset, packet & ~kHdmi0AudioPacketControl_Hdmi0AudioTestEn.mask());
  }
  mmio_.set_bits(kHdmi0Control + offset, kHdmi0Control_Hdmi0ErrorAck.mask());
  mmio_.clear_bits(kHdmi0InfoframeControl0 + offset, kHdmi0InfoframeControl0_Hdmi0AudioInfoSource.mask());
  const ConstByteView pb = ConstByteView(frame, sizeof(frame)).subview(3, 8);
  mmio_.write(kHdmi0AudioInfo0 + offset, pack4(pb, 0));
  mmio_.write(kHdmi0AudioInfo1 + offset, pack4(pb, 4));
  mmio_.set_bits(kHdmi0InfoframeControl0 + offset,
                 kHdmi0InfoframeControl0_Hdmi0AudioInfoCont.mask() | kHdmi0InfoframeControl0_Hdmi0AudioInfoUpdate.mask());
  const uint32_t status_mask = kHdmi0_60958_0_Hdmi0_60958CsA.mask() | kHdmi0_60958_0_Hdmi0_60958CsB.mask() |
                               kHdmi0_60958_0_Hdmi0_60958CsC.mask() | kHdmi0_60958_0_Hdmi0_60958CsD.mask() |
                               kHdmi0_60958_0_Hdmi0_60958CsMode.mask() | kHdmi0_60958_0_Hdmi0_60958CsCategoryCode.mask();
  (void)mmio_.update(kHdmi0_60958_0 + offset, status_mask, iec60958_status_word(source));
}

AmdR600AudioStatus AmdR600Audio::mode_set(const AmdR600AudioMode& mode) {
  kernel::ScopedMutex guard(lock_);
  if (!started_) [[unlikely]] return AmdR600AudioStatus::NotStarted;
  if (mode.block >= kBlocks) [[unlikely]] return AmdR600AudioStatus::BadBlock;
  if (mode.crtc > 1) [[unlikely]] return AmdR600AudioStatus::BadCrtc;
  if (mode.clock_khz == 0 && !mode.dp) [[unlikely]] return AmdR600AudioStatus::BadClock;
  if (mode.avi.size() < kAviBytes || mode.avi[0] != kAviType) [[unlikely]] return AmdR600AudioStatus::BadInfoframe;
  if (mode.dp && !dce32_) [[unlikely]] return AmdR600AudioStatus::NoDpAudio;
  const uint32_t offset = block_base(mode.block) - kHdmi0Control;

  if (dce32_) {
    if (mode.sink_audio && mode.sink == nullptr) [[unlikely]] return AmdR600AudioStatus::NoSink;
    const EdidAudio::Info none{};
    amd_radeon::AudioModeSet set;
    set.encoder = mode.block;
    set.crtc = mode.crtc;
    set.dp = mode.dp;
    set.sink_audio = mode.sink_audio;
    set.clock_khz = mode.clock_khz;
    set.dp_vco_frequency = mode.dp_vco_frequency;
    set.interlaced = mode.interlaced;
    set.avi = mode.avi;
    core_status_ = core_.mode_set(set, mode.sink ? *mode.sink : none);
    if (core_status_ != amd_radeon::AudioStatus::Ok) [[unlikely]] return AmdR600AudioStatus::CoreFailed;
    if (mode.sink_audio && !mode.dp) {
      last_ = source();
      update_settings_locked(mode.block, last_);
    }
    return AmdR600AudioStatus::Ok;
  }

  if (!mode.sink_audio) {
    write_avi(offset, mode.avi);
    return AmdR600AudioStatus::Ok;
  }
  set_mute(offset, true);
  write_dto(mode.crtc, mode.clock_khz);
  const uint32_t vbi = kHdmi0VbiPacketControl_Hdmi0NullSend.mask() | kHdmi0VbiPacketControl_Hdmi0GcSend.mask() |
                       kHdmi0VbiPacketControl_Hdmi0GcCont.mask();
  mmio_.set_bits(kHdmi0VbiPacketControl + offset, vbi);
  write_acr(offset, mode.clock_khz);
  write_audio_packet(offset);
  write_avi(offset, mode.avi);
  last_ = source();
  update_settings_locked(mode.block, last_);
  set_mute(offset, false);
  return AmdR600AudioStatus::Ok;
}

AmdR600AudioStatus AmdR600Audio::enable(uint32_t block, AmdR600HdmiStream stream, bool on) {
  kernel::ScopedMutex guard(lock_);
  if (!started_) [[unlikely]] return AmdR600AudioStatus::NotStarted;
  if (block >= kBlocks) [[unlikely]] return AmdR600AudioStatus::BadBlock;
  if (static_cast<uint32_t>(stream) > 3) [[unlikely]] return AmdR600AudioStatus::BadStream;
  const uint32_t base = block_base(block);
  if (dce2_) {
    uint32_t control = kHdmi0Control_Hdmi0ErrorAck.mask();
    if (on) control |= kHdmi0Control_Hdmi0Enable.mask() | kHdmi0Control_Hdmi0Stream.place(static_cast<uint32_t>(stream));
    const uint32_t value = on ? ~0u : 0u;
    switch (stream) {
      case AmdR600HdmiStream::Tmdsa: (void)mmio_.update(kTmdsaCntl, kTmdsaCntl_TmdsaHdmiEn.mask(), value); break;
      case AmdR600HdmiStream::Lvtma: (void)mmio_.update(kLvtmaCntl, kLvtmaCntl_LvtmaHdmiEn.mask(), value); break;
      case AmdR600HdmiStream::Ddia: (void)mmio_.update(kDdiaCntl, kDdiaCntl_DdiaHdmiEn.mask(), value); break;
      case AmdR600HdmiStream::Dvoa: break;   // no HDMI bit of its own
    }
    mmio_.write(base, control);
  } else {
    (void)mmio_.update(base, kHdmi0Control_Hdmi0Enable.mask(), on ? kHdmi0Control_Hdmi0Enable.mask() : 0);
  }
  if (on != enabled_[block] && irq_) {
    if (on) irq_->get(amd_radeon::irq_afmt(block));
    else irq_->put(amd_radeon::irq_afmt(block));
  }
  enabled_[block] = on;
  stream_[block] = stream;
  return AmdR600AudioStatus::Ok;
}

void AmdR600Audio::format_changed(uint32_t blocks) {
  kernel::ScopedMutex guard(lock_);
  if (!started_) return;
  last_ = source();
  for (uint32_t b = 0; b < kBlocks; ++b) {
    if ((blocks >> b & 1) && enabled_[b] && sink_audio_[b]) update_settings_locked(b, last_);
  }
}

}  // namespace hardware::amd_r600
