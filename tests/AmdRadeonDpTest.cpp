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

// DisplayPort (RadeonKmsCore/AmdRadeonDp) against docs/Hardware/AMD/RadeonKmsCore.md 12.12: the native AUX engine's register
// sequence (pins, AUX_CONTROL, the byte count twice, header and payload, acknowledge, GO, polls, status, reply), DPCD reads and writes
// in 16-byte chunks, DEFER and I2C DEFER retries, NACK, time-outs and every status error bit, I2C over AUX, four threads on one
// channel; the link configuration, the DP 1.2 test, mode validation, the panel mode and the ATOM hot-plug argument.
#include <stdint.h>
#include <stdio.h>
#include <thread>
#include <vector>
#include "FakeAmdRadeonAux.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonDp.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::amd_radeon;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kClockMask = 0x6460;   // a DCE5 DDC clock mask register (any register: bit 16 is what matters)

struct Board {
  explicit Board(Family family = Family::Barts, uint8_t aux_id = 0x13)
      : mmio("mmio", 0x20000), access(mmio, AmdRadeonChip(family, flag::kPcie, 0x6738), time),
        engine(mmio, AmdRadeonNativeAux::kEngineOffsets[(aux_id & 0xf) < 6 ? (aux_id & 0xf) : 0]), aux(access, aux_id, kClockMask, 2) {}
  FakeDriverTime time;
  RegisterModel mmio;
  AmdRadeonRegisterAccess access;
  FakeAmdRadeonAuxEngine engine;
  AmdRadeonNativeAux aux;
};

void native_sequence() {
  Board b;   // engine 3: offset 0x100
  const uint32_t off = 0x100;
  b.mmio.poke(off + 0x6200, 0x00500000 | 0x10000000);   // an old HPD select and test mode
  for (uint32_t i = 0; i < 20; ++i) b.engine.dpcd[i] = static_cast<uint8_t>(0x10 + i);
  uint8_t caps[20] = {};
  CHECK(b.aux.dpcd_read(0x000, ByteView(caps, 20)));
  CHECK(caps[0] == 0x10 && caps[15] == 0x1f && caps[16] == 0x20 && caps[19] == 0x23);
  CHECK(b.engine.transactions == 2 && b.engine.framing_errors == 0);
  // The pins handed over; AUX_CONTROL = old HPD field | pin 2 | enable | LS read enable, the rest cleared.
  CHECK((b.mmio.peek(kClockMask) & 0x10000) != 0);
  CHECK(b.mmio.peek(off + 0x6200) == (0x00500000u | 2u << 20 | 0x101));
  // The first transaction: count 4 twice, the header with auto-increment disable, acknowledge, GO with the count.
  CHECK(b.mmio.wrote_in_order({{off + 0x6204, 4u << 16}, {off + 0x6204, 4u << 16}, {off + 0x6218, 0x80009000u}, {off + 0x6218, 0},
                               {off + 0x6218, 0}, {off + 0x6218, 15u << 8}, {off + 0x620c, 0x2}, {off + 0x6204, 4u << 16 | 1},
                               {off + 0x6218, 0x80000001u}, {off + 0x620c, 0x2}}));
  CHECK(b.engine.requests[1] == (std::vector<uint8_t>{0x90, 0x00, 0x10, 3}));
  CHECK(b.time.total_delay_us() == 2 * AmdRadeonNativeAux::kPollUs);

  // A write: count 4 + payload; the payload follows the header.
  const uint8_t settings[3] = {0x0a, 0x84, 0x00};
  CHECK(b.aux.dpcd_write(0x100, ConstByteView(settings, 3)));
  CHECK(b.engine.dpcd[0x100] == 0x0a && b.engine.dpcd[0x101] == 0x84);
  CHECK(b.engine.requests.back() == (std::vector<uint8_t>{0x80, 0x01, 0x00, 2, 0x0a, 0x84, 0x00}));
  CHECK(b.mmio.writes_to(off + 0x6204).back() == (7u << 16 | 1));
  // A 20-byte write: 16 + 4.
  uint8_t big[20];
  for (uint8_t i = 0; i < 20; ++i) big[i] = static_cast<uint8_t>(0xa0 + i);
  CHECK(b.aux.dpcd_write(0x200, ConstByteView(big, 20)) && b.engine.dpcd[0x213] == 0xb3 && b.engine.requests.back().size() == 8);
  CHECK(b.engine.framing_errors == 0);
}

