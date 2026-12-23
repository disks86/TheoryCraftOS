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

// HDMI audio of one VC4/VC5/VC6 HDMI controller (docs/Hardware/Broadcom/Vc4Display.md section 12.9, Vc4Display.Downstream.md section 6): the MAI
// (multichannel audio interface) FIFO, its sample-rate divider, thresholds, channel map and format, the audio packetiser, audio clock regeneration
// (N/CTS) and the audio infoframe. Samples are IEC 60958 subframes (32-bit words), 1 to 8 channels, 32 to 192 kHz.
//
// The MAI FIFO is fed by the SoC's system DMA engine (`dmas` / `audio-rx` in the device tree), which is not part of this document: the stream is handed
// an IMaiDma channel that carries the transfer this unit describes (destination = the bus address of HDMI_MAI_DATA, 4-byte accesses, bursts of two
// words, a cyclic source buffer in memory).
//
// Pure arithmetic (the rational divider, the rate code, N and CTS, the channel map) is in free functions so the tests check it on its own.
//
// Not synchronized: the display device serializes calls with the encoder's (they share the `hd` block). The sequences do not sleep except where the
// encoder's packet RAM poll does, so they run in a thread.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayChip.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayHdmiRegs.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::vc4_display {

class HdmiEncoder;

// --- arithmetic (12.9 prepare)

// The best rational approximation n / m of numerator / denominator with n <= max_n and 1 <= m <= max_m, by continued fractions: the last convergent
// inside the limits, or the semi-convergent past it when that is closer (the rule of Linux's rational_best_approximation). Empty for a zero
// denominator or zero limits.
struct Rational {
  uint64_t n;
  uint64_t m;
};
[[nodiscard]] Optional<Rational> best_rational(uint64_t numerator, uint64_t denominator, uint64_t max_n, uint64_t max_m);

inline constexpr uint64_t kMaiSmpMaxN = (uint64_t{1} << 24) - 1;   // N [31:8]
inline constexpr uint64_t kMaiSmpMaxM = 256;                       // M [7:0] holds m - 1
// HDMI_MAI_SMP for an audio clock and a sample rate; empty when either is 0.
[[nodiscard]] Optional<uint32_t> mai_smp(uint64_t audio_clock_hz, uint32_t sample_rate);

// HDMI_MAI_FMT.SAMPLE_RATE: the code of a rate in the 12.9 table; empty for a rate the table does not list ("not indicated" is code 0, never chosen).
[[nodiscard]] Optional<uint8_t> mai_rate_code(uint32_t sample_rate);
// The stream rates this encoder offers (12.9): 32, 44.1, 48, 88.2, 96, 176.4, 192 kHz.
bool hdmi_audio_rate_supported(uint32_t sample_rate);

inline constexpr uint8_t kMaiFormatPcm = 2, kMaiFormatHbr = 200;
// HDMI_MAI_CONFIG / HDMI_AUDIO_PACKET_CONFIG channel mask: (1 << channels) - 1.
uint32_t mai_channel_mask(uint8_t channels);
// HDMI_MAI_CHANNEL_MAP: slot i <- channel i for each set bit i of mask, 3 bits a slot on BCM2835, 4 on BCM2711/2712.
uint32_t mai_channel_map(HdmiVariant variant, uint32_t mask);
// HDMI_MAI_THR for a chip: BCM2835 8/8/6/8, BCM2711 and BCM2712 C0 0x10/0x10/0x1c/0x1c, BCM2712 D0 the same values in its wider fields.
uint32_t mai_thresholds(Chip chip);

// Audio clock regeneration: N = 128 fs / 1000; CTS = pixel_clock * N / (128 fs), truncated (the mode's pixel clock, not the TMDS rate).
uint32_t audio_acr_n(uint32_t sample_rate);
uint32_t audio_acr_cts(uint64_t pixel_clock_hz, uint32_t sample_rate);

// The VideoCore bus address of a register at CPU physical address `cpu_physical` (section 4: the DT's 0x7e...... addresses appear at 0x20000000 on
// BCM2835, 0x3f000000 on BCM2836/2837, 0xfe000000 on BCM2711; BCM2712 uses its 40-bit addresses directly). Empty outside the 16 MiB peripheral
// window of the GEN4/GEN5 chips.
[[nodiscard]] Optional<uint64_t> peripheral_bus_address(Chip chip, uint64_t cpu_physical);
inline constexpr uint64_t kPeripheralBusBase = 0x7e000000;
// The bus address the audio DMA reads the sample ring from: on BCM2835/6/7 and BCM2711 the chip's DMA window (section 4, the same `dma-ranges` the HVS
// sees through); on BCM2712 the 40-bit physical address (the HVS's IOMMU is not in front of the system DMA engine; the document gives no other
// translation). Empty when [physical, physical + bytes) leaves the window.
inline constexpr uint64_t kBcm2712DmaLimit = uint64_t{1} << 40;
[[nodiscard]] Optional<uint64_t> audio_dma_source_address(Chip chip, uint64_t physical, uint64_t bytes);
inline constexpr uint64_t kPeripheralWindowBytes = 0x01000000;

