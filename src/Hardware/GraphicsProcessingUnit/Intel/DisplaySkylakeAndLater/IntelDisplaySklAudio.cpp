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

#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklAudio.hpp"

namespace hardware::intel_display_skl {

namespace {
constexpr uint32_t kAllOnes = 0xFFFFFFFFu;
using A = IntelDisplaySklAudio;

// 12.16.7 HDMI pixel clock index table (index = position).
constexpr uint32_t kPixelClocks[] = {25175, 25200, 27000, 27027, 54000, 54054, 74176, 74250, 148352, 148500, 296703, 297000, 593407, 594000};
constexpr uint32_t kDefaultPixelClockIndex = 1;   // 25200

// 12.16.7 N tables: sample rates in the tables' row order, then N per TMDS clock.
constexpr uint32_t kRates[] = {32000, 44100, 88200, 176400, 48000, 96000, 192000};
struct NColumn {
  uint32_t tmds_khz;
  uint32_t n[7];
};
constexpr NColumn kNTable[] = {
    {296703, {5824, 4459, 8918, 17836, 5824, 11648, 23296}},     // 8 bpc
    {297000, {3072, 4704, 9408, 18816, 5120, 10240, 20480}},
    {593407, {5824, 8918, 17836, 35672, 5824, 11648, 23296}},
    {594000, {3072, 9408, 18816, 37632, 6144, 12288, 24576}},
    {370878, {5824, 8918, 17836, 35672, 11648, 23296, 46592}},   // 10 bpc
    {371250, {6144, 4704, 9408, 18816, 5120, 10240, 20480}},
    {445054, {5824, 8918, 17836, 35672, 5824, 11648, 23296}},    // 12 bpc
    {445500, {4096, 4704, 9408, 18816, 5120, 10240, 20480}},
};
// AUD_CONFIG_BE hblank start count codes (Registers companion): 32 -> 2, 64 -> 3, 96 -> 4, 128 -> 5.
constexpr uint32_t kStartCount32 = 2, kStartCount64 = 3, kStartCount96 = 4, kStartCount128 = 5;

constexpr uint64_t div_round_up(uint64_t a, uint64_t b) { return (a + b - 1) / b; }
bool has_dp20(const DisplayInfo& info) { return info.platform == Platform::Dg2 || info.version >= 14; }
bool wa_14020863754(const DisplayInfo& info) {
  return (info.version == 14 && info.release == 1) || (info.version == 20 && info.release == 0) || (info.version == 30 && info.release == 0);
}
}  // namespace

const char* audio_status_name(AudioStatus status) {
  switch (status) {
    case AudioStatus::Ok: return "ok";
    case AudioStatus::NoSuchTranscoder: return "no such transcoder";
    case AudioStatus::BadStream: return "stream parameters incomplete";
    case AudioStatus::DeviceNotAnswering: return "device not answering";
  }
  return "?";
}

uint32_t audio_pixel_clock_index(const DisplayInfo& info, uint32_t pixel_clock_khz) {
  for (uint32_t i = 0; i < sizeof(kPixelClocks) / sizeof(kPixelClocks[0]); ++i) {
    if (kPixelClocks[i] != pixel_clock_khz) continue;
    if (info.version < 12 && pixel_clock_khz > 148500) break;
    return i;
  }
  return kDefaultPixelClockIndex;
}

uint32_t audio_hdmi_n(uint32_t tmds_clock_khz, uint32_t sample_rate_hz) {
  for (const NColumn& column : kNTable) {
    if (column.tmds_khz != tmds_clock_khz) continue;
    for (uint32_t r = 0; r < 7; ++r) {
      if (kRates[r] == sample_rate_hz) return column.n[r];
    }
  }
  return 0;
}

int64_t audio_hblank_early_prog(const AudioStream& s) {
  // From the reference (12.16.7 names "the link-clock and hblank calculation" only): FEC efficiency 0.972261 in parts per million.
  constexpr uint64_t kFec = 972261, kMillion = 1'000'000;
  const uint64_t link = s.port_clock_khz, pixel = s.pixel_clock_khz, lanes = s.lanes, cdclk = s.cdclk_khz, bpp16 = s.compressed_bpp_x16;
  const uint64_t hactive = s.hdisplay, htotal = s.htotal;
  const int64_t available = int64_t((htotal - hactive) * link / pixel) - 28;
  const uint64_t required = div_round_up(192000u * htotal, 1000u * pixel) * (48u / lanes + 2u);
  const uint64_t delta = available > int64_t(required) ? 32u : div_round_up(5u * (link + cdclk) * pixel, link * cdclk);
  const uint64_t tu_data = pixel * bpp16 * 8u * kMillion / (link * lanes * 16u * kFec);
  const uint64_t tu_line = hactive * link * kFec / (64u * pixel * kMillion);
  const int64_t active = (int64_t(tu_line) - 1) * 64 + int64_t(tu_data);
  const int64_t rise_clocks = active + 6 * int64_t(div_round_up(uint64_t(active > 0 ? active : 0), 250u)) + 4;
  const int64_t rise = rise_clocks * int64_t(pixel) / int64_t(link);
  return int64_t(hactive) - rise + int64_t(delta);
}

uint32_t audio_samples_room(const AudioStream& s) {
  const uint64_t blank = uint64_t(s.htotal - s.hdisplay) * s.port_clock_khz, reserve = 12u * uint64_t(s.pixel_clock_khz);
  if (blank <= reserve) return 0;
  return uint32_t((blank - reserve) / (uint64_t(s.pixel_clock_khz) * (48u / s.lanes + 2u)));
}

void IntelDisplaySklAudio::init() {
  if (info_.version < 9) return;
  const uint32_t firmware = r_.read32(kFreqCntrl);
  freq_ = info_.version >= 12 ? kFreqGen12 : firmware;
  const bool tgl_rkl = info_.platform == Platform::TigerLake || info_.platform == Platform::RocketLake;
  if (tgl_rkl && firmware != kFreqTglBroken) freq_ = firmware;   // the firmware value, unless it is the known bad one
}

AudioStatus IntelDisplaySklAudio::enable(const AudioStream& s) {
  const uint8_t t = s.transcoder;
  if (t > 3 || !info_.has_transcoder(t) || !info_.has_pipe(s.pipe)) [[unlikely]] return AudioStatus::NoSuchTranscoder;
  const bool dsc_4k = s.dp && s.dsc && s.hdisplay >= 3840 && s.vdisplay >= 2160;
  if (dsc_4k && (s.port_clock_khz == 0 || s.pixel_clock_khz == 0 || s.lanes == 0 || s.compressed_bpp_x16 == 0 || s.cdclk_khz == 0 ||
                 s.htotal <= s.hdisplay)) [[unlikely]] {
    return AudioStatus::BadStream;
  }
  kernel::ScopedMutex lock(mutex_);
  if (r_.read32(kPinEldCpVld) == kAllOnes) [[unlikely]] return AudioStatus::DeviceNotAnswering;
  // 1. DP, version 11+: early hblank (and the DSC 4K start count and samples per line).
  if (s.dp && info_.version >= 11) {
    uint32_t be = r_.read32(kConfigBe) | early_enable(info_.version, t);
    if (dsc_4k) {
      const int64_t prog = audio_hblank_early_prog(s);
      const uint32_t code = prog < 32 ? kStartCount32 : prog < 64 ? kStartCount64 : prog < 96 ? kStartCount96 : kStartCount128;
      be = (be & ~start_count_mask(t)) | (code << (3u + 6u * t));
      const uint32_t room = audio_samples_room(s);
      be = (be & ~samples_mask(t)) | ((room < 3 ? room : 0u) << (6u * t));   // 0: all samples available in the buffer
    }
    r_.write32(kConfigBe, be);
  }
  // 2. SDP split, Wa_14020863754.
  if (has_dp20(info_)) r_.update32(kAudDp2Ctrl + kStride * t, kSdpSplit, s.sdp_split ? kSdpSplit : 0u);
  if (wa_14020863754(info_)) r_.set_bits32(kChickenBit3, kDacbeDisableMinHblankFix);
  // 3. Presence detect on, a vblank, ELD invalid (the audio driver validates it after reading the new ELD).
  r_.set_bits32(kPinEldCpVld, output_enable(t));
  vblank_.wait_vblank(s.pipe);
  r_.clear_bits32(kPinEldCpVld, eld_valid(t));
  // 4. Time stamps.
  const uint32_t cfg_reg = kAudCfg + kStride * t;
  uint32_t cfg = r_.read32(cfg_reg) & ~(kCfgNValueIndex | kCfgPixelClockMask | kCfgNProgEnable);
  if (s.dp) {
    cfg |= kCfgNValueIndex;
  } else {
    cfg |= audio_pixel_clock_index(info_, s.pixel_clock_khz) << 16;
    const uint32_t n = audio_hdmi_n(s.port_clock_khz, s.sample_rate_hz);
    if (n != 0) {
      cfg &= ~(kCfgUpperNMask | kCfgLowerNMask);
      cfg |= ((n >> 12) & 0xFFu) << 20 | (n & 0xFFFu) << 4 | kCfgNProgEnable;
    }
  }
  r_.write32(cfg_reg, cfg);
  r_.update32(kAudMCtsEnable + kStride * t, kMMask | kMIndex | kMProgEnable, 0);
  return AudioStatus::Ok;
}

AudioStatus IntelDisplaySklAudio::disable(const AudioStream& s) {
  const uint8_t t = s.transcoder;
  if (t > 3 || !info_.has_transcoder(t) || !info_.has_pipe(s.pipe)) [[unlikely]] return AudioStatus::NoSuchTranscoder;
  kernel::ScopedMutex lock(mutex_);
  // 1. Time stamps off.
  const uint32_t old = r_.update32(kAudCfg + kStride * t, kCfgNValueIndex | kCfgUpperNMask | kCfgLowerNMask | kCfgNProgEnable,
                                   kCfgNProgEnable | (s.dp ? kCfgNValueIndex : 0u));
  if (old == kAllOnes) [[unlikely]] return AudioStatus::DeviceNotAnswering;
  // 2. ELD invalid, two vblanks.
  r_.clear_bits32(kPinEldCpVld, eld_valid(t));
  vblank_.wait_vblank(s.pipe);
  vblank_.wait_vblank(s.pipe);
  // 3. Presence detect off, the workaround bit, SDP split.
  r_.clear_bits32(kPinEldCpVld, output_enable(t));
  if (wa_14020863754(info_)) r_.clear_bits32(kChickenBit3, kDacbeDisableMinHblankFix);
  if (has_dp20(info_)) r_.clear_bits32(kAudDp2Ctrl + kStride * t, kSdpSplit);
  return AudioStatus::Ok;
}

void IntelDisplaySklAudio::get_power() {
  kernel::ScopedMutex lock(mutex_);
  if (power_refs_++ != 0) return;
  if (info_.version >= 9) r_.write32(kFreqCntrl, freq_);
  if (info_.version >= 10) r_.set_bits32(kPinBufCtl, kPinBufEnable);
}

void IntelDisplaySklAudio::put_power() {
  kernel::ScopedMutex lock(mutex_);
  if (power_refs_ != 0) --power_refs_;
}

uint32_t IntelDisplaySklAudio::min_cdclk_khz() const {
  const uint32_t refs = __atomic_load_n(&power_refs_, __ATOMIC_RELAXED);
  return info_.platform == Platform::GeminiLake && refs != 0 ? kGlkAudioCdclkFloorKhz : 0u;
}

void IntelDisplaySklAudio::codec_wake(bool enable) {
  if (info_.version < 9) return;
  kernel::ScopedMutex lock(mutex_);
  r_.clear_bits32(kChickenBit, kCodecWake);
  time_.delay_us(kCodecWakeUs);
  if (enable) {
    r_.set_bits32(kChickenBit, kCodecWake);
    time_.delay_us(kCodecWakeUs);
  }
}

}  // namespace hardware::intel_display_skl
