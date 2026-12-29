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

// Host test of the audio co-processor (docs/Hardware/AMD/VolcanicIslandsPolaris.md 13.4) against tests/FakeAmdPolarisAcp.hpp: the
// stream and child-device layouts, the chips without an ACP, the BAR check, the HD-audio path with its power messages around suspend,
// the bring-up and DMA set-up write by write on Carrizo and Stoney, a playback stream (page table, descriptors, channels, the Carrizo
// banks, the start order, the position, the interrupt, the stop with the reset handshake), a capture stream on Stoney with the
// copy-out of each filled half, every time-out and refusal, the shut-down, suspend and resume, and four threads.
#include <stdio.h>
#include <atomic>
#include <thread>
#include <vector>
#include "FakeAmdPolarisAcp.hpp"
#include "FakeAmdPolarisGpu.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisAcp.hpp"

using namespace hardware::amd_polaris;
using fakepolaris::FakeAmdPolarisAcp;
using fakepolaris::FakeAmdPolarisGpu;

static std::atomic<int> g_failed{0};
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

bool sent(FakeAmdPolarisGpu& gpu, uint32_t message) {
  for (const auto& m : gpu.messages()) if (m.first == message) return true;
  return false;
}

struct Bench {
  explicit Bench(Chip chip, uint64_t length = 0x40000) : gpu(true), acp_bar(gpu, length), access(acp_bar, time, chip_info(chip)), acp(access, AcpConfig{}) {}
  drivertest::FakeDriverTime time;
  FakeAmdPolarisGpu gpu;
  FakeAmdPolarisAcp acp_bar;
  AmdPolarisAccess access;
  AmdPolarisAcp acp;
};

std::vector<uint64_t> pages(uint64_t base, uint32_t count) {
  std::vector<uint64_t> out;
  for (uint32_t i = 0; i < count; ++i) out.push_back(base + uint64_t{i} * 4096);
  return out;
}

void test_layout() {
  const AcpStreamLayout& playback = acp_stream_layout(AcpStream::Playback);
  CHECK(playback.playback);
  CHECK_EQ(playback.memory_channel, 12);
  CHECK_EQ(playback.i2s_channel, 13);
  CHECK_EQ(playback.port, 2);
  CHECK_EQ(playback.default_bank, 1);
  CHECK_EQ(playback.counter_high, 0x51B1);
  const AcpStreamLayout& capture = acp_stream_layout(AcpStream::Capture);
  CHECK(!capture.playback);
  CHECK_EQ(capture.i2s_channel, 14);
  CHECK_EQ(capture.memory_channel, 15);
  CHECK_EQ(capture.port, 0xA);
  CHECK_EQ(capture.default_bank, 5);
  CHECK_EQ(capture.counter_low, 0x51F5);
  CHECK_EQ(acp_stream_layout(AcpStream::BtPlayback).memory_channel, 8);
  CHECK_EQ(acp_stream_layout(AcpStream::BtPlayback).i2s_channel, 9);
  CHECK_EQ(acp_stream_layout(AcpStream::BtCapture).i2s_channel, 10);
  CHECK_EQ(acp_stream_layout(AcpStream::BtCapture).memory_channel, 11);
  CHECK_EQ(acp_stream_layout(AcpStream::BtCapture).port, 0xB);
  CHECK_EQ(acp_stream_layout(AcpStream::Playback2).memory_channel, 4);
  CHECK_EQ(acp_stream_layout(AcpStream::Playback2).i2s_channel, 5);
  CHECK_EQ(acp_stream_layout(AcpStream::Playback2).port, 4);

  CHECK_EQ(AmdPolarisAcp::transfer_word(0x4000, 8, false), 0x84000);
  CHECK_EQ(AmdPolarisAcp::transfer_word(0x1000, 0xA, true), 0x4A1000);
  CHECK_EQ(AmdPolarisAcp::sram_address(1), 0x4002000);
  CHECK_EQ(AmdPolarisAcp::sram_address(5), 0x400A000);
  CHECK_EQ(AmdPolarisAcp::i2s_descriptor(AcpStream::Capture, 1), 7);

  const AcpChildLayout carrizo = acp_child_layout(Chip::Carrizo, true);
  CHECK_EQ(carrizo.dma_window_end, 0x146C0);
  CHECK_EQ(carrizo.interrupt_source, 162);
  CHECK_EQ(carrizo.i2s_count, 3);            // "Jadeite" is a Stoney family
  CHECK(!carrizo.sixteen_bit_quirk);
  CHECK_EQ(carrizo.i2s[0].start, 0x14840);
  CHECK_EQ(carrizo.i2s[0].end, 0x148B4);
  CHECK_EQ(carrizo.i2s[0].comp1, 0x6C);
  CHECK_EQ(carrizo.i2s[0].comp2, 0x68);
  CHECK_EQ(carrizo.i2s[1].start, 0x148B8);
  CHECK_EQ(carrizo.i2s[1].comp1, 0xAC);
  CHECK_EQ(carrizo.i2s[2].end, 0x14A24);
  CHECK_EQ(carrizo.max_playback_rate, 96000);
  CHECK_EQ(carrizo.max_capture_rate, 48000);
  CHECK_EQ(carrizo.min_rate, 8000);
  const AcpChildLayout stoney = acp_child_layout(Chip::Stoney, false);
  CHECK(stoney.sixteen_bit_quirk);
  CHECK_EQ(stoney.i2s_count, 3);
  const AcpChildLayout jadeite = acp_child_layout(Chip::Stoney, true);
  CHECK_EQ(jadeite.i2s_count, 1);
  CHECK(jadeite.i2s[0].playback && jadeite.i2s[0].capture);
  CHECK(acp_status_name(AcpStatus::ChannelTimeout)[0] != 0);
}