void native_faults() {
  Board b;
  uint8_t byte[1] = {};
  // DEFER twice: retried 500 us apart.
  b.engine.defers = 2;
  uint64_t before = b.time.total_delay_us();
  CHECK(b.aux.dpcd_read(0x000, ByteView(byte, 1)) && b.engine.transactions == 3);
  CHECK(b.time.total_delay_us() - before == 3 * AmdRadeonNativeAux::kPollUs + 2 * AmdRadeonDpAux::kRetryIntervalUs);
  // DEFER for ever: kTries transactions, then failure.
  b.engine.transactions = 0;
  b.engine.defers = 100;
  CHECK(!b.aux.dpcd_read(0x000, ByteView(byte, 1)) && b.engine.transactions == AmdRadeonDpAux::kTries);
  b.engine.defers = 0;
  // NACK: no retry.
  b.engine.nack = true;
  b.engine.transactions = 0;
  AmdRadeonDpAux::Msg msg;
  msg.request = AmdAux::kNativeRead;
  msg.buffer = ByteView(byte, 1);
  CHECK(b.aux.do_msg(&msg) == AmdAux::kRemoteIo && b.engine.transactions == 1);
  b.engine.nack = false;
  // A hung engine: 1000 polls, a time-out, the done acknowledge still written.
  b.engine.hang = true;
  before = b.time.total_delay_us();
  CHECK(b.aux.aux_transfer(&msg) == AmdAux::kTimedOut && b.aux.timeouts() == 1);
  CHECK(b.time.total_delay_us() - before == uint64_t{AmdRadeonNativeAux::kPolls} * AmdRadeonNativeAux::kPollUs);
  CHECK(b.mmio.writes_to(0x100 + 0x620c).back() == 0x2);
  b.engine.hang = false;
  // Receive time-out → time-out; the error bits → I/O error; minimum count violation and invalid stop → not errors.
  b.engine.status_bits = 0x80;
  CHECK(b.aux.aux_transfer(&msg) == AmdAux::kTimedOut && b.aux.timeouts() == 2);
  const uint32_t errors[] = {0x100, 0x200, 0x400, 0x800, 0x20000, 0x40000, 0x80000, 0x100000, 0x400000, 0x800000};
  for (const uint32_t bit : errors) {
    b.engine.status_bits = bit;
    CHECK(b.aux.aux_transfer(&msg) == AmdAux::kIo);
  }
  CHECK(b.aux.io_errors() == 10);
  b.engine.status_bits = 0x1000 | 0x4000;
  CHECK(b.aux.aux_transfer(&msg) == 1 && msg.reply == AmdAux::kNativeAck);
  b.engine.status_bits = 0;
  // An empty reply (no reply code) is an I/O error.
  b.engine.empty_reply = true;
  CHECK(b.aux.aux_transfer(&msg) == AmdAux::kIo);
  b.engine.empty_reply = false;
  // Requests the engine cannot carry.
  uint8_t seventeen[17] = {};
  msg.buffer = ByteView(seventeen, 17);
  CHECK(b.aux.aux_transfer(&msg) == AmdAux::kInvalid);
  msg.buffer = ByteView(byte, 1);
  msg.request = 0x3;
  CHECK(b.aux.aux_transfer(&msg) == AmdAux::kInvalid);
  // Not DCE5, or no such engine: nothing touched.
  Board juniper(Family::Juniper);
  juniper.mmio.clear_log();
  msg.request = AmdAux::kNativeRead;
  CHECK(!juniper.aux.usable() && juniper.aux.aux_transfer(&msg) == AmdAux::kInvalid && juniper.mmio.writes().empty());
  Board seventh(Family::Barts, 0x06);
  seventh.mmio.clear_log();
  CHECK(!seventh.aux.usable() && seventh.aux.aux_transfer(&msg) == AmdAux::kInvalid && seventh.mmio.writes().empty());
}

