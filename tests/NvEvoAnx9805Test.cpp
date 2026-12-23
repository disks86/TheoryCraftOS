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

// The ANX9805 external DP encoder of the NvEvo unit (DisplayEvo.md 12.14.5, 12.14.6) against the chip model: the addresses per link type,
// the DDC sequence (reset, settle, the EDID read with segments through the shared EDID reader, the stop on every path, unsupported
// messages, a hung byte), AUX transfers (native DPCD reads and writes in 16-byte chunks, the register order, the error flag, a hung
// transfer, I2C over AUX with MOT and the EDID reader on it), link training (success, the failure bits, the 500 ms timeout, bad
// arguments) and a chip that does not answer.
#include <stdio.h>
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeNvEvoAnx9805.hpp"
#include "FakeNvEvoI2c.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoAnx9805.hpp"
#include "Utility/ByteBuffer.hpp"

using namespace hardware::nv_evo;
using drivertest::FakeDriverTime;
using drivertest::FakeNvEvoAnx9805;

static int g_failed;
#define CHECK(cond)                                                    \
  do {                                                                 \
    if (!(cond)) {                                                     \
      printf("FAILED line %d: %s\n", __LINE__, #cond);                 \
      ++g_failed;                                                      \
    }                                                                  \
  } while (0)

namespace {

// An EDID of `extensions` + 1 blocks with a valid header and checksums; byte 20 + block marks each block.
void make_edid(std::vector<uint8_t>& e, uint32_t extensions) {
  for (uint32_t b = 0; b <= extensions; ++b) {
    uint8_t* blk = e.data() + b * 128;
    for (uint32_t k = 0; k < 128; ++k) blk[k] = static_cast<uint8_t>(k * 3 + b);
    if (b == 0) {
      const uint8_t header[8] = {0x00, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x00};
      for (uint32_t k = 0; k < 8; ++k) blk[k] = header[k];
      blk[126] = static_cast<uint8_t>(extensions);
    } else {
      blk[0] = 0x02;   // CTA extension tag
    }
    uint32_t sum = 0;
    for (uint32_t k = 0; k < 127; ++k) sum += blk[k];
    blk[127] = static_cast<uint8_t>(0x100u - (sum & 0xffu));
  }
}

void addresses() {
  NvEvoAnx9805Addresses a;
  CHECK(nv_evo_anx9805_addresses(0x0d, a) == NvEvoStatus::Ok && a.main == 0x39 && a.ddc == 0x3d && a.aux == 0x38);
  CHECK(nv_evo_anx9805_addresses(0x0e, a) == NvEvoStatus::Ok && a.main == 0x3b && a.ddc == 0x3f && a.aux == 0x3c);
  CHECK(nv_evo_anx9805_addresses(0x0c, a) == NvEvoStatus::BadArgument && nv_evo_anx9805_addresses(0x01, a) == NvEvoStatus::BadArgument);
  FakeNvEvoAnx9805 chip(0x39, 0x3d, 0x38);
  FakeDriverTime time;
  NvEvoAnx9805 anx(chip, time);
  uint8_t b[4] = {};
  CHECK(anx.aux(9, 0, ByteView(b, 4)) == NvEvoStatus::BadArgument && anx.train(6, 1, false) == NvEvoStatus::BadArgument);
  CHECK(anx.ddc_xfer(ArrayView<const hardware::II2cBus::Message>()) == NvEvoStatus::BadArgument);
  CHECK(anx.init(0x10) == NvEvoStatus::BadArgument);
}

void ddc() {
  FakeNvEvoAnx9805 chip(0x3b, 0x3f, 0x3c);
  FakeDriverTime time;
  NvEvoAnx9805 anx(chip, time);
  CHECK(anx.init(0x0e) == NvEvoStatus::Ok);
  make_edid(chip.edid, 3);   // blocks 2 and 3 need the segment pointer
  NvEvoAnx9805Ddc bus(anx);
  nvevotest::HostAllocator heap;
  ByteBuffer edid(heap);
  CHECK(hardware::i2c_edid::read(bus, &edid));
  CHECK(edid.size() == 512);
  bool same = edid.size() == 512;
  for (uint32_t k = 0; same && k < 512; ++k) same = edid.view()[k] == chip.edid[k];
  CHECK(same);
  // The order of one transfer: reset pulse, 5, the settle, the read set-up, the bytes, the stop.
  chip.log.clear();
  uint8_t offset = 0x10, out[3] = {};
  hardware::II2cBus::Message m[2];
  m[0].address = 0x50;
  m[0].data = ByteView(&offset, 1);
  m[1].address = 0x50;
  m[1].read = true;
  m[1].data = ByteView(out, 3);
  const uint64_t t0 = time.total_delay_us();
  CHECK(anx.ddc_xfer(ArrayView<const hardware::II2cBus::Message>(m, 2)) == NvEvoStatus::Ok);
  CHECK(out[0] == chip.edid[0x10] && out[1] == chip.edid[0x11] && out[2] == chip.edid[0x12]);
  CHECK(chip.log.in_order({"main r 0x7 0x0", "main w 0x7 0x10", "main w 0x7 0x0", "ddc w 0x43 0x5", "ddc w 0x40 0xa0", "ddc w 0x41 0x0",
                           "ddc w 0x42 0x10", "ddc w 0x44 0x3", "ddc w 0x45 0x0", "ddc w 0x43 0x1", "ddc r 0x46 0x10", "ddc r 0x46 0x0",
                           "ddc r 0x47 " + drivertest::hex(chip.edid[0x10]), "ddc r 0x47 " + drivertest::hex(chip.edid[0x12]),
                           "ddc w 0x43 0x0"}));
  // 5 ms settle plus 5 ms per busy poll (2 per byte).
  CHECK(time.total_delay_us() - t0 == NvEvoAnx9805::kDdcSettleUs + 3 * 2 * NvEvoAnx9805::kPollUs);
  // Other messages are refused, and the block is still stopped.
  chip.log.clear();
  uint8_t two[2] = {0, 0};
  m[0].address = 0x50;
  m[0].data = ByteView(two, 2);
  CHECK(anx.ddc_xfer(ArrayView<const hardware::II2cBus::Message>(m, 1)) == NvEvoStatus::Unsupported && chip.log.contains("ddc w 0x43 0x0"));
  m[0].address = 0x51;
  m[0].data = ByteView(&offset, 1);
  CHECK(anx.ddc_xfer(ArrayView<const hardware::II2cBus::Message>(m, 1)) == NvEvoStatus::Unsupported);
  std::vector<uint8_t> big(256);
  m[0].address = 0x50;
  m[0].read = true;
  m[0].data = ByteView(big.data(), big.size());
  CHECK(anx.ddc_xfer(ArrayView<const hardware::II2cBus::Message>(m, 1)) == NvEvoStatus::BadArgument);
  // A byte that never comes: Timeout after 32 polls, stopped.
  chip.ddc_hang = true;
  chip.log.clear();
  m[0].data = ByteView(out, 1);
  const uint64_t t1 = time.total_delay_us();
  CHECK(anx.ddc_xfer(ArrayView<const hardware::II2cBus::Message>(m, 1)) == NvEvoStatus::Timeout && chip.log.contains("ddc w 0x43 0x0"));
  CHECK(time.total_delay_us() - t1 == NvEvoAnx9805::kDdcSettleUs + NvEvoAnx9805::kPolls * NvEvoAnx9805::kPollUs);
  chip.ddc_hang = false;
  chip.fail = true;
  CHECK(anx.ddc_xfer(ArrayView<const hardware::II2cBus::Message>(m, 1)) == NvEvoStatus::NoDevice);
  CHECK(!bus.transfer(ArrayView<hardware::II2cBus::Message>(m, 1)));
}

void aux() {
  FakeNvEvoAnx9805 chip(0x39, 0x3d, 0x38);
  FakeDriverTime time;
  NvEvoAnx9805 anx(chip, time);
  CHECK(anx.init(0x0d) == NvEvoStatus::Ok);
  for (uint32_t k = 0; k < 0x40; ++k) chip.dpcd[k] = static_cast<uint8_t>(0xa0 + k);
  // A 20-byte DPCD read is two transfers (16 + 4).
  uint8_t caps[20] = {};
  CHECK(anx.read_dpcd(0x000, ByteView(caps, 20)) == NvEvoStatus::Ok && caps[0] == 0xa0 && caps[19] == 0xb3);
  CHECK(chip.aux_requests.size() == 2 && chip.aux_requests[0] == std::make_pair(uint8_t(0xf9), 0u) &&
        chip.aux_requests[1] == std::make_pair(uint8_t(0x39), 16u));
  // The register order of a write.
  chip.log.clear();
  const uint8_t set[2] = {0x14, 0x84};
  CHECK(anx.dpcd_write(0x12345, ConstByteView(set, 2)) == false);   // past the model's DPCD: the chip flags an error
  chip.log.clear();
  CHECK(anx.write_dpcd(0x100, ConstByteView(set, 2)) == NvEvoStatus::Ok && chip.dpcd[0x100] == 0x14 && chip.dpcd[0x101] == 0x84);
  CHECK(chip.log.in_order({"main w 0x7 0x4", "main w 0x7 0x0", "main w 0xf7 0x1", "aux w 0xe4 0x80", "aux w 0xf0 0x14", "aux w 0xf1 0x84",
                           "aux w 0xe5 0x18", "aux w 0xe6 0x0", "aux w 0xe7 0x1", "aux w 0xe8 0x0", "aux w 0xe9 0x1", "aux r 0xe9 0x1",
                           "aux r 0xe9 0x0", "main r 0xf7 0x0", "main w 0xf7 0x1"}));
  // The error flag: BusError, and the flag is cleared at the end.
  chip.aux_error = true;
  chip.log.clear();
  CHECK(anx.read_dpcd(0x0, ByteView(caps, 1)) == NvEvoStatus::BusError && chip.main_regs[0xf7] == 0);
  chip.aux_error = false;
  // A transfer that never ends: Timeout after 32 polls, the flag still cleared.
  chip.aux_hang = true;
  chip.log.clear();
  const uint64_t t0 = time.total_delay_us();
  CHECK(anx.read_dpcd(0x0, ByteView(caps, 1)) == NvEvoStatus::Timeout && time.total_delay_us() - t0 == 32 * NvEvoAnx9805::kPollUs);
  CHECK(chip.log.events.back() == "main w 0xf7 0x1");
  chip.aux_hang = false;
  // Bad sizes and addresses.
  std::vector<uint8_t> seventeen(17);
  CHECK(anx.aux(9, 0, ByteView(seventeen.data(), 17)) == NvEvoStatus::BadArgument && anx.aux(9, 0, ByteView()) == NvEvoStatus::BadArgument);
  CHECK(anx.aux(9, 0x100000, ByteView(caps, 1)) == NvEvoStatus::BadArgument);
  CHECK(anx.read_dpcd(0xffffe, ByteView(caps, 4)) == NvEvoStatus::BadArgument && anx.read_dpcd(0xffffc, ByteView(caps, 4)) == NvEvoStatus::BusError);
  // I2C over AUX: the EDID reader through the chip's AUX block; MOT on all but the last chunk.
  make_edid(chip.edid, 1);
  chip.aux_requests.clear();
  NvEvoAnx9805AuxI2c i2c(anx);
  nvevotest::HostAllocator heap;
  ByteBuffer edid(heap);
  CHECK(hardware::i2c_edid::read(i2c, &edid) && edid.size() == 256);
  bool same = edid.size() == 256;
  for (uint32_t k = 0; same && k < 256; ++k) same = edid.view()[k] == chip.edid[k];
  CHECK(same);
  // Block 0: offset write (I2C write + MOT, one byte), then 128 bytes read as 8 chunks, MOT on all but the last.
  CHECK(chip.aux_requests.size() >= 9 && chip.aux_requests[0] == std::make_pair(uint8_t(0x04), 0x50u) &&
        chip.aux_requests[1] == std::make_pair(uint8_t(0xf5), 0x50u) && chip.aux_requests[8] == std::make_pair(uint8_t(0xf1), 0x50u));
  hardware::II2cBus::Message empty;
  empty.address = 0x50;
  CHECK(anx.aux_i2c_xfer(ArrayView<const hardware::II2cBus::Message>(&empty, 1)) == NvEvoStatus::Unsupported);
  chip.fail = true;
  CHECK(anx.read_dpcd(0, ByteView(caps, 1)) == NvEvoStatus::NoDevice && !anx.dpcd_read(0, ByteView(caps, 1)));
}

void training() {
  FakeNvEvoAnx9805 chip(0x39, 0x3d, 0x38);
  FakeDriverTime time;
  NvEvoAnx9805 anx(chip, time);
  CHECK(anx.init(0x0d) == NvEvoStatus::Ok);
  CHECK(anx.train(0x0a, 4, true) == NvEvoStatus::Ok);
  CHECK(chip.log.in_order({"aux w 0xa0 0xa", "aux w 0xa1 0x84", "aux w 0xa2 0x1", "aux w 0xa8 0x1", "aux r 0xa8 0x1", "aux r 0xa8 0x0"}));
  CHECK(time.total_delay_us() == 3 * NvEvoAnx9805::kPollUs);
  chip.log.clear();
  CHECK(anx.train(0x06, 1, false) == NvEvoStatus::Ok && chip.log.contains("aux w 0xa1 0x1"));
  for (const uint8_t bad : {0x10u, 0x20u, 0x40u, 0x70u}) {
    chip.train_result = bad;
    CHECK(anx.train(0x14, 2, true) == NvEvoStatus::TrainingFailed);
  }
  chip.train_result = 0x0e;   // other bits are not failures
  CHECK(anx.train(0x14, 2, true) == NvEvoStatus::Ok);
  chip.train_hang = true;
  const uint64_t t0 = time.total_delay_us();
  CHECK(anx.train(0x14, 2, true) == NvEvoStatus::Timeout && time.total_delay_us() - t0 == 100 * NvEvoAnx9805::kPollUs);
  CHECK(anx.train(0x1e, 4, true) == NvEvoStatus::BadArgument && anx.train(0x14, 3, true) == NvEvoStatus::BadArgument &&
        anx.train(0x14, 0, true) == NvEvoStatus::BadArgument);
}

}  // namespace

int main() {
  addresses();
  ddc();
  aux();
  training();
  if (g_failed) {
    printf("NvEvoAnx9805Test: %d failed\n", g_failed);
    return 1;
  }
  printf("NvEvoAnx9805Test: all passed\n");
  return 0;
}