void test_not_present() {
  drivertest::FakeDriverTime time;
  FakeAmdPolarisGpu gpu;
  FakeAmdPolarisAcp bar(gpu);
  AmdPolarisAccess access(bar, time, chip_info(Chip::Polaris10));
  AmdPolarisAcp acp(access, AcpConfig{});
  CHECK(!AmdPolarisAcp::present(Chip::Polaris10));
  CHECK(AmdPolarisAcp::present(Chip::Carrizo) && AmdPolarisAcp::present(Chip::Stoney));
  CHECK(acp.start() == AcpStatus::NotPresent);
  CHECK(bar.writes().empty());
  CHECK(gpu.messages().empty());
  CHECK(acp.path() == AcpPath::Unknown);

  Bench small(Chip::Carrizo, 0x5288 * 4);
  CHECK(small.acp.start() == AcpStatus::BarTooSmall);
  CHECK(small.acp_bar.writes().empty());
}

void test_hd_audio() {
  Bench b(Chip::Carrizo);
  b.acp_bar.set_reg(acp::kAzaliaI2sSelect, 1);
  CHECK(b.acp.start() == AcpStatus::Done);
  CHECK(b.acp.path() == AcpPath::HdAudio);
  CHECK(!b.acp.running());
  CHECK(b.acp_bar.writes().empty());          // no reset, no clock, no DMA set-up
  CHECK(sent(b.gpu, acp::kSmuAcpPowerOff));
  CHECK(!sent(b.gpu, acp::kSmuAcpPowerOn));
  CHECK(b.acp.start() == AcpStatus::WrongState);
  const uint64_t page = 0x1000;
  AcpStreamConfig config;
  config.period_bytes = 2048;   // one page
  CHECK(b.acp.configure_stream(AcpStream::Playback, config, ArrayView<const uint64_t>(&page, 1)) == AcpStatus::WrongState);

  // Powered on before suspend, off again after resume.
  b.gpu.clear_log();
  CHECK(b.acp.suspend() == AcpStatus::Done);
  CHECK(sent(b.gpu, acp::kSmuAcpPowerOn));
  CHECK(b.acp.suspend() == AcpStatus::WrongState);
  b.gpu.clear_log();
  CHECK(b.acp.resume() == AcpStatus::Done);
  CHECK(sent(b.gpu, acp::kSmuAcpPowerOff));
  CHECK(b.acp.resume() == AcpStatus::WrongState);
  CHECK(b.acp.stop() == AcpStatus::Done);
  CHECK(b.acp.path() == AcpPath::Unknown);
  CHECK(b.acp_bar.writes().empty());

  // The SMU refuses the power-off.
  Bench refused(Chip::Stoney);
  refused.acp_bar.set_reg(acp::kAzaliaI2sSelect, 2);
  refused.gpu.unsupported.insert(acp::kSmuAcpPowerOff);
  CHECK(refused.acp.start() == AcpStatus::PowerFailed);
}

