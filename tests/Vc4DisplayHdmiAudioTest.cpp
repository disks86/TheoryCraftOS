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

// HDMI audio of Vc4Display (D11, docs/Hardware/Broadcom/Vc4Display.md section 12.9 and Vc4Display.Downstream.md section 6) against
// FakeVc4DisplayHdmi: the rational divider against a brute-force search, the rate codes, the channel maps and thresholds of each variant, N and CTS, the
// bus addresses the DMA uses, the startup / prepare / shutdown register sequences of BCM2711 and BCM2835 as exact writes, the audio infoframe in packet
// RAM slot 4, N/CTS and the infoframe again after a modeset, and every refusal and failure path. Expected values are worked out by hand from the
// document (written next to each check), not from the code.
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "FakeVc4DisplayHdmiRig.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayHdmiAudio.hpp"
#include "Utility/ByteBuffer.hpp"

using namespace hardware;
using namespace hardware::vc4_display;
using namespace drivertest;
using R = HdmiRegister;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

// Optional has no comparison of its own: equal when both are empty or both hold equal values.
template <typename T>
bool operator==(const Optional<T>& a, const Optional<T>& b) {
  if (a.has_value() != b.has_value()) return false;
  return !a.has_value() || *a == *b;
}

namespace {

const DisplayMode k1080p{148500, 1920, 2008, 2052, 2200, 1080, 1084, 1089, 1125, false, false};
const DisplayMode k720p{74250, 1280, 1390, 1430, 1650, 720, 725, 730, 750, false, false};

class FakeMaiDma final : public IMaiDma {
 public:
  bool refuse = false;
  int starts = 0, stops = 0;
  bool running = false;
  MaiDmaTransfer last;
  bool start_cyclic(const MaiDmaTransfer& transfer) override {
    ++starts;
    if (refuse) return false;
    last = transfer;
    running = true;
    return true;
  }
  void stop() override {
    ++stops;
    running = false;
  }
};

// |n/m - x| for x = num/den, compared exactly: returns |n * den - num * m| / (m * den) as the pair (numerator, denominator).
struct Error {
  unsigned __int128 top, bottom;
};
bool less_or_equal(const Error& a, const Error& b) { return a.top * b.bottom <= b.top * a.bottom; }
Error error_of(uint64_t n, uint64_t m, uint64_t num, uint64_t den) {
  const unsigned __int128 lhs = static_cast<unsigned __int128>(n) * den, rhs = static_cast<unsigned __int128>(num) * m;
  return {lhs > rhs ? lhs - rhs : rhs - lhs, static_cast<unsigned __int128>(m) * den};
}
// The smallest error any n/m inside the limits reaches.
Error brute_force(uint64_t num, uint64_t den, uint64_t max_n, uint64_t max_m) {
  Error best{~static_cast<unsigned __int128>(0) >> 1, 1};
  for (uint64_t m = 1; m <= max_m; ++m) {
    const unsigned __int128 scaled = static_cast<unsigned __int128>(num) * m;
    for (unsigned __int128 n : {scaled / den, scaled / den + 1}) {
      const uint64_t clipped = n > max_n ? max_n : static_cast<uint64_t>(n);
      const Error e = error_of(clipped, m, num, den);
      if (less_or_equal(e, best) && !less_or_equal(best, e)) best = e;
    }
  }
  return best;
}

void arithmetic() {
  // Exact values: 216 MHz / 48 kHz = 4500 / 1; 216 MHz / 44.1 kHz = 240000 / 49.
  const Optional<Rational> r48 = best_rational(216'000'000, 48'000, kMaiSmpMaxN, kMaiSmpMaxM);
  CHECK(r48.has_value() && r48->n == 4500 && r48->m == 1);
  const Optional<Rational> r441 = best_rational(216'000'000, 44'100, kMaiSmpMaxN, kMaiSmpMaxM);
  CHECK(r441.has_value() && r441->n == 240000 && r441->m == 49);
  CHECK(mai_smp(216'000'000, 48'000) == Optional<uint32_t>(4500u << 8));                  // M field = m - 1 = 0
  CHECK(mai_smp(216'000'000, 44'100) == Optional<uint32_t>((240000u << 8) | 48));
  // Classic semi-convergent case: pi ~ 355/113 within m <= 256 (the next convergent 103993/33102 is past the limit); with m <= 100, 311/99 (a
  // semi-convergent between 22/7 and 355/113) beats 22/7.
  const Optional<Rational> pi = best_rational(314159265358979ull, 100000000000000ull, 1u << 24, 256);
  CHECK(pi.has_value() && pi->n == 355 && pi->m == 113);
  const Optional<Rational> pi100 = best_rational(314159265358979ull, 100000000000000ull, 1u << 24, 100);
  CHECK(pi100.has_value() && pi100->n == 311 && pi100->m == 99);
  // n bound: a huge ratio is clamped to max_n / 1.
  const Optional<Rational> big = best_rational(uint64_t{1} << 40, 3, kMaiSmpMaxN, kMaiSmpMaxM);
  CHECK(big.has_value() && big->n == kMaiSmpMaxN && big->m == 1);
  // Below 1: 1/3 exactly; zero numerator gives 0/1.
  const Optional<Rational> third = best_rational(1, 3, kMaiSmpMaxN, kMaiSmpMaxM);
  CHECK(third.has_value() && third->n == 1 && third->m == 3);
  const Optional<Rational> zero = best_rational(0, 7, kMaiSmpMaxN, kMaiSmpMaxM);
  CHECK(zero.has_value() && zero->n == 0 && zero->m == 1);
  CHECK(!best_rational(5, 0, 10, 10).has_value() && !best_rational(5, 1, 0, 10).has_value() && !best_rational(5, 1, 10, 0).has_value());
  CHECK(!mai_smp(0, 48000).has_value() && !mai_smp(216'000'000, 0).has_value());
  // Against a brute-force search over every denominator: no n/m inside the limits is closer (audio clocks of all three families and odd values).
  const uint64_t clocks[] = {149'985'000, 216'000'000, 108'000'000, 54'000'000, 162'000'000, 299'999'999, 123'456'789, 7, 1'000'003};
  const uint32_t rates[] = {32000, 44100, 48000, 88200, 96000, 176400, 192000, 8000, 11025, 7919};
  for (uint64_t clock : clocks) {
    for (uint32_t rate : rates) {
      const Optional<Rational> got = best_rational(clock, rate, kMaiSmpMaxN, kMaiSmpMaxM);
      CHECK(got.has_value() && got->m >= 1 && got->m <= kMaiSmpMaxM && got->n <= kMaiSmpMaxN);
      if (got.has_value()) CHECK(less_or_equal(error_of(got->n, got->m, clock, rate), brute_force(clock, rate, kMaiSmpMaxN, kMaiSmpMaxM)));
    }
  }
  // A small n limit makes the n bound the binding one.
  for (uint64_t limit : {1ull, 2ull, 50ull, 1000ull}) {
    const Optional<Rational> got = best_rational(123'456'789, 44'100, limit, kMaiSmpMaxM);
    CHECK(got.has_value() && got->n <= limit && less_or_equal(error_of(got->n, got->m, 123'456'789, 44'100), brute_force(123'456'789, 44'100, limit, 256)));
  }

  // Rate codes (12.9 table).
  const uint32_t table[][2] = {{8000, 1}, {11025, 2}, {12000, 3}, {16000, 4}, {22050, 5}, {24000, 6}, {32000, 7}, {44100, 8},
                               {48000, 9}, {64000, 10}, {88200, 11}, {96000, 12}, {128000, 13}, {176400, 14}, {192000, 15}};
  for (const auto& row : table) CHECK(mai_rate_code(row[0]) == Optional<uint8_t>(static_cast<uint8_t>(row[1])));
  CHECK(!mai_rate_code(0).has_value() && !mai_rate_code(44000).has_value());
  for (uint32_t r : {32000u, 44100u, 48000u, 88200u, 96000u, 176400u, 192000u}) CHECK(hdmi_audio_rate_supported(r));
  for (uint32_t r : {8000u, 22050u, 64000u, 128000u, 0u}) CHECK(!hdmi_audio_rate_supported(r));

  // Channel masks and maps: 3 bits a slot on BCM2835 (8 channels: octal 76543210 = 0xfac688), 4 bits elsewhere.
  CHECK(mai_channel_mask(1) == 1 && mai_channel_mask(2) == 3 && mai_channel_mask(8) == 0xff);
  CHECK(mai_channel_map(HdmiVariant::Bcm2835, 0xff) == 0xfac688 && mai_channel_map(HdmiVariant::Bcm2711Hdmi0, 0xff) == 0x76543210);
  CHECK(mai_channel_map(HdmiVariant::Bcm2835, 3) == 0x8 && mai_channel_map(HdmiVariant::Bcm2712Hdmi1, 3) == 0x10);
  CHECK(mai_channel_map(HdmiVariant::Bcm2711Hdmi1, 0x3f) == 0x543210);

  // Thresholds: BCM2835 8/8/6/8; BCM2711, C0 0x10/0x10/0x1c/0x1c at [29:24] [21:16] [13:8] [5:0]; D0 at [29:23] [21:15] [13:7] [6:0].
  CHECK(mai_thresholds(Chip::Bcm2835) == 0x08080608 && mai_thresholds(Chip::Bcm2837) == 0x08080608);
  CHECK(mai_thresholds(Chip::Bcm2711) == 0x10101c1c && mai_thresholds(Chip::Bcm2712C0) == 0x10101c1c);
  CHECK(mai_thresholds(Chip::Bcm2712D0) == 0x08080e1c);

  // N = 128 fs / 1000; CTS = pixel * N / (128 fs).
  CHECK(audio_acr_n(32000) == 4096 && audio_acr_n(44100) == 5644 && audio_acr_n(48000) == 6144 && audio_acr_n(192000) == 24576);
  CHECK(audio_acr_cts(148'500'000, 48000) == 148500 && audio_acr_cts(74'250'000, 48000) == 74250);
  CHECK(audio_acr_cts(148'500'000, 44100) == 148478);   // 148500000 * 5644 / 5644800 = 148478.95.., truncated
  CHECK(audio_acr_cts(25'175'000, 32000) == 25175 && audio_acr_cts(594'000'000, 192000) == 594000 && audio_acr_cts(1, 0) == 0);

  // Bus addresses (section 4): CPU 0x20808000 -> 0x7e808000 (BCM2835), 0xfef20000 -> 0x7ef20000 (BCM2711), BCM2712 unchanged.
  CHECK(peripheral_bus_address(Chip::Bcm2835, 0x20808020) == Optional<uint64_t>(0x7e808020));
  CHECK(peripheral_bus_address(Chip::Bcm2837, 0x3f808020) == Optional<uint64_t>(0x7e808020));
  CHECK(peripheral_bus_address(Chip::Bcm2711, 0xfef2001c) == Optional<uint64_t>(0x7ef2001c));
  CHECK(peripheral_bus_address(Chip::Bcm2712D0, 0x107c72001cull) == Optional<uint64_t>(0x107c72001cull));
  CHECK(!peripheral_bus_address(Chip::Bcm2835, 0x1fffffff).has_value() && !peripheral_bus_address(Chip::Bcm2835, 0x21000000).has_value());
  CHECK(!peripheral_bus_address(Chip::Bcm2711, 0x7ef20000).has_value() && !peripheral_bus_address(Chip::Cygnus, 0x20000000).has_value());
  // Sample memory: BCM2835 0x40000000 + physical in 512 MiB; BCM2711 0xc0000000 + physical in 1 GiB; BCM2712 physical below 2^40.
  CHECK(audio_dma_source_address(Chip::Bcm2835, 0x1000, 0x100) == Optional<uint64_t>(0x40001000));
  CHECK(audio_dma_source_address(Chip::Bcm2711, 0x3fffff00, 0x100) == Optional<uint64_t>(0xffffff00));
  CHECK(!audio_dma_source_address(Chip::Bcm2711, 0x3fffff00, 0x101).has_value());
  CHECK(audio_dma_source_address(Chip::Bcm2712C0, 0x80'0000'0000ull, 0x100) == Optional<uint64_t>(0x80'0000'0000ull));
  CHECK(!audio_dma_source_address(Chip::Bcm2712D0, (uint64_t{1} << 40) - 0x80, 0x100).has_value());
  CHECK(!audio_dma_source_address(Chip::Bcm2712D0, 0, 0).has_value());
}

// BCM2711 HDMI0, 2 channels at 48 kHz over 1080p: every register of 12.9 at its BCM2711 place (MAI_* in `hd` at 0x10.., the rest in `hdmi`).
void bcm2711_stream() {
  Vc4HdmiRig rig(HdmiVariant::Bcm2711Hdmi0);
  FakeMaiDma dma;
  HdmiAudioConfig config;
  config.chip = Chip::Bcm2711;
  HdmiAudio audio(rig.encoder, config, &dma);
  CHECK(rig.encoder.pre_configure(k1080p) && rig.encoder.pre_enable(k1080p) && rig.encoder.post_enable(k1080p));
  CHECK(rig.encoder.pixel_clock_hz() == 148'500'000 && rig.encoder.audio_clock_hz() == 216'000'000);
  rig.hw.poke(R::TxPhyPowerdownCtl, 0xffffffff);
  rig.log.clear();

  // Startup: MAI_CTL = RESET | ERRORF | ERRORE | FLUSH | DLATE = 0x8207; the RNG powered (RNDGEN_PWRDN cleared).
  CHECK(audio.open() == HdmiAudioStatus::Ok && audio.is_open() && rig.encoder.runtime_references() == 2);
  CHECK(rig.log.in_order({"hd w 0x10 0x8207"}));
  CHECK(rig.hw.peek(R::TxPhyPowerdownCtl) != 0xffffffff);
  CHECK(audio.open() == HdmiAudioStatus::AlreadyOpen);

  rig.log.clear();
  HdmiAudioParams p;
  p.sample_rate = 48000;
  p.channels = 2;
  CHECK(audio.prepare(p) == HdmiAudioStatus::Ok && audio.prepared());
  // SMP 4500 << 8 = 0x119400; CTL CHNUM 2 | WHOLSMP | CHALIGN | ENABLE = 0x3028; FMT rate 9, PCM = 0x20900; THR 0x10101c1c; CONFIG BIT_REVERSE |
  // FORMAT_REVERSE | mask 3 = 0x0c000003; MAP 0x10; AUDIO_PACKET 1<<29 | 1<<24 | 8<<10 | 3 = 0x21002003; CRP 1<<24 | 6144 = 0x1001800; CTS 148500.
  CHECK(rig.log.in_order({"hd w 0x20 0x119400", "hd w 0x10 0x3028", "hd w 0x18 0x20900", "hd w 0x14 0x10101c1c", "hdmi w 0xa0 0xc000003",
                          "hdmi w 0x9c 0x10", "hdmi w 0xb8 0x21002003", "hdmi w 0xc8 0x1001800", "hdmi w 0xcc 0x24414", "hdmi w 0xd0 0x24414"}));
  // Audio infoframe, slot 4: 84 01 0a, checksum 0x100 - (0x84 + 1 + 0x0a + 1) = 0x70, CC = 1 (two channels), CA 0.
  CHECK(rig.hw.slot(4) == std::vector<uint32_t>({0x000a0184, 0x00000170, 0, 0, 0, 0, 0, 0, 0}));
  CHECK(rig.hw.peek(R::RamPacketConfig) & (1u << 4));
  CHECK(rig.encoder.audio_rate() == 48000);

  // The DMA: destination hd (CPU 0xfef20000, bus 0x7ef20000) + MAI_DATA 0x1c; 4-byte accesses, bursts of 2; source through the 1 GiB window.
  CHECK(audio.mai_data_bus_address() == Optional<uint64_t>(0x7ef2001c));
  driver::DmaBuffer ring;
  CHECK(ring.allocate(rig.arena, 4096, 4096, driver::DmaZone::Below4G));
  const uint64_t physical = driver::dma_bus_address(ring.view().data());
  const HdmiAudioStatus started = audio.start(ring.view(), 1024);
  if (physical + 4096 <= (1ull << 30)) {
    CHECK(started == HdmiAudioStatus::Ok && dma.running && audio.running());
    CHECK(dma.last.destination == 0x7ef2001c && dma.last.access_bytes == 4 && dma.last.burst_words == 2);
    CHECK(dma.last.source == 0xc0000000 + physical && dma.last.bytes == 4096 && dma.last.period_bytes == 1024);
  } else {
    CHECK(started == HdmiAudioStatus::BadBuffer && !dma.running);   // the host arena lies above the BCM2711 window
  }

  // A modeset while prepared: N/CTS follow the new pixel clock (74250), the infoframe goes out again with the others.
  rig.encoder.post_disable();
  rig.encoder.power_down();
  rig.log.clear();
  CHECK(rig.encoder.pre_configure(k720p) && rig.encoder.pre_enable(k720p) && rig.encoder.post_enable(k720p));
  CHECK(rig.log.in_order({"hdmi w 0xc8 0x1001800", "hdmi w 0xcc 0x1220a", "hdmi w 0xd0 0x1220a"}));
  CHECK(rig.log.contains("packet w 0x90 0xa0184"));   // slot 4 at 4 * 0x24

  // Shutdown: DMA stopped first; MAI_CTL = DLATE | ERRORE | ERRORF = 0x8006; RNG off; slot 4 stopped without a poll; RESET, ERRORF, FLUSH.
  rig.log.clear();
  const int stops = dma.stops;
  audio.close();
  CHECK(!audio.is_open() && !dma.running && (started != HdmiAudioStatus::Ok || dma.stops == stops + 1));
  CHECK(rig.log.in_order({"hd w 0x10 0x8006", "hd w 0x10 0x1", "hd w 0x10 0x2", "hd w 0x10 0x200"}));
  CHECK(!(rig.hw.peek(R::RamPacketConfig) & (1u << 4)) && rig.encoder.audio_rate() == 0);
  CHECK(rig.hw.writes_to(R::MaiCtl).back() == 0x200);
  CHECK(rig.encoder.runtime_references() == 1);
  rig.encoder.post_disable();
  rig.encoder.power_down();
  CHECK(rig.resources.all_off() && rig.resources.unbalanced == 0 && rig.hw.clean() && rig.hw.regs.bad_accesses() == 0);
}

// BCM2835: the HSM is the audio clock; 8 channels at 44.1 kHz, then HBR; the RNG bit is TX_PHY_CTL_0.RNG_PWRDN; unnamed ranges (hd by position).
void bcm2835_stream() {
  Vc4HdmiRig rig(HdmiVariant::Bcm2835, false);
  FakeMaiDma dma;
  HdmiAudioConfig config;
  config.chip = Chip::Bcm2835;
  HdmiAudio audio(rig.encoder, config, &dma);
  CHECK(rig.encoder.pre_configure(k1080p) && rig.encoder.pre_enable(k1080p) && rig.encoder.post_enable(k1080p));
  // HSM after the modeset: 1.01 x 148.5 MHz = 149985000 Hz.
  CHECK(rig.encoder.audio_clock_hz() == 149'985'000);
  CHECK(audio.open() == HdmiAudioStatus::Ok);
  rig.log.clear();
  HdmiAudioParams p;
  p.sample_rate = 44100;
  p.channels = 8;
  p.channel_allocation = 0x13;
  CHECK(audio.prepare(p) == HdmiAudioStatus::Ok);
  // 149985000 / 44100 = 3401.0204.. = 166650 / 49 exactly (both divided by 900): SMP = 166650 << 8 | 48.
  CHECK(rig.hw.peek(R::MaiSmp) == ((166650u << 8) | 48));
  CHECK(rig.hw.peek(R::MaiCtl) == 0x3088);                     // CHNUM 8
  CHECK(rig.hw.peek(R::MaiFmt) == 0x20800);                    // code 8, PCM
  CHECK(rig.hw.peek(R::MaiThr) == 0x08080608);
  CHECK(rig.hw.peek(R::MaiConfig) == 0x0c0000ff && rig.hw.peek(R::MaiChannelMap) == 0xfac688);
  CHECK(rig.hw.peek(R::AudioPacketConfig) == 0x210020ff);
  // N 5644; CTS = 148500000 * 5644 / (128 * 44100) = 838134000000 / 5644800 = 148478 (truncated).
  CHECK(rig.hw.peek(R::CrpCfg) == ((1u << 24) | 5644) && rig.hw.peek(R::Cts0) == 148478 && rig.hw.peek(R::Cts1) == 148478);
  // Infoframe: CC = 7, CA 0x13; checksum 0x100 - (0x84 + 1 + 0x0a + 7 + 0x13) = 0x100 - 0xa9 = 0x57.
  CHECK(rig.hw.slot(4) == std::vector<uint32_t>({0x000a0184, 0x00000757, 0x13, 0, 0, 0, 0, 0, 0}));
  // BCM2835 placements: MAI in hd at 0x14.., the rest in hdmi at 0x90..; MAI_DATA hd+0x20 -> bus 0x7e808020 (hd is the second, unnamed range).
  CHECK(rig.log.in_order({"hd w 0x2c 0x28afa30", "hd w 0x14 0x3088", "hd w 0x1c 0x20800", "hd w 0x18 0x8080608",
                          "hdmi w 0x94 0xc0000ff", "hdmi w 0x90 0xfac688", "hdmi w 0x9c 0x210020ff", "hdmi w 0xa8 0x100160c"}));
  CHECK(audio.mai_data_bus_address() == Optional<uint64_t>(0x7e808020));
  // HBR: non-audio and 8 channels -> AUDIO_FORMAT 200; non-audio with 2 channels stays PCM.
  p.non_audio = true;
  CHECK(audio.prepare(p) == HdmiAudioStatus::Ok && rig.hw.peek(R::MaiFmt) == ((200u << 16) | (8u << 8)));
  p.channels = 2;
  CHECK(audio.prepare(p) == HdmiAudioStatus::Ok && rig.hw.peek(R::MaiFmt) == 0x20800);
  // 32 and 192 kHz: codes 7 and 15; the SMP divider follows.
  p.non_audio = false;
  p.sample_rate = 192000;
  CHECK(audio.prepare(p) == HdmiAudioStatus::Ok && rig.hw.peek(R::MaiFmt) == 0x20f00);
  CHECK(rig.hw.peek(R::CrpCfg) == ((1u << 24) | 24576) && rig.hw.peek(R::Cts0) == 148500);
  p.sample_rate = 32000;
  CHECK(audio.prepare(p) == HdmiAudioStatus::Ok && rig.hw.peek(R::MaiFmt) == 0x20700 && rig.hw.peek(R::CrpCfg) == ((1u << 24) | 4096));
  CHECK((rig.hw.peek(R::TxPhyCtl0) & reg::kVc4HdmiTxPhyRngPwrdn) == 0);
  audio.close();
  CHECK((rig.hw.peek(R::TxPhyCtl0) & reg::kVc4HdmiTxPhyRngPwrdn) != 0);
  CHECK(rig.hw.clean() && rig.hw.regs.bad_accesses() == 0);
}

// BCM2712: D0 thresholds, no RNG, the DMA reads 40-bit physical addresses; downstream rules (MAI reset first, even channel counts only).
void bcm2712_stream() {
  Vc4HdmiRig rig(HdmiVariant::Bcm2712Hdmi1);
  FakeMaiDma dma;
  HdmiAudioConfig config;
  config.chip = Chip::Bcm2712D0;
  config.downstream_rules = true;
  HdmiAudio audio(rig.encoder, config, &dma);
  CHECK(rig.encoder.pre_configure(k1080p) && rig.encoder.pre_enable(k1080p) && rig.encoder.post_enable(k1080p));
  CHECK(audio.open() == HdmiAudioStatus::Ok);
  rig.log.clear();
  HdmiAudioParams p;
  p.channels = 3;
  CHECK(audio.prepare(p) == HdmiAudioStatus::BadChannels && rig.log.size() == 0);
  p.channels = 6;
  CHECK(audio.prepare(p) == HdmiAudioStatus::Ok);
  // HDMI1 of BCM2712: MAI_CTL hd+0x30; the reset (RESET | FLUSH | DLATE | ERRORE | ERRORF = 0x8207) comes before SMP (hd+0x40).
  CHECK(rig.log.in_order({"hd w 0x30 0x8207", "hd w 0x40 0x119400", "hd w 0x30 0x3068", "hd w 0x38 0x20900", "hd w 0x34 0x8080e1c",
                          "hdmi w 0xa8 0xc00003f", "hdmi w 0xa4 0x543210", "hdmi w 0xc0 0x2100203f"}));
  CHECK(audio.mai_data_bus_address() == Optional<uint64_t>(0x107c72003cull));
  driver::DmaBuffer ring;
  CHECK(ring.allocate(rig.arena, 8192, 4096, driver::DmaZone::Below4G));
  CHECK(audio.start(ring.view(), 2048) == HdmiAudioStatus::Ok && dma.last.source == driver::dma_bus_address(ring.view().data()));
  CHECK(dma.last.destination == 0x107c72003cull && dma.last.bytes == 8192 && dma.last.period_bytes == 2048);
  // Re-prepare while running stops the DMA first.
  CHECK(audio.prepare(p) == HdmiAudioStatus::Ok && !dma.running && !audio.running() && dma.stops == 1);
  audio.close();
  rig.encoder.post_disable();
  rig.encoder.power_down();
  CHECK(rig.resources.all_off() && rig.hw.clean() && rig.hw.regs.bad_accesses() == 0);
}

void refusals() {
  {
    // DVI sink: no audio, nothing touched, no reference taken.
    Vc4HdmiRig rig(HdmiVariant::Bcm2711Hdmi0);
    HdmiOutput out;
    out.hdmi_sink = false;
    rig.encoder.set_output(out);
    HdmiAudio audio(rig.encoder, HdmiAudioConfig{});
    CHECK(audio.open() == HdmiAudioStatus::NotHdmiSink && rig.log.size() == 0 && rig.encoder.runtime_references() == 0);
  }
  {
    Vc4HdmiRig rig(HdmiVariant::Bcm2711Hdmi0);
    FakeMaiDma dma;
    HdmiAudio audio(rig.encoder, HdmiAudioConfig{}, &dma);
    HdmiAudioParams p;
    CHECK(audio.prepare(p) == HdmiAudioStatus::NotOpen);
    CHECK(audio.start(ConstByteView(), 4) == HdmiAudioStatus::NotOpen);
    // Open without a mode: prepare has no pixel clock for CTS.
    CHECK(audio.open() == HdmiAudioStatus::Ok);
    CHECK(audio.prepare(p) == HdmiAudioStatus::NoMode);
    CHECK(audio.start(ConstByteView(), 4) == HdmiAudioStatus::NotPrepared);
    audio.close();
    CHECK(rig.encoder.runtime_references() == 0 && rig.resources.all_off());
  }
  {
    Vc4HdmiRig rig(HdmiVariant::Bcm2711Hdmi0);
    FakeMaiDma dma;
    HdmiAudio audio(rig.encoder, HdmiAudioConfig{}, &dma);
    CHECK(rig.encoder.pre_configure(k1080p));
    CHECK(audio.open() == HdmiAudioStatus::Ok);
    rig.log.clear();
    HdmiAudioParams p;
    for (uint32_t rate : {0u, 8000u, 22050u, 44000u, 384000u}) {
      p.sample_rate = rate;
      CHECK(audio.prepare(p) == HdmiAudioStatus::BadRate);
    }
    p.sample_rate = 48000;
    for (uint8_t ch : {uint8_t{0}, uint8_t{9}, uint8_t{255}}) {
      p.channels = ch;
      CHECK(audio.prepare(p) == HdmiAudioStatus::BadChannels);
    }
    CHECK(rig.log.size() == 0);   // refused before any write
    // Odd counts are fine under the mainline rule.
    p.channels = 3;
    CHECK(audio.prepare(p) == HdmiAudioStatus::Ok);
    // The audio clock reads 0.
    rig.resources.set_rate(rig.device, "audio", 0);
    CHECK(audio.prepare(p) == HdmiAudioStatus::NoClock);
    rig.resources.set_rate(rig.device, "audio", 216'000'000);
    // DMA buffers: empty, not a whole number of periods, unaligned period, outside the window.
    driver::DmaBuffer ring;
    CHECK(ring.allocate(rig.arena, 4096, 4096, driver::DmaZone::Below4G));
    CHECK(audio.prepare(p) == HdmiAudioStatus::Ok);
    CHECK(audio.start(ConstByteView(), 1024) == HdmiAudioStatus::BadBuffer);
    CHECK(audio.start(ring.view(), 0) == HdmiAudioStatus::BadBuffer);
    CHECK(audio.start(ring.view(), 1000) == HdmiAudioStatus::BadBuffer);   // 4096 is not a multiple
    CHECK(audio.start(ring.view(), 6) == HdmiAudioStatus::BadBuffer);      // not 4-byte periods
    CHECK(audio.start(ring.view().subview(2, 4092), 1023 * 4) == HdmiAudioStatus::BadBuffer);   // unaligned start
    dma.refuse = true;
    const HdmiAudioStatus refused = audio.start(ring.view(), 1024);
    CHECK(refused == HdmiAudioStatus::DmaRefused || refused == HdmiAudioStatus::BadBuffer);
    CHECK(!audio.running() && dma.starts <= 1);
    audio.close();
    rig.encoder.power_down();
    CHECK(rig.resources.all_off());
  }
  {
    // No DMA channel lent.
    Vc4HdmiRig rig(HdmiVariant::Bcm2712Hdmi0);
    HdmiAudioConfig config;
    config.chip = Chip::Bcm2712C0;
    HdmiAudio audio(rig.encoder, config);
    CHECK(rig.encoder.pre_configure(k1080p));
    CHECK(audio.open() == HdmiAudioStatus::Ok && audio.prepare(HdmiAudioParams{}) == HdmiAudioStatus::Ok);
    driver::DmaBuffer ring;
    CHECK(ring.allocate(rig.arena, 4096, 4096, driver::DmaZone::Below4G));
    CHECK(audio.start(ring.view(), 1024) == HdmiAudioStatus::NoDma);
    // C0 thresholds use the GEN5 layout.
    CHECK(rig.hw.peek(R::MaiThr) == 0x10101c1c);
    // The destructor closes the stream: the reference goes back.
  }
  {
    Vc4HdmiRig rig(HdmiVariant::Bcm2712Hdmi0);
    {
      HdmiAudio audio(rig.encoder, HdmiAudioConfig{});
      CHECK(audio.open() == HdmiAudioStatus::Ok && rig.encoder.runtime_references() == 1);
    }
    CHECK(rig.encoder.runtime_references() == 0 && rig.resources.all_off());
  }
  {
    // The controller cannot be resumed: open fails with nothing left on.
    Vc4HdmiRig rig(HdmiVariant::Bcm2711Hdmi0);
    rig.resources.fail("clock_enable", "hdmi", driver::ResourceStatus::Failed);
    HdmiAudio audio(rig.encoder, HdmiAudioConfig{});
    CHECK(audio.open() == HdmiAudioStatus::PowerFailed && !audio.is_open() && rig.resources.all_off());
  }
  {
    // The audio infoframe slot never takes the frame: prepare fails and the encoder forgets the stream.
    Vc4HdmiRig rig(HdmiVariant::Bcm2711Hdmi0);
    HdmiAudio audio(rig.encoder, HdmiAudioConfig{});
    CHECK(rig.encoder.pre_configure(k1080p) && audio.open() == HdmiAudioStatus::Ok);
    rig.hw.packet_status_follows = false;
    rig.hw.poke(R::RamPacketStatus, 1u << 4);
    CHECK(audio.prepare(HdmiAudioParams{}) == HdmiAudioStatus::PacketTimeout && !audio.prepared() && rig.encoder.audio_rate() == 0);
    // No mode-less ACR writes either.
    CHECK(!rig.encoder.write_audio_clock_regeneration());
    audio.close();
    rig.encoder.power_down();
    CHECK(rig.resources.all_off());
  }
  {
    // No `hd` range at all: no DMA destination.
    Vc4HdmiRig rig(HdmiVariant::Bcm2711Hdmi0);
    rig.device.range_count = 1;
    HdmiAudio audio(rig.encoder, HdmiAudioConfig{});
    CHECK(!audio.mai_data_bus_address().has_value());
  }
  for (uint32_t i = 0; i <= static_cast<uint32_t>(HdmiAudioStatus::PacketTimeout); ++i)
    CHECK(hdmi_audio_status_name(static_cast<HdmiAudioStatus>(i))[0] != '?');
}

}  // namespace

int main() {
  arithmetic();
  bcm2711_stream();
  bcm2835_stream();
  bcm2712_stream();
  refusals();
  if (g_failed) {
    printf("Vc4DisplayHdmiAudioTest: %d failed\n", g_failed);
    return 1;
  }
  printf("Vc4DisplayHdmiAudioTest: all passed\n");
  return 0;
}
