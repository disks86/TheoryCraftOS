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
// The audio co-processor (ACP 2.2) of Carrizo and Stoney, docs/Hardware/AMD/VolcanicIslandsPolaris.md 13.4: the audio path selection
// (ACP I2S or HD audio, the SMU 8 power messages), the bring-up and shut-down sequences (soft reset and clock), the DMA set-up after
// reset (AXI-to-DAGB controls, page-table group 1, descriptor base, interrupt mask, the Carrizo SRAM bank power-down), the SRAM banks,
// the ACP page table and descriptors written through the SRBM index/data window, the DMA channels (configure, start, stop with the
// reset handshake), the streams (two channels of two descriptors each, double-buffered), the completion interrupt with the capture
// copy-out, the playback position from the 64-bit byte counters, and the layout of the child devices the audio side needs.
//
// The ACP registers are in the GPU's register BAR (an mm index times 4 is the byte offset). The few that 13.4 names are listed here
// rather than generated: they are in the main document, not in the KernelRegisters companion.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisAccess.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_polaris {

namespace acp {
// 13.4 GPU-side registers (dword indices).
inline constexpr uint32_t kControl = 0x5131;              // bit 0 ClkEn
inline constexpr uint32_t kStatus = 0x5133;               // bit 0: the clock is running
inline constexpr uint32_t kSoftReset = 0x5134;            // bit 8 SoftResetAud, bit 24 SoftResetAudDone
inline constexpr uint32_t kAzaliaI2sSelect = 0x51D4;      // 0: ACP I2S; otherwise HD audio
inline constexpr uint32_t kMemShutDownReqLo = 0x51F8;
inline constexpr uint32_t kMemShutDownReqHi = 0x51F9;
inline constexpr uint32_t kMemShutDownStsLo = 0x51FA;
inline constexpr uint32_t kMemShutDownStsHi = 0x51FB;
// The audio DMA engine.
inline constexpr uint32_t kDmaCntl0 = 0x5000;             // + channel
inline constexpr uint32_t kDmaDscrStrtIdx0 = 0x5010;      // + channel, bits 9:0
inline constexpr uint32_t kDmaDscrCnt0 = 0x5020;          // + channel, bits 9:0
inline constexpr uint32_t kDmaPrio0 = 0x5030;             // + channel, bit 0 high priority
inline constexpr uint32_t kDmaCurDscr0 = 0x5040;          // + channel
inline constexpr uint32_t kDmaDescBaseAddr = 0x5070;
inline constexpr uint32_t kDmaDescMaxNumDscr = 0x5071;
inline constexpr uint32_t kDmaChSts = 0x5072;             // bits 15:0: channel active
inline constexpr uint32_t kAxi2DagbOnionCntl = 0x50E7;
inline constexpr uint32_t kAxi2DagbGarlicCntl = 0x50F3;
inline constexpr uint32_t kDagbPageSizeGrp1 = 0x50FF;
inline constexpr uint32_t kDagbBaseAddrGrp1 = 0x5100;
inline constexpr uint32_t kDagbAtuCtrl = 0x510F;
inline constexpr uint32_t kExternalIntrEnb = 0x5157;
inline constexpr uint32_t kExternalIntrCntl = 0x5158;
inline constexpr uint32_t kExternalIntrStat = 0x515E;
inline constexpr uint32_t kSrbmTargIdxAddr = 0x519F;
inline constexpr uint32_t kSrbmTargIdxData = 0x51A0;
inline constexpr uint32_t kBtUartPadSel = 0x51D7;
inline constexpr uint32_t kI2s16BitResolutionEn = 0x5209;  // Stoney: bit 0 microphone, 1 speaker, 2 Bluetooth

// The GPU driver refuses the block when the register BAR is smaller than 0x5289; taken as dword indices, so that every register above
// is inside the BAR (13.4 gives the number without a unit; as bytes it would not even reach the first ACP register).
inline constexpr uint64_t kMinimumBarBytes = uint64_t{0x5289} * 4;

// ACP_SOFT_RESET, ACP_CONTROL, ACP_STATUS bits.
inline constexpr uint32_t kSoftResetAud = 1u << 8;
inline constexpr uint32_t kSoftResetAudDone = 1u << 24;
inline constexpr uint32_t kClkEn = 1u << 0;
inline constexpr uint32_t kClockRunning = 1u << 0;
// ACP_DMA_CNTL bits.
inline constexpr uint32_t kDmaChRst = 1u << 0;
inline constexpr uint32_t kDmaChRun = 1u << 1;
inline constexpr uint32_t kDmaChIocEn = 1u << 2;
inline constexpr uint32_t kCircularDmaEn = 1u << 3;
inline constexpr uint32_t kDmaChGracefulRstEn = 1u << 4;
inline constexpr uint32_t kDescriptorIndexMask = 0x3FF;
// Set-up values.
inline constexpr uint32_t kAxi2DagbValue = 0xFB4;
inline constexpr uint32_t kDagbPageSize4K = 2;
inline constexpr uint32_t kDagbBaseMask = 0x0FFFFFFF;
inline constexpr uint32_t kDagbSnoop = 1u << 29;
inline constexpr uint32_t kDagbTargetMemory = 1u << 30;
inline constexpr uint32_t kDagbGroupEnable = 1u << 31;
inline constexpr uint32_t kDescriptorBase = 0x4000000;     // ACP address of SRAM offset 0
inline constexpr uint32_t kDescriptorLimit = 4;
inline constexpr uint32_t kPageTableAcpAddress = 0x4001000;
inline constexpr uint32_t kPageTableSramOffset = 0x1000;
inline constexpr uint32_t kPageTableEntries = (0x2000 - kPageTableSramOffset) / 8;   // up to the first stream bank (bank 1)
inline constexpr uint32_t kIocMask = 0xFFFF0000;            // DMAIOCMask, bits 31:16
inline constexpr uint32_t kPteValid = 1u << 31;             // in the high word
inline constexpr uint32_t kSramBankBytes = 0x2000;
inline constexpr uint32_t kSramBanks = 48;
inline constexpr uint32_t kPageBytes = 4096;
inline constexpr uint32_t kChannels = 16;
inline constexpr uint32_t kDescriptorBytes = 16;
inline constexpr uint32_t kDescriptorSlots = kPageTableSramOffset / kDescriptorBytes;   // below the page table
// Transfer word.
inline constexpr uint32_t kTransferCountMask = 0xFFFF;      // below the attribute field
inline constexpr uint32_t kTransferI2s = 1u << 22;
inline constexpr uint32_t kTransferAttributeShift = 16;
inline constexpr uint32_t kAttrToSramCarrizo = 8, kAttrToSramStoney = 9;     // system memory to SRAM: onion, garlic
inline constexpr uint32_t kAttrFromSramCarrizo = 0, kAttrFromSramStoney = 1; // SRAM to system memory
inline constexpr uint32_t kPortSpeaker = 2, kPortSpeaker2 = 4, kPortBtOut = 3, kPortMicrophone = 0xA, kPortBtIn = 0xB;
// Waits.
inline constexpr uint32_t kResetPolls = 255;
inline constexpr uint32_t kResetPollIntervalUs = 100;
inline constexpr uint32_t kChannelPolls = 10000;
inline constexpr uint32_t kChannelPollIntervalUs = 100;
// SMU 8 messages (13.4).
inline constexpr uint16_t kSmuAcpPowerOff = 0xB;
inline constexpr uint16_t kSmuAcpPowerOn = 0xC;
// Child devices (13.4): the DMA device's register window and interrupt source, the DesignWare I2S windows.
inline constexpr uint32_t kDmaWindowEnd = 0x146C0;
inline constexpr uint32_t kInterruptSource = 162;
}  // namespace acp