void test_bring_up(Chip chip) {
  Bench b(chip);
  CHECK(b.acp.start() == AcpStatus::Done);
  CHECK(b.acp.path() == AcpPath::I2s);
  CHECK(b.acp.running());
  CHECK(sent(b.gpu, acp::kSmuAcpPowerOn));
  const auto w = b.acp_bar.writes();
  // Reset requested, clock enabled, reset released: in that order.
  size_t reset_on = w.size(), clock_on = w.size(), reset_off = w.size();
  for (size_t i = 0; i < w.size(); ++i) {
    if (w[i].first == acp::kSoftReset && (w[i].second & acp::kSoftResetAud) && reset_on == w.size()) reset_on = i;
    if (w[i].first == acp::kControl && (w[i].second & acp::kClkEn) && clock_on == w.size()) clock_on = i;
    if (w[i].first == acp::kSoftReset && !(w[i].second & acp::kSoftResetAud) && reset_off == w.size()) reset_off = i;
  }
  CHECK(reset_on < clock_on && clock_on < reset_off && reset_off < w.size());
  CHECK_EQ(b.acp_bar.reg(acp::kStatus) & 1, 1);
  CHECK_EQ(b.acp_bar.reg(acp::kAxi2DagbOnionCntl), 0xFB4);
  CHECK_EQ(b.acp_bar.reg(acp::kAxi2DagbGarlicCntl), 0xFB4);
  CHECK_EQ(b.acp_bar.reg(acp::kDagbBaseAddrGrp1), 0xE4001000);
  CHECK_EQ(b.acp_bar.reg(acp::kDagbPageSizeGrp1), 2);
  CHECK_EQ(b.acp_bar.reg(acp::kDmaDescBaseAddr), 0x4000000);
  CHECK_EQ(b.acp_bar.reg(acp::kDmaDescMaxNumDscr), 4);
  CHECK_EQ(b.acp_bar.reg(acp::kExternalIntrCntl), 0xFFFF0000);
  CHECK_EQ(b.acp_bar.reg(acp::kExternalIntrEnb), 1);
  CHECK_EQ(b.acp_bar.reg(acp::kBtUartPadSel) & 1, 0);
  if (chip == Chip::Carrizo) {
    CHECK_EQ(b.acp_bar.reg(acp::kMemShutDownReqLo), 0xFFFFFFFE);   // banks 1 to 31 off, bank 0 on
    CHECK_EQ(b.acp_bar.reg(acp::kMemShutDownReqHi), 0xFFFF);       // banks 32 to 47 off
    CHECK_EQ(b.acp_bar.writes_to(acp::kMemShutDownReqLo).size() + b.acp_bar.writes_to(acp::kMemShutDownReqHi).size(), 47);
  } else {
    CHECK(b.acp_bar.writes_to(acp::kMemShutDownReqLo).empty());
    CHECK(b.acp_bar.writes_to(acp::kMemShutDownReqHi).empty());
  }
  CHECK(b.acp.start() == AcpStatus::WrongState);

  // Shut-down: reset requested and acknowledged, clock off, the clock bit back to 0, ACPPowerOFF.
  b.acp_bar.clear_log();
  b.gpu.clear_log();
  CHECK(b.acp.stop() == AcpStatus::Done);
  CHECK(!b.acp.running());
  CHECK_EQ(b.acp_bar.reg(acp::kControl) & acp::kClkEn, 0);
  CHECK_EQ(b.acp_bar.reg(acp::kStatus) & 1, 0);
  CHECK(b.acp_bar.reg(acp::kSoftReset) & acp::kSoftResetAud);
  CHECK_EQ(b.acp_bar.reg(acp::kExternalIntrEnb), 0);
  CHECK(sent(b.gpu, acp::kSmuAcpPowerOff));
  CHECK(b.acp.stop() == AcpStatus::WrongState);
  // A second start runs the whole bring-up again.
  CHECK(b.acp.start() == AcpStatus::Done);

  // The Bluetooth UART pads not wanted.
  drivertest::FakeDriverTime time;
  FakeAmdPolarisGpu gpu(true);
  FakeAmdPolarisAcp bar(gpu);
  AmdPolarisAccess access(bar, time, chip_info(chip));
  AcpConfig config;
  config.bt_uart_pads = false;
  AmdPolarisAcp no_pads(access, config);
  CHECK(no_pads.start() == AcpStatus::Done);
  CHECK_EQ(bar.reg(acp::kBtUartPadSel) & 1, 1);
}

void test_timeouts() {
  {
    Bench b(Chip::Carrizo);
    b.acp_bar.reset_stuck = true;
    CHECK(b.acp.start() == AcpStatus::ResetTimeout);
    CHECK(!b.acp.running());
    CHECK(b.time.total_delay_us() >= uint64_t{acp::kResetPolls} * acp::kResetPollIntervalUs);
    CHECK(b.acp_bar.writes_to(acp::kControl).empty());   // the clock is not touched
  }
  {
    Bench b(Chip::Stoney);
    b.acp_bar.clock_stuck = true;
    CHECK(b.acp.start() == AcpStatus::ClockTimeout);
    CHECK(!b.acp.running());
  }
  {
    Bench b(Chip::Carrizo);
    b.acp_bar.bank_stuck = true;
    CHECK(b.acp.start() == AcpStatus::BankTimeout);
    CHECK(b.acp_bar.writes_to(acp::kExternalIntrEnb).empty());
  }
  {
    Bench b(Chip::Carrizo);
    b.gpu.unsupported.insert(acp::kSmuAcpPowerOn);
    CHECK(b.acp.start() == AcpStatus::PowerFailed);
    CHECK(b.acp_bar.writes().empty());
  }
  {
    // The clock does not stop: reported, and the block is still left stopped and powered off.
    Bench b(Chip::Carrizo);
    CHECK(b.acp.start() == AcpStatus::Done);
    b.acp_bar.clock_stuck = true;
    b.gpu.clear_log();
    CHECK(b.acp.stop() == AcpStatus::ClockTimeout);
    CHECK(!b.acp.running());
    CHECK(sent(b.gpu, acp::kSmuAcpPowerOff));
  }
}