// --- the DMA channel (the system DMA engine's `audio-rx` channel, lent by the display device)

struct MaiDmaTransfer {
  uint64_t destination = 0;     // the bus address of HDMI_MAI_DATA (a fixed device address: no increment)
  uint32_t access_bytes = 4;    // 32-bit accesses
  uint32_t burst_words = 2;     // bursts of two words
  uint64_t source = 0;          // the bus address of the sample ring as the DMA engine sees memory
  uint64_t bytes = 0;           // the ring's size: a whole number of periods
  uint64_t period_bytes = 0;    // the engine reports each period (the audio layer refills it)
};

class IMaiDma {
 public:
  // Starts a cyclic transfer; false when the engine refuses it (nothing runs then).
  [[nodiscard]] virtual bool start_cyclic(const MaiDmaTransfer& transfer) = 0;
  // Stops it and waits until no access is in flight.
  virtual void stop() = 0;

 protected:
  IMaiDma() = default;
  ~IMaiDma() = default;
};

// --- the stream

enum class HdmiAudioStatus : uint8_t {
  Ok,
  NotHdmiSink,     // the output drives a DVI sink: no audio (12.9)
  NotOpen,         // prepare/start/stop before open
  AlreadyOpen,
  NotPrepared,     // start before prepare
  NoMode,          // no video mode is set: CTS has no pixel clock
  BadRate,         // not one of the 12.9 stream rates
  BadChannels,     // 0, more than 8, or odd under the downstream rule
  BadBuffer,       // empty, not a whole number of periods, not 4-byte aligned, or outside the DMA window
  NoClock,         // the audio clock rate reads 0
  PowerFailed,     // the controller could not be resumed
  NoDma,           // no DMA channel was lent
  DmaRefused,      // the DMA engine refused the transfer
  PacketTimeout,   // the audio infoframe slot did not take the frame
};
const char* hdmi_audio_status_name(HdmiAudioStatus status);

struct HdmiAudioParams {
  uint32_t sample_rate = 48000;
  uint8_t channels = 2;
  bool non_audio = false;            // IEC 60958 channel status byte 0 bit 1 (compressed data): with 8 channels the MAI carries HBR
  uint8_t channel_allocation = 0;    // CTA-861 CA of the audio infoframe
};

struct HdmiAudioConfig {
  Chip chip = Chip::Bcm2711;
  // Vc4Display.Downstream.md section 6: prepare first resets the MAI (which also recovers from an underrun) and only even channel counts are offered.
  bool downstream_rules = false;
};

class HdmiAudio {
 public:
  HdmiAudio(HdmiEncoder& encoder, const HdmiAudioConfig& config, IMaiDma* dma = nullptr);
  ~HdmiAudio();
  HdmiAudio(const HdmiAudio&) = delete;
  HdmiAudio& operator=(const HdmiAudio&) = delete;

  // Startup (stream open): holds a runtime reference on the controller until close, so the MAI registers answer.
  [[nodiscard]] HdmiAudioStatus open();
  // Prepare (per configuration): MAI divider, control, format, thresholds, config, channel map, packetiser, N/CTS, the audio infoframe.
  [[nodiscard]] HdmiAudioStatus prepare(const HdmiAudioParams& params);
  // Starts the DMA over `ring` (IEC 60958 subframes) in periods of `period_bytes`. `ring` lies in DMA memory (a driver::DmaBuffer's view).
  [[nodiscard]] HdmiAudioStatus start(ConstByteView ring, uint64_t period_bytes);
  // Stops the DMA (the stream stays prepared).
  void stop();
  // Shutdown (stream close): stops the DMA, then the 12.9 shutdown sequence, then drops the runtime reference.
  void close();

  bool is_open() const { return open_; }
  bool prepared() const { return prepared_; }
  bool running() const { return dma_running_; }
  const HdmiAudioParams& params() const { return params_; }
  // The bus address the DMA writes to: the `hd` block's bus address + the HDMI_MAI_DATA offset. Empty when the device has no such range or it is
  // outside the peripheral window.
  [[nodiscard]] Optional<uint64_t> mai_data_bus_address() const;

 private:
  void reset_mai();

  HdmiEncoder& encoder_;
  HdmiAudioConfig config_;
  IMaiDma* dma_;
  HdmiAudioParams params_;
  bool open_ = false;
  bool prepared_ = false;
  bool dma_running_ = false;
};

}  // namespace hardware::vc4_display