void i2c_over_aux() {
  Board b(Family::Tahiti, 0x10);   // engine 0
  uint8_t offset[1] = {0x00};
  uint8_t block[128] = {};
  II2cBus::Message msgs[2];
  msgs[0].address = 0x50, msgs[0].read = false, msgs[0].data = ByteView(offset, 1);
  msgs[1].address = 0x50, msgs[1].read = true, msgs[1].data = ByteView(block, 128);
  b.engine.i2c_defers = 1;
  CHECK(b.aux.transfer(ArrayView<II2cBus::Message>(msgs, 2)));
  CHECK(block[0] == 0x5a && block[127] == (127 ^ 0x5a));
  // Requests: open write (address only, MOT; I2C-deferred once and repeated), the offset, open read, 8 chunks of 16, close.
  const auto& r = b.engine.requests;
  CHECK(r.size() == 2 + 1 + 1 + 8 + 1);
  CHECK(r[0] == (std::vector<uint8_t>{0x40, 0x00, 0x50}) && r[1] == r[0] && r[2] == (std::vector<uint8_t>{0x40, 0x00, 0x50, 0, 0x00}));
  CHECK(r[3] == (std::vector<uint8_t>{0x50, 0x00, 0x50}) && r[4] == (std::vector<uint8_t>{0x50, 0x00, 0x50, 15}));
  CHECK(r.back() == (std::vector<uint8_t>{0x10, 0x00, 0x50}));
  CHECK(b.mmio.writes_to(0x6204).front() == 3u << 16);   // an address-only request is 3 bytes
  CHECK(b.engine.framing_errors == 0);
  // No device: I2C NACK, failure, the transaction still closed.
  msgs[0].address = 0x37;
  const size_t count = r.size();
  CHECK(!b.aux.transfer(ArrayView<II2cBus::Message>(msgs, 1)) && r.size() == count + 2 && r.back()[0] == 0x00);
  CHECK(!b.aux.transfer(ArrayView<II2cBus::Message>()));
}

void threads() {
  Board b;
  for (uint32_t i = 0; i < 0x100; ++i) b.engine.dpcd[i] = static_cast<uint8_t>(i);
  std::vector<std::thread> workers;
  int bad = 0;
  std::mutex bad_lock;
  for (int t = 0; t < 4; ++t) {
    workers.emplace_back([&b, &bad, &bad_lock, t]() {
      for (int i = 0; i < 50; ++i) {
        uint8_t out[8] = {};
        const uint32_t base = static_cast<uint32_t>((t * 50 + i) % 0xf0);
        const bool ok = b.aux.dpcd_read(base, ByteView(out, 8));
        bool same = ok;
        for (uint32_t k = 0; k < 8; ++k) same &= out[k] == static_cast<uint8_t>(base + k);
        if (!same) {
          std::lock_guard<std::mutex> guard(bad_lock);
          ++bad;
        }
      }
    });
  }
  for (std::thread& w : workers) w.join();
  CHECK(bad == 0 && b.engine.transactions == 200 && b.engine.framing_errors == 0);
}

Dpcd::Capabilities sink(uint8_t rate_code, uint8_t lanes) {
  Dpcd::Capabilities caps;
  caps.valid = true;
  caps.max_link_rate_code = rate_code;
  caps.max_lanes = lanes;
  return caps;
}