void test_playback_carrizo() {
  Bench b(Chip::Carrizo);
  CHECK(b.acp.start() == AcpStatus::Done);
  const std::vector<uint64_t> list = pages(0x123456000ull, 8);
  AcpStreamConfig config;
  config.period_bytes = 16384;
  config.page_offset = 3;
  config.high_priority = true;
  CHECK(b.acp.configure_stream(AcpStream::Playback, config, ArrayView<const uint64_t>(list.data(), list.size())) == AcpStatus::Done);
  // Page table: 8 entries from SRAM 0x1000 + 3 * 8.
  for (uint32_t i = 0; i < 8; ++i) {
    CHECK_EQ(b.acp_bar.sram(0x1000 + (3 + i) * 8), static_cast<uint32_t>(list[i]));
    CHECK_EQ(b.acp_bar.sram(0x1000 + (3 + i) * 8 + 4), 0x80000001u);
  }
  // Descriptors 0, 1 (memory to SRAM, onion attribute 8) and 2, 3 (SRAM to the speaker port).
  CHECK_EQ(b.acp_bar.sram(0x00), 0x3000);
  CHECK_EQ(b.acp_bar.sram(0x04), 0x4002000);
  CHECK_EQ(b.acp_bar.sram(0x08), 0x84000);
  CHECK_EQ(b.acp_bar.sram(0x0C), 0);
  CHECK_EQ(b.acp_bar.sram(0x10), 0x7000);
  CHECK_EQ(b.acp_bar.sram(0x14), 0x4006000);
  CHECK_EQ(b.acp_bar.sram(0x20), 0x4002000);
  CHECK_EQ(b.acp_bar.sram(0x24), 0);
  CHECK_EQ(b.acp_bar.sram(0x28), 0x424000);
  CHECK_EQ(b.acp_bar.sram(0x30), 0x4006000);
  CHECK_EQ(b.acp_bar.reg(acp::kDmaDscrStrtIdx0 + 12), 0);
  CHECK_EQ(b.acp_bar.reg(acp::kDmaDscrCnt0 + 12), 2);
  CHECK_EQ(b.acp_bar.reg(acp::kDmaPrio0 + 12), 1);
  CHECK_EQ(b.acp_bar.reg(acp::kDmaDscrStrtIdx0 + 13), 2);
  CHECK_EQ(b.acp_bar.reg(acp::kDmaDscrCnt0 + 13), 2);
  CHECK(b.acp_bar.starts().empty());
  CHECK_EQ(b.acp.position(AcpStream::Playback), 0);

  // Start: bank 0 and banks 1 to 4 on, the counter recorded, channel 12 then 13, each after an ATU write.
  b.acp_bar.set_counter(0x51B1, 0x51B2, 0x1FFFFF000ull);
  CHECK(b.acp.start_stream(AcpStream::Playback) == AcpStatus::Done);
  CHECK_EQ(b.acp_bar.reg(acp::kMemShutDownReqLo), 0xFFFFFFE0);
  const auto starts = b.acp_bar.starts();
  CHECK_EQ(starts.size(), 2);
  if (starts.size() == 2) {
    CHECK_EQ(starts[0].channel, 12);
    CHECK_EQ(starts[0].control, acp::kDmaChRun | acp::kCircularDmaEn);
    CHECK_EQ(starts[0].atu_writes, 1);
    CHECK_EQ(starts[1].channel, 13);
    CHECK_EQ(starts[1].control, acp::kDmaChRun | acp::kDmaChIocEn | acp::kCircularDmaEn);
    CHECK_EQ(starts[1].atu_writes, 2);
  }
  CHECK(b.acp.start_stream(AcpStream::Playback) == AcpStatus::WrongState);
  CHECK(b.acp.configure_stream(AcpStream::Playback, config, ArrayView<const uint64_t>(list.data(), list.size())) == AcpStatus::WrongState);
  // Position across the 32-bit carry of the counter: 40000 bytes later, modulo the 32 KiB buffer.
  b.acp_bar.set_counter(0x51B1, 0x51B2, 0x1FFFFF000ull + 40000);
  CHECK_EQ(b.acp.position(AcpStream::Playback), 40000 % 32768);

  // A completion of channel 13: a period of the playback stream, acknowledged.
  b.acp_bar.raise(13);
  const AcpInterrupt irq = b.acp.handle_interrupt();
  CHECK_EQ(irq.channels, 1u << 13);
  CHECK_EQ(irq.periods, 1u << 0);
  CHECK(irq.copy_status == AcpStatus::Done);
  CHECK_EQ(b.acp_bar.reg(acp::kExternalIntrStat), 0);
  CHECK_EQ(b.acp.handle_interrupt().channels, 0);

  // Stop: both channels active, the reset handshake on each, DMAChRst cleared again.
  CHECK(b.acp.stop_stream(AcpStream::Playback) == AcpStatus::Done);
  CHECK_EQ(b.acp_bar.reg(acp::kDmaChSts) & ((1u << 12) | (1u << 13)), 0);
  // Run, IOC and the reset are clear (13.4 leaves Circular_DMA_En as it was).
  CHECK_EQ(b.acp_bar.reg(acp::kDmaCntl0 + 12) & (acp::kDmaChRun | acp::kDmaChIocEn | acp::kDmaChRst), 0);
  CHECK_EQ(b.acp_bar.reg(acp::kDmaCntl0 + 13) & (acp::kDmaChRun | acp::kDmaChIocEn | acp::kDmaChRst), 0);
  CHECK(b.acp.stop_stream(AcpStream::Playback) == AcpStatus::WrongState);
  CHECK_EQ(b.acp.position(AcpStream::Playback), 0);

  // A channel that never goes idle: 10000 polls of 100 us, DMAChRst still cleared afterwards.
  CHECK(b.acp.start_stream(AcpStream::Playback) == AcpStatus::Done);
  b.acp_bar.stuck_channels.insert(13);
  const uint64_t before = b.time.total_delay_us();
  CHECK(b.acp.stop_stream(AcpStream::Playback) == AcpStatus::ChannelTimeout);
  CHECK(b.time.total_delay_us() - before >= uint64_t{acp::kChannelPolls} * acp::kChannelPollIntervalUs);
  CHECK_EQ(b.acp_bar.reg(acp::kDmaCntl0 + 13) & acp::kDmaChRst, 0);
  CHECK_EQ(b.acp_bar.reg(acp::kDmaChSts) & (1u << 12), 0);   // the memory side was stopped all the same
  b.acp_bar.stuck_channels.clear();

  // A channel already idle when stopped needs no reset.
  b.acp_bar.set_active(13, false);
  CHECK(b.acp.start_stream(AcpStream::Playback) == AcpStatus::Done);
  b.acp_bar.set_active(12, false);
  b.acp_bar.set_active(13, false);
  b.acp_bar.clear_log();
  CHECK(b.acp.stop_stream(AcpStream::Playback) == AcpStatus::Done);
  for (const uint32_t value : b.acp_bar.writes_to(acp::kDmaCntl0 + 12)) CHECK_EQ(value & acp::kDmaChRst, 0);

  // stop() with a stream running stops it first.
  CHECK(b.acp.start_stream(AcpStream::Playback) == AcpStatus::Done);
  CHECK(b.acp.stop() == AcpStatus::Done);
  CHECK_EQ(b.acp_bar.reg(acp::kDmaChSts), 0);
}

