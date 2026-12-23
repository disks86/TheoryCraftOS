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

// Host test of the FB-scratch channel transactions of docs/Hardware/AMD/AtomBios.md 12.6 (DP AUX through ProcessAuxChannelTransaction) and
// 12.7 (hardware I2C through ProcessI2cChannelTransaction). The fake command tables copy the parameter space and the request in the FB scratch
// to registers (so the test sees what a GPU table would read), then leave a reply in the PS and the scratch as a real table does.
#include <stdio.h>
#include <memory>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAmdAtomImage.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomChannel.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomMasterTables.hpp"

using namespace hardware::amd_atom;
using namespace amdatomtest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

std::vector<uint8_t> cat(std::initializer_list<std::vector<uint8_t>> parts) {
  std::vector<uint8_t> out;
  for (const auto& p : parts) out.insert(out.end(), p.begin(), p.end());
  return out;
}
std::vector<uint8_t> le32(uint32_t v) { return {lo(v), hi(v), static_cast<uint8_t>(v >> 16), static_cast<uint8_t>(v >> 24)}; }
// REG[reg] <- PS[dword]
std::vector<uint8_t> reg_from_ps(uint32_t reg, uint8_t dword) { return {kMove + kDReg, attr(kSPs), lo(reg), hi(reg), dword}; }
// REG[reg] <- FB[dword]
std::vector<uint8_t> reg_from_fb(uint32_t reg, uint8_t dword) { return {kMove + kDReg, attr(kSFb), lo(reg), hi(reg), dword}; }
std::vector<uint8_t> ps_imm(uint8_t dword, uint32_t v) { return cat({{kMove + kDPs, attr(kSImm), dword}, le32(v)}); }
std::vector<uint8_t> fb_imm(uint8_t dword, uint32_t v) { return cat({{kMove + kDFb, attr(kSImm), dword}, le32(v)}); }

struct Rig {
  ImageBuilder builder;
  std::vector<uint8_t> bytes;
  AmdAtomImage image;
  FakeAtomHost host;
  drivertest::FakeDriverTime time;
  drivertest::DmaArena arena{1u << 20};
  std::unique_ptr<AmdAtomInterpreter> interp;

  bool open(uint32_t scratch = 20 * 1024) {
    bytes = builder.build();
    if (image.open(ConstByteView(bytes.data(), bytes.size())) != AtomError::None) return false;
    interp = std::make_unique<AmdAtomInterpreter>(image, host, time, arena);
    AmdAtomInterpreter::Config config;
    config.scratch_bytes = scratch;
    return interp->initialize(config) == AtomError::None;
  }
  uint32_t reg(uint32_t index) { return host.regs.count(index) ? host.regs[index] : 0xDEADBEEF; }
  std::vector<uint32_t> written(uint32_t index) {
    std::vector<uint32_t> out;
    for (const FakeAtomHost::Access& a : host.writes())
      if (a.index == index) out.push_back(a.value);
    return out;
  }
};

// The AUX table: REG 0x100/0x101 <- PS0/PS1, REG 0x102/0x103/0x104 <- the request (FB dwords 1-3), FB dwords 5-6 <- a reply, PS1 <- `ps1_out`
// (byte 5 the reply status, byte 6 the reply length).
std::vector<uint8_t> aux_table(uint32_t ps1_out) {
  return cat({reg_from_ps(0x100, 0), reg_from_ps(0x101, 1), reg_from_fb(0x102, 1), reg_from_fb(0x103, 2), reg_from_fb(0x104, 3),
              fb_imm(5, 0x44332211), fb_imm(6, 0x88776655), fb_imm(7, 0xCCBBAA99), fb_imm(8, 0x10FFEEDD), fb_imm(9, 0x5A5A5A5A),
              ps_imm(1, ps1_out), {kEot}});
}
constexpr uint32_t aux_ps1(uint8_t status, uint8_t length) { return (uint32_t{status} << 8) | (uint32_t{length} << 16); }

// ---------------------------------------------------------------------------------------------------------------------------------------
// 12.6