enum class AcpStatus : uint8_t {
  Done,
  NotPresent,     // not Carrizo or Stoney
  BarTooSmall,    // the register BAR does not reach the ACP registers
  WrongState,     // not started, already started, the HD-audio path, a stream not configured or already running
  BadArgument,    // a stream, bank, period, page or offset outside the limits of 13.4
  PowerFailed,    // the SMU refused ACPPowerON / ACPPowerOFF
  ResetTimeout,   // SoftResetAudDone did not come within 255 polls of 100 us
  ClockTimeout,   // ACP_STATUS bit 0 did not reach the asked value within 255 polls of 100 us
  BankTimeout,    // an SRAM bank's status register did not read all ones
  ChannelTimeout, // a channel stayed active in ACP_DMA_CH_STS for 10000 polls of 100 us after DMAChRst
};
const char* acp_status_name(AcpStatus status);

enum class AcpPath : uint8_t { Unknown, I2s, HdAudio };

enum class AcpStream : uint8_t { Playback, Capture, BtPlayback, BtCapture, Playback2, Count };
inline constexpr uint32_t kAcpStreamCount = static_cast<uint32_t>(AcpStream::Count);

// The fixed facts of one stream (13.4).
struct AcpStreamLayout {
  bool playback;               // memory to I2S
  uint8_t memory_channel;      // the channel between system memory and SRAM
  uint8_t i2s_channel;         // the channel between SRAM and the I2S port
  uint8_t port;                // the I2S port code of the transfer word
  uint8_t default_bank;        // first SRAM bank 13.4 gives (playback 1, capture 5); 0: none given, the caller chooses
  uint32_t counter_high, counter_low;   // the 64-bit byte counter
  int8_t resolution_bit;       // Stoney ACP_I2S_16BIT_RESOLUTION_EN bit, -1 none given
};
const AcpStreamLayout& acp_stream_layout(AcpStream stream);