void test_capture_stoney() {
  Bench b(Chip::Stoney);
  CHECK(b.acp.start() == AcpStatus::Done);
  const std::vector<uint64_t> list = pages(0x80000000ull, 2);
  AcpStreamConfig config;
  config.period_bytes = 4096;
  config.page_offset = 10;
  config.sixteen_bit = true;
  CHECK(b.acp.configure_stream(AcpStream::Capture, config, ArrayView<const uint64_t>(list.data(), list.size())) == AcpStatus::Done);
  CHECK_EQ(b.acp_bar.sram(0x1000 + 10 * 8), 0x80000000u);
  CHECK_EQ(b.acp_bar.sram(0x1000 + 10 * 8 + 4), 0x80000000u);
  CHECK_EQ(b.acp_bar.sram(0x1000 + 11 * 8), 0x80001000u);
  // Descriptors 4, 5: SRAM to memory (garlic attribute 1); 6, 7: microphone to SRAM bank 5.
  CHECK_EQ(b.acp_bar.sram(4 * 16 + 0), 0x400A000);
  CHECK_EQ(b.acp_bar.sram(4 * 16 + 4), 0xA000);
  CHECK_EQ(b.acp_bar.sram(4 * 16 + 8), 0x11000);
  CHECK_EQ(b.acp_bar.sram(5 * 16 + 0), 0x400B000);
  CHECK_EQ(b.acp_bar.sram(5 * 16 + 4), 0xB000);
  CHECK_EQ(b.acp_bar.sram(6 * 16 + 0), 0);
  CHECK_EQ(b.acp_bar.sram(6 * 16 + 4), 0x400A000);
  CHECK_EQ(b.acp_bar.sram(6 * 16 + 8), 0x4A1000);
  CHECK_EQ(b.acp_bar.sram(7 * 16 + 4), 0x400B000);
  CHECK_EQ(b.acp_bar.reg(acp::kDmaDscrStrtIdx0 + 14), 6);
  CHECK_EQ(b.acp_bar.reg(acp::kDmaDscrCnt0 + 14), 2);
  CHECK_EQ(b.acp_bar.reg(acp::kDmaDscrStrtIdx0 + 15), 4);
  CHECK_EQ(b.acp_bar.reg(acp::kDmaDscrCnt0 + 15), 1);
  CHECK_EQ(b.acp_bar.reg(acp::kDmaPrio0 + 15), 0);
  CHECK_EQ(b.acp_bar.reg(acp::kI2s16BitResolutionEn), 1);   // bit 0: microphone

  // Start: only the I2S side runs; Stoney switches no banks.
  b.acp_bar.clear_log();
  CHECK(b.acp.start_stream(AcpStream::Capture) == AcpStatus::Done);
  CHECK(b.acp_bar.writes_to(acp::kMemShutDownReqLo).empty());
  auto starts = b.acp_bar.starts();
  CHECK_EQ(starts.size(), 1);
  if (!starts.empty()) {
    CHECK_EQ(starts[0].channel, 14);
    CHECK_EQ(starts[0].control, acp::kDmaChRun | acp::kDmaChIocEn | acp::kCircularDmaEn);
  }

  // The first half filled (the channel now works on descriptor 7): copy half 0 once, without IOC, not circular.
  b.acp_bar.set_reg(acp::kDmaCurDscr0 + 14, 7);
  b.acp_bar.raise(14);
  AcpInterrupt irq = b.acp.handle_interrupt();
  CHECK_EQ(irq.channels, 1u << 14);
  CHECK_EQ(irq.periods, 1u << 1);
  CHECK_EQ(b.acp_bar.reg(acp::kDmaDscrStrtIdx0 + 15), 4);
  CHECK_EQ(b.acp_bar.reg(acp::kDmaDscrCnt0 + 15), 1);
  starts = b.acp_bar.starts();
  CHECK_EQ(starts.size(), 2);
  if (starts.size() == 2) {
    CHECK_EQ(starts[1].channel, 15);
    CHECK_EQ(starts[1].control, acp::kDmaChRun);
  }
  // The second half filled (back on descriptor 6): channel 15 (still active) is reset, then copies half 1.
  b.acp_bar.set_reg(acp::kDmaCurDscr0 + 14, 6);
  b.acp_bar.raise(14);
  irq = b.acp.handle_interrupt();
  CHECK(irq.copy_status == AcpStatus::Done);
  CHECK_EQ(b.acp_bar.reg(acp::kDmaDscrStrtIdx0 + 15), 5);
  CHECK_EQ(b.acp_bar.starts().size(), 3);
  // The copy channel will not stop: reported, not restarted.
  b.acp_bar.stuck_channels.insert(15);
  b.acp_bar.raise(14);
  irq = b.acp.handle_interrupt();
  CHECK(irq.copy_status == AcpStatus::ChannelTimeout);
  CHECK_EQ(b.acp_bar.starts().size(), 3);
  b.acp_bar.stuck_channels.clear();
  CHECK(b.acp.stop_stream(AcpStream::Capture) == AcpStatus::Done);

  // Stoney limits: periods up to 4 KiB; sixteen-bit only where 13.4 gives a bit.
  config.period_bytes = 8192;
  CHECK(b.acp.configure_stream(AcpStream::Capture, config, ArrayView<const uint64_t>(list.data(), list.size())) == AcpStatus::BadArgument);
  config.period_bytes = 2048;
  config.sixteen_bit = false;
  CHECK(b.acp.configure_stream(AcpStream::Capture, config, ArrayView<const uint64_t>(list.data(), list.size())) == AcpStatus::Done);
  CHECK_EQ(b.acp_bar.reg(acp::kI2s16BitResolutionEn), 0);
  AcpStreamConfig second;
  second.period_bytes = 2048;
  second.page_offset = 40;
  second.sram_bank = 12;
  second.sixteen_bit = true;
  CHECK(b.acp.configure_stream(AcpStream::Playback2, second, ArrayView<const uint64_t>(list.data(), list.size())) == AcpStatus::BadArgument);
  second.sixteen_bit = false;
  CHECK(b.acp.configure_stream(AcpStream::Playback2, second, ArrayView<const uint64_t>(list.data(), list.size())) == AcpStatus::Done);
}