void test_aux_header() {
  AtomAuxHeader h;
  AtomAuxTransaction t;
  const uint8_t payload[3] = {1, 2, 3};
  t.write = true;
  t.payload = ConstByteView(payload, 3);
  t.address = 0x00102;
  t.request = 0x8;
  CHECK(aux_request_header(t, &h) == AtomError::None);
  CHECK(h.bytes[0] == 0x02 && h.bytes[1] == 0x01 && h.bytes[2] == 0x80 && h.bytes[3] == (2 | (7 << 4)));
  // A read: size - 1 and a transmit size of 4; address bits 19:16 in byte 2.
  t = AtomAuxTransaction();
  t.address = 0xF0123;
  t.request = 0x9;
  t.read_size = 2;
  CHECK(aux_request_header(t, &h) == AtomError::None);
  CHECK(h.bytes[0] == 0x23 && h.bytes[1] == 0x01 && h.bytes[2] == 0x9F && h.bytes[3] == (1 | (4 << 4)));
  // Address only (no data): size nibble 0, transmit size 3, for reads and writes.
  t.read_size = 0;
  CHECK(aux_request_header(t, &h) == AtomError::None && h.bytes[3] == 0x30);
  t.write = true;
  CHECK(aux_request_header(t, &h) == AtomError::None && h.bytes[3] == 0x30);
  // 16-byte write: size - 1 = 15, transmit size 20 keeps its low nibble (0x4) in bits 7:4.
  uint8_t big[17] = {};
  t.payload = ConstByteView(big, 16);
  CHECK(aux_request_header(t, &h) == AtomError::None && h.bytes[3] == 0x4F);
  // Bad arguments.
  t.payload = ConstByteView(big, 17);
  CHECK(aux_request_header(t, &h) == AtomError::BadArgument && h.bytes[3] == 0);
  t.payload = ConstByteView(big, 1);
  t.address = 0x100000;
  CHECK(aux_request_header(t, &h) == AtomError::BadArgument);
  t.address = 0;
  t.request = 0x10;
  CHECK(aux_request_header(t, &h) == AtomError::BadArgument);
  t = AtomAuxTransaction();
  t.read_size = 17;
  CHECK(aux_request_header(t, &h) == AtomError::BadArgument);
  t.read_size = 1;
  t.payload = ConstByteView(big, 1);   // a read with a payload
  CHECK(aux_request_header(t, &h) == AtomError::BadArgument);
}

void test_aux_write_v2() {
  Rig rig;
  rig.builder.command(command::kProcessAuxChannelTransaction, aux_table(aux_ps1(0x00, 0)), 0, 8, 1, 2);
  CHECK(rig.open());
  const uint8_t payload[6] = {0xA1, 0xA2, 0xA3, 0xA4, 0xA5, 0xA6};
  AtomAuxTransaction t;
  t.write = true;
  t.request = 0x8;
  t.address = 0x00600;
  t.payload = ConstByteView(payload, 6);
  t.channel_id = 0x91;
  t.delay_us = 100;
  t.hpd_pin = 3;
  AtomAuxReply reply;
  AtomRun run;
  uint8_t data[16] = {};
  CHECK(aux_transaction(*rig.interp, rig.image, t, ByteView(data, 16), &reply, &run) == AtomError::None && run.ok());
  // PS: lpAuxRequest 4, lpDataOut 20, channel, delay in 10 us steps, ucDataOutLen 0, ucHPD_ID 3.
  CHECK(rig.reg(0x100) == (4u | (20u << 16)));
  CHECK(rig.reg(0x101) == (0x91u | (10u << 8) | (0u << 16) | (3u << 24)));
  // The request at FB byte 4: 00 06 80 (5 | 10 << 4), then the payload.
  CHECK(rig.reg(0x102) == (0x00u | (0x06u << 8) | (0x80u << 16) | (uint32_t{5 | (10 << 4)} << 24)));
  CHECK(rig.reg(0x103) == 0xA4A3A2A1u && (rig.reg(0x104) & 0xFFFF) == 0xA6A5);
  CHECK(reply.status == AtomAuxStatus::Replied && reply.raw_status == 0 && reply.reply_code == 0 && reply.length == 0 && reply.copied == 0);
}

