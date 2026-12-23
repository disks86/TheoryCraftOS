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

#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayHdmiAudio.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayHdmi.hpp"

namespace hardware::vc4_display {

namespace {

using R = HdmiRegister;

// 12.9 prepare step 3: the HDMI_MAI_FMT.SAMPLE_RATE codes, in rate order (code = index + 1).
constexpr uint32_t kRateCodes[] = {8000, 11025, 12000, 16000, 22050, 24000, 32000, 44100, 48000, 64000, 88200, 96000, 128000, 176400, 192000};
constexpr uint32_t kStreamRates[] = {32000, 44100, 48000, 88200, 96000, 176400, 192000};

}  // namespace

const char* hdmi_audio_status_name(HdmiAudioStatus status) {
  switch (status) {
    case HdmiAudioStatus::Ok: return "ok";
    case HdmiAudioStatus::NotHdmiSink: return "the sink is DVI (no audio)";
    case HdmiAudioStatus::NotOpen: return "stream not open";
    case HdmiAudioStatus::AlreadyOpen: return "stream already open";
    case HdmiAudioStatus::NotPrepared: return "stream not prepared";
    case HdmiAudioStatus::NoMode: return "no video mode set";
    case HdmiAudioStatus::BadRate: return "sample rate not supported";
    case HdmiAudioStatus::BadChannels: return "channel count not supported";
    case HdmiAudioStatus::BadBuffer: return "sample buffer not usable for DMA";
    case HdmiAudioStatus::NoClock: return "audio clock not running";
    case HdmiAudioStatus::PowerFailed: return "controller could not be powered";
    case HdmiAudioStatus::NoDma: return "no DMA channel";
    case HdmiAudioStatus::DmaRefused: return "DMA engine refused the transfer";
    case HdmiAudioStatus::PacketTimeout: return "audio infoframe not taken";
  }
  return "?";
}

// --- arithmetic

Optional<Rational> best_rational(uint64_t numerator, uint64_t denominator, uint64_t max_n, uint64_t max_m) {
  if (denominator == 0 || max_n == 0 || max_m == 0) [[unlikely]] return {};
  // Convergents h(k) / k(k) of the continued fraction [a0; a1, a2, ...] of numerator / denominator: h(k) = a(k) h(k-1) + h(k-2), and the same for
  // k(k); (n_prev, m_prev) is k-2 and (n_cur, m_cur) is k-1, both always inside the limits. At the first convergent that would break a limit, the
  // largest semi-convergent (h(k-2) + t h(k-1)) / (k(k-2) + t k(k-1)) inside the limits replaces the previous convergent when it is closer.
  uint64_t n_prev = 0, n_cur = 1, m_prev = 1, m_cur = 0;
  uint64_t a_num = numerator, a_den = denominator;
  while (a_den != 0) {   // a remainder of 0 means the last convergent is exact
    const uint64_t a = a_num / a_den;
    const uint64_t rest = a_num % a_den;
    const uint64_t old_den = a_den;
    a_num = a_den;
    a_den = rest;
    // n_prev + a * n_cur > max_n, tested without overflow (n_prev <= max_n holds); the same for m.
    const bool n_over = n_cur != 0 && a > (max_n - n_prev) / n_cur;
    const bool m_over = m_cur != 0 && a > (max_m - m_prev) / m_cur;
    if (n_over || m_over) {
      uint64_t t = UINT64_MAX;
      if (m_cur != 0) t = (max_m - m_prev) / m_cur;
      if (n_cur != 0) {
        const uint64_t tn = (max_n - n_prev) / n_cur;
        t = tn < t ? tn : t;
      }
      // Closer when 2t > a, or 2t == a and m_prev * old_den > m_cur * rest (Legendre's half rule; old_den / rest are the remainders that gave a).
      // t < a here, so 2t cannot overflow.
      const bool better = m_cur == 0 || 2 * t > a || (2 * t == a && m_prev * old_den > m_cur * rest);
      if (better) {
        n_cur = n_prev + t * n_cur;
        m_cur = m_prev + t * m_cur;
      }
      break;
    }
    const uint64_t n_next = n_prev + a * n_cur, m_next = m_prev + a * m_cur;
    n_prev = n_cur;
    n_cur = n_next;
    m_prev = m_cur;
    m_cur = m_next;
  }
  if (m_cur == 0) [[unlikely]] return {};
  return Rational{n_cur, m_cur};
}

Optional<uint32_t> mai_smp(uint64_t audio_clock_hz, uint32_t sample_rate) {
  if (audio_clock_hz == 0 || sample_rate == 0) [[unlikely]] return {};
  const Optional<Rational> r = best_rational(audio_clock_hz, sample_rate, kMaiSmpMaxN, kMaiSmpMaxM);
  if (!r.has_value()) [[unlikely]] return {};
  return reg::kVc4HdMaiSmpN.place(static_cast<uint32_t>(r->n)) | reg::kVc4HdMaiSmpM.place(static_cast<uint32_t>(r->m - 1));
}

Optional<uint8_t> mai_rate_code(uint32_t sample_rate) {
  for (uint32_t i = 0; i < sizeof(kRateCodes) / sizeof(kRateCodes[0]); ++i)
    if (kRateCodes[i] == sample_rate) return static_cast<uint8_t>(i + 1);
  return {};
}

bool hdmi_audio_rate_supported(uint32_t sample_rate) {
  bool found = false;
  for (uint32_t rate : kStreamRates) found |= rate == sample_rate;
  return found;
}

uint32_t mai_channel_mask(uint8_t channels) {
  return channels >= 32 ? ~uint32_t{0} : (uint32_t{1} << channels) - 1;
}

uint32_t mai_channel_map(HdmiVariant variant, uint32_t mask) {
  const uint32_t width = variant == HdmiVariant::Bcm2835 ? 3 : 4;
  uint32_t value = 0;
  for (uint32_t i = 0; i < 8; ++i)
    if (mask & (1u << i)) value |= i << (width * i);
  return value;
}

uint32_t mai_thresholds(Chip chip) {
  using namespace reg;
  if (chip == Chip::Bcm2835 || chip == Chip::Bcm2837 || chip == Chip::Cygnus)
    return kVc4HdMaiThrPanichigh.place(8) | kVc4HdMaiThrPaniclow.place(8) | kVc4HdMaiThrDreqhigh.place(6) | kVc4HdMaiThrDreqlow.place(8);
  if (chip == Chip::Bcm2712D0)
    return kVc6DHdMaiThrPanichigh.place(0x10) | kVc6DHdMaiThrPaniclow.place(0x10) | kVc6DHdMaiThrDreqhigh.place(0x1c) |
           kVc6DHdMaiThrDreqlow.place(0x1c);
  return kVc4HdMaiThrPanichigh.place(0x10) | kVc4HdMaiThrPaniclow.place(0x10) | kVc4HdMaiThrDreqhigh.place(0x1c) | kVc4HdMaiThrDreqlow.place(0x1c);
}

uint32_t audio_acr_n(uint32_t sample_rate) {
  return static_cast<uint32_t>(uint64_t{128} * sample_rate / 1000);
}

uint32_t audio_acr_cts(uint64_t pixel_clock_hz, uint32_t sample_rate) {
  if (sample_rate == 0) [[unlikely]] return 0;
  const uint64_t n = audio_acr_n(sample_rate);
  // pixel_clock (< 2^32 Hz for any HDMI mode) * N (< 2^15) fits easily in 64 bits; the result is below 2^20 for every valid rate pair.
  return static_cast<uint32_t>(pixel_clock_hz * n / (uint64_t{128} * sample_rate));
}

Optional<uint64_t> peripheral_bus_address(Chip chip, uint64_t cpu_physical) {
  uint64_t base = 0;
  switch (chip) {
    case Chip::Bcm2835: base = 0x20000000; break;
    case Chip::Bcm2837: base = 0x3f000000; break;
    case Chip::Bcm2711: base = 0xfe000000; break;
    case Chip::Bcm2712C0:
    case Chip::Bcm2712D0: return cpu_physical;
    case Chip::Cygnus: return {};
  }
  if (cpu_physical < base || cpu_physical - base >= kPeripheralWindowBytes) [[unlikely]] return {};
  return kPeripheralBusBase + (cpu_physical - base);
}

Optional<uint64_t> audio_dma_source_address(Chip chip, uint64_t physical, uint64_t bytes) {
  if (is_gen6(chip)) {
    if (bytes == 0 || physical >= kBcm2712DmaLimit || bytes > kBcm2712DmaLimit - physical) [[unlikely]] return {};
    return physical;
  }
  return hvs_bus_address(chip_info(chip), physical, bytes);
}

// --- the stream

HdmiAudio::HdmiAudio(HdmiEncoder& encoder, const HdmiAudioConfig& config, IMaiDma* dma) : encoder_(encoder), config_(config), dma_(dma) {}

HdmiAudio::~HdmiAudio() {
  if (open_) close();
}

Optional<uint64_t> HdmiAudio::mai_data_bus_address() const {
  const driver::PlatformDevice& device = encoder_.device();
  // BCM2711/2712 name the range `hd`; BCM2835 may give the two ranges by position only (`hdmi` first, `hd` second).
  const driver::PlatformRange* hd = device.range(hdmi_block_name(HdmiBlock::Hd));
  if (!hd && encoder_.variant() == HdmiVariant::Bcm2835 && device.range_count >= 2) hd = &device.ranges[1];
  if (!hd) [[unlikely]] return {};
  const Optional<uint32_t> offset = encoder_.regs().offset_of(R::MaiData);
  if (!offset.has_value() || *offset > hd->bytes || hd->bytes - *offset < 4) [[unlikely]] return {};
  return peripheral_bus_address(config_.chip, hd->base + *offset);
}

HdmiAudioStatus HdmiAudio::open() {
  if (open_) [[unlikely]] return HdmiAudioStatus::AlreadyOpen;
  if (!encoder_.output().hdmi_sink) [[unlikely]] return HdmiAudioStatus::NotHdmiSink;
  if (encoder_.runtime_get() != HdmiStatus::Ok) [[unlikely]] return HdmiAudioStatus::PowerFailed;
  using namespace reg;
  HdmiRegs& regs = encoder_.regs();
  // Startup 1, 2.
  regs.write(R::MaiCtl, kVc4HdMaiCtlReset | kVc4HdMaiCtlErrorf | kVc4HdMaiCtlErrore | kVc4HdMaiCtlFlush | kVc4HdMaiCtlDlate);
  encoder_.phy().rng_enable();
  open_ = true;
  prepared_ = false;
  return HdmiAudioStatus::Ok;
}

void HdmiAudio::reset_mai() {
  using namespace reg;
  encoder_.regs().write(R::MaiCtl, kVc4HdMaiCtlReset | kVc4HdMaiCtlFlush | kVc4HdMaiCtlDlate | kVc4HdMaiCtlErrore | kVc4HdMaiCtlErrorf);
}

HdmiAudioStatus HdmiAudio::prepare(const HdmiAudioParams& params) {
  if (!open_) [[unlikely]] return HdmiAudioStatus::NotOpen;
  if (dma_running_) [[unlikely]] stop();
  if (!encoder_.output().hdmi_sink) [[unlikely]] return HdmiAudioStatus::NotHdmiSink;
  if (!hdmi_audio_rate_supported(params.sample_rate)) [[unlikely]] return HdmiAudioStatus::BadRate;
  if (params.channels < 1 || params.channels > 8 || (config_.downstream_rules && (params.channels & 1) != 0)) [[unlikely]]
    return HdmiAudioStatus::BadChannels;
  if (encoder_.pixel_clock_hz() == 0) [[unlikely]] return HdmiAudioStatus::NoMode;
  const Optional<uint32_t> smp = mai_smp(encoder_.audio_clock_hz(), params.sample_rate);
  if (!smp.has_value()) [[unlikely]] return HdmiAudioStatus::NoClock;
  const Optional<uint8_t> code = mai_rate_code(params.sample_rate);
  Infoframe frame;
  if (!code.has_value() || !audio_infoframe(params.channels, params.channel_allocation, frame)) [[unlikely]] return HdmiAudioStatus::BadRate;

  using namespace reg;
  HdmiRegs& regs = encoder_.regs();
  if (config_.downstream_rules) reset_mai();
  // 1 .. 7
  regs.write(R::MaiSmp, *smp);
  regs.write(R::MaiCtl, kVc4HdMaiCtlChnum.place(params.channels) | kVc4HdMaiCtlWholsmp | kVc4HdMaiCtlChalign | kVc4HdMaiCtlEnable);
  const uint8_t format = (params.non_audio && params.channels == 8) ? kMaiFormatHbr : kMaiFormatPcm;
  regs.write(R::MaiFmt, kVc4HdmiMaiFormatSampleRate.place(*code) | kVc4HdmiMaiFormatAudioFormat.place(format));
  regs.write(R::MaiThr, mai_thresholds(config_.chip));
  const uint32_t mask = mai_channel_mask(params.channels);
  regs.write(R::MaiConfig, kVc4HdmiMaiConfigBitReverse | kVc4HdmiMaiConfigFormatReverse | kVc4HdmiMaiChannelMask.place(mask));
  regs.write(R::MaiChannelMap, mai_channel_map(encoder_.variant(), mask));
  regs.write(R::AudioPacketConfig, kVc4HdmiAudioPacketZeroDataOnSampleFlat | kVc4HdmiAudioPacketZeroDataOnInactiveChannels |
                                       kVc4HdmiAudioPacketBFrameIdentifier.place(8) | kVc4HdmiAudioPacketCeaMask.place(mask));
  // 8: N/CTS (the encoder keeps the rate and rewrites them after each modeset).
  encoder_.set_audio(params.sample_rate, &frame);
  // 9: the audio infoframe, slot 4.
  if (encoder_.write_infoframe(frame) != HdmiStatus::Ok) [[unlikely]] {
    encoder_.set_audio(0, nullptr);
    prepared_ = false;
    return HdmiAudioStatus::PacketTimeout;
  }
  params_ = params;
  prepared_ = true;
  return HdmiAudioStatus::Ok;
}

HdmiAudioStatus HdmiAudio::start(ConstByteView ring, uint64_t period_bytes) {
  if (!open_) [[unlikely]] return HdmiAudioStatus::NotOpen;
  if (!prepared_) [[unlikely]] return HdmiAudioStatus::NotPrepared;
  if (!dma_) [[unlikely]] return HdmiAudioStatus::NoDma;
  if (ring.empty() || period_bytes == 0 || period_bytes % 4 != 0 || ring.size() % period_bytes != 0) [[unlikely]] return HdmiAudioStatus::BadBuffer;
  const uint64_t physical = driver::dma_bus_address(ring.data());
  if (physical % 4 != 0) [[unlikely]] return HdmiAudioStatus::BadBuffer;
  const Optional<uint64_t> source = audio_dma_source_address(config_.chip, physical, ring.size());
  const Optional<uint64_t> destination = mai_data_bus_address();
  if (!source.has_value() || !destination.has_value()) [[unlikely]] return HdmiAudioStatus::BadBuffer;
  if (dma_running_) stop();
  MaiDmaTransfer transfer;
  transfer.destination = *destination;
  transfer.source = *source;
  transfer.bytes = ring.size();
  transfer.period_bytes = period_bytes;
  if (!dma_->start_cyclic(transfer)) [[unlikely]] return HdmiAudioStatus::DmaRefused;
  dma_running_ = true;
  return HdmiAudioStatus::Ok;
}

void HdmiAudio::stop() {
  if (!dma_running_) return;
  dma_->stop();
  dma_running_ = false;
}

void HdmiAudio::close() {
  if (!open_) [[unlikely]] return;
  stop();
  using namespace reg;
  HdmiRegs& regs = encoder_.regs();
  // Shutdown 1: the MAI stops taking samples; the RNG goes off.
  regs.write(R::MaiCtl, kVc4HdMaiCtlDlate | kVc4HdMaiCtlErrore | kVc4HdMaiCtlErrorf);
  encoder_.phy().rng_disable();
  // 2: the audio infoframe slot stops, without waiting for its status.
  regs.clear_bits(R::RamPacketConfig, 1u << (kInfoframeAudio - 0x80));
  encoder_.set_audio(0, nullptr);
  // 3: three separate writes.
  regs.write(R::MaiCtl, kVc4HdMaiCtlReset);
  regs.write(R::MaiCtl, kVc4HdMaiCtlErrorf);
  regs.write(R::MaiCtl, kVc4HdMaiCtlFlush);
  open_ = false;
  prepared_ = false;
  encoder_.runtime_put();
}

}  // namespace hardware::vc4_display