void test_refusals() {
  Bench b(Chip::Carrizo);
  const std::vector<uint64_t> list = pages(0x100000ull, 8);
  const ArrayView<const uint64_t> view(list.data(), list.size());
  AcpStreamConfig config;
  config.period_bytes = 4096;
  CHECK(b.acp.configure_stream(AcpStream::Playback, config, view) == AcpStatus::WrongState);   // not started
  CHECK(b.acp.set_bank_power(1, true) == AcpStatus::WrongState);
  CHECK(b.acp.start() == AcpStatus::Done);
  CHECK(b.acp.start_stream(AcpStream::Playback) == AcpStatus::WrongState);   // not configured
  CHECK(b.acp.stop_stream(AcpStream::Capture) == AcpStatus::WrongState);
  CHECK(b.acp.start_stream(AcpStream::Count) == AcpStatus::BadArgument);
  CHECK(b.acp.configure_stream(AcpStream::Count, config, view) == AcpStatus::BadArgument);
  CHECK_EQ(b.acp.position(AcpStream::Count), 0);
  b.acp_bar.clear_log();

  AcpStreamConfig bad = config;
  bad.period_bytes = 1023;
  CHECK(b.acp.configure_stream(AcpStream::Playback, bad, view) == AcpStatus::BadArgument);
  bad.period_bytes = 16385;
  CHECK(b.acp.configure_stream(AcpStream::Playback, bad, view) == AcpStatus::BadArgument);
  bad = config;
  bad.sixteen_bit = true;   // Carrizo has no resolution register
  CHECK(b.acp.configure_stream(AcpStream::Playback, bad, view) == AcpStatus::BadArgument);
  CHECK(b.acp.configure_stream(AcpStream::Playback, config, view.first(1)) == AcpStatus::BadArgument);   // two pages needed
  bad = config;
  bad.page_offset = 511;   // two entries from 511 pass the end of the table
  CHECK(b.acp.configure_stream(AcpStream::Playback, bad, view) == AcpStatus::BadArgument);
  bad.page_offset = 0xFFFFFFFF;
  CHECK(b.acp.configure_stream(AcpStream::Playback, bad, view) == AcpStatus::BadArgument);
  const uint64_t misaligned[2] = {0x100800, 0x101000};
  CHECK(b.acp.configure_stream(AcpStream::Playback, config, ArrayView<const uint64_t>(misaligned, 2)) == AcpStatus::BadArgument);
  const uint64_t too_high[2] = {0x8000000000000000ull, 0x101000};
  CHECK(b.acp.configure_stream(AcpStream::Playback, config, ArrayView<const uint64_t>(too_high, 2)) == AcpStatus::BadArgument);
  CHECK(b.acp.configure_stream(AcpStream::BtPlayback, config, view) == AcpStatus::BadArgument);   // 13.4 gives it no bank
  bad = config;
  bad.sram_bank = 47;   // one bank fits ...
  bad.page_offset = 100;
  CHECK(b.acp.configure_stream(AcpStream::BtPlayback, bad, view) == AcpStatus::Done);
  bad.period_bytes = 8192;   // ... two do not
  CHECK(b.acp.configure_stream(AcpStream::BtPlayback, bad, view) == AcpStatus::BadArgument);
  CHECK(b.acp_bar.writes_to(acp::kSrbmTargIdxData).size() == 2 * 2 + 4 * 4);   // only the accepted configuration wrote

  // Overlaps with a configured stream: banks, then page-table entries.
  CHECK(b.acp.configure_stream(AcpStream::Playback, config, view) == AcpStatus::Done);   // bank 1, entries 0 and 1
  AcpStreamConfig other = config;
  other.sram_bank = 1;
  other.page_offset = 20;
  CHECK(b.acp.configure_stream(AcpStream::BtCapture, other, view) == AcpStatus::BadArgument);
  other.sram_bank = 20;
  other.page_offset = 1;
  CHECK(b.acp.configure_stream(AcpStream::BtCapture, other, view) == AcpStatus::BadArgument);
  other.page_offset = 2;
  CHECK(b.acp.configure_stream(AcpStream::BtCapture, other, view) == AcpStatus::Done);
  // Reconfiguring a stream may reuse its own banks and entries.
  CHECK(b.acp.configure_stream(AcpStream::Playback, config, view) == AcpStatus::Done);

  CHECK(b.acp.set_bank_power(48, true) == AcpStatus::BadArgument);
  CHECK(b.acp.set_bank_power(40, true) == AcpStatus::Done);
  CHECK_EQ(b.acp_bar.reg(acp::kMemShutDownReqHi) & (1u << 8), 0);
  CHECK(b.acp.set_bank_power(40, false) == AcpStatus::Done);
  CHECK(b.acp_bar.reg(acp::kMemShutDownReqHi) & (1u << 8));
  b.acp_bar.bank_stuck = true;
  CHECK(b.acp.set_bank_power(3, true) == AcpStatus::BankTimeout);
  CHECK(b.acp.start_stream(AcpStream::Playback) == AcpStatus::BankTimeout);
  b.acp_bar.bank_stuck = false;
  CHECK(b.acp.start_stream(AcpStream::Playback) == AcpStatus::Done);
}