void test_aux_read_and_status() {
  struct Case {
    uint8_t status, length;
    AtomAuxStatus expect;
    uint8_t code;
  };
  const Case cases[] = {
      {0x00, 5, AtomAuxStatus::Replied, 0},      // ACK with data
      {0x20, 0, AtomAuxStatus::Replied, 2},      // DEFER
      {0x10, 0, AtomAuxStatus::Replied, 1},      // NACK
      {0x01, 0, AtomAuxStatus::Timeout, 0},
      {0x02, 0, AtomAuxStatus::FlagsNotZero, 0},
      {0x03, 0, AtomAuxStatus::Error, 0},
  };
  for (const Case& c : cases) {
    Rig rig;
    rig.builder.command(command::kProcessAuxChannelTransaction, aux_table(aux_ps1(c.status, c.length)), 0, 8, 1, 1);
    CHECK(rig.open());
    AtomAuxTransaction t;
    t.request = 0x9;
    t.address = 0x00000;
    t.read_size = 5;
    t.channel_id = 0x92;
    AtomAuxReply reply;
    uint8_t data[16] = {};
    CHECK(aux_transaction(*rig.interp, rig.image, t, ByteView(data, 16), &reply) == AtomError::None);
    CHECK(reply.status == c.expect && reply.raw_status == c.status && reply.reply_code == c.code && reply.length == c.length);
    // The V1 layout leaves byte 7 zero; the request bytes are written for a read too.
    CHECK(rig.reg(0x101) == 0x92u && rig.reg(0x102) == (0x00u | (0x90u << 16) | (uint32_t{4 | (4 << 4)} << 24)));
    CHECK(reply.copied == c.length);
    if (c.length == 5) CHECK(data[0] == 0x11 && data[4] == 0x55 && data[5] == 0);
  }
}

void test_aux_reply_bounds() {
  // The table claims 40 bytes: only 16 (the AUX maximum) are copied, and only as many as the buffer holds.
  Rig rig;
  rig.builder.command(command::kProcessAuxChannelTransaction, aux_table(aux_ps1(0, 40)), 0, 8, 1, 2);
  CHECK(rig.open());
  AtomAuxTransaction t;
  t.request = 0x9;
  t.read_size = 16;
  AtomAuxReply reply;
  uint8_t data[20] = {};
  CHECK(aux_transaction(*rig.interp, rig.image, t, ByteView(data, 20), &reply) == AtomError::None);
  CHECK(reply.length == 40 && reply.copied == 16 && data[15] == 0x10 && data[16] == 0);
  uint8_t small[3] = {};
  CHECK(aux_transaction(*rig.interp, rig.image, t, ByteView(small, 3), &reply) == AtomError::None);
  CHECK(reply.copied == 3 && small[2] == 0x33);
  CHECK(aux_transaction(*rig.interp, rig.image, t, ByteView(), &reply) == AtomError::None && reply.copied == 0);
  // Argument checks happen before the table runs.
  rig.host.log.clear();
  t.delay_us = kAuxMaxDelayUs + 1;
  CHECK(aux_transaction(*rig.interp, rig.image, t, ByteView(data, 20), &reply) == AtomError::BadArgument);
  t.delay_us = 0;
  t.hpd_pin = 6;
  CHECK(aux_transaction(*rig.interp, rig.image, t, ByteView(data, 20), &reply) == AtomError::BadArgument);
  t.hpd_pin = kAuxNoHpdId;
  t.read_size = 17;
  CHECK(aux_transaction(*rig.interp, rig.image, t, ByteView(data, 20), &reply) == AtomError::BadArgument);
  CHECK(rig.host.log.empty());
}