// The four dwords of a descriptor as written into SRAM.
struct AcpDescriptor {
  uint32_t source = 0, destination = 0, transfer = 0, reserved = 0;
};

// The child devices the audio side creates (13.4).
struct AcpI2sWindow {
  uint32_t start, end;          // byte offsets in the register BAR (end inclusive)
  uint32_t comp1, comp2;        // DesignWare COMP1 / COMP2 offsets inside the window
  bool playback, capture;
};
struct AcpChildLayout {
  uint32_t dma_window_end;      // the DMA device's window is [0, dma_window_end)
  uint32_t interrupt_source;
  AcpI2sWindow i2s[3];
  uint8_t i2s_count;            // 3, or 1 (the combined device of the "Jadeite" Stoney boards)
  bool sixteen_bit_quirk;       // Stoney
  uint32_t max_playback_rate, max_capture_rate, min_rate;
};
// `jadeite`: the DMI product name matched "Jadeite" (the caller reads DMI); only the Stoney boards of that family use it.
AcpChildLayout acp_child_layout(Chip chip, bool jadeite);

struct AcpConfig {
  bool bt_uart_pads = true;     // false: ACP_BT_UART_PAD_SEL bit 0 set (the Bluetooth UART pads are not wanted)
};

struct AcpStreamConfig {
  uint32_t period_bytes = 0;    // 1 to 16 KiB (Carrizo), 1 to 4 KiB (Stoney); the buffer is two periods
  uint32_t page_offset = 0;     // first entry of the ACP page table the stream uses
  uint8_t sram_bank = 0;        // first SRAM bank; 0: the stream's default of 13.4
  bool sixteen_bit = false;     // Stoney: the 16-bit resolution bit of the port
  bool high_priority = false;   // ACP_DMA_PRIO of both channels
};

// What one interrupt (source 162) carried.
struct AcpInterrupt {
  uint16_t channels = 0;        // completion bits seen and acknowledged (bit n: channel n)
  uint8_t periods = 0;          // bit s: stream s finished a period
  AcpStatus copy_status = AcpStatus::Done;   // the capture copy-out start (ChannelTimeout when its channel would not stop)
};

class AmdPolarisAcp {
 public:
  AmdPolarisAcp(AmdPolarisAccess& access, const AcpConfig& config) : access_(access), config_(config) {}
  AmdPolarisAcp(const AmdPolarisAcp&) = delete;
  AmdPolarisAcp& operator=(const AmdPolarisAcp&) = delete;

  static bool present(Chip chip) { return chip == Chip::Carrizo || chip == Chip::Stoney; }