void test_suspend_resume() {
  Bench b(Chip::Carrizo);
  CHECK(b.acp.suspend() == AcpStatus::WrongState);
  CHECK(b.acp.resume() == AcpStatus::WrongState);
  CHECK(b.acp.start() == AcpStatus::Done);
  const std::vector<uint64_t> list = pages(0x200000ull, 2);
  AcpStreamConfig config;
  config.period_bytes = 4096;
  CHECK(b.acp.configure_stream(AcpStream::Playback, config, ArrayView<const uint64_t>(list.data(), list.size())) == AcpStatus::Done);
  CHECK(b.acp.start_stream(AcpStream::Playback) == AcpStatus::Done);
  b.gpu.clear_log();
  CHECK(b.acp.suspend() == AcpStatus::Done);
  CHECK(!b.acp.running());
  CHECK_EQ(b.acp_bar.reg(acp::kDmaChSts), 0);
  CHECK(sent(b.gpu, acp::kSmuAcpPowerOff));
  b.acp_bar.clear_log();
  CHECK(b.acp.resume() == AcpStatus::Done);
  CHECK(b.acp.running());
  CHECK(sent(b.gpu, acp::kSmuAcpPowerOn));
  CHECK_EQ(b.acp_bar.reg(acp::kDagbBaseAddrGrp1), 0xE4001000);
  // The streams are configured anew after a resume.
  CHECK(b.acp.start_stream(AcpStream::Playback) == AcpStatus::WrongState);
}