void link_config() {
  CHECK(dp_bits_per_pixel(0) == 24 && dp_bits_per_pixel(10) == 30);
  CHECK(dp_max_pixel_clock(1, 162000, 24) == 54000 && dp_max_pixel_clock(4, 540000, 24) == 720000);
  // 1080p60 (148.5 MHz) on a 2.7 Gbit/s, 4-lane sink: the lowest rate first, then the fewest lanes: 4 x 1.62.
  RadeonDpLink link = dp_link_config(sink(0x0a, 4), 148500, 8, false);
  CHECK(link.lanes == 4 && link.rate == 162000 && link.bandwidth_code() == 0x06);
  // 2 lanes are enough at 1.62 for 100 MHz.
  link = dp_link_config(sink(0x0a, 4), 100000, 8, false);
  CHECK(link.lanes == 2 && link.rate == 162000);
  // 4K60 (533.25 MHz) needs 5.4 Gbit/s on 4 lanes.
  link = dp_link_config(sink(0x14, 4), 533250, 8, false);
  CHECK(link.lanes == 4 && link.rate == 540000 && link.bandwidth_code() == 0x14);
  // Deep colour: 10 bits per colour.
  link = dp_link_config(sink(0x0a, 4), 150000, 10, false);
  CHECK(link.lanes == 4 && link.rate == 162000);   // 4 x 1.62 carries 172.8 MHz at 30 bits per pixel
  link = dp_link_config(sink(0x0a, 4), 180000, 10, false);
  CHECK(link.lanes == 4 && link.rate == 270000);
  // A 1-lane sink; nothing fits.
  CHECK(dp_link_config(sink(0x0a, 1), 90000, 8, false).rate == 270000);
  CHECK(dp_link_config(sink(0x0a, 1), 100000, 8, false).lanes == 0);
  // Nutmeg: fixed at 2.7 Gbit/s whatever the sink says.
  link = dp_link_config(sink(0x06, 2), 100000, 8, true);
  CHECK(link.lanes == 2 && link.rate == 270000);
  CHECK(dp_link_config(sink(0x14, 4), 400000, 8, true).lanes == 0);

  // DP 1.2: DCE5, 539 MHz display clock, HBR2 encoder.
  const AmdRadeonChip barts(Family::Barts, flag::kPcie, 0x6738), juniper(Family::Juniper, flag::kPcie, 0x68b8);
  CHECK(dp12_capable(barts, 53900, true) && !dp12_capable(barts, 53899, true) && !dp12_capable(barts, 60000, false));
  CHECK(!dp12_capable(juniper, 60000, true));
  // Mode validation.
  CHECK(dp_mode_valid(sink(0x14, 4), 350000, 8, false, false) == DpModeStatus::ClockHigh);
  CHECK(dp_mode_valid(sink(0x14, 4), 350000, 8, false, true) == DpModeStatus::Ok);
  CHECK(dp_mode_valid(sink(0x14, 4), 300000, 8, false, false) == DpModeStatus::Ok);           // 4 x 2.7
  CHECK(dp_mode_valid(sink(0x14, 2), 300000, 8, false, false) == DpModeStatus::ClockHigh);    // 2 x 5.4 needed
  CHECK(dp_mode_valid(sink(0x14, 2), 300000, 8, false, true) == DpModeStatus::Ok);
  CHECK(dp_mode_valid(sink(0x0a, 1), 200000, 8, false, false) == DpModeStatus::NoLink);
  CHECK(dp_mode_valid(Dpcd::Capabilities{}, 25175, 8, false, false) == DpModeStatus::NoLink);
}

void panel_mode() {
  const AmdRadeonChip juniper(Family::Juniper, flag::kPcie, 0x68b8), rv770(Family::RV770, flag::kPcie, 0x9440);
  CHECK(dp_panel_mode(juniper, false, DpBridge::Nutmeg, 0) == DpPanelMode::InternalDp1);
  CHECK(dp_panel_mode(juniper, false, DpBridge::Travis, 0) == DpPanelMode::InternalDp1);
  CHECK(dp_panel_mode(juniper, false, DpBridge::Travis, 1) == DpPanelMode::InternalDp2);
  CHECK(dp_panel_mode(juniper, false, DpBridge::Other, 0) == DpPanelMode::External);
  CHECK(dp_panel_mode(juniper, false, DpBridge::Other, 1) == DpPanelMode::InternalDp2);
  CHECK(dp_panel_mode(juniper, true, DpBridge::None, 1) == DpPanelMode::InternalDp2);
  CHECK(dp_panel_mode(juniper, true, DpBridge::None, 0) == DpPanelMode::External);
  CHECK(dp_panel_mode(juniper, false, DpBridge::None, 1) == DpPanelMode::External);
  CHECK(dp_panel_mode(rv770, true, DpBridge::Nutmeg, 1) == DpPanelMode::External);
  CHECK(static_cast<uint8_t>(DpPanelMode::InternalDp1) == 0x11);
  // The ATOM AUX table's hot-plug argument: DCE4 and later only.
  CHECK(atom_aux_hpd(juniper, 3) == 3 && atom_aux_hpd(rv770, 3) == 0);
}

}  // namespace

int main() {
  native_sequence();
  native_faults();
  i2c_over_aux();
  threads();
  link_config();
  panel_mode();
  if (g_failed != 0) {
    printf("AmdRadeonDpTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdRadeonDpTest: all passed\n");
  return 0;
}