  // Reads the audio path. ACP I2S: ACPPowerON, the bring-up sequence, the DMA set-up. HD audio: ACPPowerOFF and nothing else (path()
  // says which; both are Done).
  [[nodiscard]] AcpStatus start();
  // Streams stopped; I2S: the shut-down sequence then ACPPowerOFF. HD audio: nothing (the block is off).
  [[nodiscard]] AcpStatus stop();
  // System suspend and resume: I2S stops and starts again (streams must be configured anew); HD audio powers the ACP on before
  // suspend and off again after resume.
  // Called by the device's own thread, not concurrently with start() / stop().
  [[nodiscard]] AcpStatus suspend();
  [[nodiscard]] AcpStatus resume();
  AcpPath path() const { return path_; }
  bool running() const { return running_; }
  // The configuration of the next start() (ignored while running).
  void set_config(const AcpConfig& config) {
    kernel::ScopedMutex guard(mutex_);
    if (!running_) config_ = config;
  }

  // One SRAM bank (0 to 47): off sets its MEM_SHUT_DOWN_REQ bit, on clears it; then the status register must read all ones.
  [[nodiscard]] AcpStatus set_bank_power(uint32_t bank, bool on);

  // Writes the stream's page-table entries (one per 4 KiB page of `pages`, bus addresses) and its four descriptors, and configures its
  // two channels. The pages must cover the buffer (two periods).
  [[nodiscard]] AcpStatus configure_stream(AcpStream stream, const AcpStreamConfig& stream_config, ArrayView<const uint64_t> pages);
  // Powers the stream's banks (Carrizo), starts its channels (circular) and records the byte counter.
  [[nodiscard]] AcpStatus start_stream(AcpStream stream);
  [[nodiscard]] AcpStatus stop_stream(AcpStream stream);
  // The byte position in the buffer: the 64-bit counter minus its value at start, modulo the buffer size (0 for a stopped stream).
  uint32_t position(AcpStream stream);
  // Reads ACP_EXTERNAL_INTR_STAT, acknowledges by writing the bits back, and on capture starts the copy-out of the half just filled.
  AcpInterrupt handle_interrupt();

  // The transfer word and descriptor index helpers (public for the tests).
  static uint32_t transfer_word(uint32_t bytes, uint32_t attribute, bool i2s) {
    return (bytes & acp::kTransferCountMask) | ((attribute & 0xF) << acp::kTransferAttributeShift) | (i2s ? acp::kTransferI2s : 0u);
  }
  // Stream s uses descriptors 4s, 4s + 1 (memory-side channel, halves 0 and 1) and 4s + 2, 4s + 3 (I2S-side channel).
  static uint32_t memory_descriptor(AcpStream stream, uint32_t half) { return static_cast<uint32_t>(stream) * 4 + half; }
  static uint32_t i2s_descriptor(AcpStream stream, uint32_t half) { return static_cast<uint32_t>(stream) * 4 + 2 + half; }
  static uint32_t sram_address(uint32_t bank) { return acp::kDescriptorBase + bank * acp::kSramBankBytes; }

 private:
  struct StreamState {
    bool configured = false, active = false;
    uint32_t buffer_bytes = 0, period_bytes = 0;
    uint8_t first_bank = 0, banks = 0;
    uint16_t first_page = 0, pages = 0;
    bool high_priority = false;
    uint64_t start_count = 0;
  };

  AcpStatus bring_up_locked();
  AcpStatus shut_down_locked();
  AcpStatus dma_setup_locked();
  AcpStatus set_bank_locked(uint32_t bank, bool on);
  bool wait_soft_reset_done();
  bool wait_clock(bool running);
  void sram_write_locked(uint32_t offset, uint32_t value);
  void write_descriptor_locked(uint32_t index, const AcpDescriptor& descriptor);
  void configure_channel_locked(uint32_t channel, uint32_t first, uint32_t count, bool high_priority);
  void start_channel_locked(uint32_t channel, bool ioc, bool circular);
  AcpStatus stop_channel_locked(uint32_t channel);
  AcpStatus stop_stream_locked(AcpStream stream);
  AcpStatus stop_all_locked();
  uint64_t counter_locked(const AcpStreamLayout& layout);
  AcpStatus power(bool on);

  AmdPolarisAccess& access_;
  AcpConfig config_;
  kernel::Mutex mutex_;          // every register sequence and the SRAM index/data window
  AcpPath path_ = AcpPath::Unknown;
  bool running_ = false;
  bool suspended_ = false;
  StreamState streams_[kAcpStreamCount];
};

}  // namespace hardware::amd_polaris