void test_threads() {
  Bench b(Chip::Stoney);
  CHECK(b.acp.start() == AcpStatus::Done);
  const std::vector<uint64_t> list = pages(0x300000ull, 2);
  AcpStreamConfig config;
  config.period_bytes = 4096;
  CHECK(b.acp.configure_stream(AcpStream::Playback, config, ArrayView<const uint64_t>(list.data(), list.size())) == AcpStatus::Done);
  config.page_offset = 4;
  CHECK(b.acp.configure_stream(AcpStream::Capture, config, ArrayView<const uint64_t>(list.data(), list.size())) == AcpStatus::Done);
  CHECK(b.acp.start_stream(AcpStream::Playback) == AcpStatus::Done);
  CHECK(b.acp.start_stream(AcpStream::Capture) == AcpStatus::Done);
  std::atomic<uint32_t> periods{0};
  std::atomic<bool> bad_position{false};
  std::vector<std::thread> threads;
  for (int t = 0; t < 2; ++t) {
    threads.emplace_back([&] {
      for (int i = 0; i < 500; ++i) {
        b.acp_bar.raise(13);
        b.acp_bar.raise(14);
        const AcpInterrupt irq = b.acp.handle_interrupt();
        periods += __builtin_popcount(irq.periods);
        if (irq.copy_status != AcpStatus::Done) bad_position = true;
      }
    });
    threads.emplace_back([&] {
      for (int i = 0; i < 500; ++i) {
        b.acp_bar.set_counter(0x51B1, 0x51B2, uint64_t(i) * 100);
        if (b.acp.position(AcpStream::Playback) >= 8192) bad_position = true;
      }
    });
  }
  for (std::thread& thread : threads) thread.join();
  CHECK(!bad_position);
  CHECK(periods.load() > 0);
  CHECK(b.acp.stop() == AcpStatus::Done);
  CHECK_EQ(b.acp_bar.reg(acp::kDmaChSts), 0);
}

}  // namespace

int main() {
  test_layout();
  test_not_present();
  test_hd_audio();
  test_bring_up(Chip::Carrizo);
  test_bring_up(Chip::Stoney);
  test_timeouts();
  test_playback_carrizo();
  test_capture_stoney();
  test_refusals();
  test_suspend_resume();
  test_threads();
  if (g_failed) {
    printf("AmdPolarisAcpTest: %d failures\n", g_failed.load());
    return 1;
  }
  printf("AmdPolarisAcpTest: all passed\n");
  return 0;
}
