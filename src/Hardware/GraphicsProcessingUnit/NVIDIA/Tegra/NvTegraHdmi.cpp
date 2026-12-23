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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraHdmi.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraDisplayRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraUapi.hpp"

namespace hardware::nv_tegra {

namespace {

namespace E = uapi_err;
using driver::ResourceStatus;
using namespace hdmi_reg;

namespace pll0 = HDMI_NV_PDISP_SOR_PLL0_;
namespace pwr = HDMI_NV_PDISP_SOR_PWR_;
namespace seq = HDMI_NV_PDISP_SOR_SEQ_CTL_;
namespace inst = HDMI_NV_PDISP_SOR_SEQ_INST_;
namespace cstm = HDMI_NV_PDISP_SOR_CSTM_;
namespace st0 = HDMI_NV_PDISP_SOR_STATE0_;
namespace st1 = HDMI_NV_PDISP_SOR_STATE1_;
namespace st2 = HDMI_NV_PDISP_SOR_STATE2_;
namespace acr = HDMI_NV_PDISP_HDMI_ACR_1920_SUBPACK_HIGH_;
namespace an = HDMI_NV_PDISP_AUDIO_N_;
namespace ac0 = HDMI_NV_PDISP_AUDIO_CNTRL0_;
namespace sac0 = HDMI_NV_PDISP_SOR_AUDIO_CNTRL0_;
namespace gen = HDMI_NV_PDISP_HDMI_GENERIC_CTRL_;
namespace ifr = HDMI_NV_PDISP_HDMI_AVI_INFOFRAME_SUBPACK1_HIGH_;
namespace ints = HDMI_NV_PDISP_INT_STATUS_;
namespace scr = HDMI_NV_PDISP_SOR_AUDIO_HDA_CODEC_SCRATCH0_;

// The HDMI block's infoframe CTRL bits (12.10): ENABLE 0, OTHER 4, SINGLE 8.
constexpr uint32_t kInfoframeEnable = 0x1, kInfoframeOther = 0x10, kInfoframeSingle = 0x100;

constexpr uint32_t kFuseBit31 = 0x80000000u;
constexpr NvTegraHdmiChip kChips[] = {
    {NvTegraSoc::Tegra20, ArrayView<const tables::HdmiTmds>(tables::kTegra20HdmiTmds), HDMI_NV_PDISP_SOR_LANE_DRIVE_CURRENT, kFuseBit31, false, false, false},
    {NvTegraSoc::Tegra30, ArrayView<const tables::HdmiTmds>(tables::kTegra30HdmiTmds), HDMI_NV_PDISP_SOR_LANE_DRIVE_CURRENT, kFuseBit31, false, true, false},
    {NvTegraSoc::Tegra114, ArrayView<const tables::HdmiTmds>(tables::kTegra114HdmiTmds), HDMI_NV_PDISP_SOR_PAD_CTLS0, kFuseBit31, true, true, true},
    {NvTegraSoc::Tegra124, ArrayView<const tables::HdmiTmds>(tables::kTegra124HdmiTmds), HDMI_NV_PDISP_SOR_PAD_CTLS0, kFuseBit31, true, true, true},
};

// The AVAL register of each rate of kHdmiAudioRateHz (12.8 audio step 9).
constexpr uint32_t kAvalRegister[kHdmiAudioRates] = {
    HDMI_NV_PDISP_SOR_AUDIO_AVAL_0320, HDMI_NV_PDISP_SOR_AUDIO_AVAL_0441, HDMI_NV_PDISP_SOR_AUDIO_AVAL_0480, HDMI_NV_PDISP_SOR_AUDIO_AVAL_0882,
    HDMI_NV_PDISP_SOR_AUDIO_AVAL_0960, HDMI_NV_PDISP_SOR_AUDIO_AVAL_1764, HDMI_NV_PDISP_SOR_AUDIO_AVAL_1920,
};

constexpr const char* kSupplies[3] = {"hdmi", "pll", "vdd"};

uint64_t absolute_difference(uint64_t a, uint64_t b) { return a > b ? a - b : b - a; }

}  // namespace

const uint32_t kHdmiAudioRateHz[kHdmiAudioRates] = {32000, 44100, 48000, 88200, 96000, 176400, 192000};

const NvTegraHdmiChip* hdmi_chip(NvTegraSoc soc) {
  if (soc == NvTegraSoc::Tegra132) soc = NvTegraSoc::Tegra124;   // "as Tegra124" (1.1)
  for (const NvTegraHdmiChip& chip : kChips) {
    if (chip.soc == soc) return &chip;
  }
  return nullptr;
}

const tables::HdmiTmds& hdmi_tmds(const NvTegraHdmiChip& chip, uint64_t pixel_hz) {
  for (const tables::HdmiTmds& row : chip.tmds) {
    if (pixel_hz <= row.max_pixel_hz) return row;
  }
  return chip.tmds[chip.tmds.size() - 1];   // (unreachable: the last row has no limit)
}

Optional<NvTegraHdmiAcr> hdmi_acr(uint32_t sample_rate_hz, uint64_t pixel_hz) {
  if (sample_rate_hz == 0 || pixel_hz == 0) [[unlikely]] return Optional<NvTegraHdmiAcr>();
  // (pclk << 16) * N must fit 64 bits for every N up to afreq / 300: pixel clocks are far below 2^32 Hz, N below 2^17.
  if (pixel_hz > 0xFFFFFFFFull) [[unlikely]] return Optional<NvTegraHdmiAcr>();
  const uint64_t afreq = uint64_t{128} * sample_rate_hz;
  const uint64_t ideal = afreq / 1000;
  const uint64_t min_n = afreq / 1500, max_n = afreq / 300;
  bool found = false;
  uint64_t best_n = 0, best_cts = 0, best_aval = 0, best_error = 0;
  for (uint64_t n = min_n; n <= max_n; ++n) {
    if (n == 0) continue;
    const uint64_t aval_f = (uint64_t{24'000'000} << 16) * n / afreq;
    if ((aval_f & 0xFFFF) != 0) continue;   // AVAL = 24 MHz * N / afreq must be whole
    const uint64_t cts_f = (pixel_hz << 16) * n / afreq;
    const uint64_t cts = (cts_f & ~uint64_t{0xFFFF}) + ((cts_f & 0x8000) << 1);   // round half up
    const uint64_t error = absolute_difference(cts_f, cts);
    const bool better = !found || error < best_error || (error == best_error && absolute_difference(n, ideal) < absolute_difference(best_n, ideal));
    if (better) {
      found = true;
      best_n = n;
      best_cts = cts >> 16;
      best_aval = aval_f >> 16;
      best_error = error;
    }
  }
  if (!found) [[unlikely]] return Optional<NvTegraHdmiAcr>();
  // AUDIO_N holds N - 1 in 20 bits, the ACR subpack CTS in 24 bits; a CTS of 0 regenerates no clock.
  if (best_n - 1 > 0xFFFFF || best_cts == 0 || best_cts > 0xFFFFFF) [[unlikely]] return Optional<NvTegraHdmiAcr>();
  NvTegraHdmiAcr result;
  result.n = static_cast<uint32_t>(best_n);
  result.cts = static_cast<uint32_t>(best_cts);
  result.aval = static_cast<uint32_t>(best_aval);
  return result;
}

Optional<uint32_t> hdmi_audio_rate_index(uint32_t sample_rate_hz) {
  for (uint32_t i = 0; i < kHdmiAudioRates; ++i) {
    if (kHdmiAudioRateHz[i] == sample_rate_hz) return i;
  }
  return Optional<uint32_t>();
}

uint32_t hdmi_audio_fs(uint32_t index) {
  namespace fs = HDMI_NV_PDISP_AUDIO_FS_;
  const uint32_t f = kHdmiAudioRateHz[index < kHdmiAudioRates ? index : 0];
  const uint32_t eight_half = static_cast<uint32_t>(uint64_t{8} * kHdmiAudioClockHz / (uint64_t{f} * 128));
  const uint32_t delta = f > 96000 ? 2 : f > 48000 ? 6 : 9;
  return fs::AUDIO_FS_LOW(eight_half - delta) | fs::AUDIO_FS_HIGH(eight_half + delta);
}

uint32_t hdmi_max_ac_packet(const NvTegraMode& mode) {
  const uint32_t blanking = mode.htotal > mode.hdisplay ? mode.htotal - mode.hdisplay : 0;   // hsw + hbp + hfp
  const uint32_t overhead = kHdmiRekey + 18;
  const uint32_t value = blanking > overhead ? (blanking - overhead) / 32 : 0;
  return value < 31 ? value : 31;
}

Optional<uint32_t> hdmi_pulse2_start(const NvTegraMode& mode) {
  const Optional<NvTegraTimings> t = mode_timings(mode);
  if (!t.has_value()) [[unlikely]] return Optional<uint32_t>();
  const uint32_t hsw = t.value().sync_width & 0xFFFF, hbp = t.value().back_porch & 0xFFFF;
  if (1 + hsw + hbp < 10) [[unlikely]] return Optional<uint32_t>();
  return 1 + hsw + hbp - 10;
}

uint32_t hdmi_refclk(uint64_t hz) {
  namespace rc = HDMI_NV_PDISP_SOR_REFCLK_;
  const uint32_t div82 = static_cast<uint32_t>(hz / 1'000'000 * 4);
  return rc::SOR_REFCLK_DIV_INT(div82 >> 2) | rc::SOR_REFCLK_DIV_FRAC(div82);
}

NvTegraDcClock hdmi_dc_clock(uint64_t pixel_hz) {
  NvTegraDcClock clock;
  clock.dc_hz = pixel_hz;
  clock.parent_hz = pixel_hz;
  clock.shift_divider = 0;
  return clock;
}

// --- the block

NvTegraHdmi::~NvTegraHdmi() {
  work_.stop();
  if (attached_) detach_interrupt();
}

bool NvTegraHdmi::initialize(const Config& config) {
  if (initialized_ || !config.device || !config.soc || !config.registers || !config.time) [[unlikely]] return false;
  const NvTegraHdmiChip* chip = hdmi_chip(config.soc->soc);
  if (!chip) [[unlikely]] return false;
  if (config.registers->length() < uint64_t{HDMI_NV_PDISP_SOR_PAD_CTLS0 + 1} * 4) [[unlikely]] return false;
  config_ = config;
  chip_ = chip;
  initialized_ = true;
  work_started_ = work_.start("tegra-hdmi", &work_routine, this);
  (void)status_.assign("off");
  return true;
}

uint32_t NvTegraHdmi::read(uint32_t word) { return config_.registers->read32(uint64_t{word} * 4); }

void NvTegraHdmi::write(uint32_t word, uint32_t value) { config_.registers->write32(uint64_t{word} * 4, value); }

void NvTegraHdmi::fail(const char* step) {
  status_.clear();
  (void)status_.append("hdmi: ");
  (void)status_.append(step);
}

int NvTegraHdmi::resource_error(const char* what, StringView name, ResourceStatus status) {
  status_.clear();
  (void)status_.append("hdmi: ");
  (void)status_.append(what);
  (void)status_.append(" ");
  (void)status_.append(name);
  (void)status_.append(": ");
  (void)status_.append(driver::resource_status_name(status));
  return status == ResourceStatus::Timeout ? E::kEtimedout : E::kEio;
}

// 15.1 resume: supplies (4.2), clock on, 1-2 ms, reset released. Every failure undoes what was done. Unsupported (firmware-owned) counts as done.
int NvTegraHdmi::power_up() {
  if (powered_) return 0;
  driver::IResourceControl* r = config_.resources;
  const driver::PlatformDevice& d = *config_.device;
  if (r) {
    for (uint32_t i = 0; i < 3; ++i) {
      const ResourceStatus s = r->supply_enable(d, kSupplies[i]);
      if (s == ResourceStatus::Ok) supplies_on_[i] = true;
      if (s == ResourceStatus::Ok || s == ResourceStatus::NotFound || s == ResourceStatus::Unsupported) continue;
      for (uint32_t j = i; j-- > 0;) {
        if (supplies_on_[j]) (void)r->supply_disable(d, kSupplies[j]);
        supplies_on_[j] = false;
      }
      return resource_error("supply", kSupplies[i], s);
    }
    ResourceStatus s = r->clock_enable(d, "hdmi");
    if (s != ResourceStatus::Ok && s != ResourceStatus::Unsupported) [[unlikely]] {
      for (uint32_t j = 3; j-- > 0;) {
        if (supplies_on_[j]) (void)r->supply_disable(d, kSupplies[j]);
        supplies_on_[j] = false;
      }
      return resource_error("clock", "hdmi", s);
    }
    config_.time->delay_us(1000);
    s = r->reset_release(d, "hdmi");
    if (s != ResourceStatus::Ok && s != ResourceStatus::Unsupported) [[unlikely]] {
      (void)r->clock_disable(d, "hdmi");
      for (uint32_t j = 3; j-- > 0;) {
        if (supplies_on_[j]) (void)r->supply_disable(d, kSupplies[j]);
        supplies_on_[j] = false;
      }
      return resource_error("reset", "hdmi", s);
    }
  }
  __atomic_store_n(&powered_, true, __ATOMIC_RELEASE);
  return 0;
}

// 15.1 suspend: reset asserted, 1-2 ms, clock off; then the supplies.
void NvTegraHdmi::power_down() {
  if (!powered_) return;
  __atomic_store_n(&powered_, false, __ATOMIC_RELEASE);
  driver::IResourceControl* r = config_.resources;
  if (!r) return;
  const driver::PlatformDevice& d = *config_.device;
  (void)r->reset_assert(d, "hdmi");
  config_.time->delay_us(1000);
  (void)r->clock_disable(d, "hdmi");
  for (uint32_t j = 3; j-- > 0;) {
    if (supplies_on_[j]) (void)r->supply_disable(d, kSupplies[j]);
    supplies_on_[j] = false;
  }
}

void NvTegraHdmi::attach_interrupt() {
  if (attached_ || !config_.interrupts || !config_.has_interrupt) return;
  attached_ = config_.interrupts->attach(config_.interrupt_number, config_.interrupt_level, config_.interrupt_active_high, &interrupt_routine, this, "tegra-hdmi");
}

void NvTegraHdmi::detach_interrupt() {
  if (!attached_) return;
  config_.interrupts->detach(config_.interrupt_number, &interrupt_routine, this);
  attached_ = false;
}

// The fast routine (14.2): INT_STATUS written back; CODEC_SCRATCH0 hands the format change to the deferred work.
bool NvTegraHdmi::interrupt_routine(void* context) { return static_cast<NvTegraHdmi*>(context)->acknowledge(); }

bool NvTegraHdmi::acknowledge() {
  if (!__atomic_load_n(&powered_, __ATOMIC_ACQUIRE)) return false;
  const uint32_t status = read(HDMI_NV_PDISP_INT_STATUS);
  if (status == 0) return false;
  write(HDMI_NV_PDISP_INT_STATUS, status);
  if (status & ints::INT_CODEC_SCRATCH0) {
    __atomic_store_n(&scratch_pending_, true, __ATOMIC_RELEASE);
    work_.signal();
  }
  return true;
}

void NvTegraHdmi::work_routine(void* context) { static_cast<NvTegraHdmi*>(context)->service(); }

// CODEC_SCRATCH0 (14.2): a valid format sets the audio up again for it; an invalid one stops the audio and its infoframe.
void NvTegraHdmi::service() {
  kernel::ScopedMutex guard(mutex_);
  if (!__atomic_exchange_n(&scratch_pending_, false, __ATOMIC_ACQ_REL)) return;
  if (!enabled_ || !powered_ || !chip_->has_hda) return;
  __atomic_add_fetch(&scratch_events_, 1, __ATOMIC_ACQ_REL);
  const uint32_t value = read(HDMI_NV_PDISP_SOR_AUDIO_HDA_CODEC_SCRATCH0);
  if (!(value & scr::SOR_AUDIO_HDA_CODEC_SCRATCH0_VALID)) {
    write(HDMI_NV_PDISP_HDMI_AUDIO_INFOFRAME_CTRL, read(HDMI_NV_PDISP_HDMI_AUDIO_INFOFRAME_CTRL) & ~(kInfoframeEnable | kInfoframeOther | kInfoframeSingle));
    disable_audio();
    return;
  }
  const NvTegraHdaFormat format = decode_hda_format(value & scr::SOR_AUDIO_HDA_CODEC_SCRATCH0_FMT_MASK);
  sample_rate_ = format.rate_hz;
  channels_ = format.channels;
  if (sink_.dvi) return;   // a DVI sink takes no audio
  if (setup_audio() != 0) {
    disable_audio();
    return;
  }
  start_audio();
}

// After a successful audio set-up on a running HDMI sink: an output that fell back to DVI at enable (no N/CTS then) becomes HDMI now that the audio has a
// clock (12.8 steps 9, 10 and 17), the audio infoframe follows the channel count, and the audio is sent.
void NvTegraHdmi::start_audio() {
  if (dvi_) {
    dvi_ = false;
    write(HDMI_NV_PDISP_HDMI_CTRL, read(HDMI_NV_PDISP_HDMI_CTRL) | HDMI_NV_PDISP_HDMI_CTRL_::HDMI_CTRL_ENABLE);
    write_infoframe(HDMI_NV_PDISP_HDMI_AVI_INFOFRAME_HEADER, avi_infoframe(sink_.mode, sink_.picture_aspect), 2);
    write(HDMI_NV_PDISP_HDMI_AVI_INFOFRAME_CTRL, read(HDMI_NV_PDISP_HDMI_AVI_INFOFRAME_CTRL) | kInfoframeEnable);
    if (sink_.stereo) {
      write_infoframe(HDMI_NV_PDISP_HDMI_GENERIC_HEADER, stereo_vendor_infoframe(), 4);
      write(HDMI_NV_PDISP_HDMI_GENERIC_CTRL, read(HDMI_NV_PDISP_HDMI_GENERIC_CTRL) | gen::GENERIC_CTRL_ENABLE);
    }
    (void)status_.assign("running (HDMI)");
  }
  write_infoframe(HDMI_NV_PDISP_HDMI_AUDIO_INFOFRAME_HEADER, audio_infoframe(channels_), 1);
  write(HDMI_NV_PDISP_HDMI_AUDIO_INFOFRAME_CTRL, read(HDMI_NV_PDISP_HDMI_AUDIO_INFOFRAME_CTRL) | kInfoframeEnable);
  enable_audio();
}

void NvTegraHdmi::poll() {
  {
    kernel::ScopedMutex guard(mutex_);
    if (!attached_ && powered_) (void)acknowledge();
  }
  (void)work_.pump();
}

// 12.10: header, then the subpacks the registers have (`max_subpacks`); bytes past them must be 0 in every frame this block sends.
void NvTegraHdmi::write_infoframe(uint32_t header, const NvTegraInfoframe& frame, uint32_t max_subpacks) {
  write(header, infoframe_header_word(frame));
  const uint32_t subpacks = infoframe_subpacks(frame) < max_subpacks ? infoframe_subpacks(frame) : max_subpacks;
  for (uint32_t k = 0; k < subpacks; ++k) {
    write(header + 1 + 2 * k, infoframe_subpack_low(frame, k));
    write(header + 2 + 2 * k, infoframe_subpack_high(frame, k));
  }
}

void NvTegraHdmi::disable_infoframes() {
  constexpr uint32_t kOff = ~(kInfoframeEnable | kInfoframeOther | kInfoframeSingle);
  if (sink_.stereo) write(HDMI_NV_PDISP_HDMI_GENERIC_CTRL, read(HDMI_NV_PDISP_HDMI_GENERIC_CTRL) & ~gen::GENERIC_CTRL_ENABLE);
  disable_audio();
  write(HDMI_NV_PDISP_HDMI_AUDIO_INFOFRAME_CTRL, read(HDMI_NV_PDISP_HDMI_AUDIO_INFOFRAME_CTRL) & kOff);
  write(HDMI_NV_PDISP_HDMI_AVI_INFOFRAME_CTRL, read(HDMI_NV_PDISP_HDMI_AVI_INFOFRAME_CTRL) & kOff);
}

void NvTegraHdmi::enable_audio() {
  write(HDMI_NV_PDISP_HDMI_GENERIC_CTRL, read(HDMI_NV_PDISP_HDMI_GENERIC_CTRL) | gen::GENERIC_CTRL_AUDIO);
  audio_on_ = true;
}

void NvTegraHdmi::disable_audio() {
  write(HDMI_NV_PDISP_HDMI_GENERIC_CTRL, read(HDMI_NV_PDISP_HDMI_GENERIC_CTRL) & ~gen::GENERIC_CTRL_AUDIO);
  audio_on_ = false;
}

// 12.8 audio steps 1-9 (step 10, the enable, is the caller's). Everything is worked out before the first write: a failure writes nothing.
int NvTegraHdmi::setup_audio() {
  const NvTegraHdmiAudioSource source = config_.audio_source;
  if (source == NvTegraHdmiAudioSource::Hda && !chip_->has_hda) [[unlikely]] return E::kEinval;   // Tegra20 has no HDA
  const Optional<uint32_t> index = hdmi_audio_rate_index(sample_rate_);
  if (!index.has_value()) [[unlikely]] return E::kEinval;   // HDMI carries 32-192 kHz only; no FS window or AVAL register exists for another rate
  const Optional<NvTegraHdmiAcr> config = hdmi_acr(sample_rate_, pixel_hz_);
  if (!config.has_value()) [[unlikely]] return E::kEinval;
  const NvTegraHdmiAcr& a = config.value();
  // 1, 2: the source.
  uint32_t source_bits = 0;
  if (source == NvTegraHdmiAudioSource::Spdif) source_bits = chip_->has_hda ? sac0::SOR_AUDIO_CNTRL0_SOURCE_SELECT_SPDIF : ac0::AUDIO_CNTRL0_SOURCE_SELECT_SPDIF;
  if (source == NvTegraHdmiAudioSource::Hda) source_bits = sac0::SOR_AUDIO_CNTRL0_SOURCE_SELECT_HDAL;
  if (chip_->has_hda) write(HDMI_NV_PDISP_SOR_AUDIO_CNTRL0, source_bits | (channels_ == 2 ? sac0::SOR_AUDIO_CNTRL0_INJECT_NULLSMPL : 0));
  write(HDMI_NV_PDISP_AUDIO_CNTRL0,
        ac0::AUDIO_CNTRL0_FRAMES_PER_BLOCK(0xC0) | ac0::AUDIO_CNTRL0_ERROR_TOLERANCE(6) | (chip_->has_hda ? 0 : source_bits));
  // 3: HBR.
  if (chip_->has_hbr) {
    write(HDMI_NV_PDISP_SOR_AUDIO_SPARE0, read(HDMI_NV_PDISP_SOR_AUDIO_SPARE0) | HDMI_NV_PDISP_SOR_AUDIO_SPARE0_::SOR_AUDIO_SPARE0_HBR_ENABLE);
  }
  // The FS windows of the seven rates.
  for (uint32_t i = 0; i < kHdmiAudioRates; ++i) write(HDMI_NV_PDISP_AUDIO_FS(i), hdmi_audio_fs(i));
  // 4-8: ACR.
  write(HDMI_NV_PDISP_HDMI_ACR_CTRL, 0);
  write(HDMI_NV_PDISP_AUDIO_N, an::AUDIO_N_RESETF | an::AUDIO_N_GENERATE_ALTERNATE | an::AUDIO_N_VALUE(a.n - 1));
  write(HDMI_NV_PDISP_HDMI_ACR_0441_SUBPACK_HIGH, acr::ACR_SUBPACK_N(a.n) | acr::ACR_ENABLE);
  write(HDMI_NV_PDISP_HDMI_ACR_0441_SUBPACK_LOW, acr::ACR_SUBPACK_CTS(a.cts));
  namespace sp = HDMI_NV_PDISP_HDMI_SPARE_;
  write(HDMI_NV_PDISP_HDMI_SPARE, sp::SPARE_HW_CTS | sp::SPARE_FORCE_SW_CTS | sp::SPARE_CTS_RESET_VAL(1));
  write(HDMI_NV_PDISP_AUDIO_N, read(HDMI_NV_PDISP_AUDIO_N) & ~an::AUDIO_N_RESETF);
  // 9: AVAL.
  if (chip_->has_hda) write(kAvalRegister[index.value()], a.aval);
  return 0;
}

// 12.8 step 8: the ELD buffer, 96 entries of (index << 8) | byte, then ELDV | PD.
void NvTegraHdmi::write_eld() {
  const uint32_t size = sink_.eld_size < kHdmiEldBytes ? sink_.eld_size : kHdmiEldBytes;
  for (uint32_t i = 0; i < kHdmiEldBytes; ++i) write(HDMI_NV_PDISP_SOR_AUDIO_HDA_ELD_BUFWR, i << 8 | (i < size ? sink_.eld[i] : 0));
  namespace pr = HDMI_NV_PDISP_SOR_AUDIO_HDA_PRESENSE_;
  write(HDMI_NV_PDISP_SOR_AUDIO_HDA_PRESENSE, pr::SOR_AUDIO_HDA_PRESENSE_VALID | pr::SOR_AUDIO_HDA_PRESENSE_PRESENT);
}

// 12.8 TMDS settings.
void NvTegraHdmi::program_tmds() {
  const tables::HdmiTmds& row = hdmi_tmds(*chip_, pixel_hz_);
  write(HDMI_NV_PDISP_SOR_PLL0, row.pll0);
  write(HDMI_NV_PDISP_SOR_PLL1, row.pll1);
  write(HDMI_NV_PDISP_PE_CURRENT, row.pe_current);
  write(HDMI_NV_PDISP_SOR_LANE_DRIVE_CURRENT, row.drive_current);
  write(chip_->fuse_register, read(chip_->fuse_register) | chip_->fuse_value);
  if (chip_->has_peak_current) write(HDMI_NV_PDISP_SOR_IO_PEAK_CURRENT, row.peak_current);
}

// 12.8 enable steps 2-17 (step 1's interrupt set-up and performance state are done by enable()).
int NvTegraHdmi::program(NvTegraDc& dc) {
  const NvTegraMode& mode = sink_.mode;
  // 2. PLL out of power-down.
  write(HDMI_NV_PDISP_SOR_PLL0, read(HDMI_NV_PDISP_SOR_PLL0) & ~pll0::SOR_PLL_PDBG);
  config_.time->delay_us(10);
  write(HDMI_NV_PDISP_SOR_PLL0, read(HDMI_NV_PDISP_SOR_PLL0) & ~pll0::SOR_PLL_PWR);
  // 3, 4. The head's timing options, colour and H_PULSE2.
  const uint32_t start = hdmi_pulse2_start(mode).value();   // (checked by enable())
  dc.locked([&](NvTegraDc& d) {
    namespace pp = dc_reg::DC_DISP_PP_SELECT_D_;
    namespace cc = dc_reg::DC_DISP_DISP_COLOR_CONTROL_;
    d.write(dc_reg::DC_DISP_DISP_TIMING_OPTIONS, dc_reg::DC_DISP_DISP_TIMING_OPTIONS_::VSYNC_H_POSITION(1));
    d.write(dc_reg::DC_DISP_DISP_COLOR_CONTROL, cc::DITHER_CONTROL_DISABLE | cc::BASE_COLOR_SIZE888);
    d.write(dc_reg::DC_DISP_DISP_SIGNAL_OPTIONS0, dc_reg::DC_DISP_DISP_SIGNAL_OPTIONS0_::H_PULSE2_ENABLE);   // a plain write (16)
    d.write(dc_reg::DC_DISP_H_PULSE2_CONTROL, pp::PULSE_LAST_END_A | pp::PULSE_QUAL_VACTIVE | pp::PULSE_POLARITY_HIGH | pp::PULSE_MODE_NORMAL);
    d.write(dc_reg::DC_DISP_H_PULSE2_POSITION_A, pp::PULSE_END(start + 8) | pp::PULSE_START(start));
  });
  // 5. VSYNC window.
  namespace vw = HDMI_NV_PDISP_HDMI_VSYNC_WINDOW_;
  write(HDMI_NV_PDISP_HDMI_VSYNC_WINDOW, vw::VSYNC_WINDOW_END(0x210) | vw::VSYNC_WINDOW_START(0x200) | vw::VSYNC_WINDOW_ENABLE);
  // 6. Source head and video range (as the reference: FULL for 720x480 and 720x576, LIMITED otherwise; 16).
  namespace ic = HDMI_NV_PDISP_INPUT_CONTROL_;
  const bool sd = mode.hdisplay == 720 && (mode.vdisplay == 480 || mode.vdisplay == 576);
  write(HDMI_NV_PDISP_INPUT_CONTROL, (dc.pipe() ? ic::HDMI_SRC_DISPLAYB : ic::HDMI_SRC_DISPLAYA) | (sd ? ic::ARM_VIDEO_RANGE_FULL : ic::ARM_VIDEO_RANGE_LIMITED));
  // 7. Reference clock from the block's clock.
  uint64_t rate = config_.resources ? config_.resources->clock_rate(*config_.device, "hdmi") : 0;
  if (rate == 0) rate = pixel_hz_;
  write(HDMI_NV_PDISP_SOR_REFCLK, hdmi_refclk(rate));
  // 8. Audio, then the ELD.
  dvi_ = sink_.dvi;
  bool audio_ready = false;
  if (!dvi_ && sample_rate_ > 0) {
    audio_ready = setup_audio() == 0;
    if (!audio_ready) dvi_ = true;
  }
  if (chip_->has_hda) write_eld();
  // 9. HDMI_CTRL.
  namespace hc = HDMI_NV_PDISP_HDMI_CTRL_;
  write(HDMI_NV_PDISP_HDMI_CTRL, hc::HDMI_CTRL_REKEY(kHdmiRekey) | hc::HDMI_CTRL_MAX_AC_PACKET(hdmi_max_ac_packet(mode)) | (dvi_ ? 0 : hc::HDMI_CTRL_ENABLE));
  // 10. Infoframes.
  if (!dvi_) {
    write_infoframe(HDMI_NV_PDISP_HDMI_AVI_INFOFRAME_HEADER, avi_infoframe(mode, sink_.picture_aspect), 2);
    write_infoframe(HDMI_NV_PDISP_HDMI_AUDIO_INFOFRAME_HEADER, audio_infoframe(channels_), 1);
    if (sink_.stereo) write_infoframe(HDMI_NV_PDISP_HDMI_GENERIC_HEADER, stereo_vendor_infoframe(), 4);
  }
  // 11. TMDS.
  program_tmds();
  // 12. Sequencer.
  write(HDMI_NV_PDISP_SOR_SEQ_CTL, seq::SOR_SEQ_PU_PC(0) | seq::SOR_SEQ_PU_PC_ALT(0) | seq::SOR_SEQ_PD_PC(8) | seq::SOR_SEQ_PD_PC_ALT(8));
  const uint32_t instruction = inst::SOR_SEQ_INST_WAIT_TIME(1) | inst::SOR_SEQ_INST_WAIT_UNITS_VSYNC | inst::SOR_SEQ_INST_HALT | inst::SOR_SEQ_INST_PIN_A_LOW |
                               inst::SOR_SEQ_INST_PIN_B_LOW | inst::SOR_SEQ_INST_DRIVE_PWM_OUT_LO;
  write(HDMI_NV_PDISP_SOR_SEQ_INST(0), instruction);
  write(HDMI_NV_PDISP_SOR_SEQ_INST(8), instruction);
  // 13. CSTM.
  uint32_t value = read(HDMI_NV_PDISP_SOR_CSTM);
  value &= ~(cstm::SOR_CSTM_ROTCLK_FIELD | cstm::SOR_CSTM_LVDS_ENABLE | cstm::SOR_CSTM_MODE_MASK);
  value |= cstm::SOR_CSTM_ROTCLK(2) | cstm::SOR_CSTM_PLLDIV | cstm::SOR_CSTM_MODE_TMDS;
  write(HDMI_NV_PDISP_SOR_CSTM, value);
  // 14. Power state, polled up to 1000 reads.
  const uint32_t power = pwr::SOR_PWR_NORMAL_STATE_PU | pwr::SOR_PWR_NORMAL_START_NORMAL | pwr::SOR_PWR_SAFE_STATE_PD;
  write(HDMI_NV_PDISP_SOR_PWR, power | pwr::SOR_PWR_SETTING_NEW_TRIGGER);
  write(HDMI_NV_PDISP_SOR_PWR, power | pwr::SOR_PWR_SETTING_NEW_DONE);
  bool settled = false;
  for (uint32_t i = 0; i < 1000; ++i) {
    if (!(read(HDMI_NV_PDISP_SOR_PWR) & pwr::SOR_PWR_SETTING_NEW_PENDING)) {
      settled = true;
      break;
    }
  }
  if (!settled) [[unlikely]] {
    fail("SOR_PWR setting still pending");
    return E::kEtimedout;
  }
  // 15. State 2.
  write(HDMI_NV_PDISP_SOR_STATE2, st2::SOR_STATE_ASY_CRCMODE_COMPLETE | st2::SOR_STATE_ASY_OWNER_HEAD0 | st2::SOR_STATE_ASY_SUBOWNER_BOTH |
                                      st2::SOR_STATE_ASY_PROTOCOL_SINGLE_TMDS_A | st2::SOR_STATE_ASY_DEPOL_POS |
                                      (mode.hsync_negative ? st2::SOR_STATE_ASY_HSYNCPOL_NEG : st2::SOR_STATE_ASY_HSYNCPOL_POS) |
                                      (mode.vsync_negative ? st2::SOR_STATE_ASY_VSYNCPOL_NEG : st2::SOR_STATE_ASY_VSYNCPOL_POS));
  // 16. State 1 and the update.
  write(HDMI_NV_PDISP_SOR_STATE1, st1::SOR_STATE_ASY_HEAD_OPMODE_AWAKE | st1::SOR_STATE_ASY_ORMODE_NORMAL);
  write(HDMI_NV_PDISP_SOR_STATE0, 0);
  write(HDMI_NV_PDISP_SOR_STATE0, st0::SOR_STATE_UPDATE);
  write(HDMI_NV_PDISP_SOR_STATE1, read(HDMI_NV_PDISP_SOR_STATE1) | st1::SOR_STATE_ATTACHED);
  write(HDMI_NV_PDISP_SOR_STATE0, 0);
  // 17. The head drives HDMI; then the infoframes and the audio.
  dc.locked([](NvTegraDc& d) {
    d.write(dc_reg::DC_DISP_DISP_WIN_OPTIONS, d.read(dc_reg::DC_DISP_DISP_WIN_OPTIONS) | dc_reg::DC_DISP_DISP_WIN_OPTIONS_::HDMI_ENABLE);
    d.commit_general();
  });
  if (!dvi_) {
    write(HDMI_NV_PDISP_HDMI_AVI_INFOFRAME_CTRL, read(HDMI_NV_PDISP_HDMI_AVI_INFOFRAME_CTRL) | kInfoframeEnable);
    write(HDMI_NV_PDISP_HDMI_AUDIO_INFOFRAME_CTRL, read(HDMI_NV_PDISP_HDMI_AUDIO_INFOFRAME_CTRL) | kInfoframeEnable);
    if (sink_.stereo) write(HDMI_NV_PDISP_HDMI_GENERIC_CTRL, read(HDMI_NV_PDISP_HDMI_GENERIC_CTRL) | gen::GENERIC_CTRL_ENABLE);
    if (audio_ready) enable_audio();
  }
  return 0;
}

int NvTegraHdmi::enable(NvTegraDc& dc, const NvTegraHdmiSink& sink) {
  kernel::ScopedMutex guard(mutex_);
  if (!initialized_) [[unlikely]] return E::kEnodev;
  if (enabled_ || sleeping_) [[unlikely]] return E::kEbusy;
  if (dc.nvdisplay() || !dc.enabled()) [[unlikely]] return E::kEinval;
  if (sink.mode.clock_khz == 0 || sink.mode.interlaced || sink.eld_size > kHdmiEldBytes || !hdmi_pulse2_start(sink.mode).has_value()) [[unlikely]] {
    fail("mode not supported");
    return E::kEinval;
  }
  sink_ = sink;
  dc_ = &dc;
  pixel_hz_ = uint64_t{sink.mode.clock_khz} * 1000;
  int error = power_up();
  if (error != 0) [[unlikely]] return error;
  // The block's clock at the pixel clock (its rate feeds SOR_REFCLK, step 7). A clock the platform cannot set keeps its rate.
  if (config_.resources) {
    const ResourceStatus s = config_.resources->clock_set_rate(*config_.device, "hdmi", pixel_hz_);
    if (s != ResourceStatus::Ok && s != ResourceStatus::Unsupported && s != ResourceStatus::NotFound) [[unlikely]] {
      error = resource_error("clock rate", "hdmi", s);
      power_down();
      return error;
    }
    // 1. The DC's performance state for the pixel clock (Tegra20/30: the DC's OPP table; 0 microvolts: the table's voltage for that rate).
    if (chip_->soc == NvTegraSoc::Tegra20 || chip_->soc == NvTegraSoc::Tegra30) {
      const ResourceStatus o = config_.resources->set_operating_point(*dc.config().device, pixel_hz_, 0);
      if (o == ResourceStatus::Failed || o == ResourceStatus::Timeout) [[unlikely]] {
        error = resource_error("operating point", "dc", o);
        power_down();
        return error;
      }
    }
  }
  attach_interrupt();
  // 1. The codec scratch interrupt.
  write(HDMI_NV_PDISP_INT_ENABLE, ints::INT_CODEC_SCRATCH0);
  write(HDMI_NV_PDISP_INT_MASK, ints::INT_CODEC_SCRATCH0);
  error = program(dc);
  if (error != 0) [[unlikely]] {
    write(HDMI_NV_PDISP_INT_ENABLE, 0);
    write(HDMI_NV_PDISP_INT_MASK, 0);
    detach_interrupt();
    power_down();
    return error;
  }
  __atomic_store_n(&enabled_, true, __ATOMIC_RELEASE);
  (void)status_.assign(dvi_ ? "running (DVI)" : "running (HDMI)");
  return 0;
}

int NvTegraHdmi::disable() {
  kernel::ScopedMutex guard(mutex_);
  if (!enabled_) [[unlikely]] return E::kEinval;
  if (dc_ && dc_->enabled()) {
    dc_->locked([](NvTegraDc& d) {
      d.write(dc_reg::DC_DISP_DISP_WIN_OPTIONS, d.read(dc_reg::DC_DISP_DISP_WIN_OPTIONS) & ~dc_reg::DC_DISP_DISP_WIN_OPTIONS_::HDMI_ENABLE);
      d.commit_general();
    });
  }
  if (!dvi_) disable_infoframes();
  write(HDMI_NV_PDISP_INT_ENABLE, 0);
  write(HDMI_NV_PDISP_INT_MASK, 0);
  detach_interrupt();
  __atomic_store_n(&scratch_pending_, false, __ATOMIC_RELEASE);
  audio_on_ = false;
  power_down();
  __atomic_store_n(&enabled_, false, __ATOMIC_RELEASE);
  (void)status_.assign("off");
  return 0;
}

int NvTegraHdmi::set_audio_params(uint32_t sample_rate_hz, uint32_t channels) {
  kernel::ScopedMutex guard(mutex_);
  if (!initialized_) [[unlikely]] return E::kEnodev;
  if (chip_->has_hda) [[unlikely]] return E::kEopnotsupp;
  if (sample_rate_hz == 0 || channels == 0 || channels > 8) [[unlikely]] return E::kEinval;
  sample_rate_ = sample_rate_hz;
  channels_ = channels;
  if (!enabled_ || sink_.dvi) return 0;
  const int error = setup_audio();
  if (error != 0) [[unlikely]] {
    disable_audio();
    return error;
  }
  start_audio();
  return 0;
}

void NvTegraHdmi::suspend() {
  bool was_enabled;
  {
    kernel::ScopedMutex guard(mutex_);
    if (sleeping_) return;
    was_enabled = enabled_;
  }
  if (was_enabled) (void)disable();
  kernel::ScopedMutex guard(mutex_);
  resume_enabled_ = was_enabled;
  sleeping_ = true;
}

int NvTegraHdmi::resume() {
  NvTegraDc* dc;
  NvTegraHdmiSink sink;
  {
    kernel::ScopedMutex guard(mutex_);
    if (!sleeping_) return 0;
    sleeping_ = false;
    if (!resume_enabled_) return 0;
    resume_enabled_ = false;
    dc = dc_;
    sink = sink_;
  }
  return dc ? enable(*dc, sink) : E::kEinval;
}

}  // namespace hardware::nv_tegra