void test_aux_failures() {
  {
    // A scratch shorter than the request and reply areas.
    Rig rig;
    rig.builder.command(command::kProcessAuxChannelTransaction, aux_table(0), 0, 8, 1, 2);
    CHECK(rig.open(32));
    AtomAuxTransaction t;
    t.read_size = 1;
    AtomAuxReply reply;
    uint8_t data[4];
    CHECK(aux_transaction(*rig.interp, rig.image, t, ByteView(data, 4), &reply) == AtomError::ScratchTooSmall);
    CHECK(rig.host.log.empty());
  }
  {
    // No table; a failing table.
    Rig rig;
    rig.builder.command(1, {kEot});
    CHECK(rig.open());
    AtomAuxTransaction t;
    AtomAuxReply reply;
    CHECK(aux_transaction(*rig.interp, rig.image, t, ByteView(), &reply) == AtomError::TableMissing);
  }
  {
    Rig rig;
    rig.builder.command(command::kProcessAuxChannelTransaction, {0xFF}, 0, 8, 1, 2);
    CHECK(rig.open());
    AtomAuxTransaction t;
    AtomAuxReply reply;
    AtomRun run;
    CHECK(aux_transaction(*rig.interp, rig.image, t, ByteView(), &reply, &run) == AtomError::InvalidOpcode && !run.ok());
    CHECK(reply.status == AtomAuxStatus::Error && reply.copied == 0);
  }
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// 12.7

// The I2C table: REG 0x100/0x101 <- PS0/PS1 (logged per run), FB dwords 0-1 <- read data, PS0 <- `ps0_out` (byte 1 the status).
std::vector<uint8_t> i2c_table(uint32_t ps0_out) {
  return cat({reg_from_ps(0x100, 0), reg_from_ps(0x101, 1), fb_imm(0, 0x44332211), fb_imm(1, 0x88776655), ps_imm(0, ps0_out), {kEot}});
}
constexpr uint32_t kOk = 1u << 8;   // HW_ASSISTED_I2C_STATUS_SUCCESS in ucStatus
constexpr uint32_t ps1(uint8_t flag, uint8_t bytes, uint8_t slave8, uint8_t line) {
  return flag | (uint32_t{bytes} << 8) | (uint32_t{slave8} << 16) | (uint32_t{line} << 24);
}

void test_i2c_write_chunks() {
  Rig rig;
  rig.builder.command(command::kProcessI2cChannelTransaction, i2c_table(kOk), 0, 8);
  CHECK(rig.open());
  const uint8_t bytes[7] = {1, 2, 3, 4, 5, 6, 7};
  AtomI2cMessage m;
  m.address = 0x50;
  m.write_data = ConstByteView(bytes, 7);
  uint32_t runs = 0;
  CHECK(hw_i2c_transfer(*rig.interp, rig.image, 0x93, ArrayView<const AtomI2cMessage>(&m, 1), &runs) == AtomError::None);
  CHECK(runs == 3);
  // Chunks [1 2 3] [4 5 6] [7]: first byte in ucRegIndex, the rest little-endian in lpI2CDataOut, ucTransBytes = bytes after the first.
  CHECK(rig.written(0x100) == (std::vector<uint32_t>{50u | (1u << 8) | (0x0302u << 16), 50u | (4u << 8) | (0x0605u << 16), 50u | (7u << 8)}));
  CHECK(rig.written(0x101) == (std::vector<uint32_t>{ps1(1, 2, 0xA0, 0x93), ps1(1, 2, 0xA0, 0x93), ps1(1, 0, 0xA0, 0x93)}));
}

void test_i2c_read_probe_and_transfer() {
  Rig rig;
  rig.builder.command(command::kProcessI2cChannelTransaction, i2c_table(kOk), 0, 8);
  CHECK(rig.open(100));   // a 100-byte scratch: read chunks are cut to it
  uint8_t offset = 0x00;
  uint8_t edid[300] = {};
  AtomI2cMessage ms[3];
  ms[0].address = 0x50;                                  // probe (zero bytes)
  ms[1].address = 0x50;
  ms[1].write_data = ConstByteView(&offset, 1);          // the EDID offset
  ms[2].address = 0x50;
  ms[2].read = true;
  ms[2].read_data = ByteView(edid, 300);
  uint32_t runs = 0;
  CHECK(hw_i2c_transfer(*rig.interp, rig.image, 0x90, ArrayView<const AtomI2cMessage>(ms, 3), &runs) == AtomError::None);
  CHECK(runs == 1 + 1 + 3);
  CHECK(rig.written(0x101) == (std::vector<uint32_t>{ps1(1, 0, 0xA0, 0x90), ps1(1, 0, 0xA0, 0x90), ps1(0, 100, 0xA0, 0x90), ps1(0, 100, 0xA0, 0x90),
                                                      ps1(0, 100, 0xA0, 0x90)}));
  CHECK(rig.written(0x100) == (std::vector<uint32_t>{50, 50, 50, 50, 50}));
  // Each chunk's data comes from FB scratch offset 0.
  for (uint32_t base : {0u, 100u, 200u}) CHECK(edid[base] == 0x11 && edid[base + 7] == 0x88 && edid[base + 8] == 0);
  // The default 20 KB scratch: 255-byte chunks.
  Rig big;
  big.builder.command(command::kProcessI2cChannelTransaction, i2c_table(kOk), 0, 8);
  CHECK(big.open());
  CHECK(hw_i2c_transfer(*big.interp, big.image, 0x90, ArrayView<const AtomI2cMessage>(&ms[2], 1), &runs) == AtomError::None && runs == 2);
  CHECK(big.written(0x101) == (std::vector<uint32_t>{ps1(0, 255, 0xA0, 0x90), ps1(0, 45, 0xA0, 0x90)}));
  CHECK(edid[255] == 0x11 && edid[262] == 0x88);
}

void test_i2c_failures() {
  {
    // ucStatus other than success stops the transfer at that chunk.
    Rig rig;
    rig.builder.command(command::kProcessI2cChannelTransaction, i2c_table(2u << 8), 0, 8);
    CHECK(rig.open());
    const uint8_t bytes[5] = {1, 2, 3, 4, 5};
    AtomI2cMessage m;
    m.address = 0x37;
    m.write_data = ConstByteView(bytes, 5);
    uint32_t runs = 0;
    CHECK(hw_i2c_transfer(*rig.interp, rig.image, 0x91, ArrayView<const AtomI2cMessage>(&m, 1), &runs) == AtomError::I2cFailed && runs == 1);
    uint8_t data[4] = {};
    m.read = true;
    m.read_data = ByteView(data, 4);
    CHECK(hw_i2c_transfer(*rig.interp, rig.image, 0x91, ArrayView<const AtomI2cMessage>(&m, 1)) == AtomError::I2cFailed);
    CHECK(data[0] == 0);   // a failed read copies nothing
    // The register write does not check the status.
    rig.host.log.clear();
    CHECK(hw_i2c_register_write(*rig.interp, rig.image, 0x96, 0x10, 0x1E, 0xDD) == AtomError::None);
    CHECK(rig.written(0x100) == (std::vector<uint32_t>{50u | (0x1Eu << 8) | (0xDDu << 16)}));
    CHECK(rig.written(0x101) == (std::vector<uint32_t>{ps1(1, 1, 0x10, 0x96)}));
    // A 7-bit address above 0x7F is refused before anything runs.
    rig.host.log.clear();
    m.address = 0x80;
    CHECK(hw_i2c_transfer(*rig.interp, rig.image, 0x91, ArrayView<const AtomI2cMessage>(&m, 1)) == AtomError::BadArgument && rig.host.log.empty());
  }
  {
    Rig rig;
    rig.builder.command(command::kProcessI2cChannelTransaction, {0xFF}, 0, 8);
    CHECK(rig.open());
    AtomI2cMessage m;
    m.address = 0x50;
    AtomRun run;
    CHECK(hw_i2c_transfer(*rig.interp, rig.image, 0x91, ArrayView<const AtomI2cMessage>(&m, 1), nullptr, &run) == AtomError::InvalidOpcode);
    CHECK(hw_i2c_register_write(*rig.interp, rig.image, 0x96, 0x10, 0x1E, 0xDD, &run) == AtomError::InvalidOpcode && !run.ok());
  }
  {
    Rig rig;
    rig.builder.command(1, {kEot});
    CHECK(rig.open());
    AtomI2cMessage m;
    CHECK(hw_i2c_transfer(*rig.interp, rig.image, 0x91, ArrayView<const AtomI2cMessage>(&m, 1)) == AtomError::TableMissing);
    CHECK(hw_i2c_register_write(*rig.interp, rig.image, 0x96, 0x10, 0x1E, 0xDD) == AtomError::TableMissing);
  }
}

}  // namespace

int main() {
  test_aux_header();
  test_aux_write_v2();
  test_aux_read_and_status();
  test_aux_reply_bounds();
  test_aux_failures();
  test_i2c_write_chunks();
  test_i2c_read_probe_and_transfer();
  test_i2c_failures();
  if (g_failed) {
    printf("AmdAtomChannelTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdAtomChannelTest: all passed\n");
  return 0;
}
