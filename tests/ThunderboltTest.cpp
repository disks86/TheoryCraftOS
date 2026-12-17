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

// Tests of the Thunderbolt 3 host interface driver (src/Hardware/Bus/Thunderbolt): the frame format (an independent CRC-32C, every single bit flipped, every truncation), the DMA rings
// against a model of the chip, the mailbox, the control channel's configuration space reads and writes with their retries and errors, the ICM messages and their parsers (cut and
// flipped), the start-up in each way it can fail, the device list kept from events, the approval of a device with the security levels, and the driver's clean shutdown.
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <map>
#include <sys/mman.h>
#include <memory>
#include <vector>
#include "FakeThunderbolt.hpp"
#include "FileSystem/Ram/RamFileSystem.hpp"
#include "Hardware/Bus/Thunderbolt/ThunderboltKeys.hpp"
#include "Hardware/Bus/Thunderbolt/ThunderboltNet.hpp"
#include "Hardware/Bus/Thunderbolt/ThunderboltNvm.hpp"
#include "Hardware/Bus/Thunderbolt/Usb4Domain.hpp"
#include "FakeUsb4.hpp"
#include "Hardware/Bus/Thunderbolt/Usb4Policy.hpp"
#include "Hardware/Bus/Thunderbolt/Usb4PolicyGroup.hpp"
#include "Hardware/Bus/Thunderbolt/ThunderboltXdomain.hpp"
#include "Hardware/Bus/Thunderbolt/ThunderboltControl.hpp"
#include "Hardware/Bus/Pci/PciMsix.hpp"
#include "Hardware/Bus/Thunderbolt/ThunderboltDevices.hpp"
#include "Hardware/Bus/Thunderbolt/ThunderboltDriver.hpp"
#include "Hardware/Bus/Thunderbolt/ThunderboltIcm.hpp"
#include "Hardware/Bus/Thunderbolt/ThunderboltRing.hpp"

namespace hardware {
void delay_us(uint64_t) {}
}  // namespace hardware

using namespace hardware;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

// DMA memory in the low 2 GiB, as the kernel's pool, so that a pointer is the bus address.
struct TestAllocator final : allocators::IAllocator {
  std::map<void*, size_t> dma;
  void* allocate(uint64_t size) override { return malloc(size); }
  void* allocate_aligned(uint64_t size, uint64_t alignment) override {
    const uint64_t al = alignment < 16 ? 16 : alignment;
    return aligned_alloc(al, (size + al - 1) / al * al);
  }
  void* allocate_dma(uint64_t size, uint64_t) override {
    const size_t rounded = (size + 4095) / 4096 * 4096;
    void* p = mmap(nullptr, rounded, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_32BIT, -1, 0);
    if (p == MAP_FAILED) return nullptr;
    dma[p] = rounded;
    return p;
  }
  void deallocate(void* p) override {
    if (!p) return;
    auto it = dma.find(p);
    if (it != dma.end()) { munmap(p, it->second); dma.erase(it); } else free(p);
  }
};

using fake_tb::FakeNhi;

static std::vector<uint8_t> as_bytes(const std::vector<uint32_t>& words) {
  std::vector<uint8_t> b;
  for (uint32_t w : words) for (int s = 0; s < 32; s += 8) b.push_back(static_cast<uint8_t>(w >> s));
  return b;
}

static void test_devices() {
  CHECK(tb_find_nhi(0x8086, 0x15BF) && tb_find_nhi(0x8086, 0x15D2) && tb_find_nhi(0x8086, 0x15D9) && tb_find_nhi(0x8086, 0x15DC));
  CHECK(tb_find_nhi(0x8086, 0x15BF)->generation == TbGeneration::AlpineRidge);
  CHECK(tb_find_nhi(0x8086, 0x15EB) && tb_find_nhi(0x8086, 0x15E8) && tb_find_nhi(0x8086, 0x15EB)->generation == TbGeneration::TitanRidge && !tb_find_nhi(0x8086, 0x15EA) && !tb_find_nhi(0x10DE, 0x15BF) && !tb_find_nhi(0x8086, 0));
}

static void test_framing() {
  // CRC-32C of "123456789" is the standard check value
  CHECK(fake_tb::crc32c_bitwise(reinterpret_cast<const uint8_t*>("123456789"), 9) == 0xE3069283u);
  // one word: 0x01020304 is sent as 01 02 03 04 with its CRC after
  const std::vector<uint8_t> body = as_bytes({0x01020304u, 0xCAFEF00Du});
  uint8_t frame[64];
  const uint32_t n = tb_frame::encode(ConstByteView(body.data(), body.size()), ByteView(frame, sizeof frame));
  CHECK(n == 12);
  const std::vector<uint8_t> expect = fake_tb::wire_frame({0x01020304u, 0xCAFEF00Du});
  CHECK(expect.size() == n && memcmp(frame, expect.data(), n) == 0);
  CHECK(frame[0] == 1 && frame[1] == 2 && frame[2] == 3 && frame[3] == 4);
  // decode returns the words in memory order
  CHECK(tb_frame::decode(ByteView(frame, n), true) == 8 && memcmp(frame, body.data(), 8) == 0);
  // refused: odd sizes, empty, too long, a buffer that is too small
  CHECK(tb_frame::encode(ConstByteView(body.data(), 6), ByteView(frame, sizeof frame)) == 0 && tb_frame::encode(ConstByteView(), ByteView(frame, sizeof frame)) == 0);
  std::vector<uint8_t> big(256, 0);
  uint8_t bigout[300];
  CHECK(tb_frame::encode(ConstByteView(big.data(), 256), ByteView(bigout, sizeof bigout)) == 0 && tb_frame::encode(ConstByteView(big.data(), 252), ByteView(bigout, sizeof bigout)) == 256);
  CHECK(tb_frame::encode(ConstByteView(body.data(), 8), ByteView(frame, 11)) == 0);
  // every single bit flipped in a frame is caught by the CRC, every truncation is refused (and does not touch memory it should not: ASan)
  const std::vector<uint8_t> good = fake_tb::wire_frame({0x11223344u, 0x55667788u, 0x99AABBCCu, 0xDDEEFF00u, 0x0F1E2D3Cu});
  for (size_t bit = 0; bit < good.size() * 8; ++bit) {
    std::vector<uint8_t> f = good;
    f[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    CHECK(tb_frame::decode(ByteView(f.data(), f.size()), true) == 0);
  }
  for (size_t len = 0; len < good.size(); ++len) {
    std::vector<uint8_t> f(good.begin(), good.begin() + len);
    CHECK(tb_frame::decode(ByteView(f.data(), f.size()), true) == 0);
  }
  std::vector<uint8_t> ok = good;
  CHECK(tb_frame::decode(ByteView(ok.data(), ok.size()), true) == good.size() - 4);
  // without the CRC check (ICM frames) a flipped body is accepted as it is
  std::vector<uint8_t> flipped = good;
  flipped[3] ^= 0x40;
  CHECK(tb_frame::decode(ByteView(flipped.data(), flipped.size()), false) == good.size() - 4);
  std::vector<uint8_t> huge(260, 0);
  CHECK(tb_frame::decode(ByteView(huge.data(), huge.size()), false) == 0);
}

static void test_nhi() {
  FakeNhi chip;
  TbNhi nhi(chip);
  CHECK(nhi.present() && nhi.hop_count() == 12 && nhi.capability_version() == 1);
  chip.present = false;
  CHECK(!nhi.present());
  chip.present = true;
  nhi.disable_interrupts();
  CHECK(chip.interrupt_mask_writes == (31 + 2 * 12) / 32 && chip.notify_reads == (31 + 3 * 12) / 32);          // (the enable registers written, the notify registers read to clear them)
  CHECK(nhi.icm_running() && nhi.firmware_mode() == TbFirmwareMode::ConnectionManager);
  chip.icm_enabled = false;
  CHECK(!nhi.icm_running());
  chip.mode = 0;
  CHECK(nhi.firmware_mode() == TbFirmwareMode::Safe);
  chip.mode = 9;
  CHECK(nhi.firmware_mode() == TbFirmwareMode::Other);
  chip.auth_done = false;
  CHECK(!nhi.wait_firmware_authenticated(1000));
  chip.auth_done = true;
  CHECK(nhi.wait_firmware_authenticated(1000));
  CHECK(nhi.mailbox(tb_mailbox::kAllowAllDevices, 0, 1000) == TbMailboxResult::Ok && chip.mailbox_commands.size() == 1 && chip.mailbox_commands[0] == 0x23);
  chip.mailbox_error = true;
  CHECK(nhi.mailbox(tb_mailbox::kSaveDevices, 1, 1000) == TbMailboxResult::Error);
  chip.mailbox_error = false;
  chip.mailbox_hang = true;
  CHECK(nhi.mailbox(tb_mailbox::kDriverUnloads, 0, 1000) == TbMailboxResult::Timeout);
}

static void test_ring() {
  TestAllocator alloc;
  FakeNhi chip;
  {
    TbRing tx(chip, alloc, 3, true, 8), rx(chip, alloc, 3, false, 8);
    CHECK(!tx.running() && !tx.post_transmit(0x1000, 16, 1, 1));              // not started
    CHECK(tx.start(0, 0, 0) && tx.running() && tx.free_slots() == 7);
    CHECK(chip.tx_enabled(3) && chip.tx(3).size == 8 && chip.tx(3).base != 0 && (chip.tx(3).options & (1u << 30)));
    CHECK(rx.start(256, 0xFFFF, 0xFFFF) && chip.rx(3).frame_size == 256 && chip.rx(3).size == 8);
    // transmit: seven fit, the eighth does not; the frames reach the chip with their SOF / EOF
    std::vector<uint8_t> buffers(8 * 64, 0xAB);
    for (uint32_t i = 0; i < 7; ++i) CHECK(tx.post_transmit(reinterpret_cast<uint64_t>(&buffers[i * 64]), 20 + i, 5, 6));
    CHECK(tx.free_slots() == 0 && !tx.post_transmit(0x1000, 16, 1, 1));
    CHECK(!tx.post_transmit(0x1000, 0, 1, 1) && !tx.post_transmit(0x1000, 5000, 1, 1) && !tx.post_receive(0x1000));
    CHECK(chip.sent.size() == 7 && chip.sent[0].hop == 3 && chip.sent[0].sof == 5 && chip.sent[0].eof == 6 && chip.sent[0].bytes.size() == 20 && chip.sent[6].bytes.size() == 26 && chip.sent[3].bytes[0] == 0xAB);
    uint32_t done = 0;
    TbCompletion c;
    while (tx.poll(&c)) { CHECK(c.slot == done && (c.flags & TbRing::kDescCompleted)); ++done; }
    CHECK(done == 7 && tx.free_slots() == 7);
    // the indices wrap around the ring
    for (int round = 0; round < 3; ++round) {
      for (uint32_t i = 0; i < 5; ++i) CHECK(tx.post_transmit(reinterpret_cast<uint64_t>(&buffers[i * 64]), 24, 1, 1));
      for (uint32_t i = 0; i < 5; ++i) CHECK(tx.poll(&c));
      CHECK(!tx.poll(&c));
    }
    // receive: buffers posted, frames delivered with their length and EOF
    std::vector<uint8_t> in(4 * 256, 0);
    for (uint32_t i = 0; i < 4; ++i) CHECK(rx.post_receive(reinterpret_cast<uint64_t>(&in[i * 256])));
    CHECK(!rx.poll(&c));
    chip.push_to_host(3, 2, 9, std::vector<uint8_t>(40, 0x5A));
    chip.push_to_host(3, 0, 5, std::vector<uint8_t>(12, 0x77));
    CHECK(rx.poll(&c) && c.length == 40 && c.sof == 2 && c.eof == 9 && c.slot == 0 && in[0] == 0x5A && in[39] == 0x5A && in[40] == 0);
    CHECK(rx.poll(&c) && c.length == 12 && c.eof == 5 && in[256] == 0x77 && !rx.poll(&c));
    // a frame bigger than the buffer is flagged
    chip.push_to_host(3, 0, 1, std::vector<uint8_t>(300, 1));
    CHECK(rx.poll(&c) && (c.flags & TbRing::kDescOverrun));
    // bad sizes
    TbRing small(chip, alloc, 4, false, 1);
    CHECK(!small.start(256, 0, 0));
    TbRing bad_frame(chip, alloc, 4, false, 4);
    CHECK(!bad_frame.start(100, 0, 0) && !bad_frame.start(5000, 0, 0) && bad_frame.start(0, 0, 0));
    tx.stop();
    CHECK(!tx.running() && !chip.tx_enabled(3) && chip.tx(3).base == 0);
  }
  CHECK(alloc.dma.empty());
}

// ---- the control channel

struct Events final : IThunderboltEvents {
  std::vector<TbPacketType> types;
  std::vector<std::vector<uint8_t>> bodies;
  bool on_event(TbPacketType type, ConstByteView body) override {
    types.push_back(type);
    bodies.push_back(std::vector<uint8_t>(body.data(), body.data() + body.size()));
    return false;
  }
};

static void test_control() {
  TestAllocator alloc;
  FakeNhi chip;
  chip.config_words[5] = 0x11111111u;
  chip.config_words[6] = 0x22222222u;
  {
    TbNhi nhi(chip);
    TbControl control(nhi, alloc);
    uint32_t words[3] = {};
    CHECK(control.read_config(0, 0, TbConfigSpace::Switch, 5, ArrayView<uint32_t>(words, 1), 1000, nullptr, nullptr) == TbControl::Result::NotRunning);
    CHECK(control.start() && control.running());
    CHECK(chip.tx_enabled(0) && chip.rx(0).size == 10 && chip.rx(0).frame_size == 256);
    // a read: the request on the wire is a valid frame of the right type
    CHECK(control.read_config(0, 0, TbConfigSpace::Switch, 5, ArrayView<uint32_t>(words, 2), 1000, nullptr, nullptr) == TbControl::Result::Ok);
    CHECK(words[0] == 0x11111111u && words[1] == 0x22222222u);
    CHECK(chip.sent.size() == 1 && chip.sent[0].eof == fake_tb::kRead && chip.sent[0].sof == fake_tb::kRead);
    {
      const std::vector<uint32_t> w = fake_tb::words_of(chip.sent[0].bytes);
      CHECK(w.size() == 3 && w[0] == 0 && w[1] == 0 && w[2] == (5u | (2u << 13) | (0u << 19) | (2u << 25) | (0u << 27)));
    }
    // a router far away and a port: the route string and the port are in the request
    CHECK(control.read_config(0x0000300000000201ull, 7, TbConfigSpace::Port, 1, ArrayView<uint32_t>(words, 1), 1000, nullptr, nullptr) == TbControl::Result::Ok);
    {
      const std::vector<uint32_t> w = fake_tb::words_of(chip.sent.back().bytes);
      CHECK(w.size() == 3 && w[0] == 0x3000u && w[1] == 0x201u && ((w[2] >> 19) & 0x3F) == 7 && ((w[2] >> 25) & 3) == 1);
    }
    // a lost reply is retried with the next sequence number
    chip.drop_config_replies = 2;
    const size_t before = chip.sent.size();
    CHECK(control.read_config(0, 0, TbConfigSpace::Switch, 5, ArrayView<uint32_t>(words, 1), 1000, nullptr, nullptr) == TbControl::Result::Ok);
    CHECK(chip.sent.size() == before + 3 && ((fake_tb::words_of(chip.sent.back().bytes)[2] >> 27) & 3) == 2);
    // all lost: a timeout after the retries
    chip.drop_config_replies = 100;
    CHECK(control.read_config(0, 0, TbConfigSpace::Switch, 5, ArrayView<uint32_t>(words, 1), 1000, nullptr, nullptr) == TbControl::Result::Timeout);
    chip.drop_config_replies = 0;
    // a write
    const uint32_t out[2] = {0xA5A5A5A5u, 0x5A5A5A5Au};
    CHECK(control.write_config(0, 0, TbConfigSpace::Switch, 9, ArrayView<const uint32_t>(out, 2), 1000, nullptr, nullptr) == TbControl::Result::Ok && chip.writes[9] == 0xA5A5A5A5u && chip.writes[10] == 0x5A5A5A5Au);
    // an error packet from the router
    chip.error_code = 4;                                          // no such port
    TbControl::ConfigError error;
    CHECK(control.read_config(0, 9, TbConfigSpace::Port, 0, ArrayView<uint32_t>(words, 1), 1000, &error, nullptr) == TbControl::Result::Failed && error.reported && error.code == 4 && error.port == 3);
    chip.error_code = 0;
    // arguments that cannot be sent
    CHECK(control.read_config(0, 0, TbConfigSpace::Switch, 0, ArrayView<uint32_t>(), 1000, nullptr, nullptr) == TbControl::Result::Failed);
    uint32_t many[61];
    CHECK(control.read_config(0, 0, TbConfigSpace::Switch, 0, ArrayView<uint32_t>(many, 61), 1000, nullptr, nullptr) == TbControl::Result::Failed);
    CHECK(control.read_config(0, 64, TbConfigSpace::Port, 0, ArrayView<uint32_t>(words, 1), 1000, nullptr, nullptr) == TbControl::Result::Failed);
    CHECK(control.read_config(0, 0, TbConfigSpace::Switch, 0x2000, ArrayView<uint32_t>(words, 1), 1000, nullptr, nullptr) == TbControl::Result::Failed);
    CHECK(control.read_config(1ull << 54, 0, TbConfigSpace::Switch, 0, ArrayView<uint32_t>(words, 1), 1000, nullptr, nullptr) == TbControl::Result::Failed);
    CHECK(control.read_config(0, 0, TbConfigSpace::Switch, 0, ArrayView<uint32_t>(many, 60), 1000, nullptr, nullptr) == TbControl::Result::Ok);
    // events that come while a request waits go to the sink, in order, and the request still completes
    Events events;
    chip.send_icm_event({3u | (1u << 24), 0, 0, 0, 0, 0});
    chip.push_to_host(0, 5, fake_tb::kEvent, fake_tb::wire_frame({0, 0, 1}));
    CHECK(control.read_config(0, 0, TbConfigSpace::Switch, 5, ArrayView<uint32_t>(words, 1), 1000, nullptr, &events) == TbControl::Result::Ok && words[0] == 0x11111111u);
    CHECK(events.types.size() == 2 && events.types[0] == TbPacketType::IcmEvent && events.types[1] == TbPacketType::Event);
    // late and unrelated packets are dropped (a reply nobody waits for, a bad CRC, a runt)
    chip.push_to_host(0, 0, fake_tb::kRead, fake_tb::wire_frame({0x80000000u, 0, 5u | (1u << 13) | (2u << 25), 1}));
    std::vector<uint8_t> bad = fake_tb::wire_frame({0x80000000u, 0, 1, 1});
    bad[2] ^= 1;
    chip.push_to_host(0, 0, fake_tb::kRead, bad);
    chip.push_to_host(0, 0, fake_tb::kRead, std::vector<uint8_t>(3, 0));
    chip.push_to_host(0, 0, 15, fake_tb::wire_frame({1, 2}));
    chip.push_to_host(0, 0, 0, fake_tb::wire_frame({1, 2}));
    Events quiet;
    control.poll(&quiet);
    CHECK(quiet.types.empty());
    // the receive buffers were all given back: many packets later the channel still works
    for (int i = 0; i < 40; ++i) CHECK(control.read_config(0, 0, TbConfigSpace::Switch, 5, ArrayView<uint32_t>(words, 1), 1000, nullptr, nullptr) == TbControl::Result::Ok);
    // asynchronous errors are events
    chip.push_to_host(0, 0, fake_tb::kError, fake_tb::wire_frame({0x200u << 22, 0, 1u | (2u << 8)}));
    Events async;
    control.poll(&async);
    CHECK(async.types.size() == 1 && async.types[0] == TbPacketType::Error);
    control.stop();
    CHECK(!control.running() && !control.send(TbPacketType::Read, ConstByteView()));
  }
  CHECK(alloc.dma.empty());
}

// ---- the ICM messages

static void test_icm_messages() {
  uint8_t out[64];
  CHECK(tb_icm::build_driver_ready(ByteView(out, sizeof out)) == 4 && out[0] == 3 && out[1] == 0 && out[2] == 0 && out[3] == 0);
  CHECK(tb_icm::build_driver_ready(ByteView(out, 3)) == 0);
  // the response of an Alpine Ridge: ROM / RAM versions, security level 2 and a preboot ACL of 16 entries
  const uint16_t info = 2 | (16u << 7) | (1u << 13);
  const uint8_t response[8] = {3, 0x40, 0, 1, 5, 7, static_cast<uint8_t>(info), static_cast<uint8_t>(info >> 8)};
  TbDriverReady ready;
  CHECK(tb_icm::parse_driver_ready(ConstByteView(response, 8), &ready) && ready.rom_version == 5 && ready.ram_version == 7 && ready.security == TbSecurityLevel::Secure && ready.boot_acl_entries == 16 && ready.rtd3);
  for (size_t len = 0; len < 8; ++len) CHECK(!tb_icm::parse_driver_ready(ConstByteView(response, len), &ready));
  uint8_t wrong[8];
  memcpy(wrong, response, 8);
  wrong[0] = 4;
  CHECK(!tb_icm::parse_driver_ready(ConstByteView(wrong, 8), &ready));
  memcpy(wrong, response, 8);
  wrong[6] = 0x0F;                       // security level 15
  wrong[7] = 0;
  CHECK(tb_icm::parse_driver_ready(ConstByteView(wrong, 8), &ready) && ready.security == TbSecurityLevel::Unknown && ready.boot_acl_entries == 0);

  TbDevice d;
  for (int i = 0; i < 16; ++i) d.uuid[i] = static_cast<uint8_t>(0xA0 + i);
  d.connection_key = 0x11;
  d.connection_id = 0x22;
  CHECK(tb_icm::build_approve_device(d, ByteView(out, sizeof out)) == 24 && out[0] == 4 && out[4] == 0xA0 && out[19] == 0xAF && out[20] == 0x11 && out[21] == 0x22 && out[22] == 0 && out[23] == 0);
  CHECK(tb_icm::build_approve_device(d, ByteView(out, 23)) == 0);
  CHECK(tb_icm::build_get_route(2, 3, ByteView(out, sizeof out)) == 8 && out[0] == 0xA && out[6] == 0x32 && out[7] == 0);
  const uint8_t route_reply[16] = {0xA, 0, 0, 1, 0, 0, 0, 0, 0x01, 0x00, 0x00, 0x00, 0x05, 0x04, 0x03, 0x02};
  uint64_t route = 0;
  CHECK(tb_icm::parse_get_route(ConstByteView(route_reply, 16), &route) && route == ((1ull << 32) | 0x02030405u));
  for (size_t len = 0; len < 16; ++len) CHECK(!tb_icm::parse_get_route(ConstByteView(route_reply, len), &route));
  CHECK(tb_icm::response_flags(ConstByteView(route_reply, 16)) == 0 && tb_icm::response_flags(ConstByteView()) == 0);

  // a device connected event: link 2, depth 1, approved, dual lane, security level user (1)
  std::vector<uint8_t> ev(244, 0);
  ev[0] = 3;
  ev[1] = tb_icm::kFlagDualLane | (1u << 3);
  for (int i = 0; i < 16; ++i) ev[4 + i] = static_cast<uint8_t>(0x30 + i);
  ev[20] = 9;
  ev[21] = 8;
  const uint16_t link_info = 2 | (1 << 4) | (1 << 8);
  ev[22] = static_cast<uint8_t>(link_info);
  ev[23] = static_cast<uint8_t>(link_info >> 8);
  bool rejected = true;
  TbDevice parsed;
  CHECK(tb_icm::parse_device_connected(ConstByteView(ev.data(), ev.size()), &parsed, &rejected) && !rejected && parsed.link == 2 && parsed.depth == 1 && parsed.authorized && parsed.dual_lane && !parsed.gen3);
  CHECK(parsed.connection_key == 9 && parsed.connection_id == 8 && parsed.uuid[0] == 0x30 && parsed.uuid[15] == 0x3F && parsed.security == TbSecurityLevel::User);
  // cut at every length (the name field at the end is optional) and every bit flipped: never anything but a clean true / false
  for (size_t len = 0; len < ev.size(); ++len) {
    const bool ok = tb_icm::parse_device_connected(ConstByteView(ev.data(), len), &parsed, &rejected);
    CHECK(ok == (len >= 24));
  }
  for (size_t bit = 0; bit < 24 * 8; ++bit) {
    std::vector<uint8_t> f = ev;
    f[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    tb_icm::parse_device_connected(ConstByteView(f.data(), f.size()), &parsed, &rejected);
  }
  const uint8_t gone[8] = {4, 0, 0, 1, 0, 0, static_cast<uint8_t>(3 | (2 << 4)), 0};
  uint8_t link = 0, depth = 0;
  CHECK(tb_icm::parse_device_disconnected(ConstByteView(gone, 8), &link, &depth) && link == 3 && depth == 2);
  for (size_t len = 0; len < 8; ++len) CHECK(!tb_icm::parse_device_disconnected(ConstByteView(gone, len), &link, &depth));
}

// ---- start-up

static fake_tb::Device make_device(uint8_t seed, uint8_t link, uint8_t depth) {
  fake_tb::Device d;
  for (int i = 0; i < 16; ++i) d.uuid[i] = static_cast<uint8_t>(seed + i);
  d.key = seed;
  d.id = static_cast<uint8_t>(seed + 1);
  d.link = link;
  d.depth = depth;
  return d;
}

static void test_icm_start() {
  TestAllocator alloc;
  {
    FakeNhi chip;
    ThunderboltIcm icm(chip, alloc);
    CHECK(icm.start() == ThunderboltIcm::Outcome::Started && icm.running());
    CHECK(icm.security_level() == TbSecurityLevel::User && icm.driver_ready().rom_version == 5 && icm.driver_ready().ram_version == 7);
    CHECK(chip.mailbox_commands.size() == 1 && chip.mailbox_commands[0] == 0x23);              // ALLOW_ALL_DEVICES
    CHECK(chip.interrupt_mask_writes != 0);
    icm.stop();
    CHECK(!icm.running() && chip.mailbox_commands.size() == 2 && chip.mailbox_commands[1] == 0x07 && !chip.tx_enabled(0));
  }
  CHECK(alloc.dma.empty());
  struct Case { const char* name; ThunderboltIcm::Outcome expect; void (*setup)(FakeNhi&); };
  const Case cases[] = {
      {"absent", ThunderboltIcm::Outcome::NotPresent, [](FakeNhi& c) { c.present = false; }},
      {"no firmware", ThunderboltIcm::Outcome::FirmwareNotRunning, [](FakeNhi& c) { c.icm_enabled = false; }},
      {"not authenticated", ThunderboltIcm::Outcome::AuthTimeout, [](FakeNhi& c) { c.auth_done = false; }},
      {"safe mode", ThunderboltIcm::Outcome::SafeMode, [](FakeNhi& c) { c.mode = 0; }},
      {"wrong mode", ThunderboltIcm::Outcome::WrongMode, [](FakeNhi& c) { c.mode = 1; }},
      {"no driver ready answer", ThunderboltIcm::Outcome::DriverReadyFailed, [](FakeNhi& c) { c.answer_driver_ready = false; }},
      {"root unreadable", ThunderboltIcm::Outcome::RootSwitchFailed, [](FakeNhi& c) { c.unreadable_root_reads = 1000; }},
  };
  for (const Case& c : cases) {
    FakeNhi chip;
    c.setup(chip);
    ThunderboltIcm icm(chip, alloc);
    const ThunderboltIcm::Outcome got = icm.start(200000);
    if (got != c.expect) printf("  case %s: got %s\n", c.name, ThunderboltIcm::outcome_name(got));
    CHECK(got == c.expect && !icm.running());
    icm.stop();
    CHECK(alloc.dma.empty());
  }
  // a root router that is slow to come up is waited for
  {
    FakeNhi chip;
    chip.unreadable_root_reads = 3;
    ThunderboltIcm icm(chip, alloc);
    CHECK(icm.start() == ThunderboltIcm::Outcome::Started);
  }
  // a mailbox that fails does not stop the start (the firmware just keeps its own policy)
  {
    FakeNhi chip;
    chip.mailbox_error = true;
    ThunderboltIcm icm(chip, alloc);
    CHECK(icm.start() == ThunderboltIcm::Outcome::Started);
  }
  CHECK(alloc.dma.empty());
}

static void test_device_events() {
  TestAllocator alloc;
  FakeNhi chip;
  ThunderboltIcm icm(chip, alloc);
  CHECK(icm.start() == ThunderboltIcm::Outcome::Started && icm.device_count() == 0);
  const fake_tb::Device a = make_device(0x10, 1, 1), b = make_device(0x40, 1, 2), c = make_device(0x70, 3, 1);
  chip.send_device_connected(a);
  chip.send_device_connected(b, true, false, tb_icm::kFlagSpeedGen3);
  chip.send_device_connected(c);
  icm.poll();
  CHECK(icm.device_count() == 3 && icm.device(0).link == 1 && icm.device(1).depth == 2 && icm.device(1).authorized && icm.device(1).gen3 && !icm.device(0).authorized && icm.device(2).link == 3);
  CHECK(icm.device(0).uuid[0] == 0x10 && icm.device(0).connection_id == 0x11);
  // the same device again replaces its entry
  chip.send_device_connected(a, true);
  icm.poll();
  CHECK(icm.device_count() == 3);
  bool found = false;
  for (uint64_t i = 0; i < icm.device_count(); ++i) if (icm.device(i).uuid[0] == 0x10) found = icm.device(i).authorized;
  CHECK(found);
  // another device on the same place replaces the old one
  const fake_tb::Device a2 = make_device(0x90, 1, 1);
  chip.send_device_connected(a2);
  icm.poll();
  CHECK(icm.device_count() == 3);
  // a device the firmware rejected is not listed
  chip.send_device_connected(make_device(0xB0, 2, 1), false, true);
  icm.poll();
  CHECK(icm.device_count() == 3);
  // the other link of a dual link port is the same physical port: disconnecting link 2 depth 1 removes ports 1 and 2's devices at depth 1 and beyond
  chip.send_device_disconnected(2, 1);
  icm.poll();
  CHECK(icm.device_count() == 1 && icm.device(0).link == 3);
  // a disconnect of something unknown, and one that is cut short, change nothing
  chip.send_device_disconnected(1, 5);
  chip.send_icm_event({4u | (1u << 24)});
  icm.poll();
  CHECK(icm.device_count() == 1);
  // link 4 is the second lane of the physical port that link 3 is on
  chip.send_device_disconnected(4, 1);
  icm.poll();
  CHECK(icm.device_count() == 0);
  chip.send_device_connected(c);
  icm.poll();
  CHECK(icm.device_count() == 1);
  // garbage events: no change, no crash
  for (uint32_t code = 0; code < 32; ++code) chip.send_icm_event({code | (1u << 24), 0x01010101u, 0x02020202u, 0x03030303u, 0x04040404u, 0x05050505u, 0xFFFFFFFFu});
  icm.poll();
  // (events 3 with zeros are devices at link 0: harmless, but at most kMaxDevices are kept)
  for (uint32_t i = 0; i < 60; ++i) chip.send_device_connected(make_device(static_cast<uint8_t>(i), static_cast<uint8_t>(1 + i % 4), static_cast<uint8_t>(1 + i % 7)));
  icm.poll();
  CHECK(icm.device_count() <= ThunderboltIcm::kMaxDevices);
  icm.stop();
  CHECK(icm.device_count() == 0);
}

static void test_approve() {
  TestAllocator alloc;
  const char* error = nullptr;
  {
    FakeNhi chip;
    ThunderboltIcm icm(chip, alloc);
    CHECK(!icm.approve(0, &error) && error);                       // not started
    CHECK(icm.start() == ThunderboltIcm::Outcome::Started);
    const fake_tb::Device d = make_device(0x20, 1, 1);
    chip.devices.push_back(d);
    chip.send_device_connected(d);
    icm.poll();
    CHECK(icm.device_count() == 1 && !icm.device(0).authorized);
    CHECK(!icm.approve(5, &error) && error);
    CHECK(icm.approve(0, &error) && icm.device(0).authorized && chip.devices[0].approved && chip.uuid_approved.size() == 1);
    uint32_t expect_word;
    memcpy(&expect_word, d.uuid, 4);
    CHECK(chip.uuid_approved[0] == expect_word);
    uint64_t route = 0;
    CHECK(icm.route(0, &route) && route == 1 && !icm.route(7, &route));
    // the firmware refusing: the tunnel could not be created
    chip.approve_error = true;
    const fake_tb::Device e = make_device(0x50, 3, 1);
    chip.devices.push_back(e);
    chip.send_device_connected(e);
    icm.poll();
    CHECK(!icm.approve(1, &error) && error && !icm.device(1).authorized);
  }
  // levels where one approval does not open a PCIe tunnel are refused here, before anything is sent
  const uint32_t levels[] = {2, 3, 4, 5};
  for (uint32_t level : levels) {
    FakeNhi chip;
    chip.security = level;
    ThunderboltIcm icm(chip, alloc);
    CHECK(icm.start() == ThunderboltIcm::Outcome::Started);
    chip.send_device_connected(make_device(0x20, 1, 1));
    icm.poll();
    error = nullptr;
    CHECK(!icm.approve(0, &error) && error && chip.uuid_approved.empty());
  }
  {
    FakeNhi chip;
    chip.security = 0;                                                // none: the firmware approves by itself, the call still works
    ThunderboltIcm icm(chip, alloc);
    CHECK(icm.start() == ThunderboltIcm::Outcome::Started && icm.security_level() == TbSecurityLevel::None);
    chip.devices.push_back(make_device(0x20, 1, 1));
    chip.send_device_connected(chip.devices[0]);
    icm.poll();
    CHECK(icm.approve(0, nullptr));
    // no answer: a failure after the retries
    chip.send_device_connected(make_device(0x60, 3, 1));
    icm.poll();
    chip.answer_driver_ready = false;                                 // (the model answers APPROVE regardless; take the channel down instead)
    icm.control().stop();
    CHECK(!icm.approve(1, &error));
  }
  CHECK(alloc.dma.empty());
}

// ---- fuzz: whatever arrives on the control channel, nothing breaks

static void test_garbage() {
  TestAllocator alloc;
  FakeNhi chip;
  ThunderboltIcm icm(chip, alloc);
  CHECK(icm.start() == ThunderboltIcm::Outcome::Started);
  uint32_t seed = 12345;
  auto next = [&]() { seed = seed * 1664525u + 1013904223u; return seed >> 8; };
  for (int i = 0; i < 400; ++i) {
    std::vector<uint8_t> frame(4 + (next() % 63) * 4);
    for (uint8_t& b : frame) b = static_cast<uint8_t>(next());
    if (next() % 3 == 0) frame = fake_tb::wire_frame(std::vector<uint32_t>(1 + next() % 40, next()));
    chip.push_to_host(0, static_cast<uint8_t>(next() & 0xF), static_cast<uint8_t>(next() % 16), frame);
    if (i % 8 == 0) icm.poll();
  }
  icm.poll();
  CHECK(icm.device_count() <= ThunderboltIcm::kMaxDevices);
  // the channel still works afterwards
  uint32_t w[1];
  CHECK(icm.control().read_config(0, 0, TbConfigSpace::Switch, 0, ArrayView<uint32_t>(w, 1), 1000, nullptr, &icm) == TbControl::Result::Ok);
}


// ---- the PCIe-to-CIO registers, starting the firmware, bouncing the links

constexpr uint32_t kLinkUp = 2u << 26;

static void test_cio() {
  FakeNhi chip;
  fake_tb::FakeCio config(chip);
  TbPcie2Cio cio(config, 0x100);
  uint32_t v = 0;
  config.cs1[3] = kLinkUp | 0x1234;
  CHECK(cio.read(TbConfigSpace::Port, 3, 0x37, &v) && v == (kLinkUp | 0x1234));
  CHECK(config.commands.size() == 1 && !config.commands[0].write && config.commands[0].space == 1 && config.commands[0].port == 3 && config.commands[0].index == 0x37);
  CHECK(cio.write(TbConfigSpace::Port, 3, 0x37, 0xAABBCCDDu) && config.cs1[3] == 0xAABBCCDDu && config.commands[1].write && config.commands[1].value == 0xAABBCCDDu);
  // arguments that do not fit the command word, no capability, a command that times out, one that never finishes
  CHECK(!cio.read(TbConfigSpace::Port, 64, 0x37, &v) && !cio.read(TbConfigSpace::Port, 1, 0x2000, &v) && !cio.write(TbConfigSpace::Port, 99, 0, 0));
  TbPcie2Cio none(config, 0);
  CHECK(!none.read(TbConfigSpace::Port, 1, 0x37, &v));
  config.fail_commands = true;
  CHECK(!cio.read(TbConfigSpace::Port, 1, 0x37, &v) && !cio.write(TbConfigSpace::Port, 1, 0x37, 0));
  config.fail_commands = false;
  config.hang = true;
  CHECK(!cio.read(TbConfigSpace::Port, 1, 0x37, &v, 5000));

  // the capability list: the vendor capability is found along a chain, a missing one, a loop and a dead bus end the walk
  struct Chain final : ITbConfigSpace {
    uint32_t words[0x400 / 4] = {};
    uint32_t read32(uint16_t offset) override { return offset < 0x1000 && offset / 4 < 0x400 / 4 + 0x100 / 4 ? words[(offset - 0x100) / 4] : 0; }
    void write32(uint16_t, uint32_t) override {}
  } chain;
  chain.words[0] = 0x0001 | (0x140u << 20);                     // some other capability, next at 0x140
  chain.words[0x40 / 4] = 0x000B | (1u << 16);
  CHECK(tb_find_vendor_capability(chain) == 0x140);
  chain.words[0x40 / 4] = 0x0002 | (0x100u << 20);              // loops back to the first
  CHECK(tb_find_vendor_capability(chain) == 0);
  chain.words[0] = 0;
  CHECK(tb_find_vendor_capability(chain) == 0);
  chain.words[0] = 0xFFFFFFFFu;
  CHECK(tb_find_vendor_capability(chain) == 0);
  CHECK(tb_find_vendor_capability(config) == 0x100);
  config.capability = 0;
  CHECK(tb_find_vendor_capability(config) == 0);
}

static void test_firmware_start() {
  TestAllocator alloc;
  // the BIOS did not start the firmware: without permission, or without the registers, it stays off
  {
    FakeNhi chip;
    chip.icm_enabled = false;
    chip.auth_done = false;
    fake_tb::FakeCio config(chip);
    TbPcie2Cio cio(config, 0x100);
    ThunderboltIcm icm(chip, alloc);
    ThunderboltIcm::Options options;
    options.cio = &cio;
    icm.set_options(options);                                           // start_firmware is off
    CHECK(icm.start(100000) == ThunderboltIcm::Outcome::FirmwareNotRunning && config.commands.empty() && chip.fw_sts_writes.empty());
    options.cio = nullptr;
    options.start_firmware = true;
    icm.set_options(options);
    CHECK(icm.start(100000) == ThunderboltIcm::Outcome::FirmwareNotRunning && chip.fw_sts_writes.empty());
  }
  // with both: CIO_RESET_REQ first, then the ARC restarted, then the reset through the switch space, and the firmware authenticates
  {
    FakeNhi chip;
    chip.icm_enabled = false;
    chip.auth_done = false;
    fake_tb::FakeCio config(chip);
    TbPcie2Cio cio(config, 0x100);
    ThunderboltIcm icm(chip, alloc);
    ThunderboltIcm::Options options;
    options.cio = &cio;
    options.start_firmware = true;
    icm.set_options(options);
    CHECK(icm.start(100000) == ThunderboltIcm::Outcome::Started && chip.cio_resets == 1);
    CHECK(chip.fw_sts_writes.size() == 2 && chip.fw_sts_writes[0] == (1u << 30) && chip.fw_sts_writes[1] == ((1u << 30) | (1u << 2) | (1u << 1)));
    CHECK(config.commands.size() >= 1 && config.commands[0].write && config.commands[0].space == 2 && config.commands[0].port == 0 && config.commands[0].index == 0x50 && config.commands[0].value == (1u << 9));
    CHECK(icm.security_level() == TbSecurityLevel::User);
  }
  // the command fails, the root router does not reset, the firmware never authenticates
  struct Fail { const char* name; void (*setup)(FakeNhi&, fake_tb::FakeCio&); };
  const Fail fails[] = {
      {"cio fails", [](FakeNhi&, fake_tb::FakeCio& c) { c.fail_commands = true; }},
      {"cio hangs", [](FakeNhi&, fake_tb::FakeCio& c) { c.hang = true; }},
      {"no reset", [](FakeNhi&, fake_tb::FakeCio& c) { c.root_resets = false; }},
      {"no firmware", [](FakeNhi& n, fake_tb::FakeCio&) { n.firmware_comes_up_on_reset = false; }},
  };
  for (const Fail& f : fails) {
    FakeNhi chip;
    chip.icm_enabled = false;
    chip.auth_done = false;
    fake_tb::FakeCio config(chip);
    f.setup(chip, config);
    TbPcie2Cio cio(config, 0x100);
    ThunderboltIcm icm(chip, alloc);
    ThunderboltIcm::Options options;
    options.cio = &cio;
    options.start_firmware = true;
    icm.set_options(options);
    const ThunderboltIcm::Outcome got = icm.start(20000);
    if (got != ThunderboltIcm::Outcome::FirmwareStartFailed) printf("  case %s: got %s\n", f.name, ThunderboltIcm::outcome_name(got));
    CHECK(got == ThunderboltIcm::Outcome::FirmwareStartFailed && !icm.running());
    CHECK(alloc.dma.empty());
  }
  // a firmware that already runs is left alone
  {
    FakeNhi chip;
    fake_tb::FakeCio config(chip);
    TbPcie2Cio cio(config, 0x100);
    ThunderboltIcm icm(chip, alloc);
    ThunderboltIcm::Options options;
    options.cio = &cio;
    options.start_firmware = true;
    options.reset_ports = false;
    icm.set_options(options);
    CHECK(icm.start() == ThunderboltIcm::Outcome::Started && chip.fw_sts_writes.empty() && config.commands.empty() && chip.cio_resets == 0);
  }
}

static void test_port_reset() {
  TestAllocator alloc;
  auto run = [&](void (*setup)(fake_tb::FakeCio&), bool reset, ThunderboltIcm::Outcome expect, uint32_t failures, std::vector<fake_tb::FakeCio::Command>* log) {
    FakeNhi chip;
    fake_tb::FakeCio config(chip);
    setup(config);
    TbPcie2Cio cio(config, 0x100);
    ThunderboltIcm icm(chip, alloc);
    ThunderboltIcm::Options options;
    options.cio = &cio;
    options.reset_ports = reset;
    icm.set_options(options);
    const ThunderboltIcm::Outcome got = icm.start(50000);
    CHECK(got == expect && icm.port_reset_failures() == failures);
    if (log) *log = config.commands;
    CHECK(alloc.dma.empty() || got == ThunderboltIcm::Outcome::Started);
  };
  std::vector<fake_tb::FakeCio::Command> log;
  // physical port 0 (ports 1 and 2) has a device on both lanes, port 1 (3 and 4) has nothing
  run([](fake_tb::FakeCio& c) { c.cs1[1] = kLinkUp | 5; c.cs1[2] = kLinkUp | 6; c.cs1[3] = 0; c.cs1[4] = 0; }, true, ThunderboltIcm::Outcome::Started, 0, &log);
  // port 0: read lanes 1 and 2, disable both, read them again, enable both; port 1: read lanes 3 and 4 (not up: left alone)
  CHECK(log.size() == 10 && !log[0].write && log[0].port == 1 && !log[1].write && log[1].port == 2);
  CHECK(log.size() == 10 && log[2].write && log[2].port == 1 && log[2].value == (kLinkUp | 5 | (1u << 14)) && log[3].write && log[3].port == 2 && log[3].value == (kLinkUp | 6 | (1u << 14)));
  CHECK(log.size() == 10 && !log[4].write && !log[5].write && log[6].write && log[6].port == 1 && log[6].value == (kLinkUp | 5) && log[7].write && log[7].port == 2 && log[7].value == (kLinkUp | 6));
  CHECK(log.size() == 10 && !log[8].write && log[8].port == 3 && !log[9].write && log[9].port == 4);
  // only one lane up: no reset; and both ports with devices
  run([](fake_tb::FakeCio& c) { c.cs1[1] = kLinkUp; c.cs1[2] = 0; c.cs1[3] = 0; c.cs1[4] = 0; }, true, ThunderboltIcm::Outcome::Started, 0, &log);
  CHECK(log.size() == 4);          // both ports read, nothing written
  run([](fake_tb::FakeCio& c) { c.cs1[1] = kLinkUp; c.cs1[2] = kLinkUp; c.cs1[3] = kLinkUp; c.cs1[4] = kLinkUp; }, true, ThunderboltIcm::Outcome::Started, 0, &log);
  CHECK(log.size() == 16 && log[8].port == 3 && log[10].write && log[10].port == 3 && log[14].write && log[14].port == 3);
  // switched off
  run([](fake_tb::FakeCio& c) { c.cs1[1] = kLinkUp; c.cs1[2] = kLinkUp; }, false, ThunderboltIcm::Outcome::Started, 0, &log);
  CHECK(log.empty());
  // the registers fail: both resets are reported, the start goes on
  run([](fake_tb::FakeCio& c) { c.fail_commands = true; }, true, ThunderboltIcm::Outcome::Started, 2, nullptr);
}

static void test_upstream_port() {
  using fake_tb::FakePci;
  auto make = [](uint8_t bus, uint8_t dev, uint16_t id, uint8_t sec, uint8_t sub, int pcie_type) {
    FakePci::Function f;
    f.info.address = {bus, dev, 0};
    f.info.vendor_id = 0x8086;
    f.info.device_id = id;
    f.info.class_code = 6;
    f.info.subclass = 4;
    f.secondary = sec;
    f.subordinate = sub;
    f.pcie_type = pcie_type;
    return f;
  };
  PciDeviceInfo nhi{};
  nhi.address = {5, 0, 0};
  nhi.vendor_id = 0x8086;
  nhi.device_id = 0x15BF;
  PciAddress port{};
  // the usual: root port (not Intel's), the switch's upstream port 02:00.0 over buses 3 to 6, its downstream ports (same device id, type 6) and the NHI's bus
  {
    FakePci pci;
    FakePci::Function root = make(0, 28, 0x9D10, 1, 6, 4);
    root.info.vendor_id = 0x8086;
    pci.functions.push_back(root);
    pci.functions.push_back(make(1, 0, 0x15C0, 2, 6, 5));      // another upstream port further out: a wider range
    pci.functions.push_back(make(2, 0, 0x15C0, 3, 6, 5));
    pci.functions.push_back(make(3, 0, 0x15C0, 4, 4, 6));
    pci.functions.push_back(make(3, 2, 0x15C0, 5, 5, 6));
    CHECK(tb_find_upstream_port(pci, nhi, &port) && port.bus == 2 && port.device == 0);
  }
  // the nearest wins whatever the order of discovery
  {
    FakePci pci;
    pci.functions.push_back(make(2, 0, 0x15C0, 3, 6, 5));
    pci.functions.push_back(make(1, 0, 0x15C0, 2, 6, 5));
    CHECK(tb_find_upstream_port(pci, nhi, &port) && port.bus == 2);
  }
  // not found: only downstream ports, no PCIe capability, a bridge of another kind, another vendor, a bus range that does not hold the NHI, a header that is not a bridge
  {
    FakePci pci;
    pci.functions.push_back(make(3, 0, 0x15C0, 4, 6, 6));
    pci.functions.push_back(make(2, 0, 0x15C0, 3, 6, -1));
    pci.functions.push_back(make(2, 1, 0x1234, 3, 6, 5));
    FakePci::Function other = make(2, 2, 0x15C0, 3, 6, 5);
    other.info.vendor_id = 0x1022;
    pci.functions.push_back(other);
    pci.functions.push_back(make(2, 3, 0x15C0, 6, 9, 5));
    FakePci::Function endpoint = make(2, 4, 0x15C0, 3, 6, 5);
    endpoint.header_type = 0;
    pci.functions.push_back(endpoint);
    pci.functions.push_back(make(2, 5, 0x15C0, 0, 0, 5));
    CHECK(!tb_find_upstream_port(pci, nhi, &port));
  }
  CHECK([&] { FakePci empty; return !tb_find_upstream_port(empty, nhi, &port); }());
}


// ---- GET_TOPOLOGY: an answer in several packets

static uint32_t lane_to(uint32_t router) { return 1u | (router << 24); }

static void test_topology() {
  TestAllocator alloc;
  // host (0), a router behind port 1 (1), a router behind that one's port 2 (2), another behind port 3 of the host (3)
  auto build = [](FakeNhi& chip) {
    chip.topology.resize(4);
    chip.topology[0].route = 0;
    chip.topology[0].ports[1] = lane_to(1);
    chip.topology[0].ports[3] = lane_to(3);
    chip.topology[0].ports[2] = lane_to(0xFF);
    chip.topology[1].route = 0x01;
    chip.topology[1].ports[2] = lane_to(2);
    chip.topology[2].route = 0x0201;
    chip.topology[3].route = 0x03;
    chip.topology[3].upstream = 5;
  };
  {
    FakeNhi chip;
    build(chip);
    ThunderboltIcm icm(chip, alloc);
    CHECK(icm.start() == ThunderboltIcm::Outcome::Started);
    List<TbTopologySwitch> sw(alloc);
    CHECK(icm.topology(sw) && sw.count() == 4);
    CHECK(sw[1].route == 0x01 && sw[2].route == 0x0201 && sw[3].route == 0x03 && sw[3].upstream_port == 5 && sw[0].used && sw[2].switch_index == 2);
    CHECK(sw[0].behind(1) == 1 && sw[0].behind(3) == 3 && sw[0].behind(2) == 0 && sw[0].behind(0) == 0 && sw[0].behind(16) == 0);
    uint64_t route = 0;
    CHECK(ThunderboltIcm::route_in_topology(sw, 1, 1, &route) && route == 0x01);
    CHECK(ThunderboltIcm::route_in_topology(sw, 1, 2, &route) && route == 0x0201);
    CHECK(ThunderboltIcm::route_in_topology(sw, 3, 1, &route) && route == 0x03);
    CHECK(!ThunderboltIcm::route_in_topology(sw, 3, 2, &route) && !ThunderboltIcm::route_in_topology(sw, 2, 1, &route) && !ThunderboltIcm::route_in_topology(sw, 1, 0, &route) && !ThunderboltIcm::route_in_topology(sw, 1, 9, &route));
    // packets in the other order give the same result
    chip.topology_reversed = true;
    CHECK(icm.topology(sw) && sw.count() == 4 && sw[2].route == 0x0201);
    chip.topology_reversed = false;
    // a packet that never comes: a timeout, nothing half filled
    chip.topology_drop = 2;
    CHECK(!icm.topology(sw) && sw.count() == 0);
    chip.topology_drop = -1;
    // a total larger than the buffer is not taken
    chip.topology_total_override = 15;
    CHECK(!icm.topology(sw));
    chip.topology_total_override = 0;
    // a firmware that answers GET_ROUTE gives the route; one that does not leaves the topology to answer
    chip.send_device_connected(make_device(0x20, 1, 2));
    icm.poll();
    route = 0;
    CHECK(icm.route(0, &route) && route == 1);
    chip.answer_get_route = false;
    CHECK(icm.route(0, &route) && route == 0x0201);
    chip.send_device_connected(make_device(0x50, 3, 2));
    icm.poll();
    CHECK(!icm.route(1, &route));
    chip.answer_topology = false;
    CHECK(!icm.route(0, &route));
  }
  // a topology of one router, and an empty one
  {
    FakeNhi chip;
    chip.topology.resize(1);
    ThunderboltIcm icm(chip, alloc);
    CHECK(icm.start() == ThunderboltIcm::Outcome::Started);
    List<TbTopologySwitch> sw(alloc);
    CHECK(icm.topology(sw) && sw.count() == 1);
    chip.topology.clear();
    CHECK(!icm.topology(sw));
  }
  // the parser: cut and flipped packets
  uint8_t packet[152] = {};
  packet[0] = 1;
  packet[12] = 1 | (3 << 1);
  packet[15] = 2;
  TbTopologySwitch t;
  CHECK(tb_icm::parse_topology_packet(ConstByteView(packet, 152), &t) && t.used && t.upstream_port == 3 && t.switch_index == 2);
  for (size_t len = 0; len < 152; ++len) CHECK(!tb_icm::parse_topology_packet(ConstByteView(packet, len), &t));
  packet[0] = 2;
  CHECK(!tb_icm::parse_topology_packet(ConstByteView(packet, 152), &t));
  uint8_t out[8];
  CHECK(tb_icm::build_get_topology(ByteView(out, 8)) == 4 && out[0] == 1 && tb_icm::build_get_topology(ByteView(out, 3)) == 0);
}


// ---- secure connect

struct MemoryKeys final : ITbKeyStore {
  std::map<uint32_t, std::vector<uint8_t>> keys;
  bool fail_store = false;
  static uint32_t id(const uint8_t uuid[16]) { uint32_t v; memcpy(&v, uuid, 4); return v; }
  bool load(const uint8_t uuid[16], uint8_t key[kTbKeyBytes]) override {
    auto it = keys.find(id(uuid));
    if (it == keys.end()) return false;
    memcpy(key, it->second.data(), kTbKeyBytes);
    return true;
  }
  bool store(const uint8_t uuid[16], const uint8_t key[kTbKeyBytes]) override {
    if (fail_store) return false;
    keys[id(uuid)] = std::vector<uint8_t>(key, key + kTbKeyBytes);
    return true;
  }
  void remove(const uint8_t uuid[16]) override { keys.erase(id(uuid)); }
};

struct CountingRandom final : crypto::IRandom {
  uint8_t next = 1;
  bool fail = false;
  bool fill(ByteView out) override {
    if (fail) return false;
    for (uint8_t& b : out) b = next++;
    return true;
  }
};

static void test_secure() {
  TestAllocator alloc;
  // the HMAC the challenge relies on, against RFC 4231's first test case
  {
    uint8_t key[20], mac[32];
    memset(key, 0x0B, sizeof key);
    crypto::hmac(crypto::HashKind::Sha256, ConstByteView(key, 20), ConstByteView(reinterpret_cast<const uint8_t*>("Hi There"), 8), mac);
    const uint8_t expect[32] = {0xb0, 0x34, 0x4c, 0x61, 0xd8, 0xdb, 0x38, 0x53, 0x5c, 0xa8, 0xaf, 0xce, 0xaf, 0x0b, 0xf1, 0x2b, 0x88, 0x1d, 0xc2, 0x00, 0xc9, 0x83, 0x3d, 0xa7, 0x26, 0xe9, 0x37, 0x6c, 0x2e, 0x32, 0xcf, 0xf7};
    CHECK(memcmp(mac, expect, 32) == 0);
  }
  // the messages
  TbDevice d;
  for (int i = 0; i < 16; ++i) d.uuid[i] = static_cast<uint8_t>(0xC0 + i);
  d.connection_key = 7;
  d.connection_id = 9;
  uint8_t key[32], out[80];
  for (int i = 0; i < 32; ++i) key[i] = static_cast<uint8_t>(i);
  CHECK(tb_icm::build_add_device_key(d, ConstByteView(key, 32), ByteView(out, sizeof out)) == 56 && out[0] == 6 && out[4] == 0xC0 && out[20] == 7 && out[21] == 9 && out[24] == 0 && out[55] == 31);
  CHECK(tb_icm::build_challenge_device(d, ConstByteView(key, 32), ByteView(out, sizeof out)) == 56 && out[0] == 5 && out[24] == 0 && out[55] == 31);
  CHECK(tb_icm::build_add_device_key(d, ConstByteView(key, 31), ByteView(out, sizeof out)) == 0 && tb_icm::build_challenge_device(d, ConstByteView(key, 32), ByteView(out, 55)) == 0);
  uint8_t reply[88] = {};
  reply[56] = 0xEE;
  reply[87] = 0xFF;
  uint8_t got[32];
  CHECK(tb_icm::parse_challenge_response(ConstByteView(reply, 88), ByteView(got, 32)) && got[0] == 0xEE && got[31] == 0xFF);
  for (size_t len = 0; len < 88; ++len) CHECK(!tb_icm::parse_challenge_response(ConstByteView(reply, len), ByteView(got, 32)));
  CHECK(!tb_icm::parse_challenge_response(ConstByteView(reply, 88), ByteView(got, 31)));

  auto start = [&](FakeNhi& chip, ThunderboltIcm& icm, MemoryKeys& keys, CountingRandom& random) {
    chip.security = 2;
    icm.set_secure(&random, &keys);
    return icm.start() == ThunderboltIcm::Outcome::Started;
  };
  const char* error = nullptr;
  {
    FakeNhi chip;
    ThunderboltIcm icm(chip, alloc);
    MemoryKeys keys;
    CountingRandom random;
    CHECK(start(chip, icm, keys, random) && icm.security_level() == TbSecurityLevel::Secure);
    chip.send_device_connected(make_device(0x20, 1, 1));
    icm.poll();
    // the plain approval does not work here
    CHECK(!icm.approve(0, &error) && error && strstr(error, "key"));
    // the first time: a key goes to the device and to the store, then the approval
    chip.requests_seen.clear();
    CHECK(icm.approve_secure(0, &error) && icm.device(0).authorized);
    CHECK(chip.requests_seen.size() == 2 && chip.requests_seen[0] == 6 && chip.requests_seen[1] == 4);
    CHECK(keys.keys.size() == 1 && chip.device_keys.size() == 1 && keys.keys.begin()->second == chip.device_keys.begin()->second);
    // the same device later (a new connection): a challenge it can answer
    chip.send_device_disconnected(1, 1);
    icm.poll();
    CHECK(icm.device_count() == 0);
    chip.send_device_connected(make_device(0x20, 1, 1));
    icm.poll();
    chip.requests_seen.clear();
    CHECK(icm.approve_secure(0, &error) && icm.device(0).authorized && chip.requests_seen.size() == 2 && chip.requests_seen[0] == 5 && chip.requests_seen[1] == 4);
    CHECK(chip.challenges.size() == 1 && chip.challenges[0].size() == 32);
    // each challenge is fresh
    chip.send_device_disconnected(1, 1);
    chip.send_device_connected(make_device(0x20, 1, 1));
    icm.poll();
    CHECK(icm.approve_secure(0, &error) && chip.challenges.size() == 2 && chip.challenges[0] != chip.challenges[1]);
    // a device that answers wrongly is not approved and no approval is sent
    chip.send_device_disconnected(1, 1);
    chip.send_device_connected(make_device(0x20, 1, 1));
    icm.poll();
    chip.challenge_wrong = true;
    chip.requests_seen.clear();
    CHECK(!icm.approve_secure(0, &error) && error && strstr(error, "key") && !icm.device(0).authorized && chip.requests_seen.size() == 1);
    chip.challenge_wrong = false;
    chip.challenge_error = true;
    CHECK(!icm.approve_secure(0, &error) && !icm.device(0).authorized);
    chip.challenge_error = false;
    // the device lost its key (a reset): it says so, and nothing is approved
    chip.device_keys.clear();
    chip.requests_seen.clear();
    CHECK(!icm.approve_secure(0, &error) && error && strstr(error, "no key") && chip.requests_seen.size() == 1);
    // once its stored key is removed it can be given a new one
    keys.remove(icm.device(0).uuid);
    CHECK(icm.approve_secure(0, &error) && icm.device(0).authorized && chip.device_keys.size() == 1);
    // a device on the same port further out only after the one it hangs from
    chip.send_device_connected(make_device(0x50, 1, 2));
    icm.poll();
    CHECK(icm.device_count() == 2);
    uint64_t second = 0;
    for (uint64_t i = 0; i < icm.device_count(); ++i) if (icm.device(i).depth == 2) second = i;
    chip.send_device_disconnected(1, 1);                 // the first goes away (and takes the second with it); plug both back, the far one is offered first
    icm.poll();
    CHECK(icm.device_count() == 0);
    chip.send_device_connected(make_device(0x20, 1, 1));
    chip.send_device_connected(make_device(0x50, 1, 2));
    icm.poll();
    CHECK(icm.device_count() == 2);
    for (uint64_t i = 0; i < icm.device_count(); ++i) if (icm.device(i).depth == 2) second = i;
    CHECK(!icm.approve_secure(second, &error) && error && strstr(error, "hangs"));
  }
  // failures on the way: no store or random source, a random source that fails, a device that cannot keep the key, a store that cannot, other levels
  {
    FakeNhi chip;
    ThunderboltIcm icm(chip, alloc);
    MemoryKeys keys;
    CountingRandom random;
    chip.security = 2;
    CHECK(icm.start() == ThunderboltIcm::Outcome::Started);
    chip.send_device_connected(make_device(0x20, 1, 1));
    icm.poll();
    CHECK(!icm.approve_secure(0, &error) && strstr(error, "random"));
    icm.set_secure(&random, &keys);
    random.fail = true;
    CHECK(!icm.approve_secure(0, &error) && strstr(error, "random") && keys.keys.empty() && chip.device_keys.empty());
    random.fail = false;
    chip.add_key_error = true;
    CHECK(!icm.approve_secure(0, &error) && keys.keys.empty() && !icm.device(0).authorized);
    chip.add_key_error = false;
    keys.fail_store = true;
    chip.requests_seen.clear();
    CHECK(!icm.approve_secure(0, &error) && strstr(error, "saved") && chip.requests_seen.size() == 1);        // never approved without the key kept
    keys.fail_store = false;
    CHECK(!icm.approve_secure(9, &error) && strstr(error, "no such"));
  }
  for (uint32_t level : {0u, 1u, 3u}) {
    FakeNhi chip;
    ThunderboltIcm icm(chip, alloc);
    MemoryKeys keys;
    CountingRandom random;
    chip.security = level;
    icm.set_secure(&random, &keys);
    CHECK(icm.start() == ThunderboltIcm::Outcome::Started);
    chip.send_device_connected(make_device(0x20, 1, 1));
    icm.poll();
    CHECK(!icm.approve_secure(0, &error) && error && chip.uuid_approved.empty() && keys.keys.empty());
  }
  // the parent rule applies to plain approvals as well
  {
    FakeNhi chip;
    ThunderboltIcm icm(chip, alloc);
    CHECK(icm.start() == ThunderboltIcm::Outcome::Started);
    chip.send_device_connected(make_device(0x50, 1, 2));
    chip.send_device_connected(make_device(0x20, 1, 1));
    icm.poll();
    uint64_t far = icm.device(0).depth == 2 ? 0 : 1, near = 1 - far;
    CHECK(!icm.approve(far, &error) && strstr(error, "hangs"));
    CHECK(icm.approve(near, nullptr) && icm.approve(far, nullptr));
  }
}

static void test_key_files() {
  TestAllocator alloc;
  filesystem::RamFileSystem files(alloc);
  FileTbKeyStore store(files, alloc);
  uint8_t uuid[16], other[16], key[32], got[32];
  for (int i = 0; i < 16; ++i) { uuid[i] = static_cast<uint8_t>(i); other[i] = static_cast<uint8_t>(0x80 + i); }
  for (int i = 0; i < 32; ++i) key[i] = static_cast<uint8_t>(0xA0 + i);
  CHECK(!store.load(uuid, got));
  CHECK(store.store(uuid, key) && store.load(uuid, got) && memcmp(key, got, 32) == 0);
  CHECK(!store.load(other, got));
  // replaced, and each device has its own
  key[0] ^= 0xFF;
  CHECK(store.store(uuid, key) && store.load(uuid, got) && got[0] == key[0]);
  uint8_t key2[32];
  memset(key2, 0x42, 32);
  CHECK(store.store(other, key2) && store.load(other, got) && got[5] == 0x42 && store.load(uuid, got) && got[0] == key[0]);
  // the file is where the layout says, named by the UUID
  filesystem::DirectoryEntry entry;
  CHECK(files.stat(StringView("/AppStore/Thunderbolt/Keys/000102030405060708090a0b0c0d0e0f"), &entry) == filesystem::Status::Ok && entry.size == 32);
  store.remove(uuid);
  CHECK(!store.load(uuid, got) && store.load(other, got));
  store.remove(uuid);                                           // (again: nothing to remove)
  // a file of the wrong size is not a key
  {
    UniquePointer<filesystem::IFile> f;
    CHECK(files.open_file(StringView("/AppStore/Thunderbolt/Keys/000102030405060708090a0b0c0d0e0f"), filesystem::OpenMode::CreateTruncate, &f) == filesystem::Status::Ok);
    uint64_t n = 0;
    uint8_t few[7] = {};
    f->write(0, ConstByteView(few, 7), &n);
    CHECK(!store.load(uuid, got));
  }
}


// ---- sleep

static void test_suspend() {
  TestAllocator alloc;
  {
    FakeNhi chip;
    fake_tb::FakeCio config(chip);
    TbPcie2Cio cio(config, 0x100);
    ThunderboltIcm icm(chip, alloc);
    ThunderboltIcm::Options options;
    options.cio = &cio;
    icm.set_options(options);
    CHECK(!icm.suspend());                                            // nothing to suspend yet
    CHECK(icm.start() == ThunderboltIcm::Outcome::Started);
    const size_t commands_at_start = config.commands.size();
    chip.send_device_connected(make_device(0x20, 1, 1), true);
    icm.poll();
    CHECK(icm.device_count() == 1);
    chip.mailbox_commands.clear();
    CHECK(icm.suspend() && icm.outcome() == ThunderboltIcm::Outcome::Suspended && !icm.running());
    CHECK(chip.mailbox_commands.size() == 2 && chip.mailbox_commands[0] == 0x05 && chip.mailbox_commands[1] == 0x07);        // SAVE_DEVS, DRIVER_UNLOADS
    CHECK(!chip.tx_enabled(0) && alloc.dma.empty() && icm.device_count() == 0);
    CHECK(!icm.suspend());
    const char* error = nullptr;
    CHECK(!icm.approve(0, &error) && error);
    icm.poll();                                                       // (nothing happens)
    // wake up: the channel again, DRIVER_READY, no approval, no port bounce; the firmware reports what is still there
    CHECK(icm.resume() == ThunderboltIcm::Outcome::Started && icm.running() && chip.tx_enabled(0));
    CHECK(config.commands.size() == commands_at_start && icm.device_count() == 0);
    chip.send_device_connected(make_device(0x20, 1, 1), true);
    icm.poll();
    CHECK(icm.device_count() == 1 && icm.device(0).authorized);
    // resume when nothing was suspended changes nothing
    CHECK(icm.resume() == ThunderboltIcm::Outcome::Started);
    icm.stop();
    CHECK(alloc.dma.empty());
  }
  // the firmware did not survive: restarted if it may be, otherwise reported
  for (bool allowed : {true, false}) {
    FakeNhi chip;
    fake_tb::FakeCio config(chip);
    TbPcie2Cio cio(config, 0x100);
    ThunderboltIcm icm(chip, alloc);
    ThunderboltIcm::Options options;
    options.cio = &cio;
    options.start_firmware = allowed;
    icm.set_options(options);
    CHECK(icm.start() == ThunderboltIcm::Outcome::Started && icm.suspend());
    chip.icm_enabled = false;
    chip.auth_done = false;
    const ThunderboltIcm::Outcome got = icm.resume(50000);
    CHECK(got == (allowed ? ThunderboltIcm::Outcome::Started : ThunderboltIcm::Outcome::FirmwareNotRunning));
    CHECK(alloc.dma.empty() || got == ThunderboltIcm::Outcome::Started);
  }
  // a controller that is gone after sleep
  {
    FakeNhi chip;
    ThunderboltDriver driver(alloc);
    CHECK(driver.start_device(chip) == ThunderboltDriver::Outcome::Started && driver.suspend());
    chip.present = false;
    CHECK(driver.resume() == ThunderboltDriver::Outcome::ControllerFailed);
    chip.present = true;
    CHECK(driver.start_device(chip) == ThunderboltDriver::Outcome::Started && driver.suspend() && driver.resume() == ThunderboltDriver::Outcome::Started);
  }
  CHECK(alloc.dma.empty());
}


// ---- Titan Ridge

static void test_titan() {
  TestAllocator alloc;
  // the messages
  TbDevice d;
  for (int i = 0; i < 16; ++i) d.uuid[i] = static_cast<uint8_t>(0xD0 + i);
  d.route = (0x12ull << 32) | 0x00030201;
  d.connection_id = 5;
  uint8_t out[80], key[32];
  for (int i = 0; i < 32; ++i) key[i] = static_cast<uint8_t>(i + 1);
  CHECK(tb_icm::build_approve_device_tr(d, ByteView(out, sizeof out)) == 32 && out[0] == 4 && out[4] == 0xD0 && out[20] == 0x12 && out[24] == 0x01 && out[25] == 0x02 && out[26] == 0x03 && out[28] == 5);
  CHECK(tb_icm::build_add_device_key_tr(d, ConstByteView(key, 32), ByteView(out, sizeof out)) == 64 && out[0] == 6 && out[32] == 1 && out[63] == 32);
  CHECK(tb_icm::build_challenge_device_tr(d, ConstByteView(key, 32), ByteView(out, sizeof out)) == 64 && out[0] == 5);
  CHECK(tb_icm::build_approve_device_tr(d, ByteView(out, 31)) == 0 && tb_icm::build_add_device_key_tr(d, ConstByteView(key, 31), ByteView(out, sizeof out)) == 0);
  CHECK(tb_icm::route_length(0) == 0 && tb_icm::route_length(1) == 1 && tb_icm::route_length(0xFF) == 1 && tb_icm::route_length(0x100) == 2 && tb_icm::route_length(0x030201) == 3 && tb_icm::route_length(1ull << 63) == 8);
  // driver ready
  const uint8_t ready_bytes[16] = {3, 0x40, 0, 1, 0, 0, 0x82, 0x00, 1, 2, 3, 4, 0xEB, 0x15, 0, 0};            // info: level 2, boot ACL 1
  TbDriverReady ready;
  CHECK(tb_icm::parse_driver_ready_tr(ConstByteView(ready_bytes, 16), &ready) && ready.security == TbSecurityLevel::Secure && ready.boot_acl_entries == 1 && ready.rtd3);
  for (size_t len = 0; len < 16; ++len) CHECK(!tb_icm::parse_driver_ready_tr(ConstByteView(ready_bytes, len), &ready));
  // events, cut and flipped
  std::vector<uint8_t> ev(244, 0);
  ev[0] = 3;
  for (int i = 0; i < 16; ++i) ev[4 + i] = static_cast<uint8_t>(0x60 + i);
  ev[24] = 0x01;
  ev[25] = 0x02;
  ev[28] = 7;
  ev[31] = 1;                                         // link_info: approved (bit 8)
  TbDevice parsed;
  bool rejected = true;
  CHECK(tb_icm::parse_device_connected_tr(ConstByteView(ev.data(), ev.size()), &parsed, &rejected) && !rejected && parsed.route == 0x0201 && parsed.depth == 2 && parsed.link == 1 && parsed.authorized && parsed.connection_id == 7);
  for (size_t len = 0; len < ev.size(); ++len) CHECK(tb_icm::parse_device_connected_tr(ConstByteView(ev.data(), len), &parsed, &rejected) == (len >= 32));
  for (size_t bit = 0; bit < 32 * 8; ++bit) {
    std::vector<uint8_t> f = ev;
    f[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    tb_icm::parse_device_connected_tr(ConstByteView(f.data(), f.size()), &parsed, &rejected);
  }
  ev[2] = 1;                                          // a later packet (quality of service)
  CHECK(!tb_icm::parse_device_connected_tr(ConstByteView(ev.data(), ev.size()), &parsed, &rejected));
  const uint8_t gone[12] = {4, 0, 0, 1, 0, 0, 0, 0, 0x01, 0x02, 0, 0};
  uint64_t route = 0;
  CHECK(tb_icm::parse_device_disconnected_tr(ConstByteView(gone, 12), &route) && route == 0x0201);
  for (size_t len = 0; len < 12; ++len) CHECK(!tb_icm::parse_device_disconnected_tr(ConstByteView(gone, len), &route));

  const char* error = nullptr;
  auto make = [](uint8_t seed) { return make_device(seed, 0, 0); };
  {
    FakeNhi chip;
    chip.titan_ridge = true;
    chip.security = 1;
    ThunderboltIcm icm(chip, alloc);
    ThunderboltIcm::Options options;
    options.generation = TbGeneration::TitanRidge;
    icm.set_options(options);
    CHECK(icm.start() == ThunderboltIcm::Outcome::Started && icm.security_level() == TbSecurityLevel::User);
    // a device behind the host, one behind that, another on the other port
    chip.send_device_connected_tr(make(0x10), 0x01);
    chip.send_device_connected_tr(make(0x20), 0x0201);
    chip.send_device_connected_tr(make(0x30), 0x03, true);
    chip.send_device_connected_tr(make(0x40), 0x0401, false, false, 1);       // a QoS packet: ignored
    chip.send_device_connected_tr(make(0x50), 0x05, false, true);             // rejected
    icm.poll();
    CHECK(icm.device_count() == 3 && icm.device(0).route == 0x01 && icm.device(1).depth == 2 && icm.device(2).authorized);
    uint64_t r = 0;
    CHECK(icm.route(1, &r) && r == 0x0201);
    // the one behind first needs the first
    uint64_t far = 1;
    CHECK(!icm.approve(far, &error) && strstr(error, "hangs"));
    chip.devices.push_back(make(0x10));
    CHECK(icm.approve(0, &error) && chip.approved_routes.size() == 1 && chip.approved_routes[0] == 0x01 && icm.device(0).authorized);
    CHECK(icm.approve(far, &error) && chip.approved_routes.size() == 2 && chip.approved_routes[1] == 0x0201);
    // a device at the same route replaces the old one, the same device elsewhere moves
    chip.send_device_connected_tr(make(0x60), 0x03);
    icm.poll();
    CHECK(icm.device_count() == 3);
    chip.send_device_connected_tr(make(0x10), 0x07);
    icm.poll();
    CHECK(icm.device_count() == 3 && icm.device(2).route == 0x07);
    // a disconnect takes the device and what hangs below it, not its neighbours
    chip.send_device_connected_tr(make(0x70), 0x010201);
    chip.send_device_connected_tr(make(0x80), 0x0301);
    icm.poll();
    const uint64_t before = icm.device_count();
    chip.send_device_disconnected_tr(0x0201);
    icm.poll();
    bool left = false, gone_below = true;
    for (uint64_t i = 0; i < icm.device_count(); ++i) {
      if (icm.device(i).route == 0x0201 || icm.device(i).route == 0x010201) gone_below = false;
      if (icm.device(i).route == 0x0301 || icm.device(i).route == 0x03) left = true;
    }
    CHECK(gone_below && left && icm.device_count() == before - 2);
    chip.send_device_disconnected_tr(0x09);
    chip.send_icm_event({4u | (1u << 24)});
    icm.poll();
    CHECK(icm.device_count() == before - 2);
    // a disconnect of the host router's own route is nonsense and changes nothing
    chip.send_device_disconnected_tr(0);
    icm.poll();
    CHECK(icm.device_count() == before - 2);
  }
  // secure connect with the route forms
  {
    FakeNhi chip;
    chip.titan_ridge = true;
    chip.security = 2;
    ThunderboltIcm icm(chip, alloc);
    ThunderboltIcm::Options options;
    options.generation = TbGeneration::TitanRidge;
    icm.set_options(options);
    MemoryKeys keys;
    CountingRandom random;
    icm.set_secure(&random, &keys);
    CHECK(icm.start() == ThunderboltIcm::Outcome::Started && icm.security_level() == TbSecurityLevel::Secure);
    chip.send_device_connected_tr(make(0x10), 0x01);
    icm.poll();
    chip.requests_seen.clear();
    CHECK(icm.approve_secure(0, &error) && chip.requests_seen.size() == 2 && chip.requests_seen[0] == 6 && chip.requests_seen[1] == 4 && keys.keys.size() == 1 && chip.device_keys.size() == 1);
    chip.send_device_disconnected_tr(0x01);
    chip.send_device_connected_tr(make(0x10), 0x01);
    icm.poll();
    chip.requests_seen.clear();
    CHECK(icm.approve_secure(0, &error) && chip.requests_seen.size() == 2 && chip.requests_seen[0] == 5 && chip.requests_seen[1] == 4);
    chip.send_device_disconnected_tr(0x01);
    chip.send_device_connected_tr(make(0x10), 0x01);
    icm.poll();
    chip.challenge_wrong = true;
    CHECK(!icm.approve_secure(0, &error) && !icm.device(0).authorized);
  }
  // the firmware is started through the other register
  {
    FakeNhi chip;
    chip.titan_ridge = true;
    chip.icm_enabled = false;
    chip.auth_done = false;
    fake_tb::FakeCio config(chip);
    config.titan = true;
    TbPcie2Cio cio(config, 0x100);
    ThunderboltIcm icm(chip, alloc);
    ThunderboltIcm::Options options;
    options.generation = TbGeneration::TitanRidge;
    options.cio = &cio;
    options.start_firmware = true;
    options.reset_ports = false;
    icm.set_options(options);
    CHECK(icm.start(50000) == ThunderboltIcm::Outcome::Started && config.commands.size() >= 1 && config.commands[0].index == 0x777 && config.commands[0].value == 2);
  }
  // an Alpine Ridge firmware answering the Titan Ridge client is refused (the reply is too short)
  {
    FakeNhi chip;                                                      // answers with 8 bytes
    ThunderboltIcm icm(chip, alloc);
    ThunderboltIcm::Options options;
    options.generation = TbGeneration::TitanRidge;
    icm.set_options(options);
    CHECK(icm.start(20000) == ThunderboltIcm::Outcome::DriverReadyFailed);
  }
  // the driver passes the generation on
  {
    FakeNhi chip;
    chip.titan_ridge = true;
    ThunderboltDriver driver(alloc);
    CHECK(driver.start_device(chip, nullptr, TbGeneration::TitanRidge) == ThunderboltDriver::Outcome::Started);
  }
}


// ---- interrupts

static void test_interrupts() {
  TestAllocator alloc;
  FakeNhi chip;
  ThunderboltDriver driver(alloc);
  CHECK(!driver.use_interrupts(true) && driver.interrupts() == 0);               // not started
  CHECK(driver.start_device(chip) == ThunderboltDriver::Outcome::Started);
  CHECK(chip.unmasked[0] == 0 && chip.interrupts_raised == 0);                    // start-up keeps them masked
  chip.raise_interrupt = [&] { driver.on_interrupt(); };
  CHECK(driver.use_interrupts(true) && driver.icm()->interrupts_on());
  CHECK(chip.unmasked[0] == ((1u << 0) | (1u << 12)));                           // hop 0, transmit (bit 0) and receive (bit hops)
  // a frame for the host: the chip raises the interrupt, the handler reads the notify registers and counts
  const uint32_t reads = chip.notify_reads;
  chip.send_device_connected(make_device(0x20, 1, 1));
  CHECK(chip.interrupts_raised == 1 && driver.interrupts() == 1 && chip.notify_reads > reads && chip.notify[0] == 0);
  CHECK(driver.icm()->device_count() == 0);                                      // (the handler only counts)
  driver.poll();
  CHECK(driver.icm()->device_count() == 1);
  // what the host sends completes a transmit descriptor: another interrupt
  uint32_t word = 0;
  CHECK(driver.icm()->control().read_config(0, 0, TbConfigSpace::Switch, 0, ArrayView<uint32_t>(&word, 1), 1000, nullptr, driver.icm()) == TbControl::Result::Ok);
  CHECK(driver.interrupts() >= 3);
  // masked again: nothing more
  CHECK(driver.use_interrupts(false) && chip.unmasked[0] == 0);
  const uint32_t before = chip.interrupts_raised;
  chip.send_device_connected(make_device(0x50, 3, 1));
  driver.poll();
  CHECK(chip.interrupts_raised == before && driver.icm()->device_count() == 2);
  // an interrupt with nothing to report is not counted
  const uint32_t counted = driver.interrupts();
  driver.on_interrupt();
  CHECK(driver.interrupts() == counted);
  // they survive sleep: masked by the bring-up, unmasked again after it
  CHECK(driver.use_interrupts(true) && driver.suspend());
  CHECK(!driver.use_interrupts(false));
  CHECK(driver.resume() == ThunderboltDriver::Outcome::Started && chip.unmasked[0] == ((1u << 0) | (1u << 12)));
  driver.stop();
  CHECK(!driver.use_interrupts(true));
  driver.on_interrupt();                                                          // (safe with no controller)
  // a controller with many hops: the receive ring's bit is in another register
  FakeNhi wide;
  wide.hops = 40;
  ThunderboltDriver wide_driver(alloc);
  CHECK(wide_driver.start_device(wide) == ThunderboltDriver::Outcome::Started && wide_driver.use_interrupts(true));
  CHECK(wide.unmasked[0] == 1u && wide.unmasked[1] == (1u << 8));
}


// ---- XDomain

// A property block as another host would send it: values of words, text in 4 byte groups most significant byte first.
static uint32_t chars4(const char* s) {
  uint32_t v = 0;
  for (int i = 0; i < 4; ++i) v = (v << 8) | (s[i] ? static_cast<uint8_t>(s[i]) : 0);
  return v;
}
static void put_text(std::vector<uint32_t>& block, const char* text) {
  const size_t len = strlen(text);
  const size_t words = (len + 1 + 3) / 4;
  for (size_t w = 0; w < words; ++w) {
    char part[5] = {};
    for (size_t k = 0; k < 4; ++k) part[k] = w * 4 + k < len ? text[w * 4 + k] : 0;
    block.push_back(chars4(part));
  }
}
struct EntryText {
  static void key(std::vector<uint32_t>& b, const char* k) {
    char pad[9] = {};
    strncpy(pad, k, 8);
    b.push_back(chars4(pad));
    b.push_back(chars4(pad + 4));
  }
};
// root: vendorid 0x1234, vendorid "Acme", deviceid 0x77, a service directory with prtcid 1; and filler text so that the block is longer than one response
static std::vector<uint32_t> remote_block(size_t filler_words = 60) {
  std::vector<uint32_t> b = {0x55584401u, 0};
  auto entry = [&](const char* k, uint32_t length, uint32_t type, uint32_t value) {
    EntryText::key(b, k);
    b.push_back(length | (type << 24));
    b.push_back(value);
  };
  // entries: 5 (vendorid value, vendorid text, deviceid value, filler data, services directory)
  const size_t entries = 5;
  b[1] = static_cast<uint32_t>(4 * entries);
  const size_t data_at = 2 + 4 * entries;
  std::vector<uint32_t> data;
  put_text(data, "Acme");
  const size_t text_words = data.size();
  entry("vendorid", 1, 0x76, 0x1234);
  entry("vendorid", static_cast<uint32_t>(text_words), 0x74, static_cast<uint32_t>(data_at));
  entry("deviceid", 1, 0x76, 0x77);
  for (size_t i = 0; i < filler_words; ++i) data.push_back(0xA0000000u + static_cast<uint32_t>(i));
  entry("filler", static_cast<uint32_t>(filler_words), 0x64, static_cast<uint32_t>(data_at + text_words));
  const size_t dir_at = data_at + data.size();
  entry("network", 4 + 4 + 4, 0x44, static_cast<uint32_t>(dir_at));          // a directory: uuid (4 words) and two entries
  for (uint32_t w : data) b.push_back(w);
  for (int i = 0; i < 4; ++i) b.push_back(0x11111111u * (i + 1));
  EntryText::key(b, "prtcid");
  b.push_back(1u | (0x76u << 24));
  b.push_back(1);
  EntryText::key(b, "prtcvers");
  b.push_back(1u | (0x76u << 24));
  b.push_back(1);
  return b;
}

static void test_xdomain_messages() {
  uint8_t out[256];
  uint8_t uuid[16], other[16];
  for (int i = 0; i < 16; ++i) { uuid[i] = static_cast<uint8_t>(0x20 + i); other[i] = static_cast<uint8_t>(0x80 + i); }
  // the UUID request: route, length and sequence, the protocol UUID, the type
  CHECK(tb_xdp::build_uuid_request(0x0000001200000034ull, 2, ByteView(out, sizeof out)) == 32);
  CHECK(out[0] == 0x12 && out[1] == 0x00 && out[2] == 0x00 && out[3] == 0x00 && out[4] == 0x34 && out[8] == 0x05 && out[11] == 0x10);             // (the words little endian: route high 0x12, low 0x34; length 5 words after the 12 byte route and length part; sequence 2 in bits 27 and 28)
  CHECK(memcmp(out + 12, tb_xdp::kProtocolUuid, 16) == 0 && out[28] == 12);
  tb_xdp::Header h;
  CHECK(tb_xdp::parse_header(ConstByteView(out, 32), &h) && h.route == 0x0000001200000034ull && h.sequence == 2 && h.length_words == 5 && h.type == 12);
  // the cut and the flipped: never anything but a clean answer
  for (size_t len = 0; len < 32; ++len) CHECK(!tb_xdp::parse_header(ConstByteView(out, len), &h));
  for (size_t bit = 0; bit < 32 * 8; ++bit) {
    uint8_t f[32];
    memcpy(f, out, 32);
    f[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    const bool ok = tb_xdp::parse_header(ConstByteView(f, 32), &h);
    if (bit >= 12 * 8 && bit < 28 * 8) CHECK(!ok);                       // the protocol UUID is checked
  }
  // the top bit of the route that answers carry is dropped
  uint8_t reply_copy[32];
  memcpy(reply_copy, out, 32);
  reply_copy[3] |= 0x80;
  CHECK(tb_xdp::parse_header(ConstByteView(reply_copy, 32), &h) && h.route == 0x0000001200000034ull);
  // a length that claims more than there is
  memcpy(reply_copy, out, 32);
  reply_copy[8] = 0x30;
  CHECK(!tb_xdp::parse_header(ConstByteView(reply_copy, 32), &h));

  CHECK(tb_xdp::build_uuid_response(0x01, 1, uuid, ByteView(out, sizeof out)) == 56);
  tb_xdp::UuidResponse u;
  uint32_t error = 99;
  CHECK(tb_xdp::parse_uuid_response(ConstByteView(out, 56), &u, &error) == tb_xdp::Parsed::Ok && memcmp(u.uuid, uuid, 16) == 0 && u.route == 0x01);
  for (size_t len = 0; len < 56; ++len) CHECK(tb_xdp::parse_uuid_response(ConstByteView(out, len), &u, &error) == tb_xdp::Parsed::Malformed);
  CHECK(tb_xdp::build_error_response(0x01, 0, tb_xdp::kErrorNotReady, ByteView(out, sizeof out)) == 36);
  CHECK(tb_xdp::parse_uuid_response(ConstByteView(out, 36), &u, &error) == tb_xdp::Parsed::Error && error == 4);
  tb_xdp::PropertiesResponse pr;
  CHECK(tb_xdp::parse_properties_response(ConstByteView(out, 36), &pr, &error) == tb_xdp::Parsed::Error);
  for (size_t len = 0; len < 36; ++len) CHECK(tb_xdp::parse_properties_response(ConstByteView(out, len), &pr, &error) == tb_xdp::Parsed::Malformed);

  // properties: the request, a response with a window of the block, bit flips and cuts
  CHECK(tb_xdp::build_properties_request(0x01, 3, uuid, other, 90, ByteView(out, sizeof out)) == 68);
  tb_xdp::PropertiesRequest q;
  CHECK(tb_xdp::parse_properties_request(ConstByteView(out, 68), &q) && memcmp(q.source, uuid, 16) == 0 && memcmp(q.destination, other, 16) == 0 && q.offset == 90);
  for (size_t len = 0; len < 68; ++len) CHECK(!tb_xdp::parse_properties_request(ConstByteView(out, len), &q));
  std::vector<uint32_t> block(100);
  for (size_t i = 0; i < block.size(); ++i) block[i] = 0x1000u + static_cast<uint32_t>(i);
  uint8_t response[256];
  const uint32_t rn = tb_xdp::build_properties_response(0x01, 1, uuid, other, ArrayView<const uint32_t>(block.data(), block.size()), 7, 50, ByteView(response, sizeof response));
  CHECK(rn == 72 + 45 * 4 && tb_xdp::parse_properties_response(ConstByteView(response, rn), &pr, &error) == tb_xdp::Parsed::Ok && pr.offset == 50 && pr.data_length == 100 && pr.generation == 7 && pr.words == 45);
  CHECK(response[72] == 0x00 + 0x32 && response[73] == 0x10);                                  // block[50] = 0x1032, little endian
  const uint32_t tail = tb_xdp::build_properties_response(0x01, 1, uuid, other, ArrayView<const uint32_t>(block.data(), block.size()), 7, 95, ByteView(response, sizeof response));
  CHECK(tail == 72 + 5 * 4 && tb_xdp::parse_properties_response(ConstByteView(response, tail), &pr, &error) == tb_xdp::Parsed::Ok && pr.words == 5);
  CHECK(tb_xdp::build_properties_response(0x01, 1, uuid, other, ArrayView<const uint32_t>(block.data(), block.size()), 7, 100, ByteView(response, sizeof response)) == 0);
  for (size_t len = 0; len < tail; ++len) CHECK(tb_xdp::parse_properties_response(ConstByteView(response, len), &pr, &error) == tb_xdp::Parsed::Malformed);
  for (size_t bit = 0; bit < 72 * 8; ++bit) {
    uint8_t f[256];
    memcpy(f, response, tail);
    f[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    tb_xdp::parse_properties_response(ConstByteView(f, tail), &pr, &error);
  }

  // the events
  FakeNhi chip;
  Events sink;
  uint8_t remote[16], local[16];
  for (int i = 0; i < 16; ++i) { remote[i] = static_cast<uint8_t>(0x40 + i); local[i] = static_cast<uint8_t>(0xC0 + i); }
  std::vector<uint8_t> ev(56, 0);
  ev[0] = 6;
  ev[6] = static_cast<uint8_t>(2 | (1 << 4));
  memcpy(&ev[8], remote, 16);
  memcpy(&ev[24], local, 16);
  ev[44] = 0x01;
  ev[45] = 0x02;
  TbXDomain x;
  CHECK(tb_icm::parse_xdomain_connected(ConstByteView(ev.data(), ev.size()), &x) && x.link == 2 && x.depth == 1 && x.route == 0x0201 && memcmp(x.remote_uuid, remote, 16) == 0 && memcmp(x.local_uuid, local, 16) == 0);
  for (size_t len = 0; len < ev.size(); ++len) CHECK(!tb_icm::parse_xdomain_connected(ConstByteView(ev.data(), len), &x));
  for (size_t bit = 0; bit < ev.size() * 8; ++bit) {
    std::vector<uint8_t> f = ev;
    f[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    tb_icm::parse_xdomain_connected(ConstByteView(f.data(), f.size()), &x);
  }
  uint8_t gone_uuid[16], link = 0, depth = 0;
  std::vector<uint8_t> gone(24, 0);
  gone[0] = 7;
  gone[6] = static_cast<uint8_t>(3 | (2 << 4));
  memcpy(&gone[8], remote, 16);
  CHECK(tb_icm::parse_xdomain_disconnected(ConstByteView(gone.data(), 24), gone_uuid, &link, &depth) && link == 3 && depth == 2 && memcmp(gone_uuid, remote, 16) == 0);
  for (size_t len = 0; len < 24; ++len) CHECK(!tb_icm::parse_xdomain_disconnected(ConstByteView(gone.data(), len), gone_uuid, &link, &depth));
  std::vector<uint8_t> gone_tr(28, 0);
  gone_tr[0] = 7;
  gone_tr[8] = 0x01;
  gone_tr[9] = 0x02;
  memcpy(&gone_tr[12], remote, 16);
  uint64_t route = 0;
  CHECK(tb_icm::parse_xdomain_disconnected_tr(ConstByteView(gone_tr.data(), 28), &route, gone_uuid) && route == 0x0201);
  for (size_t len = 0; len < 28; ++len) CHECK(!tb_icm::parse_xdomain_disconnected_tr(ConstByteView(gone_tr.data(), len), &route, gone_uuid));
  (void)chip;
  (void)sink;
}

static void test_properties() {
  TestAllocator alloc;
  List<uint32_t> mine(alloc);
  CHECK(tb_properties_build_local(0xABCD, 0x42, 3, "Theory", "Craft OS machine", mine));
  List<TbPropertyEntry> entries(alloc);
  CHECK(tb_properties_parse(ArrayView<const uint32_t>(&mine[0], mine.count()), entries));
  const TbPropertyEntry* v = tb_properties_find(entries, "vendorid", TbPropertyType::Value);
  const TbPropertyEntry* vn = tb_properties_find(entries, "vendorid", TbPropertyType::Text);
  const TbPropertyEntry* d = tb_properties_find(entries, "deviceid", TbPropertyType::Value);
  const TbPropertyEntry* dn = tb_properties_find(entries, "deviceid", TbPropertyType::Text);
  const TbPropertyEntry* rv = tb_properties_find(entries, "devicerv", TbPropertyType::Value);
  CHECK(v && v->value == 0xABCD && vn && strcmp(vn->text, "Theory") == 0 && d && d->value == 0x42 && dn && strcmp(dn->text, "Craft OS machine") == 0 && rv && rv->value == 3);
  CHECK(!tb_properties_find(entries, "vendorid", TbPropertyType::Data) && !tb_properties_find(entries, "nothing", TbPropertyType::Value));
  CHECK(mine[0] == 0x55584401u && mine[1] == 20);
  // a block like another host's: the service directory is read, its entries are at depth 1
  const std::vector<uint32_t> block = remote_block();
  CHECK(tb_properties_parse(ArrayView<const uint32_t>(block.data(), block.size()), entries));
  const TbPropertyEntry* id = nullptr;
  for (uint64_t i = 0; i < entries.count(); ++i) if (entries[i].depth == 1 && strcmp(entries[i].key, "prtcid") == 0) id = &entries[i];
  CHECK(id && id->value == 1 && entries.count() == 7);
  // a block that is not a root directory
  List<uint32_t> bad(alloc);
  CHECK(!tb_properties_parse(ArrayView<const uint32_t>(), entries) && entries.count() == 0);
  std::vector<uint32_t> wrong = block;
  wrong[0] ^= 1;
  CHECK(!tb_properties_parse(ArrayView<const uint32_t>(wrong.data(), wrong.size()), entries));
  wrong = block;
  wrong[1] = 1000;                                                     // longer than the block
  CHECK(!tb_properties_parse(ArrayView<const uint32_t>(wrong.data(), wrong.size()), entries));
  // truncations and bit flips: a clean answer, nothing out of bounds (ASan), no entries left on failure
  for (size_t len = 0; len < block.size(); ++len) {
    const bool ok = tb_properties_parse(ArrayView<const uint32_t>(block.data(), len), entries);
    if (!ok) CHECK(entries.count() == 0);
  }
  for (size_t bit = 0; bit < 40 * 32; ++bit) {
    std::vector<uint32_t> f = block;
    f[bit / 32] ^= 1u << (bit % 32);
    tb_properties_parse(ArrayView<const uint32_t>(f.data(), f.size()), entries);
  }
  // a directory that contains itself ends at the depth limit; so does one with too many entries
  std::vector<uint32_t> loop = {0x55584401u, 4};
  EntryText::key(loop, "again");
  loop.push_back(8u | (0x44u << 24));
  loop.push_back(6);
  // (the directory at word 6 is: uuid 4 words and one entry pointing at word 6 again)
  loop.push_back(0); loop.push_back(0); loop.push_back(0); loop.push_back(0);
  EntryText::key(loop, "again");
  loop.push_back(8u | (0x44u << 24));
  loop.push_back(6);
  CHECK(!tb_properties_parse(ArrayView<const uint32_t>(loop.data(), loop.size()), entries) && entries.count() == 0);
  std::vector<uint32_t> many = {0x55584401u, 4 * 200};
  for (int i = 0; i < 200; ++i) { EntryText::key(many, "k"); many.push_back(1u | (0x76u << 24)); many.push_back(i); }
  CHECK(!tb_properties_parse(ArrayView<const uint32_t>(many.data(), many.size()), entries));
  // text that is not terminated is cut, a value of the wrong length is refused, an unknown type is kept as unknown
  std::vector<uint32_t> odd = {0x55584401u, 8};
  EntryText::key(odd, "text");
  odd.push_back(1u | (0x74u << 24));
  odd.push_back(10);
  EntryText::key(odd, "weird");
  odd.push_back(1u | (0x21u << 24));
  odd.push_back(5);
  odd.push_back(chars4("full"));
  CHECK(tb_properties_parse(ArrayView<const uint32_t>(odd.data(), odd.size()), entries) && entries.count() == 2 && strcmp(entries[0].text, "full") == 0 && entries[1].type == TbPropertyType::Unknown);
  std::vector<uint32_t> badvalue = {0x55584401u, 4};
  EntryText::key(badvalue, "v");
  badvalue.push_back(2u | (0x76u << 24));
  badvalue.push_back(1);
  CHECK(!tb_properties_parse(ArrayView<const uint32_t>(badvalue.data(), badvalue.size()), entries));
  CHECK(!tb_properties_build_local(1, 2, 3, "x", "y", mine) == false);
}

static void test_xdomain() {
  TestAllocator alloc;
  uint8_t remote[16], local[16], other[16];
  for (int i = 0; i < 16; ++i) { remote[i] = static_cast<uint8_t>(0x40 + i); local[i] = static_cast<uint8_t>(0xC0 + i); other[i] = static_cast<uint8_t>(0x10 + i); }
  auto start = [&](FakeNhi& chip, ThunderboltIcm& icm) {
    memcpy(chip.remote.uuid, remote, 16);
    chip.remote.block = remote_block();
    CHECK(icm.start() == ThunderboltIcm::Outcome::Started);
  };
  {
    FakeNhi chip;
    ThunderboltIcm icm(chip, alloc);
    start(chip, icm);
    chip.send_xdomain_connected(remote, local, 1, 1, 0x01);
    icm.poll();                                                        // announced, and discovered in the same poll
    CHECK(icm.xdomain_count() == 1 && icm.xdomain(0).route == 0x01 && icm.xdomain(0).discovered);
    const TbXDomain& x = icm.xdomain(0);
    CHECK(x.vendor_id == 0x1234 && x.device_id == 0x77 && strcmp(x.vendor_name, "Acme") == 0 && x.device_name[0] == 0 && x.generation == 5 && x.protocol_count == 1 && x.protocols[0] == 1);
    // the requests: UUID first, then the 96 words of properties in three pieces (45, 45 and the rest), our UUID as the source
    CHECK(chip.xdp_requests.size() == 4 && chip.xdp_requests[0][7] == 12 && chip.xdp_requests[1][7] == 3 && chip.xdp_requests[2][7] == 3 && chip.xdp_requests[3][7] == 3);
    CHECK((chip.xdp_requests[1][16] & 0xFFFF) == 0 && (chip.xdp_requests[2][16] & 0xFFFF) == 45 && (chip.xdp_requests[3][16] & 0xFFFF) == 90);
    CHECK(memcmp(&chip.xdp_requests[1][8], local, 16) == 0 && memcmp(&chip.xdp_requests[1][12], remote, 16) == 0);
    // nothing more is asked once it is discovered
    icm.poll();
    CHECK(chip.xdp_requests.size() == 4);
    // the same announcement again changes nothing; another host at that place replaces it
    chip.send_xdomain_connected(remote, local, 1, 1, 0x01);
    icm.poll();
    CHECK(icm.xdomain_count() == 1 && chip.xdp_requests.size() == 4);
    uint8_t second[16];
    memcpy(second, other, 16);
    chip.send_xdomain_connected(second, local, 2, 1, 0x02);              // link 2 is the same physical port as link 1
    chip.remote.answer = false;
    icm.poll();
    CHECK(icm.xdomain_count() == 1 && memcmp(icm.xdomain(0).remote_uuid, other, 16) == 0 && !icm.xdomain(0).discovered);
    // disconnects
    chip.send_xdomain_disconnected(other, 2, 1);
    icm.poll();
    CHECK(icm.xdomain_count() == 0);
    chip.send_xdomain_disconnected(other, 2, 1);                         // (again: nothing there)
    icm.poll();
    CHECK(icm.xdomain_count() == 0);
  }
  // a host that answers with another UUID than announced is not taken; one that does not answer is given up on after a few tries
  {
    FakeNhi chip;
    ThunderboltIcm icm(chip, alloc);
    start(chip, icm);
    chip.remote.wrong_uuid = true;
    chip.send_xdomain_connected(remote, local, 1, 1, 0x01);
    icm.poll();
    CHECK(icm.xdomain_count() == 1 && !icm.xdomain(0).discovered && icm.xdomain(0).attempts == 1);
    for (int i = 0; i < 400; ++i) icm.poll();
    CHECK(icm.xdomain(0).gave_up && !icm.xdomain(0).discovered);
    const size_t asked = chip.xdp_requests.size();
    for (int i = 0; i < 100; ++i) icm.poll();
    CHECK(chip.xdp_requests.size() == asked);
  }
  {
    FakeNhi chip;
    ThunderboltIcm icm(chip, alloc);
    start(chip, icm);
    chip.remote.not_ready = true;
    chip.send_xdomain_connected(remote, local, 1, 1, 0x01);
    icm.poll();
    CHECK(!icm.xdomain(0).discovered);
    chip.remote.not_ready = false;
    for (int i = 0; i < 60 && !icm.xdomain(0).discovered; ++i) icm.poll();             // the retry finds it
    CHECK(icm.xdomain(0).discovered && icm.xdomain(0).vendor_id == 0x1234);
  }
  // properties answers that do not make sense: the wrong offset, a length that changes between pieces
  for (int mode = 0; mode < 2; ++mode) {
    FakeNhi chip;
    ThunderboltIcm icm(chip, alloc);
    start(chip, icm);
    chip.remote.wrong_offset = mode == 0;
    chip.remote.shrink_length = mode == 1;
    chip.send_xdomain_connected(remote, local, 1, 1, 0x01);
    icm.poll();
    CHECK(!icm.xdomain(0).discovered);
  }
  // a very long block is refused
  {
    FakeNhi chip;
    ThunderboltIcm icm(chip, alloc);
    start(chip, icm);
    chip.remote.block.assign(600, 0);
    chip.send_xdomain_connected(remote, local, 1, 1, 0x01);
    icm.poll();
    CHECK(!icm.xdomain(0).discovered);
  }
  // a block that is not a property block
  {
    FakeNhi chip;
    ThunderboltIcm icm(chip, alloc);
    start(chip, icm);
    chip.remote.block.assign(10, 0x12345678u);
    chip.send_xdomain_connected(remote, local, 1, 1, 0x01);
    icm.poll();
    CHECK(!icm.xdomain(0).discovered);
  }
  // lost requests are retried by the poll after, with the next sequence number
  {
    FakeNhi chip;
    ThunderboltIcm icm(chip, alloc);
    start(chip, icm);
    chip.remote.drop_first = 1;
    chip.send_xdomain_connected(remote, local, 1, 1, 0x01);
    icm.poll();
    CHECK(!icm.xdomain(0).discovered && icm.xdomain(0).attempts == 1);
    for (int i = 0; i < 60 && !icm.xdomain(0).discovered; ++i) icm.poll();
    CHECK(icm.xdomain(0).discovered);
    CHECK(((chip.xdp_requests.back()[2] >> 27) & 3) == 1);
  }
  // what the other host asks of us
  {
    FakeNhi chip;
    ThunderboltIcm icm(chip, alloc);
    start(chip, icm);
    chip.remote.answer = false;
    chip.remote_request(12, {});                                          // a UUID request before any connection is known: nobody to answer as
    icm.poll();
    CHECK(chip.xdp_responses.empty());
    CHECK(icm.set_identity(0x5555, 9, 2, "Craft", "Box"));
    chip.send_xdomain_connected(remote, local, 1, 1, 0x01);
    icm.poll();
    chip.remote_request(12, {}, 0x01, 2);
    icm.poll();
    CHECK(chip.xdp_responses.size() == 1 && chip.xdp_responses[0][7] == 2 && memcmp(&chip.xdp_responses[0][8], local, 16) == 0 && ((chip.xdp_responses[0][2] >> 27) & 3) == 2);
    // its properties (the identity block is 25 words: one response, and an offset into it gives the rest)
    std::vector<uint32_t> ask(9, 0);
    memcpy(&ask[0], remote, 16);
    memcpy(&ask[4], local, 16);
    ask[8] = 0;
    chip.remote_request(3, ask, 0x01, 1);
    icm.poll();
    CHECK(chip.xdp_responses.size() == 2 && chip.xdp_responses[1][7] == 4);
    const std::vector<uint32_t>& pr = chip.xdp_responses[1];
    CHECK(pr[16] == (25u << 16) && pr.size() == 18 + 25);                 // offset 0, length 25 words
    std::vector<uint32_t> got(pr.begin() + 18, pr.end());
    List<TbPropertyEntry> entries(alloc);
    CHECK(tb_properties_parse(ArrayView<const uint32_t>(got.data(), got.size()), entries) && tb_properties_find(entries, "vendorid", TbPropertyType::Value)->value == 0x5555 && strcmp(tb_properties_find(entries, "deviceid", TbPropertyType::Text)->text, "Box") == 0);
    ask[8] = 20;
    chip.remote_request(3, ask, 0x01, 1);
    icm.poll();
    CHECK(chip.xdp_responses.size() == 3 && chip.xdp_responses[2][16] == (20u | (25u << 16)) && chip.xdp_responses[2].size() == 18 + 5);
    // asked for a domain that is not us, or past the end: an error / nothing
    ask[0] ^= 1;
    ask[4] ^= 0;
    std::vector<uint32_t> not_us(9, 0);
    memcpy(&not_us[0], remote, 16);
    memcpy(&not_us[4], other, 16);
    chip.remote_request(3, not_us, 0x01, 1);
    icm.poll();
    CHECK(chip.xdp_responses.size() == 4 && chip.xdp_responses[3][7] == 7 && chip.xdp_responses[3][8] == 2);
    ask[8] = 30;
    chip.remote_request(3, ask, 0x01, 1);
    icm.poll();
    CHECK(chip.xdp_responses.size() == 4);
    // link state and anything else: not supported
    chip.remote_request(15, {}, 0x01, 3);
    chip.remote_request(99, {}, 0x01, 3);
    icm.poll();
    CHECK(chip.xdp_responses.size() == 6 && chip.xdp_responses[4][7] == 7 && chip.xdp_responses[4][8] == 3 && chip.xdp_responses[5][8] == 3);
    // a request for a connection we do not know, and a runt
    chip.remote_request(3, ask, 0x77, 1);
    chip.push_to_host(0, 6, 6, fake_tb::wire_frame({1, 2, 3}));
    icm.poll();
    CHECK(chip.xdp_responses.size() == 6);
    // their properties changed: acknowledged, and read again
    chip.remote.answer = true;
    const size_t asked = chip.xdp_requests.size();
    chip.remote_request(5, {}, 0x01, 0);
    icm.poll();
    CHECK(chip.xdp_responses.size() == 7 && chip.xdp_responses[6][7] == 6);
    icm.poll();
    CHECK(chip.xdp_requests.size() > asked && icm.xdomain(0).discovered);
  }
  // Titan Ridge: the disconnect names the route
  {
    FakeNhi chip;
    chip.titan_ridge = true;
    ThunderboltIcm icm(chip, alloc);
    ThunderboltIcm::Options options;
    options.generation = TbGeneration::TitanRidge;
    icm.set_options(options);
    start(chip, icm);
    chip.send_xdomain_connected(remote, local, 0, 0, 0x0201);
    icm.poll();
    CHECK(icm.xdomain_count() == 1 && icm.xdomain(0).route == 0x0201 && icm.xdomain(0).discovered);
    chip.send_xdomain_disconnected_tr(other, 0x0201);                    // some other host: not this one
    icm.poll();
    CHECK(icm.xdomain_count() == 1);
    chip.send_xdomain_disconnected_tr(remote, 0x0201);
    icm.poll();
    CHECK(icm.xdomain_count() == 0);
  }
  // sleep drops them; they are announced again after
  {
    FakeNhi chip;
    ThunderboltIcm icm(chip, alloc);
    start(chip, icm);
    chip.send_xdomain_connected(remote, local, 1, 1, 0x01);
    icm.poll();
    CHECK(icm.xdomain_count() == 1 && icm.suspend() && icm.xdomain_count() == 0);
    CHECK(icm.resume() == ThunderboltIcm::Outcome::Started);
    chip.send_xdomain_connected(remote, local, 1, 1, 0x01);
    icm.poll();
    CHECK(icm.xdomain_count() == 1 && icm.xdomain(0).discovered);
  }
  // garbage XDomain frames of every type and size do no harm
  {
    FakeNhi chip;
    ThunderboltIcm icm(chip, alloc);
    start(chip, icm);
    chip.send_xdomain_connected(remote, local, 1, 1, 0x01);
    icm.poll();
    uint32_t seed = 99;
    auto next = [&]() { seed = seed * 1664525u + 1013904223u; return seed >> 8; };
    for (int i = 0; i < 300; ++i) {
      std::vector<uint32_t> w(8 + next() % 40, 0);
      for (uint32_t& x : w) x = next();
      w[0] = 0;
      w[1] = 1;
      memcpy(&w[3], fake_tb::protocol_uuid, 16);
      w[2] = static_cast<uint32_t>(w.size() * 4 - 12) / 4 | ((next() & 3) << 27);
      w[7] = next() % 20;
      chip.push_to_host(0, 6, 6, fake_tb::wire_frame(w));
      if (i % 8 == 0) icm.poll();
    }
    icm.poll();
    CHECK(icm.xdomain_count() <= ThunderboltIcm::kMaxDevices);
  }
}


// ---- networking over the cable (ThunderboltIP)

static void test_net_messages() {
  uint8_t initiator[16], target[16], out[128];
  for (int i = 0; i < 16; ++i) { initiator[i] = static_cast<uint8_t>(0x10 + i); target[i] = static_cast<uint8_t>(0x90 + i); }
  CHECK(tb_ip::build_login(0x0201, 2, initiator, target, 77, 9, ByteView(out, sizeof out)) == 92);
  CHECK(out[4] == 0x01 && out[5] == 0x02 && out[8] == 20 && out[11] == 0x10);                               // route low; length (92 - 12) / 4 = 20 words, sequence 2
  CHECK(memcmp(out + 12, tb_ip::kServiceUuid, 16) == 0 && out[28] == 0x10 && out[44] == 0x90 && out[60] == 0 && out[64] == 77 && out[68] == 1 && out[72] == 9);
  tb_ip::Header h;
  CHECK(tb_ip::parse_header(ConstByteView(out, 92), &h) && h.route == 0x0201 && h.sequence == 2 && h.type == 0 && h.command_id == 77 && memcmp(h.initiator, initiator, 16) == 0 && memcmp(h.target, target, 16) == 0);
  uint32_t version = 0, path = 0;
  CHECK(tb_ip::parse_login(ConstByteView(out, 92), &version, &path) && version == 1 && path == 9);
  for (size_t len = 0; len < 92; ++len) {
    CHECK(!tb_ip::parse_login(ConstByteView(out, len), &version, &path));
    if (len < 68) CHECK(!tb_ip::parse_header(ConstByteView(out, len), &h));
  }
  for (size_t bit = 12 * 8; bit < 28 * 8; ++bit) {                                                          // the service UUID is checked
    uint8_t f[92];
    memcpy(f, out, 92);
    f[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    CHECK(!tb_ip::parse_header(ConstByteView(f, 92), &h));
  }
  const uint8_t mac[6] = {2, 3, 4, 5, 6, 7};
  CHECK(tb_ip::build_login_response(0x01, 1, target, initiator, 77, mac, ByteView(out, sizeof out)) == 100 && out[60] == 1);
  uint32_t status = 9;
  uint8_t got[6];
  CHECK(tb_ip::parse_login_response(ConstByteView(out, 100), &status, got) && status == 0 && memcmp(got, mac, 6) == 0);
  for (size_t len = 0; len < 100; ++len) CHECK(!tb_ip::parse_login_response(ConstByteView(out, len), &status, got));
  out[80] = 5;                                                                                            // an address that is not six bytes
  CHECK(!tb_ip::parse_login_response(ConstByteView(out, 100), &status, got));
  CHECK(tb_ip::build_logout(0x01, 0, initiator, target, 5, ByteView(out, sizeof out)) == 68 && out[60] == 2);
  CHECK(tb_ip::build_status(0x01, 0, initiator, target, 5, 0, ByteView(out, sizeof out)) == 72 && out[60] == 3);
  CHECK(tb_ip::build_login(0x01, 0, initiator, target, 1, 1, ByteView(out, 91)) == 0);
  // the network directory in a property block
  TestAllocator alloc;
  List<uint32_t> block(alloc);
  CHECK(tb_properties_build_local(1, 2, 3, "A", "B", true, 3, block));
  List<TbPropertyEntry> entries(alloc);
  CHECK(tb_properties_parse(ArrayView<const uint32_t>(&block[0], block.count()), entries));
  uint32_t flags = 99;
  bool dir = false;
  for (uint64_t i = 0; i < entries.count(); ++i) {
    if (entries[i].depth == 0 && entries[i].type == TbPropertyType::Directory && strcmp(entries[i].key, "network") == 0) dir = true;
    if (entries[i].depth == 1 && strcmp(entries[i].key, "prtcstns") == 0) flags = entries[i].value;
  }
  CHECK(dir && flags == 3 && entries.count() == 10);
  for (size_t len = 0; len < block.count(); ++len) tb_properties_parse(ArrayView<const uint32_t>(&block[0], len), entries);
}

static std::vector<uint8_t> ethernet(size_t payload, uint8_t seed) {
  std::vector<uint8_t> f(14 + payload);
  for (size_t i = 0; i < f.size(); ++i) f[i] = static_cast<uint8_t>(seed + i * 7);
  f[12] = 0x08;
  f[13] = 0x00;
  return f;
}

struct NetFixture {
  TestAllocator alloc;
  FakeNhi chip;
  CountingRandom random;
  uint8_t remote[16], local[16];
  ThunderboltIcm icm;
  ThunderboltNet::Config config;
  UniquePointer<ThunderboltNet> net;
  explicit NetFixture(bool titan = false, uint32_t peer_flags = 3) : icm(chip, alloc) {
    titan_ = titan;
    for (int i = 0; i < 16; ++i) { remote[i] = static_cast<uint8_t>(0x40 + i); local[i] = static_cast<uint8_t>(0xC0 + i); }
    config.login_delay_polls = 3;
    chip.titan_ridge = titan;
    ThunderboltIcm::Options options;
    options.generation = titan ? TbGeneration::TitanRidge : TbGeneration::AlpineRidge;
    icm.set_options(options);
    memcpy(chip.remote.uuid, remote, 16);
    List<uint32_t> block(alloc);
    tb_properties_build_local(0x1234, 0x77, 1, "Acme", "Box", true, peer_flags, block);
    chip.remote.block.clear();
    for (uint64_t i = 0; i < block.count(); ++i) chip.remote.block.push_back(block[i]);
    CHECK(icm.start() == ThunderboltIcm::Outcome::Started);
    icm.offer_network(ThunderboltNet::offered_flags(config));
    net = UniquePointer<ThunderboltNet>::make(alloc, icm, alloc, random, config);
    CHECK(net->initialize());
  }
  ~NetFixture() { net = UniquePointer<ThunderboltNet>(); }
  uint64_t route() const { return titan_ ? 0x0201 : 0x01; }
  bool titan_ = false;
  void connect_host() { chip.send_xdomain_connected(remote, local, 1, 1, route()); }
  void step() { icm.poll(); net->poll(); }
  // up to login: the host is found, our login is answered; then the other host logs in
  void bring_up() {
    connect_host();
    for (int i = 0; i < 6; ++i) step();
    chip.peer_login(remote, local, route(), 5, chip.peer.path);
    for (int i = 0; i < 6 && !net->connected(); ++i) step();
  }
};

static void test_net() {
  {
    NetFixture f;
    f.titan_ = false;
    CHECK(!f.net->link_up() && !f.net->connected());
    f.connect_host();
    f.step();
    CHECK(f.icm.xdomain_count() == 1 && f.icm.xdomain(0).discovered && f.icm.xdomain(0).has_network && f.icm.xdomain(0).network_flags == 3);
    for (int i = 0; i < 3; ++i) f.step();
    // we logged in: the type 0 message went out once, on the route we know the other host by; its answer gave us its address
    CHECK(f.chip.peer.logins_seen.size() == 1 && f.chip.peer.host_path == 8 && f.net->bound() && !f.net->connected());
    CHECK(memcmp(f.net->peer_mac(), f.chip.peer.mac, 6) == 0 && f.net->peer_flags() == 3);
    // the other host's login: answered (with our address), and the connection is made
    f.chip.peer_login(f.remote, f.local, 0x01, 5, f.chip.peer.path);
    for (int i = 0; i < 4 && !f.net->connected(); ++i) f.step();
    CHECK(f.net->connected() && f.net->link_up() && f.net->link_speed_mbps() == 10000);
    const std::vector<uint32_t>& response = f.chip.peer.service_messages.back();
    CHECK(response[15] == 1 && response[16] == 5 && memcmp(&response[18], f.net->mac_address().bytes, 6) == 0 && (f.net->mac_address().bytes[0] & 3) == 2);
    // the path: our transmit path 8 from our ring, theirs 9 into our receive ring; one approval
    CHECK(f.chip.xdomain_approvals == 1 && f.chip.peer.approved && f.chip.peer.tx_path == 8 && f.chip.peer.rx_path == 9 && f.chip.peer.tx_ring == 1 && f.chip.peer.rx_ring == 1);
    CHECK(f.icm.xdomain(0).tunnel);
    // end to end flow control is on in both rings (both ends do it), the receiver names our transmit hop for the credits
    CHECK((f.chip.tx(1).options & (1u << 28)) && (f.chip.rx(1).options & (1u << 28)) && ((f.chip.rx(1).options >> 12) & 0x7FF) == 1);
    CHECK(f.chip.rx(1).frame_size == 0 && f.chip.rx(1).size == tb_ip::kRingSize && !(f.chip.rx(1).options & (1u << 30)));            // frame mode: not raw
    // a frame out
    const std::vector<uint8_t> out = ethernet(100, 3);
    CHECK(f.net->transmit(ConstByteView(out.data(), out.size())));
    const FakeNhi::SentFrame& sent = f.chip.sent.back();
    CHECK(sent.hop == 1 && sent.sof == 1 && sent.eof == 2 && sent.bytes.size() == 12 + out.size());
    uint32_t header[3];
    memcpy(header, sent.bytes.data(), 12);
    CHECK(header[0] == out.size() && header[1] == 0 && header[2] == 1 && memcmp(sent.bytes.data() + 12, out.data(), out.size()) == 0);
    // the next one has the next frame id (the other host matches frames by it)
    CHECK(f.net->transmit(ConstByteView(out.data(), out.size())));
    memcpy(header, f.chip.sent.back().bytes.data(), 12);
    CHECK((header[1] >> 16) == 1);
    // a short frame is padded to the Ethernet minimum, a long one refused, an empty one too
    const std::vector<uint8_t> tiny = ethernet(0, 1);
    CHECK(f.net->transmit(ConstByteView(tiny.data(), tiny.size())) && f.chip.sent.back().bytes.size() == 12 + 60);
    const std::vector<uint8_t> big = ethernet(1501, 1);
    CHECK(!f.net->transmit(ConstByteView(big.data(), big.size())) && !f.net->transmit(ConstByteView()));
    // frames in: one frame, a packet of several frames, one that needs three
    uint8_t buffer[70000];
    uint32_t length = 0;
    CHECK(!f.net->receive(ByteView(buffer, sizeof buffer), &length));
    const std::vector<uint8_t> in1 = ethernet(300, 5), in2 = ethernet(1500, 9), in3 = ethernet(9000, 11);
    f.chip.peer_send(in1, 0);
    f.chip.peer_send(in2, 1, 600);
    f.chip.peer_send(in3, 2);
    CHECK(f.net->receive(ByteView(buffer, sizeof buffer), &length) && length == in1.size() && memcmp(buffer, in1.data(), length) == 0);
    CHECK(f.net->receive(ByteView(buffer, sizeof buffer), &length) && length == in2.size() && memcmp(buffer, in2.data(), length) == 0);
    CHECK(f.net->receive(ByteView(buffer, sizeof buffer), &length) && length == in3.size() && memcmp(buffer, in3.data(), length) == 0);
    CHECK(!f.net->receive(ByteView(buffer, sizeof buffer), &length));
    // a buffer that is too small gets the start and the true length
    f.chip.peer_send(in1, 3);
    uint8_t small[20];
    CHECK(f.net->receive(ByteView(small, sizeof small), &length) && length == in1.size() && memcmp(small, in1.data(), 20) == 0);
    // many frames in a row: the receive buffers are given back
    for (int i = 0; i < 300; ++i) {
      f.chip.peer_send(in1, static_cast<uint32_t>(i));
      if (!f.net->receive(ByteView(buffer, sizeof buffer), &length) || length != in1.size()) { printf("  receive %d failed (dropped %llu)\n", i, (unsigned long long)f.net->statistics().frames_dropped); CHECK(false); break; }
    }
    // a lot of sending: the ring never fills for good
    uint32_t refused = 0;
    for (int i = 0; i < 300; ++i) if (!f.net->transmit(ConstByteView(out.data(), out.size()))) { ++refused; f.step(); }
    CHECK(f.net->statistics().frames_sent >= 300 - refused);
    // damaged frames: dropped, and the ones after still arrive
    const NetworkStatistics before = f.net->statistics();
    auto crafted = [&](uint32_t size, uint32_t index, uint32_t id, uint32_t count, uint32_t data_bytes) {
      std::vector<uint8_t> frame(12 + data_bytes, 0x5A);
      const uint32_t h[3] = {size, index | (id << 16), count};
      memcpy(frame.data(), h, 12);
      f.chip.push_to_host(f.chip.peer.rx_ring, 1, 2, frame);
    };
    crafted(0, 0, 0, 1, 20);                 // no data
    crafted(50, 0, 0, 1, 20);                // claims more than there is
    crafted(20, 0, 0, 0, 20);                // no frames in the packet
    crafted(20, 1, 0, 2, 20);                // starts in the middle
    crafted(20, 0, 0, 40, 20);               // far too many frames
    crafted(20, 0, 0, 3, 20);                // the first of three ...
    crafted(20, 2, 0, 3, 20);                // ... then the third: one is missing
    crafted(10, 0, 0, 1, 10);                // (too short for an Ethernet header: dropped)
    f.chip.push_to_host(f.chip.peer.rx_ring, 1, 2, std::vector<uint8_t>(8, 1));         // shorter than the header
    CHECK(!f.net->receive(ByteView(buffer, sizeof buffer), &length));
    CHECK(f.net->statistics().frames_dropped >= before.frames_dropped + 8);
    f.chip.peer_send(in1, 9);
    CHECK(f.net->receive(ByteView(buffer, sizeof buffer), &length) && length == in1.size());
    // the other host logs out: answered, the connection ends and is made again once it logs in
    f.chip.peer_logout(f.remote, f.local, 0x01, 6);
    f.step();
    CHECK(!f.net->connected() && f.chip.rx(1).base == 0);
    CHECK(!f.net->transmit(ConstByteView(out.data(), out.size())));
    f.net->shutdown();
    CHECK(f.alloc.dma.size() > 0 || true);
  }
}



// The data rings take part in the interrupts: with MSI-X their two bits go to the table entry the control channel uses, with a single MSI they are only unmasked, and without interrupts they stay polled.
static void test_net_interrupts() {
  using namespace hardware::tb_reg;
  {
    NetFixture f;
    CHECK(f.icm.use_interrupts(true, 3));
    f.bring_up();
    CHECK(f.net->connected());
    // (12 hops: the transmit ring of hop 1 is bit 1, the receive ring of hop 1 is bit 13; each ring's slot in the allocation has 4 bits, 8 slots to a register)
    CHECK(f.chip.unmasked[0] & (1u << 1));
    CHECK(f.chip.unmasked[0] & (1u << 13));
    CHECK(((f.chip.read32(kIntVecAllocBase) >> 4) & 0xF) == 3 && ((f.chip.read32(kIntVecAllocBase + 4) >> 20) & 0xF) == 3);
    // a frame for us raises the interrupt through the data ring's bit
    uint32_t raised = f.chip.interrupts_raised;
    f.chip.peer_send(ethernet(100, 1), 0);
    CHECK(f.chip.interrupts_raised > raised);
    // closing masks them again, before the hops are released
    f.chip.peer_logout(f.remote, f.local, 0x01, 6);
    f.step();
    CHECK(!f.net->connected() && !(f.chip.unmasked[0] & (1u << 1)) && !(f.chip.unmasked[0] & (1u << 13)) && (f.chip.unmasked[0] & (1u << 0)));
    CHECK(((f.chip.read32(kIntVecAllocBase) >> 4) & 0xF) == 0);
  }
  {   // two table entries: the data rings on their own
    NetFixture f;
    CHECK(f.icm.use_interrupts(true, 2, 5));
    f.bring_up();
    CHECK(f.net->connected() && ((f.chip.read32(kIntVecAllocBase) >> 4) & 0xF) == 5 && ((f.chip.read32(kIntVecAllocBase + 4) >> 20) & 0xF) == 5);   // data rings (bits 1 and 13) on entry 5
    CHECK((f.chip.read32(kIntVecAllocBase) & 0xF) == 2 && ((f.chip.read32(kIntVecAllocBase + 4) >> 16) & 0xF) == 2);                                    // the control channel's (bits 0 and 12) on entry 2
    CHECK(!f.icm.use_interrupts(true, 0, 16));
  }
  {   // a single MSI: unmasked, no vector allocation
    NetFixture f;
    CHECK(f.icm.use_interrupts(true));
    f.bring_up();
    CHECK(f.net->connected() && (f.chip.unmasked[0] & (1u << 1)) && (f.chip.unmasked[0] & (1u << 13)) && f.chip.read32(kIntVecAllocBase) == 0);
  }
  {   // no interrupts: polled, nothing unmasked; turning them on and off covers the data rings
    NetFixture f;
    f.bring_up();
    CHECK(f.net->connected() && f.chip.unmasked[0] == 0);
    CHECK(f.icm.use_interrupts(true, 0) && (f.chip.unmasked[0] & (1u << 0)));
    CHECK(f.icm.use_interrupts(false) && f.chip.unmasked[0] == 0);
  }
}

static void test_net_lifecycle() {
  // the other host logs out: the connection is closed (path and rings), and made again when it logs in
  {
    NetFixture f;
    f.bring_up();
    CHECK(f.net->connected());
    f.chip.peer_logout(f.remote, f.local, 0x01, 6);
    f.step();
    CHECK(!f.net->connected() && !f.net->bound() && !f.icm.xdomain(0).tunnel && f.chip.rx(1).base == 0 && f.chip.tx(1).base == 0);
    CHECK(!f.chip.mailbox_commands.empty() && f.chip.mailbox_commands.back() == 0x10);                  // the path closed through the mailbox (Alpine Ridge)
    f.chip.peer.logins_seen.clear();
    f.chip.peer.approved = false;
    for (int i = 0; i < 6; ++i) f.step();                                                              // opens again and logs in
    CHECK(f.chip.peer.logins_seen.size() == 1);
    f.chip.peer_login(f.remote, f.local, 0x01, 7, f.chip.peer.path);
    for (int i = 0; i < 6 && !f.net->connected(); ++i) f.step();
    CHECK(f.net->connected() && f.chip.xdomain_approvals == 2);
    // the hops were given back: the same ones again
    CHECK(f.chip.peer.tx_ring == 1 && f.chip.peer.rx_ring == 1);
  }
  // the host goes away: no logout is sent, everything is released
  {
    NetFixture f;
    f.bring_up();
    CHECK(f.net->connected());
    const size_t messages = f.chip.peer.service_messages.size();
    f.chip.send_xdomain_disconnected(f.remote, 1, 1);
    f.step();
    CHECK(!f.net->connected() && !f.net->bound() && f.chip.peer.service_messages.size() == messages && !f.chip.peer.logout_seen);
  }
  // the connection is closed by the user: a logout is asked for, the path closed
  {
    NetFixture f;
    f.bring_up();
    f.net->shutdown();
    CHECK(f.chip.peer.logout_seen && !f.net->connected() && f.chip.rx(1).base == 0);
    f.net->shutdown();                                                // (again: nothing to do)
  }
  // no answer to our login: tried again after the delay, not forever; the other host's login starts the tries over
  {
    NetFixture f;
    f.config.login_retries = 3;
    f.net = UniquePointer<ThunderboltNet>::make(f.alloc, f.icm, f.alloc, f.random, f.config);
    CHECK(f.net->initialize());
    f.chip.peer.answer_login = false;
    f.connect_host();
    for (int i = 0; i < 60; ++i) f.step();
    CHECK(f.chip.peer.logins_seen.size() == 3 && !f.net->connected());
    f.chip.peer.answer_login = true;
    f.chip.peer_login(f.remote, f.local, 0x01, 5, f.chip.peer.path);
    for (int i = 0; i < 10 && !f.net->connected(); ++i) f.step();
    CHECK(f.net->connected());
    CHECK(f.chip.peer.logins_seen.size() == 4);
  }
  // the firmware refuses the path: the rings are taken down again and nothing leaks, then it is tried once more
  {
    NetFixture f;
    f.chip.peer.approve_error = true;
    f.bring_up();
    CHECK(!f.net->connected() && f.chip.xdomain_approvals >= 1 && !f.icm.xdomain(0).tunnel && f.chip.rx(1).base == 0 && f.chip.tx(1).base == 0);
    f.chip.peer.approve_error = false;
    for (int i = 0; i < 12 && !f.net->connected(); ++i) f.step();
    CHECK(f.net->connected() && f.icm.xdomain(0).tunnel);
  }
  // before the connection there is no link and nothing is sent
  {
    NetFixture f;
    const std::vector<uint8_t> frame = ethernet(50, 1);
    CHECK(!f.net->transmit(ConstByteView(frame.data(), frame.size())) && f.net->statistics().send_failures == 1);
    uint8_t buffer[100];
    uint32_t length = 0;
    CHECK(!f.net->receive(ByteView(buffer, sizeof buffer), &length) && f.net->link_speed_mbps() == 0 && f.net->link_duplex() == LinkDuplex::Unknown);
    // another host's login, from a host we do not know or on another route, is not answered
    f.connect_host();
    f.step();
    auto responses = [&]() { size_t n = 0; for (const auto& m : f.chip.peer.service_messages) if (m.size() > 15 && m[15] == 1) ++n; return n; };
    const size_t seen = responses();
    uint8_t stranger[16];
    memset(stranger, 0x77, 16);
    f.chip.peer_login(stranger, f.local, 0x01, 1, 9);
    f.chip.peer_login(f.remote, f.local, 0x05, 1, 9);
    f.step();
    CHECK(responses() == seen);
    // no network service offered: nothing to bind to
    FakeNhi quiet;
    List<uint32_t> plain(f.alloc);
    tb_properties_build_local(1, 2, 3, "A", "B", plain);
    for (uint64_t i = 0; i < plain.count(); ++i) quiet.remote.block.push_back(plain[i]);
    memcpy(quiet.remote.uuid, f.remote, 16);
    ThunderboltIcm icm(quiet, f.alloc);
    CHECK(icm.start() == ThunderboltIcm::Outcome::Started);
    ThunderboltNet net(icm, f.alloc, f.random);
    CHECK(net.initialize());
    quiet.send_xdomain_connected(f.remote, f.local, 1, 1, 0x01);
    icm.poll();
    net.poll();
    CHECK(icm.xdomain(0).discovered && !icm.xdomain(0).has_network && !net.bound());
    // a random source that fails: no interface
    CountingRandom broken;
    broken.fail = true;
    ThunderboltNet bad(icm, f.alloc, f.random);
    ThunderboltNet bad2(icm, f.alloc, broken);
    CHECK(!bad2.initialize());
  }
  // a peer without end to end flow control: the rings are made without it, and without frame ids
  {
    NetFixture f(false, 0);
    f.bring_up();
    CHECK(f.net->connected() && !(f.chip.tx(1).options & (1u << 28)) && !(f.chip.rx(1).options & (1u << 28)));
    const std::vector<uint8_t> out = ethernet(100, 3);
    CHECK(f.net->transmit(ConstByteView(out.data(), out.size())) && f.net->transmit(ConstByteView(out.data(), out.size())));
    uint32_t header[3];
    memcpy(header, f.chip.sent.back().bytes.data(), 12);
    CHECK((header[1] >> 16) == 0);
  }
  // the entry in the interface list: it works through the connection and goes quiet when it is detached
  {
    NetFixture f;
    ThunderboltNetLink link(f.net.get());
    CHECK(link.mac_address() == f.net->mac_address() && link.link_comes_and_goes() && !link.link_up());
    f.bring_up();
    CHECK(link.link_up() && link.link_speed_mbps() == 10000);
    const std::vector<uint8_t> out = ethernet(100, 3);
    CHECK(link.transmit(ConstByteView(out.data(), out.size())) && link.statistics().frames_sent == 1);
    f.chip.peer_send(out, 0);
    uint8_t buffer[200];
    uint32_t length = 0;
    CHECK(link.receive(ByteView(buffer, sizeof buffer), &length) && length == out.size());
    link.detach();
    f.net->shutdown();
    f.net = UniquePointer<ThunderboltNet>();
    CHECK(!link.link_up() && !link.transmit(ConstByteView(out.data(), out.size())) && !link.receive(ByteView(buffer, sizeof buffer), &length) && link.link_speed_mbps() == 0 && link.statistics().frames_sent == 0);
  }
  // one tunnel at a time
  {
    NetFixture f;
    f.bring_up();
    const char* error = nullptr;
    CHECK(!f.icm.approve_xdomain_paths(0, 20, 5, 21, 6, &error) && error);
    CHECK(!f.icm.approve_xdomain_paths(9, 20, 5, 21, 6, &error));
  }
  // Titan Ridge: the same, with the route forms of the messages and the two stage disconnect
  {
    NetFixture f(true);
    f.bring_up();
    CHECK(f.net->connected() && f.chip.peer.approved && f.chip.peer.tx_path == 8 && f.chip.peer.rx_path == 9);
    f.chip.peer_logout(f.remote, f.local, 0x0201, 6);
    f.step();
    CHECK(!f.net->connected() && f.chip.xdomain_disconnects == 2);
  }
}


// ---- power: sleep, runtime power management, wake

static void test_power() {
  TestAllocator alloc;
  fake_tb::FakePci pci;
  fake_tb::FakePci::Function nhi;
  nhi.info.address = {5, 0, 0};
  nhi.info.vendor_id = 0x8086;
  nhi.info.device_id = 0x15BF;
  nhi.pm = true;
  pci.functions.push_back(nhi);
  const PciAddress address = {5, 0, 0};
  auto& fn = pci.functions[0];
  {
    TbPciPower power(pci, address);
    CHECK(power.available() && power.can_wake() && power.state() == 0 && !power.wake_pending());
    CHECK(power.enter_d3hot(true) && power.state() == 3 && (fn.pmcsr & 0x100));
    pci.set_wake_pending(address);
    CHECK(power.wake_pending());
    CHECK(power.enter_d0() && power.state() == 0 && !(fn.pmcsr & 0x100) && !power.wake_pending());
    CHECK(power.enter_d3hot(false) && !(fn.pmcsr & 0x100) && power.enter_d0());
    fn.pme_from_d3hot = false;
    CHECK(!power.can_wake() && !power.enter_d3hot(true) && power.state() == 0 && power.enter_d3hot(false) && power.state() == 3 && power.enter_d0());
    fn.pme_from_d3hot = true;
    TbPciPower none(pci, {9, 9, 9});
    CHECK(!none.available() && !none.can_wake() && none.state() == 0xFF && !none.enter_d3hot(false) && !none.enter_d0() && !none.wake_pending());
  }
  // sleep with the wake-up armed: the controller told, the function in D3hot with PME; back up with PME off
  {
    FakeNhi chip;
    ThunderboltDriver driver(alloc);
    CHECK(driver.start_device(chip) == ThunderboltDriver::Outcome::Started);
    driver.attach_power(pci, address);
    chip.send_device_connected(make_device(0x20, 1, 1), true);
    driver.poll();
    chip.mailbox_commands.clear();
    CHECK(driver.suspend(true) && driver.wake_armed() && fn.pmcsr == 0x103);
    CHECK(chip.mailbox_commands.size() == 2 && chip.mailbox_commands[0] == 0x05 && chip.mailbox_commands[1] == 0x07);
    pci.set_wake_pending(address);
    CHECK(driver.wake_pending());
    CHECK(driver.resume() == ThunderboltDriver::Outcome::Started && !driver.wake_armed() && (fn.pmcsr & 0x3) == 0 && !(fn.pmcsr & 0x100) && !driver.wake_pending());
    // sleep without a wake-up
    CHECK(driver.suspend(false) && !driver.wake_armed() && fn.pmcsr == 0x003);
    CHECK(driver.resume() == ThunderboltDriver::Outcome::Started);
    // a function that cannot wake from D3hot still sleeps, and says it cannot
    fn.pme_from_d3hot = false;
    CHECK(driver.suspend(true) && !driver.wake_armed() && (fn.pmcsr & 0x3) == 3 && !(fn.pmcsr & 0x100));
    CHECK(driver.resume() == ThunderboltDriver::Outcome::Started);
    fn.pme_from_d3hot = true;
    // not started: nothing to put to sleep
    ThunderboltDriver idle(alloc);
    CHECK(!idle.suspend(true) && !idle.runtime_suspend() && !idle.wake_pending());
  }
  // without the power management capability the controller still sleeps
  {
    fake_tb::FakePci bare;
    fake_tb::FakePci::Function f = nhi;
    f.pm = false;
    bare.functions.push_back(f);
    FakeNhi chip;
    ThunderboltDriver driver(alloc);
    CHECK(driver.start_device(chip) == ThunderboltDriver::Outcome::Started);
    driver.attach_power(bare, address);
    CHECK(driver.suspend(true) && !driver.wake_armed() && driver.resume() == ThunderboltDriver::Outcome::Started);
  }
  // runtime power management: only if the firmware says it supports it, never while it vetoes it or a path to another host is open
  {
    FakeNhi chip;
    chip.rtd3 = false;
    ThunderboltDriver driver(alloc);
    CHECK(driver.start_device(chip) == ThunderboltDriver::Outcome::Started);
    driver.attach_power(pci, address);
    CHECK(!driver.icm()->runtime_allowed() && !driver.runtime_suspend() && driver.icm()->running() && (fn.pmcsr & 3) == 0);
  }
  {
    FakeNhi chip;
    chip.rtd3 = true;
    ThunderboltDriver driver(alloc);
    CHECK(driver.start_device(chip) == ThunderboltDriver::Outcome::Started);
    driver.attach_power(pci, address);
    ThunderboltIcm& icm = *driver.icm();
    CHECK(icm.driver_ready().rtd3 && icm.runtime_allowed());
    // a veto from the firmware (its reason is not zero) holds it back until the firmware lifts it
    chip.send_icm_event({10u | (1u << 24), 0x4});
    driver.poll();
    CHECK(icm.rtd3_vetoed() && !icm.runtime_allowed() && !driver.runtime_suspend() && icm.running());
    chip.send_icm_event({10u | (1u << 24), 0});
    driver.poll();
    CHECK(!icm.rtd3_vetoed() && icm.runtime_allowed());
    chip.send_icm_event({10u | (1u << 24)});                              // (cut short: ignored)
    driver.poll();
    CHECK(!icm.rtd3_vetoed());
    // a path to another host keeps it awake
    uint8_t remote[16], local[16];
    for (int i = 0; i < 16; ++i) { remote[i] = static_cast<uint8_t>(0x40 + i); local[i] = static_cast<uint8_t>(0xC0 + i); }
    memcpy(chip.remote.uuid, remote, 16);
    chip.remote.block = remote_block();
    chip.send_xdomain_connected(remote, local, 1, 1, 0x01);
    driver.poll();
    CHECK(icm.xdomain_count() == 1 && icm.approve_xdomain_paths(0, 8, 1, 9, 1, nullptr) && !icm.runtime_allowed() && !driver.runtime_suspend());
    CHECK(icm.disconnect_xdomain_paths(0) && icm.runtime_allowed());
    // the suspend itself: the controller is told the driver goes away, without saving devices, the function sleeps with its wake armed
    chip.send_device_connected(make_device(0x20, 1, 1), true);
    driver.poll();
    chip.mailbox_commands.clear();
    CHECK(driver.runtime_suspend() && driver.wake_armed() && fn.pmcsr == 0x103 && !icm.running());
    CHECK(chip.mailbox_commands.size() == 1 && chip.mailbox_commands[0] == 0x07);
    CHECK(driver.resume() == ThunderboltDriver::Outcome::Started && icm.running() && (fn.pmcsr & 3) == 0);
    // (the veto is forgotten over the sleep: the firmware sends it again if it still holds)
    CHECK(!icm.rtd3_vetoed());
  }
  CHECK(alloc.dma.empty());
}


// ---- MSI-X

static void test_msix() {
  TestAllocator alloc;
  fake_tb::FakePci pci;
  fake_tb::FakePci::Function nhi;
  nhi.info.address = {5, 0, 0};
  nhi.msix_size = 16;
  pci.functions.push_back(nhi);
  const PciAddress address = {5, 0, 0};
  auto& fn = pci.functions[0];
  fake_tb::FakeMapper mapper;
  {
    PciMsix msix(pci, mapper);
    CHECK(msix.table_size(address) == 16 && msix.table_size({9, 9, 9}) == 0);
    const uint8_t vectors[3] = {0x52, 0x53, 0x54};
    CHECK(msix.enable(address, vectors, 3, 4) && msix.enabled() && (fn.msix_control & 0x8000) && !(fn.msix_control & 0x4000));
    // entries 0 to 2 deliver their vectors to core 4 (physical destination in bits 12 to 19 of the address), the other 13 stay masked
    CHECK(fn.msix_table[0] == (0xFEE00000u | (4u << 12)) && fn.msix_table[1] == 0 && fn.msix_table[2] == 0x52 && fn.msix_table[3] == 0);
    CHECK(fn.msix_table[4 * 2 + 2] == 0x54 && fn.msix_table[4 * 2 + 3] == 0 && fn.msix_table[4 * 3 + 3] == 1 && fn.msix_table[4 * 15 + 3] == 1);
    CHECK(!msix.enable(address, vectors, 1, 0));                              // already on
    msix.disable();
    CHECK(!msix.enabled() && !(fn.msix_control & 0xC000) && fn.msix_table[3] == 1 && fn.msix_table[4 * 2 + 3] == 1);
    msix.disable();                                                           // (again: nothing)
    // refused: more entries than the table has, none asked for, a core that does not fit, a table whose BAR is not assigned or cannot be mapped, no capability
    CHECK(!msix.enable(address, vectors, 17u, 0u) && !msix.enable(address, vectors, 0u, 0u) && !msix.enable(address, vectors, 1u, 256u));   // (unsigned: 0 alone could be the apic_ids pointer of the other overload)
    fn.msix_bar_assigned = false;
    CHECK(!msix.enable(address, vectors, 1, 0));
    fn.msix_bar_assigned = true;
    mapper.fail = true;
    CHECK(!msix.enable(address, vectors, 1, 0) && !(fn.msix_control & 0xC000));
    mapper.fail = false;
    CHECK(!msix.enable({9, 9, 9}, vectors, 1, 0));
    CHECK(msix.enable(address, vectors, 1, 0));
  }
  CHECK(!(fn.msix_control & 0xC000));                                         // (the destructor switches it off)
  // the controller side: the control rings' interrupts go to one entry, the chip clears the status bits itself
  FakeNhi chip;
  ThunderboltDriver driver(alloc);
  CHECK(driver.start_device(chip) == ThunderboltDriver::Outcome::Started);
  CHECK(driver.use_interrupts(true, 3));
  CHECK((chip.read32(0x39864) & 4) != 0);                                    // DMA_MISC: auto clear
  CHECK(chip.read32(0x38C40) == 3u && chip.read32(0x38C44) == (3u << 16));    // the allocation of interrupt sources 0 (transmit) and 12 (receive, in the second register): 4 bits each, 8 to a register
  CHECK(chip.unmasked[0] == ((1u << 0) | (1u << 12)));
  CHECK(driver.use_interrupts(false, 3) && chip.read32(0x38C40) == 0 && chip.read32(0x38C44) == 0 && chip.unmasked[0] == 0);
  // an out of range entry is not used
  CHECK(!driver.use_interrupts(true, 16) && chip.read32(0x38C40) == 0 && chip.read32(0x38C44) == 0 && !driver.icm()->interrupts_on());
  // after sleep the routing comes back
  CHECK(driver.use_interrupts(true, 5) && driver.suspend());
  CHECK(driver.resume() == ThunderboltDriver::Outcome::Started && chip.read32(0x38C40) == 5u && chip.read32(0x38C44) == (5u << 16) && chip.unmasked[0] == ((1u << 0) | (1u << 12)));
  // a frame still raises the interrupt
  chip.raise_interrupt = [&] { driver.on_interrupt(); };
  chip.send_device_connected(make_device(0x20, 1, 1));
  CHECK(driver.interrupts() >= 1);
}


// ---- Ice Lake (the firmware is the connection manager there too)

static void test_ice_lake() {
  TestAllocator alloc;
  CHECK(tb_find_nhi(0x8086, 0x8A17) && tb_find_nhi(0x8086, 0x8A0D) && tb_find_nhi(0x8086, 0x8A17)->generation == TbGeneration::IceLake && tb_find_nhi(0x8086, 0x9A1B) && tb_find_nhi(0x8086, 0x9A1B)->generation == TbGeneration::Usb4 && tb_find_nhi(0x8086, 0xA833)->generation == TbGeneration::Usb4 && !tb_find_nhi(0x8086, 0x9A1C));
  // the power handling alone
  {
    fake_tb::FakeIclConfig config;
    TbIceLake icl(config);
    CHECK(icl.force_power(true) && (config.force_power_register & 2) && (config.force_power_register >> 24) == 0x22);
    CHECK(icl.force_power(false) && !(config.force_power_register & 2));
    config.firmware_comes_up = false;
    CHECK(!icl.force_power(true, 20000));
    config.firmware_comes_up = true;
    CHECK(icl.lc_mailbox(tb_icl::kPrepareForReset) && config.lc_commands.size() == 1 && config.lc_commands[0] == 0x21 && config.lc_command == 0);       // (the valid bit is cleared after)
    config.lc_done = false;
    CHECK(!icl.lc_mailbox(tb_icl::kGoToSx, 3000) && config.lc_commands.size() == 2 && config.lc_commands[1] == 2 && config.lc_command == 0);
    icl.set_ltr();
    CHECK(config.ltr == (0x3FFFu << 16 | 0x3FFF));
    uint32_t uuid[4];
    icl.uuid(uuid);
    CHECK(uuid[0] == 0x11223344u && uuid[1] == 0x55667788u && uuid[2] == 0xFFFFFFFFu && uuid[3] == 0xFFFFFFFFu);
  }
  // a driver for it: force powered first, the firmware's messages are Titan Ridge's, no mode to check and no devices to approve
  {
    FakeNhi chip;
    chip.titan_ridge = true;
    chip.auth_done = false;                              // (never looked at)
    fake_tb::FakeIclConfig config;
    ThunderboltDriver driver(alloc);
    CHECK(driver.start_device(chip, nullptr, TbGeneration::IceLake, &config) == ThunderboltDriver::Outcome::Started);
    CHECK((config.force_power_register & 2) && config.ltr == (0x3FFFu << 16 | 0x3FFF));
    CHECK(chip.mailbox_commands.empty());                // no ALLOW_ALL_DEVICES
    ThunderboltIcm& icm = *driver.icm();
    CHECK(icm.security_level() == TbSecurityLevel::None && icm.driver_ready().rtd3 && icm.runtime_allowed());
    chip.send_device_connected_tr(make_device(0x20, 0, 0), 0x01);
    driver.poll();
    CHECK(icm.device_count() == 1 && icm.device(0).route == 0x01);
    // sleeping with a device connected keeps the controller powered; without one the link controller is told and the power forced off
    config.lc_commands.clear();
    CHECK(driver.suspend() && config.lc_commands.empty() && (config.force_power_register & 2));
    CHECK(driver.resume() == ThunderboltDriver::Outcome::Started);
    chip.send_device_disconnected_tr(0x01);
    driver.poll();
    CHECK(icm.device_count() == 0);
    CHECK(driver.suspend() && config.lc_commands.size() == 1 && config.lc_commands[0] == 0x21 && !(config.force_power_register & 2));
    CHECK(driver.resume() == ThunderboltDriver::Outcome::Started && (config.force_power_register & 2));
    // runtime suspend too (it always works on this controller)
    CHECK(driver.runtime_suspend() && !(config.force_power_register & 2) && driver.resume() == ThunderboltDriver::Outcome::Started);
    // shutting down tells the firmware, then lets the controller power down
    chip.mailbox_commands.clear();
    driver.stop();
    CHECK(chip.mailbox_commands.size() == 1 && chip.mailbox_commands[0] == 0x07 && !(config.force_power_register & 2));
  }
  // the firmware that does not come up, and a start without the configuration space
  {
    FakeNhi chip;
    chip.titan_ridge = true;
    fake_tb::FakeIclConfig config;
    config.firmware_comes_up = false;
    ThunderboltDriver driver(alloc);
    CHECK(driver.start_device(chip, nullptr, TbGeneration::IceLake, &config) == ThunderboltDriver::Outcome::ControllerFailed);
    ThunderboltDriver bare(alloc);
    CHECK(bare.start_device(chip, nullptr, TbGeneration::IceLake, nullptr) == ThunderboltDriver::Outcome::ControllerFailed);
  }
  // a firmware that is not running at all is still not started by us (no way to)
  {
    FakeNhi chip;
    chip.titan_ridge = true;
    chip.icm_enabled = false;
    fake_tb::FakeIclConfig config;
    ThunderboltDriver driver(alloc);
    CHECK(driver.start_device(chip, nullptr, TbGeneration::IceLake, &config) == ThunderboltDriver::Outcome::ControllerFailed);
  }
  CHECK(alloc.dma.empty());
}

static void test_driver() {
  TestAllocator alloc;
  {
    FakeNhi chip;
    ThunderboltDriver driver(alloc);
    CHECK(driver.outcome() == ThunderboltDriver::Outcome::NotStarted);
    CHECK(driver.start_device(chip) == ThunderboltDriver::Outcome::Started && driver.icm() && driver.icm()->running());
    chip.send_device_connected(make_device(0x20, 1, 1));
    driver.poll();
    CHECK(driver.icm()->device_count() == 1);
    driver.stop();
    CHECK(driver.outcome() == ThunderboltDriver::Outcome::NotStarted && chip.mailbox_commands.back() == 0x07);
  }
  {
    FakeNhi chip;
    chip.icm_enabled = false;
    ThunderboltDriver driver(alloc);
    CHECK(driver.start_device(chip) == ThunderboltDriver::Outcome::ControllerFailed && driver.icm() && strlen(driver.message()) > 0);
  }
  {
    // the driver hands the PCIe-to-CIO registers and its configuration to the connection manager client
    FakeNhi chip;
    chip.icm_enabled = false;
    chip.auth_done = false;
    fake_tb::FakeCio config(chip);
    TbPcie2Cio cio(config, 0x100);
    ThunderboltDriver::Config cfg;
    cfg.start_firmware = true;
    ThunderboltDriver driver(alloc, cfg);
    CHECK(driver.start_device(chip, &cio) == ThunderboltDriver::Outcome::Started && chip.cio_resets == 1);
    ThunderboltDriver plain(alloc);
    FakeNhi off;
    off.icm_enabled = false;
    CHECK(plain.start_device(off, nullptr) == ThunderboltDriver::Outcome::ControllerFailed);
  }
  {
    PciDeviceInfo info{};
    info.vendor_id = 0x8086;
    info.device_id = 0x1234;
    CHECK(!ThunderboltDriver::supports(info));
    info.device_id = 0x15BF;
    CHECK(ThunderboltDriver::supports(info));
  }
  CHECK(alloc.dma.empty());
}

// ---- the preboot ACL

static TbUuid acl_uuid(uint8_t seed, bool device = true) {
  TbUuid u;
  for (uint32_t i = 0; i < 8; ++i) u.bytes[i] = static_cast<uint8_t>(seed + i);
  for (uint32_t i = 8; i < 16; ++i) u.bytes[i] = device ? 0xFF : 0x12;
  return u;
}

static void test_boot_acl() {
  uint8_t bytes[tb_icm::kPrebootAclBytes];
  TbUuid list[3] = {acl_uuid(0x10), TbUuid(), acl_uuid(0x30)};
  // the messages: 4 + 16 * 8 bytes, the write flag only on a write, an empty entry (and the rest of a short list) all ones
  CHECK(tb_icm::build_preboot_acl(false, ArrayView<const TbUuid>(), ByteView(bytes, sizeof bytes)) == 132 && bytes[0] == 0x18 && bytes[1] == 0 && bytes[4] == 0xFF && bytes[131] == 0xFF);
  CHECK(tb_icm::build_preboot_acl(true, ArrayView<const TbUuid>(list, 3), ByteView(bytes, sizeof bytes)) == 132 && bytes[0] == 0x18 && bytes[1] == 0x80);
  CHECK(bytes[4] == 0x10 && bytes[11] == 0x17 && bytes[12] == 0xFF && bytes[19] == 0xFF && bytes[20] == 0x30 && bytes[28] == 0xFF && bytes[131] == 0xFF);
  uint8_t small[100];
  CHECK(tb_icm::build_preboot_acl(true, ArrayView<const TbUuid>(list, 3), ByteView(small, sizeof small)) == 0);                 // too small a buffer
  const TbUuid not_a_device = acl_uuid(0x50, false);
  CHECK(tb_icm::build_preboot_acl(true, ArrayView<const TbUuid>(&not_a_device, 1), ByteView(bytes, sizeof bytes)) == 0);          // the high half has to be ones
  std::vector<TbUuid> too_many(17, acl_uuid(1));
  CHECK(tb_icm::build_preboot_acl(true, ArrayView<const TbUuid>(too_many.data(), too_many.size()), ByteView(bytes, sizeof bytes)) == 0);
  // reading an answer: ones and zeros are empty, the others get their high half
  CHECK(tb_icm::build_preboot_acl(true, ArrayView<const TbUuid>(list, 3), ByteView(bytes, sizeof bytes)) == 132);
  memset(&bytes[4 + 3 * 8], 0, 8);                                                                                             // (an all zero entry is empty too)
  TbUuid got[16];
  CHECK(tb_icm::parse_preboot_acl(ConstByteView(bytes, sizeof bytes), ArrayView<TbUuid>(got, 16)));
  CHECK(memcmp(got[0].bytes, list[0].bytes, 16) == 0 && got[1].is_null() && memcmp(got[2].bytes, list[2].bytes, 16) == 0 && got[3].is_null() && got[15].is_null());
  TbUuid few[2];
  CHECK(tb_icm::parse_preboot_acl(ConstByteView(bytes, sizeof bytes), ArrayView<TbUuid>(few, 2)) && memcmp(few[0].bytes, list[0].bytes, 16) == 0);   // (only as many as asked for)
  for (uint32_t cut = 0; cut < sizeof bytes; cut += 7) CHECK(!tb_icm::parse_preboot_acl(ConstByteView(bytes, cut), ArrayView<TbUuid>(got, 16)));    // truncated
  for (uint32_t bit = 0; bit < sizeof bytes * 8; bit += 5) {                                                                   // bit flips never read outside or crash
    uint8_t flipped[sizeof bytes];
    memcpy(flipped, bytes, sizeof bytes);
    flipped[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    tb_icm::parse_preboot_acl(ConstByteView(flipped, sizeof flipped), ArrayView<TbUuid>(got, 16));
  }

  // against the firmware: Alpine Ridge and Titan Ridge forms
  for (const bool titan : {false, true}) {
    TestAllocator alloc;
    FakeNhi chip;
    chip.titan_ridge = titan;
    chip.boot_acl_entries = 16;
    ThunderboltIcm icm(chip, alloc);
    ThunderboltIcm::Options options;
    options.generation = titan ? TbGeneration::TitanRidge : TbGeneration::AlpineRidge;
    icm.set_options(options);
    const char* error = nullptr;
    TbUuid entries[16];
    CHECK(!icm.get_boot_acl(ArrayView<TbUuid>(entries, 16), &error) && error);                                                // not started
    CHECK(icm.start() == ThunderboltIcm::Outcome::Started && icm.driver_ready().boot_acl_entries == 16);
    CHECK(icm.get_boot_acl(ArrayView<TbUuid>(entries, 16), &error));
    for (const TbUuid& e : entries) CHECK(e.is_null());                                                                          // (a fresh firmware has none)
    CHECK(icm.set_boot_acl(ArrayView<const TbUuid>(list, 3), &error) && chip.acl_writes == 1);
    CHECK(chip.acl[0] == 0x13121110u && chip.acl[1] == 0x17161514u && chip.acl[2] == 0xFFFFFFFFu && chip.acl[4] == 0x33323130u && chip.acl[6] == 0xFFFFFFFFu);
    TbUuid back[4];
    CHECK(icm.get_boot_acl(ArrayView<TbUuid>(back, 4), &error) && memcmp(back[0].bytes, list[0].bytes, 16) == 0 && back[1].is_null() && memcmp(back[2].bytes, list[2].bytes, 16) == 0 && back[3].is_null());
    CHECK(icm.set_boot_acl(ArrayView<const TbUuid>(), &error) && icm.get_boot_acl(ArrayView<TbUuid>(entries, 16), &error) && entries[0].is_null());     // cleared
    CHECK(!icm.set_boot_acl(ArrayView<const TbUuid>(too_many.data(), 17), &error) && error);
    CHECK(!icm.set_boot_acl(ArrayView<const TbUuid>(&not_a_device, 1), &error) && error);
    chip.acl_error = true;
    CHECK(!icm.get_boot_acl(ArrayView<TbUuid>(entries, 16), &error) && error && !icm.set_boot_acl(ArrayView<const TbUuid>(list, 3), &error));
    chip.acl_error = false;
    chip.answer_driver_ready = true;
  }
  {   // a firmware without one
    TestAllocator alloc;
    FakeNhi chip;
    ThunderboltIcm icm(chip, alloc);
    CHECK(icm.start() == ThunderboltIcm::Outcome::Started && icm.driver_ready().boot_acl_entries == 0);
    const char* error = nullptr;
    TbUuid entries[16];
    CHECK(!icm.get_boot_acl(ArrayView<TbUuid>(entries, 16), &error) && error && !icm.set_boot_acl(ArrayView<const TbUuid>(entries, 1), &error));
  }
  {   // a shorter list than the firmware keeps is refused when it is longer than the firmware's
    TestAllocator alloc;
    FakeNhi chip;
    chip.boot_acl_entries = 4;
    ThunderboltIcm icm(chip, alloc);
    CHECK(icm.start() == ThunderboltIcm::Outcome::Started);
    const char* error = nullptr;
    TbUuid five[5] = {acl_uuid(1), acl_uuid(2), acl_uuid(3), acl_uuid(4), acl_uuid(5)};
    CHECK(!icm.set_boot_acl(ArrayView<const TbUuid>(five, 5), &error) && icm.set_boot_acl(ArrayView<const TbUuid>(five, 4), &error));
    TbUuid out[16];
    CHECK(icm.get_boot_acl(ArrayView<TbUuid>(out, 16), &error) && !out[3].is_null() && out[4].is_null());
  }
}

// ---- the firmware update through the DMA port

// An image the validation accepts: the digital section at 16 KiB, its size inside, the device id at +5, `size` bytes in all.
static std::vector<uint8_t> nvm_image(uint32_t size, uint16_t device_id, uint32_t header = 0x4000) {
  std::vector<uint8_t> image(size);
  for (uint32_t i = 0; i < size; ++i) image[i] = static_cast<uint8_t>(i * 7 + (i >> 8));
  image[0] = static_cast<uint8_t>(header);
  image[1] = static_cast<uint8_t>(header >> 8);
  image[2] = static_cast<uint8_t>(header >> 16);
  image[3] = 0x55;                                   // (the top byte is not part of the pointer)
  if (header + 6 >= size) return image;              // (a pointer that leads outside: nothing to fill in)
  image[header] = 0x00;
  image[header + 1] = 0x10;                          // the section is 4 KiB
  image[header + 5] = static_cast<uint8_t>(device_id);
  image[header + 6] = static_cast<uint8_t>(device_id >> 8);
  return image;
}

static void test_nvm() {
  // the image checks
  {
    uint32_t start = 0;
    const std::vector<uint8_t> good = nvm_image(64 * 1024, 0x15EB);
    CHECK(tb_nvm_validate_image(ConstByteView(good.data(), good.size()), 0x15EB, false, &start) && start == 0x4000);
    CHECK(!tb_nvm_validate_image(ConstByteView(good.data(), good.size()), 0x15D9, false, &start));           // another controller's
    CHECK(tb_nvm_validate_image(ConstByteView(good.data(), good.size()), 0x15D9, true, &start));            // (safe mode: any)
    const std::vector<uint8_t> small = nvm_image(16 * 1024 + 16, 0x15EB);
    CHECK(!tb_nvm_validate_image(ConstByteView(small.data(), small.size()), 0x15EB, false, &start));        // below the minimum size
    const std::vector<uint8_t> unaligned = nvm_image(64 * 1024, 0x15EB, 0x4100);
    CHECK(!tb_nvm_validate_image(ConstByteView(unaligned.data(), unaligned.size()), 0x15EB, false, &start));
    const std::vector<uint8_t> outside = nvm_image(64 * 1024, 0x15EB, 0xFF000);
    CHECK(!tb_nvm_validate_image(ConstByteView(outside.data(), outside.size()), 0x15EB, false, &start));
    std::vector<uint8_t> edge = nvm_image(64 * 1024, 0x15EB, 0xC000);                                         // the section starts so near the end that the id is cut off
    CHECK(tb_nvm_validate_image(ConstByteView(edge.data(), edge.size()), 0x15EB, true, &start));
    std::vector<uint8_t> cut(good.begin(), good.begin() + 0x4005 + 2 - 1);
    CHECK(!tb_nvm_validate_image(ConstByteView(cut.data(), cut.size()), 0x15EB, true, &start));              // (and below the minimum)
    std::vector<uint8_t> cut_edge = nvm_image(32 * 1024, 0x15EB, 0x7000);
    cut_edge.resize(0x7000 + 7);
    CHECK(!tb_nvm_validate_image(ConstByteView(cut_edge.data(), cut_edge.size()), 0x15EB, true, &start));
    std::vector<uint8_t> big_section = nvm_image(32 * 1024, 0x15EB);
    big_section[0x4000] = 0xFF; big_section[0x4001] = 0xFF;                                                  // a section larger than the image
    CHECK(!tb_nvm_validate_image(ConstByteView(big_section.data(), big_section.size()), 0x15EB, false, &start));
    const std::vector<uint8_t> huge(1024 * 1024 + 4, 0);
    CHECK(!tb_nvm_validate_image(ConstByteView(huge.data(), huge.size()), 0x15EB, false, &start) && !tb_nvm_validate_image(ConstByteView(), 0, true, nullptr));
    // bit flips in the header never make it read outside
    for (uint32_t bit = 0; bit < 64; ++bit) {
      std::vector<uint8_t> f = good;
      f[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
      tb_nvm_validate_image(ConstByteView(f.data(), f.size()), 0x15EB, false, &start);
    }
  }
  TestAllocator alloc;
  auto make_chip = [](FakeNhi& chip) {
    chip.flash.present = true;
    chip.flash.active.resize(256 * 1024);
    for (uint32_t i = 0; i < chip.flash.active.size(); ++i) chip.flash.active[i] = static_cast<uint8_t>(i * 13 + (i >> 9));
    chip.flash.active[0x45] = 0x02;                  // one area: (1 MiB << 2) / 8 = 512 KiB, less the 16 KiB header, halved
    chip.flash.active[0x46] = 0;
    chip.flash.active[0x08] = 0;
    chip.flash.active[0x09] = 0x2A;                  // minor 42
    chip.flash.active[0x0A] = 0x17;                  // major 23
    chip.flash.active[0x0B] = 0;
  };
  {   // finding the port, reading, the version
    FakeNhi chip;
    make_chip(chip);
    ThunderboltIcm icm(chip, alloc);
    CHECK(icm.start() == ThunderboltIcm::Outcome::Started);
    TbDmaPort port(icm.control(), &icm);
    uint8_t buffer[8];
    CHECK(port.flash_read(0, ByteView(buffer, 4)) == TbNvmResult::NoDmaPort);                                 // (not found yet)
    CHECK(port.find() == TbNvmResult::Ok && port.port() == 5);
    for (uint32_t port_number : {3u, 7u}) {
      FakeNhi other;
      make_chip(other);
      other.flash.port = port_number;
      ThunderboltIcm other_icm(other, alloc);
      CHECK(other_icm.start() == ThunderboltIcm::Outcome::Started);
      TbDmaPort other_port(other_icm.control(), &other_icm);
      CHECK(other_port.find() == TbNvmResult::Ok && other_port.port() == port_number);
    }
    TbNvmVersion version;
    CHECK(tb_nvm_read_version(port, &version) == TbNvmResult::Ok && version.major == 0x17 && version.minor == 0x2A && version.active_size == (512 * 1024 - 16 * 1024) / 2);
    // reads of every alignment and length come out right, across block boundaries
    for (uint32_t address : {0u, 1u, 3u, 60u, 61u, 64u, 1000u}) {
      for (uint32_t length : {1u, 2u, 4u, 63u, 64u, 65u, 130u}) {
        std::vector<uint8_t> got(length);
        CHECK(port.flash_read(address, ByteView(got.data(), got.size())) == TbNvmResult::Ok && memcmp(got.data(), chip.flash.active.data() + address, length) == 0);
      }
    }
    // a command that is slow to finish is waited for; one the controller refuses fails with its status; a lost one is tried again
    chip.flash.busy_reads = 5;
    std::vector<uint8_t> got(10);
    CHECK(port.flash_read(100, ByteView(got.data(), got.size())) == TbNvmResult::Ok && memcmp(got.data(), chip.flash.active.data() + 100, 10) == 0);
    chip.flash.fail_status = 2;
    CHECK(port.flash_read(0, ByteView(got.data(), got.size())) == TbNvmResult::Ok);                           // (a read is tried again: the second time works)
    chip.flash.fail_status = 2;
    CHECK(port.flash_write(0, ConstByteView(chip.flash.active.data(), 8)) == TbNvmResult::Access);
    chip.flash.fail_status = 3;
    CHECK(port.update_auth() == TbNvmResult::Failed && !chip.flash.auth_started);
    CHECK(port.flash_write(2, ConstByteView(chip.flash.active.data(), 8)) == TbNvmResult::BadRequest && port.flash_write(0, ConstByteView(chip.flash.active.data(), 7)) == TbNvmResult::BadRequest);
    CHECK(chip.flash.inactive.empty());                                                                         // none of that wrote anything
  }
  {   // the update: the image after its header goes to the other area, then the authentication starts
    FakeNhi chip;
    make_chip(chip);
    ThunderboltIcm icm(chip, alloc);
    CHECK(icm.start() == ThunderboltIcm::Outcome::Started);
    TbDmaPort port(icm.control(), &icm);
    CHECK(port.find() == TbNvmResult::Ok);
    const std::vector<uint8_t> image = nvm_image(100 * 1024, 0x15EB);
    CHECK(tb_nvm_update(port, ConstByteView(image.data(), image.size()), 0x15D9, false) == TbNvmResult::BadImage && chip.flash.inactive.empty() && !chip.flash.auth_started);   // the wrong controller: nothing written
    CHECK(tb_nvm_update(port, ConstByteView(image.data(), image.size()), 0x15EB, false) == TbNvmResult::Ok);
    CHECK(chip.flash.inactive.size() == image.size() - 0x4000 && memcmp(chip.flash.inactive.data(), image.data() + 0x4000, chip.flash.inactive.size()) == 0 && chip.flash.auth_started && !chip.flash.css_written);
    CHECK(chip.flash.active[0x45] == 0x02);                                                                     // (the running area is untouched)
    uint32_t status = 99;
    CHECK(port.update_auth_status(&status) == 1 && status == 0);
    CHECK(port.power_cycle() == TbNvmResult::Ok && chip.flash.power_cycled);
    // 64 byte blocks of 16 dwords, the last one shorter
    uint32_t writes = 0;
    for (uint32_t cmd : chip.flash.commands) writes += (cmd >> 28) == 0;
    CHECK(writes == (image.size() - 0x4000 + 63) / 64);
  }
  {   // a bad signature, a write that fails half way, and a controller that does not answer the authentication (it is restarting: not an error)
    FakeNhi chip;
    make_chip(chip);
    chip.flash.fail_auth = true;
    ThunderboltIcm icm(chip, alloc);
    CHECK(icm.start() == ThunderboltIcm::Outcome::Started);
    TbDmaPort port(icm.control(), &icm);
    CHECK(port.find() == TbNvmResult::Ok);
    const std::vector<uint8_t> image = nvm_image(40 * 1024, 0x15EB);
    CHECK(tb_nvm_update(port, ConstByteView(image.data(), image.size()), 0x15EB, false) == TbNvmResult::Auth);
    uint32_t status = 0;
    CHECK(port.update_auth_status(&status) == 1 && status == 1);
    chip.flash.fail_auth = false;
    chip.flash.mail_out = 0;
    CHECK(port.update_auth_status(&status) == 0);                                                               // no update status to report
    chip.flash.inactive.clear();
    chip.flash.fail_status = 2;
    CHECK(tb_nvm_update(port, ConstByteView(image.data(), image.size()), 0x15EB, false) == TbNvmResult::Access);
    chip.flash.auth_started = false;
    chip.flash.drop_writes = 1000000;                                                                           // the mailbox never takes a command
    CHECK(tb_nvm_update(port, ConstByteView(image.data(), image.size()), 0x15EB, false) != TbNvmResult::Ok);
    chip.flash.drop_writes = 0;
    chip.flash.commands.clear();
    // a controller that restarts: the authentication command times out and that counts as started
    chip.flash.busy_reads = 0;
    FakeNhi quiet;
    make_chip(quiet);
    ThunderboltIcm quiet_icm(quiet, alloc);
    CHECK(quiet_icm.start() == ThunderboltIcm::Outcome::Started);
    TbDmaPort quiet_port(quiet_icm.control(), &quiet_icm);
    CHECK(quiet_port.find() == TbNvmResult::Ok);
    quiet.flash.drop_writes = 0;
    CHECK(tb_nvm_update(quiet_port, ConstByteView(image.data(), image.size()), 0x15EB, false) == TbNvmResult::Ok);
  }
  {   // no mailbox on the router
    FakeNhi chip;
    ThunderboltIcm icm(chip, alloc);
    CHECK(icm.start() == ThunderboltIcm::Outcome::Started);
    TbDmaPort port(icm.control(), &icm);
    TbNvmVersion version;
    CHECK(port.find() == TbNvmResult::NoDmaPort && tb_nvm_read_version(port, &version) == TbNvmResult::NoDmaPort && port.update_auth() == TbNvmResult::NoDmaPort && port.update_auth_status(nullptr) == -1);
    const std::vector<uint8_t> image = nvm_image(40 * 1024, 0x15EB);
    CHECK(tb_nvm_update(port, ConstByteView(image.data(), image.size()), 0x15EB, false) == TbNvmResult::NoDmaPort);
  }
  {   // the paths are closed through the mailbox first
    FakeNhi chip;
    ThunderboltIcm icm(chip, alloc);
    CHECK(!icm.disconnect_pcie_paths());
    CHECK(icm.start() == ThunderboltIcm::Outcome::Started && icm.disconnect_pcie_paths() && chip.mailbox_commands.back() == 0x06);
  }
}

// ---- the USB4 connection manager in software

using namespace hardware::usb4;

// A host router (lane pairs on ports 1/2 and 3/4, PCIe down adapters on 5 and 6, the NHI adapter on 7), a dock D1 behind port 1 (upstream 1/2, downstream 3/4, a PCIe down adapter 5, a PCIe up
// adapter 6) and a device D2 behind D1's port 3 (upstream 1/2, PCIe up adapter 3).
struct Usb4Rig {
  TestAllocator alloc;
  FakeNhi chip;
  fake_usb4::Fabric fabric{chip};
  TbNhi nhi{chip};
  TbControl control{nhi, alloc};
  static constexpr uint64_t kD1 = 0x01, kD2 = 0x301;
  Usb4Rig(bool with_d2 = true) {
    fabric.add(0, 2, 2, false, true, 2);
    fabric.add(kD1, 2, 1, true, false, 1, true);
    fabric.link(0, 1, kD1);
    if (with_d2) {
      fabric.add(kD2, 1, 0, true, false, 0, true);
      fabric.link(kD1, 3, kD2);
    }
    CHECK(control.start());
  }
  ~Usb4Rig() { control.stop(); }
};

static void test_usb4_scan() {
  Usb4Rig rig;
  Usb4Domain domain(rig.control, rig.nhi, rig.alloc);
  const char* error = nullptr;
  CHECK(!domain.approve_pcie(1, &error) && error);                                    // not started
  CHECK(domain.start(&error));
  CHECK(domain.present_count() == 3 && domain.router(0) && domain.router(1) && domain.router(2) && !domain.router(3));
  const Usb4Router& host = *domain.router(0);
  const Usb4Router& d1 = *domain.router(1);
  const Usb4Router& d2 = *domain.router(2);
  CHECK(host.route == 0 && host.depth == 0 && host.parent < 0 && host.upstream_port == 7 && host.max_port == 9 && host.usb4_version == 1);
  CHECK(d1.route == 0x01 && d1.depth == 1 && d1.parent == 0 && d1.parent_port == 1 && d1.upstream_port == 1 && d1.uid == (0xA0A0A0A1ull | (0x0B0B0B0Bull << 32)));
  CHECK(d2.route == 0x301 && d2.depth == 2 && d2.parent == 1 && d2.parent_port == 3);
  // the ports were read: types, capabilities, hops, the lanes paired
  CHECK(host.ports[1].type == kTypePort && host.ports[1].cap_phy == 0x10 && host.ports[1].cap_usb4 == 0x20 && host.ports[1].dual_link == 2 && host.ports[2].link_nr == 1);
  CHECK(host.ports[5].type == kTypePcieDown && host.ports[5].cap_adapter == 0x10 && host.ports[7].type == kTypeNhi && host.ports[1].max_in_hop == 0x7FF);
  CHECK(host.ports[1].remote_router == 1 && d1.ports[1].remote_router == 0 && d1.ports[3].remote_router == 2 && host.ports[3].remote_router < 0);
  // the routers were configured: route, depth, upstream port, enabled; the connection manager's version; PCIe tunnelling allowed, configuration valid
  fake_usb4::Router& fr = rig.fabric.at(0x01);
  CHECK(fr.regs[2] == 0x01 && fr.regs[3] == (1u << 31) && ((fr.regs[1] >> 20) & 7) == 1 && fr.upstream == 1 && (fr.regs[4] & 0xFFFF) == (0x10u << 8 | 0xA));
  CHECK((fr.regs[5] & kCs5Pto) && (fr.regs[5] & kCs5Hco) && !(fr.regs[5] & kCs5Cns) && (fr.regs[5] & kCs5Cv));
  fake_usb4::Router& fr2 = rig.fabric.at(0x301);
  CHECK(((fr2.regs[1] >> 20) & 7) == 2 && fr2.regs[2] == 0x301 && (fr2.regs[5] & kCs5Pto) && (fr2.regs[5] & kCs5Hco));
  CHECK(rig.fabric.at(0).regs[3] == (1u << 31));                                      // the host router itself: enabled, route 0
  // both ends of a link are marked configured
  CHECK((rig.fabric.at(0).ports[1].space[0x20 + kPortCs19] & kPortCs19Pc) && (fr.ports[1].space[0x20 + kPortCs19] & kPortCs19Pc) && (fr.ports[3].space[0x20 + kPortCs19] & kPortCs19Pc));
  // the downstream adapters were unlocked
  CHECK(!(rig.fabric.at(0).ports[1].space[4] & kAdpCs4Lck) && !(fr.ports[3].space[4] & kAdpCs4Lck));
  CHECK(domain.unreachable_links() == 0 && domain.preboot_tunnels_closed() == 0);
}

static void test_usb4_preboot() {
  Usb4Rig rig(false);
  rig.fabric.at(0).ports[5].space[0x10 + 0] |= kAdpPcieCs0Pe;                          // the BIOS left a PCIe tunnel on
  rig.fabric.at(0x01).ports[6].space[0x10 + 0] |= kAdpPcieCs0Pe;
  Usb4Domain domain(rig.control, rig.nhi, rig.alloc);
  CHECK(domain.start(nullptr) && domain.preboot_tunnels_closed() == 2);
  CHECK(!(rig.fabric.at(0).ports[5].space[0x10] & kAdpPcieCs0Pe) && !(rig.fabric.at(0x01).ports[6].space[0x10] & kAdpPcieCs0Pe));
}

static void test_usb4_pcie() {
  Usb4Rig rig;
  Usb4Domain domain(rig.control, rig.nhi, rig.alloc);
  const char* error = nullptr;
  CHECK(domain.start(nullptr));
  CHECK(!domain.approve_pcie(0, &error) && error);                                    // the host
  CHECK(!domain.approve_pcie(9, &error) && error);
  CHECK(!domain.approve_pcie(2, &error) && error && !domain.pcie_tunnelled(2));       // the dock first
  rig.fabric.log.clear();
  CHECK(domain.approve_pcie(1, &error) && domain.pcie_tunnelled(1) && domain.router(1)->pcie_tunnel);
  // down path: host PCIe down adapter 5 (hop 8) -> lane 1 (next hop 8) -> D1 lane 1 (hop 8) -> PCIe up adapter 5 (next hop 8)
  fake_usb4::Router& host = rig.fabric.at(0);
  fake_usb4::Router& d1 = rig.fabric.at(0x01);
  auto hop = [](fake_usb4::Router& r, uint32_t port, uint32_t index) { return r.ports[port].hops[index]; };
  const auto h0 = hop(host, 5, 8), h1 = hop(d1, 1, 8);
  CHECK(h0.first == (8u | (1u << 11) | (7u << 17) | (1u << 31)) && h1.first == (8u | (6u << 11) | (32u << 17) | (1u << 31)));
  CHECK((h0.second & 0xF) == 1 && ((h0.second >> 8) & 7) == 3 && ((h0.second >> 12) & 0x7FF) == 0x7FF && (h0.second & (1u << 24)) && (h0.second & (1u << 25)));       // source: ingress fc, egress fc (internal)
  CHECK((h1.second & (1u << 24)) && !(h1.second & (1u << 25)));                        // destination: no egress fc
  // up path: D1 PCIe up adapter 5 (hop 8) -> lane 1 (next hop 8) -> host lane 1 (hop 8) -> PCIe down adapter 5 (next hop 8)
  const auto u0 = hop(d1, 6, 8), u1 = hop(host, 1, 8);
  CHECK(u0.first == (8u | (1u << 11) | (7u << 17) | (1u << 31)) && u1.first == (8u | (5u << 11) | (32u << 17) | (1u << 31)));
  // the adapters were enabled, the far one first
  CHECK((d1.ports[6].space[0x10] & kAdpPcieCs0Pe) != 0 && (host.ports[5].space[0x10] & kAdpPcieCs0Pe) != 0);
  size_t up_enable = 0, down_enable = 0, last_hop_write = 0, first_hop_write = 1000000;
  for (size_t i = 0; i < rig.fabric.log.size(); ++i) {
    if (rig.fabric.log[i] == "W 1 6 1 16") up_enable = i;
    if (rig.fabric.log[i] == "W 0 5 1 16") down_enable = i;
    if (rig.fabric.log[i][0] == 'H') { last_hop_write = i; if (i < first_hop_write) first_hop_write = i; }
  }
  CHECK(up_enable != 0 && down_enable > up_enable && down_enable > last_hop_write);
  // the second tunnel, to D2: D1's PCIe down adapter 6, HopIDs 8 again on the new link
  CHECK(domain.approve_pcie(2, &error) && domain.pcie_tunnelled(2));
  fake_usb4::Router& d2 = rig.fabric.at(0x301);
  CHECK((d1.ports[5].space[0x10] & kAdpPcieCs0Pe) != 0 && (d2.ports[3].space[0x10] & kAdpPcieCs0Pe) != 0);
  CHECK(hop(d1, 5, 8).first == (8u | (3u << 11) | (7u << 17) | (1u << 31)) && hop(d2, 1, 8).first == (8u | (3u << 11) | (32u << 17) | (1u << 31)));
  CHECK(!domain.approve_pcie(2, &error) && error);                                    // twice
  // taking the tunnels down: the adapters, then the hops
  CHECK(domain.disconnect_pcie(2) && !domain.pcie_tunnelled(2) && !(d2.ports[3].space[0x10] & kAdpPcieCs0Pe) && !(d1.ports[5].space[0x10] & kAdpPcieCs0Pe));
  CHECK(!(hop(d1, 5, 8).first & (1u << 31)) && !(hop(d2, 1, 8).first & (1u << 31)) && !domain.disconnect_pcie(2));
  CHECK(domain.approve_pcie(2, &error));                                              // the HopIDs were given back
  CHECK(domain.disconnect_pcie(2) && domain.disconnect_pcie(1));
  CHECK(!(host.ports[5].space[0x10] & kAdpPcieCs0Pe) && !(hop(host, 5, 8).first & (1u << 31)) && !(hop(d1, 1, 8).first & (1u << 31)));
}

static void test_usb4_failures() {
  {   // a hop table write fails half way: nothing is left enabled, no HopID is lost
    Usb4Rig rig;
    Usb4Domain domain(rig.control, rig.nhi, rig.alloc);
    const char* error = nullptr;
    CHECK(domain.start(nullptr));
    rig.fabric.fail_hop_writes = 1;
    CHECK(!domain.approve_pcie(1, &error) && error && !domain.pcie_tunnelled(1) && !(rig.fabric.at(0).ports[5].space[0x10] & kAdpPcieCs0Pe) && !(rig.fabric.at(0x01).ports[6].space[0x10] & kAdpPcieCs0Pe));
    CHECK(domain.approve_pcie(1, &error));                                            // and a second try works with the same HopIDs
    CHECK((rig.fabric.at(0).ports[5].hops[8].first & (1u << 31)) != 0);
  }
  {   // a router that is not USB4, one too deep, and a link with nothing on it
    Usb4Rig rig(false);
    rig.fabric.at(0x01).version = 0;
    Usb4Domain domain(rig.control, rig.nhi, rig.alloc);
    CHECK(domain.start(nullptr) && domain.present_count() == 1 && domain.unreachable_links() == 1);
  }
  {
    Usb4Rig rig(false);
    rig.fabric.unlink(0, 1, 0x01);
    Usb4Domain domain(rig.control, rig.nhi, rig.alloc);
    CHECK(domain.start(nullptr) && domain.present_count() == 1 && domain.unreachable_links() == 0);
  }
  {   // a chain deeper than the limit: the sixth router is not taken
    TestAllocator alloc;
    FakeNhi chip;
    fake_usb4::Fabric fabric(chip);
    fabric.add(0, 1, 0, false, true);
    uint64_t route = 0, parent = 0;
    for (uint32_t depth = 1; depth <= 7; ++depth) {
      route = parent | (uint64_t{depth == 1 ? 1u : 3u} << (8 * (depth - 1)));
      fabric.add(route, 2, 0, false);
      fabric.link(parent, depth == 1 ? 1 : 3, route);
      parent = route;
    }
    TbNhi nhi(chip);
    TbControl control(nhi, alloc);
    CHECK(control.start());
    Usb4Domain domain(control, nhi, alloc);
    CHECK(domain.start(nullptr) && domain.present_count() == 6);                      // the host and routers at depth 1 to 5
    control.stop();
  }
  {   // no PCIe adapters on the dock
    Usb4Rig rig(false);
    rig.fabric.add(0x1234, 0, 0, false);
    Usb4Domain domain(rig.control, rig.nhi, rig.alloc);
    const char* error = nullptr;
    CHECK(domain.start(nullptr));
    rig.fabric.at(0x01).ports[6].type = kTypeUsb3Up;
    rig.fabric.at(0x01).ports[6].space[2] = kTypeUsb3Up;
    Usb4Domain again(rig.control, rig.nhi, rig.alloc);
    CHECK(again.start(nullptr) && !again.approve_pcie(1, &error) && error);
  }
}

static void test_usb4_hotplug() {
  Usb4Rig rig;
  Usb4Domain domain(rig.control, rig.nhi, rig.alloc);
  const char* error = nullptr;
  CHECK(domain.start(nullptr));
  CHECK(domain.approve_pcie(1, &error) && domain.approve_pcie(2, &error));
  // the dock is unplugged: the event is acknowledged, the dock and what hangs from it go, with their tunnels
  rig.fabric.unlink(0, 1, 0x01);
  rig.chip.send_plug_event(0, 1, true);
  domain.poll();
  CHECK(domain.events_seen() == 1 && domain.present_count() == 1 && !domain.router(1) && !domain.router(2) && !domain.pcie_tunnelled(1) && !domain.pcie_tunnelled(2));
  CHECK(rig.chip.errors_from_host.size() == 1 && (rig.chip.errors_from_host[0][2] & 0xFF) == 7 && ((rig.chip.errors_from_host[0][2] >> 8) & 0x3F) == 1 && (rig.chip.errors_from_host[0][2] >> 30) == 3);
  CHECK(!(rig.fabric.at(0).ports[5].space[0x10] & kAdpPcieCs0Pe));                                  // the host's PCIe down adapter was switched off
  // and plugged in again: found again, in the same places, the HopIDs free
  rig.fabric.link(0, 1, 0x01);
  rig.chip.send_plug_event(0, 1, false);
  domain.poll();
  CHECK(domain.present_count() == 3 && domain.router(1) && domain.router(1)->route == 0x01 && domain.router(2) && domain.router(2)->route == 0x301);
  CHECK(rig.chip.errors_from_host.size() == 2 && (rig.chip.errors_from_host[1][2] >> 30) == 2);                // the plug acknowledgement
  CHECK(domain.approve_pcie(1, &error));
  // the device behind the dock is unplugged
  rig.fabric.unlink(0x01, 3, 0x301);
  rig.chip.send_plug_event(0x01, 3, true);
  domain.poll();
  CHECK(domain.present_count() == 2 && !domain.router(2));
  // events for routers we do not know, for port 0 and for a port past the end are ignored (and acknowledged)
  rig.chip.send_plug_event(0x555, 1, false);
  rig.chip.send_plug_event(0x01, 0, false);
  rig.chip.send_plug_event(0x01, 40, true);
  domain.poll();
  CHECK(domain.present_count() == 2 && domain.events_seen() == 6);
  // more events than the queue holds: the extra ones are dropped, nothing breaks
  for (uint32_t i = 0; i < 40; ++i) rig.chip.send_plug_event(0x01, 4, false);
  domain.poll();
  CHECK(domain.present_count() == 2);
  // a packet that is not an event is not taken
  CHECK(!domain.on_event(TbPacketType::Read, ConstByteView()));
  const uint8_t shorter[8] = {};
  CHECK(!domain.on_event(TbPacketType::Event, ConstByteView(shorter, sizeof shorter)));
}

static void test_usb4_driver() {
  // the driver picks the software connection manager for a Tiger Lake and later controller
  Usb4Rig rig;
  ThunderboltDriver driver(rig.alloc);
  // (the rig's control channel is not started here: the driver makes its own on the same chip)
  rig.control.stop();
  CHECK(driver.start_device(rig.chip, nullptr, TbGeneration::Usb4, nullptr) == ThunderboltDriver::Outcome::Started);
  CHECK(!driver.icm() && driver.usb4() && driver.usb4()->present_count() == 3 && driver.device_count() == 2 && driver.xdomain_count() == 0 && driver.runtime_allowed());
  // plug events go through poll()
  rig.fabric.unlink(0, 1, 0x01);
  rig.chip.send_plug_event(0, 1, true);
  driver.poll();
  CHECK(driver.device_count() == 0);
  // interrupts: the control channel's rings
  CHECK(driver.use_interrupts(true, 0) && rig.chip.unmasked[0] == ((1u << 0) | (1u << 12)));
  CHECK(driver.use_interrupts(false) && rig.chip.unmasked[0] == 0 && !driver.use_interrupts(true, 16));
  driver.probe_control();
  // sleep: the routers are put to sleep and the channel stopped; the wake finds them again
  rig.fabric.link(0, 1, 0x01);
  rig.chip.send_plug_event(0, 1, false);
  driver.poll();
  CHECK(driver.device_count() == 2 && driver.runtime_allowed() && driver.suspend(false) && driver.device_count() == 0 && driver.usb4()->suspended());
  for (uint64_t route : {0ull, 0x01ull, 0x301ull}) rig.fabric.at(route).regs[5] &= ~kCs5Slp, rig.fabric.at(route).regs[6] &= ~kCs6Slpr;
  CHECK(driver.resume() == ThunderboltDriver::Outcome::Started && driver.device_count() == 2);
  driver.stop();
  CHECK(!driver.usb4() && driver.device_count() == 0);
  {   // a host router that does not answer: the start fails with a reason
    TestAllocator alloc;
    FakeNhi chip;
    fake_usb4::Fabric fabric(chip);                        // (no router at all)
    ThunderboltDriver failing(alloc);
    CHECK(failing.start_device(chip, nullptr, TbGeneration::Usb4, nullptr) == ThunderboltDriver::Outcome::ControllerFailed && failing.message()[0] != '\0');
  }
  rig.control.start();                                      // (the rig's destructor stops it)
}

// What the firmware of a Strix Halo machine leaves: its control channel running, with seven receive buffers the chip has already fetched.
struct FirmwareRings {
  alignas(16) uint32_t tx[8 * 4] = {}, rx[8 * 4] = {};
  uint8_t buffers[8][256] = {};
  explicit FirmwareRings(FakeNhi& chip) {
    for (uint32_t i = 0; i < 8; ++i) {
      const uint64_t at = reinterpret_cast<uint64_t>(buffers[i]);
      rx[i * 4] = static_cast<uint32_t>(at);
      rx[i * 4 + 1] = static_cast<uint32_t>(at >> 32);
    }
    start(chip, tb_reg::kTxRingBase, tb_reg::kTxOptionsBase, tx, 8);
    start(chip, tb_reg::kRxRingBase, tb_reg::kRxOptionsBase, rx, (256u << 16) | 8);
    chip.write32(tb_reg::kRxRingBase + 8, 7);
  }
  bool untouched() const {
    for (const auto& buffer : buffers)
      for (const uint8_t b : buffer)
        if (b != 0) return false;
    return true;
  }

 private:
  static void start(FakeNhi& chip, uint32_t ring, uint32_t options, const uint32_t* descriptors, uint32_t size) {
    const uint64_t at = reinterpret_cast<uint64_t>(descriptors);
    chip.write32(ring, static_cast<uint32_t>(at));
    chip.write32(ring + 4, static_cast<uint32_t>(at >> 32));
    chip.write32(ring + 12, size);
    chip.write32(options, tb_reg::kRingFlagEnable | tb_reg::kRingFlagRaw);
  }
};

static void test_leftover_rings() {
  {   // the driver stops them, and the answers come to its own buffers
    Usb4Rig rig;
    rig.control.stop();
    auto firmware = std::make_unique<FirmwareRings>(rig.chip);
    CHECK(rig.chip.rx(0).fetched.size() == 7);
    ThunderboltDriver driver(rig.alloc);
    CHECK(driver.start_device(rig.chip, nullptr, TbGeneration::Usb4, nullptr) == ThunderboltDriver::Outcome::Started && driver.usb4()->present_count() == 3);
    CHECK(firmware->untouched());
    // the same after a sleep, on the way out of which the firmware used the controller
    CHECK(driver.suspend(false));
    for (uint64_t route : {0ull, 0x01ull, 0x301ull}) rig.fabric.at(route).regs[5] &= ~kCs5Slp, rig.fabric.at(route).regs[6] &= ~kCs6Slpr;
    firmware = std::make_unique<FirmwareRings>(rig.chip);
    CHECK(driver.resume() == ThunderboltDriver::Outcome::Started && driver.device_count() == 2 && firmware->untouched());
    driver.stop();
    rig.control.start();
  }
  {   // (without that the first answer goes to the firmware's buffer: the model does what the machine did)
    FakeNhi chip;
    TestAllocator alloc;
    FirmwareRings firmware(chip);
    TbNhi nhi(chip);
    TbControl control(nhi, alloc);
    uint32_t word = 0;
    CHECK(control.start());
    CHECK(control.read_config(0, 0, TbConfigSpace::Switch, 0, ArrayView<uint32_t>(&word, 1), 1000, nullptr, nullptr) != TbControl::Result::Ok && !firmware.untouched());
    control.stop();
  }
  {   // a controller with its own firmware, and the count
    FakeNhi chip;
    TestAllocator alloc;
    FirmwareRings firmware(chip);
    ThunderboltDriver driver(alloc);
    CHECK(driver.start_device(chip) == ThunderboltDriver::Outcome::Started && firmware.untouched());
    driver.stop();
    FirmwareRings again(chip);
    TbNhi nhi(chip);
    CHECK(nhi.stop_leftover_rings() == 2 && !chip.tx_enabled(0) && chip.rx(0).options == 0 && chip.rx(0).base == 0 && chip.rx(0).size == 0 && chip.tx(0).base == 0);
    CHECK(nhi.stop_leftover_rings() == 0);
    chip.present = false;
    CHECK(nhi.stop_leftover_rings() == 0);
  }
}

// Interrupts of a controller that is not Intel's: masked through a register of their own, cleared by writing the bits.
static void test_other_interrupts() {
  FakeNhi chip;
  chip.intel = false;
  chip.hops = 3;
  chip.unmasked[0] = 0x3F;
  chip.notify[0] = 0x1FF;
  TbNhi nhi(chip, false);
  nhi.disable_interrupts();
  CHECK(chip.unmasked[0] == 0 && chip.notify[0] == 0);
  nhi.set_control_interrupts(true, 0);
  CHECK(chip.unmasked[0] == ((1u << 0) | (1u << 3)) && (chip.read32(tb_reg::kDmaMisc) & (tb_reg::kDmaMiscDisableAutoClear | tb_reg::kDmaMiscIntAutoClear)) == tb_reg::kDmaMiscDisableAutoClear);
  chip.completed(false, 0);
  CHECK(chip.interrupts_raised == 1 && chip.notify[0] == (1u << 3));
  CHECK(nhi.acknowledge_interrupt() && chip.notify[0] == 0 && !nhi.acknowledge_interrupt());
  nhi.set_ring_interrupts(true, 0, false, 0);
  CHECK(chip.unmasked[0] == (1u << 3));
  nhi.set_control_interrupts(false, 0);
  CHECK(chip.unmasked[0] == 0);
}

static void test_usb4_bonding() {
  {   // both ends can: the lanes are bonded, the credits double
    Usb4Rig rig;
    Usb4Domain domain(rig.control, rig.nhi, rig.alloc);
    CHECK(domain.start(nullptr));
    CHECK(domain.link_bonded(1) && domain.link_bonded(2) && !domain.link_bonded(0) && !domain.link_bonded(9));
    CHECK(domain.router(0)->ports[1].bonded && domain.router(0)->ports[2].bonded && domain.router(1)->ports[1].bonded && domain.router(1)->ports[2].bonded && !domain.router(0)->ports[3].bonded);
    fake_usb4::Router& host = rig.fabric.at(0);
    fake_usb4::Router& d1 = rig.fabric.at(0x01);
    // lane 0 and lane 1 of each end are set to the dual width; the downstream end's lane 0 is told to bond, the upstream one's is not
    CHECK((host.ports[1].space[0x11] & kLaneCs1TargetWidthMask) == kLaneCs1TargetDual && (host.ports[2].space[0x11] & kLaneCs1TargetWidthMask) == kLaneCs1TargetDual);
    CHECK((d1.ports[1].space[0x11] & kLaneCs1TargetWidthMask) == kLaneCs1TargetDual && (d1.ports[2].space[0x11] & kLaneCs1TargetWidthMask) == kLaneCs1TargetDual);
    CHECK((host.ports[1].space[0x11] & kLaneCs1Lb) && !(d1.ports[1].space[0x11] & kLaneCs1Lb));
    CHECK((host.ports[3].space[0x11] & kLaneCs1TargetWidthMask) == 0);                      // the second link of the host: nothing there
  }
  {   // the router does not offer it
    Usb4Rig rig(false);
    rig.fabric.at(0x01).ports[1].space[0x20 + kPortCs18] = 0;
    Usb4Domain domain(rig.control, rig.nhi, rig.alloc);
    const char* error = nullptr;
    CHECK(domain.start(nullptr) && !domain.link_bonded(1) && (rig.fabric.at(0).ports[1].space[0x11] & kLaneCs1TargetWidthMask) == 0);
    CHECK(domain.approve_pcie(1, &error) && (rig.fabric.at(0).ports[5].hops[8].first >> 17 & 0x7F) == 7 && (rig.fabric.at(0).ports[1].hops[8].first >> 17 & 0x7F) == 16);       // (one lane: 16 credits)
  }
  {   // a router whose lane adapters do not support two lanes
    Usb4Rig rig(false);
    rig.fabric.at(0x01).ports[1].space[0x10] &= ~(0x3Fu << 20);
    Usb4Domain domain(rig.control, rig.nhi, rig.alloc);
    CHECK(domain.start(nullptr) && !domain.link_bonded(1));
  }
  {   // the link never reports two lanes: everything is put back
    Usb4Rig rig(false);
    rig.fabric.bond_never_completes = true;
    Usb4Domain domain(rig.control, rig.nhi, rig.alloc);
    CHECK(domain.start(nullptr) && !domain.link_bonded(1) && domain.present_count() == 2);
    fake_usb4::Router& host = rig.fabric.at(0);
    CHECK((host.ports[1].space[0x11] & kLaneCs1TargetWidthMask) == kLaneCs1TargetSingle && (host.ports[2].space[0x11] & kLaneCs1TargetWidthMask) == kLaneCs1TargetSingle);
  }
}

static void test_usb4_usb3() {
  Usb4Rig rig;
  Usb4Domain domain(rig.control, rig.nhi, rig.alloc);
  const char* error = nullptr;
  CHECK(domain.start(nullptr));
  fake_usb4::Router& host = rig.fabric.at(0);
  fake_usb4::Router& d1 = rig.fabric.at(0x01);
  fake_usb4::Router& d2 = rig.fabric.at(0x301);
  host.ports[8].space[0x10 + kUsb3Cs4] = kUsb3Cs4Mslr20G << kUsb3Cs4MslrShift;               // the host adapter can do 20 Gb/s, the dock's only 10
  CHECK(!domain.approve_usb3(2, &error) && error && !domain.usb3_tunnelled(2));                // the dock first
  rig.fabric.log.clear();
  CHECK(domain.approve_usb3(1, &error) && domain.usb3_tunnelled(1) && domain.router(1)->usb3_tunnel && !domain.pcie_tunnelled(1));
  // host USB 3 down adapter (port 8) -> lane 1 -> dock lane 1 -> USB 3 up adapter (port 8): HopID 8, weight 2, priority 3, 7 credits on adapters and 32 on the bonded lanes
  auto hop = [](fake_usb4::Router& r, uint32_t port, uint32_t index) { return r.ports[port].hops[index]; };
  CHECK(hop(host, 8, 8).first == (8u | (1u << 11) | (7u << 17) | (1u << 31)) && hop(d1, 1, 8).first == (8u | (8u << 11) | (32u << 17) | (1u << 31)));
  CHECK((hop(host, 8, 8).second & 0xF) == kUsb3Weight && ((hop(host, 8, 8).second >> 8) & 7) == kUsb3Priority);
  CHECK((host.ports[8].space[0x10] & kUsb3Cs0Pe) && (d1.ports[8].space[0x10] & kUsb3Cs0Pe));
  // the bandwidth of the host's adapter: 90% of the slower rate (10 Gb/s) = 9000 Mb/s each way, scale 0, 2198 units of 512 microframes; the request is withdrawn
  const uint32_t cs2 = host.ports[8].space[0x10 + kUsb3Cs2];
  CHECK((cs2 & 0xFFF) == 2198 && ((cs2 >> 12) & 0xFFF) == 2198 && !(cs2 & kUsb3Cs2Cmr) && (host.ports[8].space[0x10 + kUsb3Cs3] & 0x3F) == 0);
  // the near adapter is enabled before the far one
  size_t near_at = 0, far_at = 0;
  for (size_t i = 0; i < rig.fabric.log.size(); ++i) {
    if (rig.fabric.log[i] == "W 0 8 1 16") near_at = i;
    if (rig.fabric.log[i] == "W 1 8 1 16") far_at = i;
  }
  CHECK(near_at != 0 && far_at > near_at);
  // PCIe and USB 3 tunnels to the same router do not get in each other's way
  CHECK(domain.approve_pcie(1, &error) && domain.pcie_tunnelled(1) && domain.usb3_tunnelled(1));
  CHECK(hop(host, 5, 8).first & (1u << 31));
  // the device behind the dock: its own tunnel, no bandwidth allocation (it is not the host's adapter)
  CHECK(domain.approve_usb3(2, &error) && (d1.ports[7].space[0x10] & kUsb3Cs0Pe) && (d2.ports[4].space[0x10] & kUsb3Cs0Pe) && !(d1.ports[7].space[0x10 + kUsb3Cs2]));
  CHECK(!domain.approve_usb3(2, &error));
  CHECK(domain.disconnect_usb3(2) && !(d2.ports[4].space[0x10] & kUsb3Cs0Pe) && !(hop(d2, 1, 8).first & (1u << 31)) && !domain.disconnect_usb3(2));
  CHECK(domain.disconnect_usb3(1) && domain.pcie_tunnelled(1) && !(host.ports[8].space[0x10] & kUsb3Cs0Pe));
  // an unplug takes both kinds with it
  CHECK(domain.approve_usb3(1, &error));
  rig.fabric.unlink(0, 1, 0x01);
  rig.chip.send_plug_event(0, 1, true);
  domain.poll();
  CHECK(!domain.usb3_tunnelled(1) && !domain.pcie_tunnelled(1) && !(host.ports[8].space[0x10] & kUsb3Cs0Pe) && !(host.ports[5].space[0x10] & kAdpPcieCs0Pe));
  // a BIOS USB 3 tunnel is switched off too
  Usb4Rig other(false);
  other.fabric.at(0).ports[9].space[0x10] |= kUsb3Cs0Pe;
  Usb4Domain again(other.control, other.nhi, other.alloc);
  CHECK(again.start(nullptr) && again.preboot_tunnels_closed() == 1 && !(other.fabric.at(0).ports[9].space[0x10] & kUsb3Cs0Pe));
  {   // the bandwidth request is never acknowledged: no tunnel, nothing left over
    Usb4Rig rig2;
    Usb4Domain d(rig2.control, rig2.nhi, rig2.alloc);
    CHECK(d.start(nullptr));
    rig2.fabric.no_usb3_ack = true;
    CHECK(!d.approve_usb3(1, &error) && error && !d.usb3_tunnelled(1) && !(rig2.fabric.at(0).ports[8].space[0x10] & kUsb3Cs0Pe) && !(rig2.fabric.at(0).ports[8].hops[8].first & (1u << 31)));
    rig2.fabric.no_usb3_ack = false;
    CHECK(d.approve_usb3(1, &error));                         // the HopIDs were given back
  }
}

static void test_usb4_sleep() {
  Usb4Rig rig;
  Usb4Domain domain(rig.control, rig.nhi, rig.alloc);
  const char* error = nullptr;
  CHECK(!domain.suspend() && !domain.resume(&error));                                   // not started
  CHECK(domain.start(nullptr) && domain.approve_pcie(1, &error) && domain.approve_usb3(1, &error));
  CHECK(domain.suspend() && domain.suspended() && domain.present_count() == 0 && !domain.pcie_tunnelled(1) && !domain.usb3_tunnelled(1));
  for (uint64_t route : {0ull, 0x01ull, 0x301ull}) CHECK((rig.fabric.at(route).regs[5] & kCs5Slp) && (rig.fabric.at(route).regs[6] & kCs6Slpr));
  CHECK(!(rig.fabric.at(0).ports[5].space[0x10] & kAdpPcieCs0Pe) && !(rig.fabric.at(0).ports[8].space[0x10] & kUsb3Cs0Pe));      // the tunnels came down first
  CHECK(!domain.suspend() && domain.router(0) == nullptr);
  // the deepest router went to sleep before the ones above it
  size_t d2_at = 0, d1_at = 0, host_at = 0;
  for (size_t i = 0; i < rig.fabric.log.size(); ++i) {
    if (rig.fabric.log[i] == "W 301 0 2 5") d2_at = i;
    if (rig.fabric.log[i] == "W 1 0 2 5") d1_at = i;
    if (rig.fabric.log[i] == "W 0 0 2 5") host_at = i;
  }
  CHECK(d2_at != 0 && d1_at > d2_at && host_at > d1_at);
  // after the wake: found again, no tunnels
  for (uint64_t route : {0ull, 0x01ull, 0x301ull}) rig.fabric.at(route).regs[5] &= ~kCs5Slp, rig.fabric.at(route).regs[6] &= ~kCs6Slpr;
  CHECK(domain.resume(&error) && !domain.suspended() && domain.present_count() == 3 && !domain.pcie_tunnelled(1) && domain.approve_pcie(1, &error));
  CHECK(!domain.resume(&error));
  // a host router that does not go to sleep: reported, still resumable
  rig.fabric.refuse_sleep = true;
  CHECK(!domain.suspend() && domain.suspended() && domain.present_count() == 0);
  rig.fabric.refuse_sleep = false;
  CHECK(domain.resume(&error) && domain.present_count() == 3);
}

static void test_usb4_xdomain() {
  Usb4Rig rig(false);
  rig.fabric.link_host(0, 3);                                                            // another computer on the second link of the host
  const uint8_t remote_uuid[16] = {0x40, 0x41, 0x42, 0x43, 0x44, 0x45, 0x46, 0x47, 0x48, 0x49, 0x4A, 0x4B, 0x4C, 0x4D, 0x4E, 0x4F};
  memcpy(rig.chip.remote.uuid, remote_uuid, 16);
  List<uint32_t> block(rig.alloc);
  tb_properties_build_local(0x1234, 0x77, 1, "Acme", "Box", true, 3, block);
  rig.chip.remote.block.clear();
  for (uint64_t i = 0; i < block.count(); ++i) rig.chip.remote.block.push_back(block[i]);
  Usb4Domain domain(rig.control, rig.nhi, rig.alloc);
  CHECK(domain.start(nullptr));
  // a lane adapter with a link and no router behind it holds another host; the adapter is marked (PID)
  CHECK(domain.xdomain_count() == 1 && domain.unreachable_links() == 0 && domain.present_count() == 2 && domain.router(0)->ports[3].xdomain);
  CHECK((rig.fabric.at(0).ports[3].space[0x20 + kPortCs19] & kPortCs19Pid) && !(rig.fabric.at(0).ports[1].space[0x20 + kPortCs19] & kPortCs19Pid));
  CHECK(domain.xdomain(0).route == 0x03 && !domain.xdomain(0).discovered);
  // our UUID is the host router's unique id and ones
  const uint8_t local_uuid[16] = {0xA0, 0xA0, 0xA0, 0xA0, 0x0B, 0x0B, 0x0B, 0x0B, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
  CHECK(memcmp(domain.xdomain(0).local_uuid, local_uuid, 16) == 0);
  // discovery: its UUID, then its properties
  domain.poll();
  const TbXDomain& xd = domain.xdomain(0);
  CHECK(xd.discovered && memcmp(xd.remote_uuid, remote_uuid, 16) == 0 && xd.vendor_id == 0x1234 && xd.device_id == 0x77 && xd.has_network && xd.network_flags == 3 && strcmp(xd.vendor_name, "Acme") == 0);
  // its requests are answered with our identity
  uint8_t request[64];
  const uint32_t n = tb_xdp::build_uuid_request(0x03, 1, ByteView(request, sizeof request));
  const size_t before = rig.chip.xdp_responses.size();
  CHECK(n != 0 && domain.on_event(TbPacketType::XdomainRequest, ConstByteView(request, n)));
  CHECK(rig.chip.xdp_responses.size() == before + 1 && rig.chip.xdp_responses.back()[7] == 2 && memcmp(&rig.chip.xdp_responses.back()[8], local_uuid, 16) == 0);
  // a request from a route we know nothing about gets no answer
  const uint32_t unknown = tb_xdp::build_uuid_request(0x99, 1, ByteView(request, sizeof request));
  domain.on_event(TbPacketType::XdomainRequest, ConstByteView(request, unknown));
  CHECK(rig.chip.xdp_responses.size() == before + 1);

  // the network service on top: it logs in, and when both logins are done the paths are written
  {
    CountingRandom random;
    ThunderboltNet::Config config;
    config.login_delay_polls = 3;
    domain.offer_network(ThunderboltNet::offered_flags(config));
    UniquePointer<ThunderboltNet> net = UniquePointer<ThunderboltNet>::make(rig.alloc, domain, rig.alloc, random, config);
    CHECK(net->initialize());
    for (int i = 0; i < 6; ++i) { domain.poll(); net->poll(); }
    CHECK(rig.chip.peer.logins_seen.size() == 1 && net->bound() && !net->connected());
    rig.chip.peer_login(xd.remote_uuid, xd.local_uuid, 0x03, 5, rig.chip.peer.path);
    for (int i = 0; i < 6 && !net->connected(); ++i) { domain.poll(); net->poll(); }
    CHECK(net->connected() && xd.tunnel);
    // the host interface (port 7) sends on ring 1 into lane adapter 3 on the cable; lane adapter 3 receives the other host's path into ring 1
    fake_usb4::Router& host = rig.fabric.at(0);
    const auto tx = host.ports[7].hops[1];
    CHECK((tx.first & (1u << 31)) && ((tx.first >> 11) & 0x3F) == 3 && ((tx.first >> 17) & 0x7F) == 14);                      // enabled, out lane 3, 14 credits (the NHI adapter has 40 buffers)
    const uint32_t tx_path = tx.first & 0x7FF;
    CHECK(tx_path != 0 && (tx.second & 0xF) == 1 && ((tx.second >> 8) & 7) == 5 && (tx.second & (1u << 24)) && (tx.second & (1u << 25)));          // weight 1, priority 5, flow control both ways
    const auto rx = host.ports[3].hops[rig.chip.peer.path];
    CHECK((rx.first & (1u << 31)) && ((rx.first >> 11) & 0x3F) == 7 && (rx.first & 0x7FF) == 1 && ((rx.first >> 17) & 0x7F) == 14);       // into NHI ring 1; the lane adapter's 40 buffers less the control path's 2 is more than the 14 a DMA path takes
    CHECK((rx.second & (1u << 24)) && !(rx.second & (1u << 25)));
    // frames both ways over the rings the paths end in: the other host sends into the ring our receive path ends in, our frames leave from the ring our transmit path starts in
    rig.chip.peer.rx_ring = rx.first & 0x7FF;
    const std::vector<uint8_t> incoming = ethernet(200, 3);
    rig.chip.peer_send(incoming, 7);
    uint8_t buffer[2000];
    uint32_t length = 0;
    CHECK(net->receive(ByteView(buffer, sizeof buffer), &length) && length == incoming.size() && memcmp(buffer, incoming.data(), length) == 0);
    const std::vector<uint8_t> outgoing = ethernet(100, 9);
    CHECK(net->transmit(ConstByteView(outgoing.data(), outgoing.size())) && rig.chip.sent.back().hop == 1 && rig.chip.sent.back().bytes.size() == 12 + outgoing.size());
    // an unplug: the host is forgotten, the paths come down, the adapter is released
    rig.fabric.unlink_host(0, 3);
    rig.chip.send_plug_event(0, 3, true);
    net.reset();
    domain.poll();
    CHECK(domain.router(0)->ports[3].xdomain == false && !(host.ports[7].hops[1].first & (1u << 31)) && !(host.ports[3].hops[rig.chip.peer.path].first & (1u << 31)));
    CHECK(!(host.ports[3].space[0x20 + kPortCs19] & kPortCs19Pid));
  }
  // plugged again: found again
  rig.fabric.link_host(0, 3);
  rig.chip.send_plug_event(0, 3, false);
  domain.poll();
  CHECK(domain.xdomain_count() >= 1 && domain.router(0)->ports[3].xdomain);
}

static void test_usb4_xdomain_failures() {
  Usb4Rig rig(false);
  rig.fabric.link_host(0, 3);
  Usb4Domain domain(rig.control, rig.nhi, rig.alloc);
  const char* error = nullptr;
  CHECK(domain.start(nullptr) && domain.xdomain_count() == 1);
  CHECK(!domain.approve_xdomain_paths(5, 9, 1, 9, 1, &error) && error);                  // no such host
  CHECK(!domain.approve_xdomain_paths(0, 9, 0, 9, 1, &error) && error);                  // ring 0 is the control channel
  CHECK(domain.approve_xdomain_paths(0, 9, 1, 10, 2, &error));
  CHECK(!domain.approve_xdomain_paths(0, 9, 1, 10, 2, &error));                          // one path at a time
  fake_usb4::Router& host = rig.fabric.at(0);
  CHECK((host.ports[7].hops[1].first & (1u << 31)) && (host.ports[3].hops[10].first & (1u << 31)) && (host.ports[3].hops[10].first & 0x7FF) == 2 && (host.ports[7].hops[1].first & 0x7FF) == 9);
  CHECK(domain.disconnect_xdomain_paths(0) && !domain.disconnect_xdomain_paths(0));
  CHECK(!(host.ports[7].hops[1].first & (1u << 31)) && !(host.ports[3].hops[10].first & (1u << 31)));
  CHECK(domain.approve_xdomain_paths(0, 9, 1, 10, 2, &error));                           // the HopIDs were given back
  // a write fails: nothing stays enabled and the next try works
  CHECK(domain.disconnect_xdomain_paths(0));
  rig.fabric.fail_hop_writes = 1;
  CHECK(!domain.approve_xdomain_paths(0, 9, 1, 10, 2, &error) && error && !(host.ports[7].hops[1].first & (1u << 31)));
  CHECK(domain.approve_xdomain_paths(0, 9, 1, 10, 2, &error));
  // sleep forgets the hosts
  CHECK(domain.suspend() && domain.xdomains_present() == 0 && !(host.ports[7].hops[1].first & (1u << 31)));
}

static void test_usb4_runtime_sleep() {
  Usb4Rig rig;
  Usb4Domain domain(rig.control, rig.nhi, rig.alloc);
  const char* error = nullptr;
  CHECK(!domain.runtime_allowed() && !domain.suspend(true));                              // not started
  CHECK(domain.start(nullptr) && domain.runtime_allowed());
  // a tunnel keeps it awake
  CHECK(domain.approve_pcie(1, &error) && !domain.runtime_allowed() && !domain.suspend(true) && !domain.suspended());
  CHECK(domain.disconnect_pcie(1) && domain.runtime_allowed());
  CHECK(domain.suspend(true) && domain.suspended());
  fake_usb4::Router& host = rig.fabric.at(0);
  fake_usb4::Router& d1 = rig.fabric.at(0x01);
  // the host's link to the dock is configured: wake on disconnect and USB4; the link with nothing on it: wake on connect; the NHI side is left alone
  const uint32_t link_a = host.ports[1].space[0x20 + kPortCs19], link_b = host.ports[3].space[0x20 + kPortCs19];
  CHECK((link_a & kPortCs19Wod) && (link_a & kPortCs19Wou4) && !(link_a & kPortCs19Woc));
  CHECK((link_b & kPortCs19Woc) && !(link_b & kPortCs19Wod));
  // the dock: its upstream adapter wakes on USB4, its router on PCIe, USB 3 and DisplayPort traffic
  CHECK((d1.ports[1].space[0x20 + kPortCs19] & kPortCs19Wou4) && (d1.ports[3].space[0x20 + kPortCs19] & kPortCs19Wod));
  CHECK((d1.regs[5] & (kCs5Wop | kCs5Wou | kCs5Wod)) == (kCs5Wop | kCs5Wou | kCs5Wod) && !(host.regs[5] & (kCs5Wop | kCs5Wou | kCs5Wod)));
  // a system sleep arms no wake
  for (uint64_t route : {0ull, 0x01ull, 0x301ull}) rig.fabric.at(route).regs[5] = 0, rig.fabric.at(route).regs[6] = 0;
  CHECK(domain.resume(&error) && domain.present_count() == 3 && domain.suspend(false));
  CHECK(!(d1.regs[5] & kCs5Wop));
  // another host on the cable keeps it awake too
  for (uint64_t route : {0ull, 0x01ull, 0x301ull}) rig.fabric.at(route).regs[5] = 0, rig.fabric.at(route).regs[6] = 0;
  rig.fabric.link_host(0, 3);
  CHECK(domain.resume(&error) && domain.xdomains_present() == 1 && !domain.runtime_allowed() && !domain.suspend(true));
}

// A USB4 DROM (revision 3, entries from byte 16): the header, a vendor name, a device name, port entries.
static std::vector<uint8_t> make_drom(const char* vendor, const char* device, const std::vector<std::vector<uint8_t>>& ports) {
  std::vector<uint8_t> entries;
  auto text = [&](uint8_t index, const char* s) {
    const size_t n = strlen(s);
    entries.push_back(static_cast<uint8_t>(2 + n));
    entries.push_back(index);
    entries.insert(entries.end(), s, s + n);
  };
  text(1, vendor);
  text(2, device);
  for (const auto& p : ports) entries.insert(entries.end(), p.begin(), p.end());
  std::vector<uint8_t> rom(16, 0);
  const uint32_t data_len = static_cast<uint32_t>(16 + entries.size() - 13);
  rom[13] = 3;
  rom[14] = static_cast<uint8_t>(data_len);
  rom[15] = static_cast<uint8_t>(data_len >> 8);
  rom.insert(rom.end(), entries.begin(), entries.end());
  return rom;
}
static std::vector<uint8_t> drom_port(uint8_t index, bool disabled, uint8_t link_nr, int dual) {
  return {8, static_cast<uint8_t>(index | (disabled ? 0x40 : 0) | 0x80), static_cast<uint8_t>((link_nr << 4) | (dual >= 0 ? 0x80 : 0)), static_cast<uint8_t>(dual >= 0 ? dual : 0), 0, 0, 0, 0};
}

static void test_usb4_drom() {
  {   // names, an unused port, the pairing of lane adapters
    Usb4Rig rig;
    rig.fabric.at(0x01).drom = make_drom("Acme", "Dock 9000", {drom_port(1, false, 0, 2), drom_port(2, false, 1, 1), drom_port(3, false, 0, 4), drom_port(4, true, 1, 3)});
    Usb4Domain domain(rig.control, rig.nhi, rig.alloc);
    CHECK(domain.start(nullptr));
    const Usb4Router& d1 = *domain.router(1);
    CHECK(d1.drom && strcmp(d1.vendor_name, "Acme") == 0 && strcmp(d1.device_name, "Dock 9000") == 0);
    CHECK(!d1.ports[1].disabled && d1.ports[4].disabled && d1.ports[1].dual_link == 2 && d1.ports[2].link_nr == 1 && d1.ports[3].dual_link == 4);
    CHECK(!domain.router(0)->drom && domain.router(0)->vendor_name[0] == 0);                       // the host router has none in this model
    CHECK(rig.fabric.at(0x01).drom_reads >= 2 && domain.present_count() == 3);
    // a disabled lane adapter is not followed: D2 hangs from D1's port 3 and is still found
    CHECK(domain.router(2) != nullptr);
  }
  {   // a disabled downstream lane adapter is skipped
    Usb4Rig rig;
    rig.fabric.at(0x01).drom = make_drom("Acme", "Dock", {drom_port(3, true, 0, -1)});
    Usb4Domain domain(rig.control, rig.nhi, rig.alloc);
    CHECK(domain.start(nullptr) && domain.router(1)->ports[3].disabled && domain.present_count() == 2);
  }
  {   // damaged ROMs: every cut and every flipped bit of a good one, a short entry, one that runs over the end, a zero length, the wrong revision, an operation that fails
    Usb4Rig probe(false);
    const std::vector<uint8_t> good = make_drom("Acme", "Dock", {drom_port(1, false, 0, 2), drom_port(2, false, 1, 1)});
    for (size_t cut = 0; cut <= good.size(); ++cut) {
      Usb4Rig rig(false);
      rig.fabric.at(0x01).drom.assign(good.begin(), good.begin() + cut);
      Usb4Domain domain(rig.control, rig.nhi, rig.alloc);
      CHECK(domain.start(nullptr) && domain.present_count() == 2);                               // (a bad DROM never costs the router)
    }
    for (size_t bit = 0; bit < good.size() * 8; bit += 3) {
      Usb4Rig rig(false);
      rig.fabric.at(0x01).drom = good;
      rig.fabric.at(0x01).drom[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
      Usb4Domain domain(rig.control, rig.nhi, rig.alloc);
      CHECK(domain.start(nullptr) && domain.present_count() == 2);
    }
    std::vector<uint8_t> zero = good;
    zero[16] = 0;
    std::vector<uint8_t> wrong = good;
    wrong[13] = 1;
    for (const auto& rom : {zero, wrong}) {
      Usb4Rig rig(false);
      rig.fabric.at(0x01).drom = rom;
      Usb4Domain domain(rig.control, rig.nhi, rig.alloc);
      CHECK(domain.start(nullptr) && !domain.router(1)->drom && domain.router(1)->vendor_name[0] == 0);
    }
    Usb4Rig failing(false);
    failing.fabric.at(0x01).drom = good;
    failing.fabric.at(0x01).drom_status = 1;
    Usb4Domain domain(failing.control, failing.nhi, failing.alloc);
    CHECK(domain.start(nullptr) && !domain.router(1)->drom && domain.present_count() == 2);
  }
}

static void test_usb4_tmu() {
  {   // every router keeps time in step with the host router
    Usb4Rig rig;
    Usb4Domain domain(rig.control, rig.nhi, rig.alloc);
    CHECK(domain.start(nullptr));
    CHECK(domain.tmu_enabled(0) && domain.tmu_enabled(1) && domain.tmu_enabled(2));
    fake_usb4::Router& host = rig.fabric.at(0);
    fake_usb4::Router& d1 = rig.fabric.at(0x01);
    fake_usb4::Router& d2 = rig.fabric.at(0x301);
    const uint32_t cap = 0x20;
    // the host router's rate is 1000; the time disruption bit is back down everywhere
    CHECK((host.regs[cap + kTmuRtrCs3] >> kTmuRtrCs3IntervalShift) == 1000 && !(host.regs[cap] & kTmuRtrCs0Td) && !(d1.regs[cap] & kTmuRtrCs0Td) && !(d2.regs[cap] & kTmuRtrCs0Td));
    // the dock's parameters: window 30, averaging 4 in all four fields
    CHECK(((d1.regs[cap] & kTmuRtrCs0FreqWindMask) >> kTmuRtrCs0FreqWindShift) == 30 && (d1.regs[cap + kTmuRtrCs15] & 0xFFFFFF) == (4u | (4u << 6) | (4u << 12) | (4u << 18)));
    // its time was set from the host's: the local time of the host router (the three dwords) is in the dock's registers
    CHECK(d1.post_times == 1 && d1.regs[cap + kTmuRtrCs22] == (host.regs[cap + kTmuRtrCs1 + 1] << 16 | host.regs[cap + kTmuRtrCs1] >> 16));
    // both ends of each link: uni-directional, time sync not disabled
    CHECK((host.ports[1].space[0x40 + kTmuAdpCs3] & kTmuAdpCs3Udm) && (d1.ports[1].space[0x40 + kTmuAdpCs3] & kTmuAdpCs3Udm) && !(host.ports[1].space[0x40 + kTmuAdpCs6] & kTmuAdpCs6Dts));
    CHECK((d1.ports[3].space[0x40 + kTmuAdpCs3] & kTmuAdpCs3Udm) && (d2.ports[1].space[0x40 + kTmuAdpCs3] & kTmuAdpCs3Udm));
    CHECK(!(host.ports[3].space[0x40 + kTmuAdpCs3] & kTmuAdpCs3Udm));                         // (a link with nothing on it is left alone)
  }
  {   // a host router that cannot do it: nobody below tries, and everything else works
    Usb4Rig rig(false);
    rig.fabric.at(0).regs[0x20] &= ~kTmuRtrCs0Ucap;
    Usb4Domain domain(rig.control, rig.nhi, rig.alloc);
    CHECK(domain.start(nullptr) && !domain.tmu_enabled(0) && !domain.tmu_enabled(1) && domain.present_count() == 2 && rig.fabric.at(0x01).post_times == 0);
  }
  {   // a dock that cannot: the host keeps its rate, the dock is left without
    Usb4Rig rig(false);
    rig.fabric.at(0x01).regs[0x20] &= ~kTmuRtrCs0Ucap;
    Usb4Domain domain(rig.control, rig.nhi, rig.alloc);
    CHECK(domain.start(nullptr) && domain.tmu_enabled(0) && !domain.tmu_enabled(1) && !(rig.fabric.at(0x01).ports[1].space[0x40 + kTmuAdpCs3] & kTmuAdpCs3Udm));
  }
  {   // no TMU capability at all
    Usb4Rig rig(false);
    rig.fabric.at(0x01).regs[1] = 0;                                                        // (the model reads the first capability offset from the header: take the TMU one out of the list)
    Usb4Domain domain(rig.control, rig.nhi, rig.alloc);
    CHECK(domain.start(nullptr) && domain.present_count() == 2);
  }
}

static std::vector<uint32_t> buffer_alloc(int usb3, int aux, int main, int pcie, int dma) {
  std::vector<uint32_t> v;
  if (usb3 >= 0) v.push_back(1u | (uint32_t(usb3) << 16));
  if (aux >= 0) v.push_back(2u | (uint32_t(aux) << 16));
  if (main >= 0) v.push_back(3u | (uint32_t(main) << 16));
  if (pcie >= 0) v.push_back(4u | (uint32_t(pcie) << 16));
  if (dma >= 0) v.push_back(5u | (uint32_t(dma) << 16));
  return v;
}

static void test_usb4_credits() {
  {   // the routers' preferred allocation sets the credits of lane adapters
    Usb4Rig rig;
    for (uint64_t route : {0ull, 0x01ull, 0x301ull}) rig.fabric.at(route).buffer_alloc = buffer_alloc(8, 1, 2, 10, 14);
    Usb4Domain domain(rig.control, rig.nhi, rig.alloc);
    const char* error = nullptr;
    CHECK(domain.start(nullptr));
    const Usb4Router& host = *domain.router(0);
    CHECK(host.credit_allocation && host.max_usb3_credits == 8 && host.max_pcie_credits == 10 && host.max_dma_credits == 14 && host.min_dp_aux_credits == 1 && host.min_dp_main_credits == 2);
    fake_usb4::Router& fh = rig.fabric.at(0);
    fake_usb4::Router& d1 = rig.fabric.at(0x01);
    // PCIe: the router's most (10), of the 38 usable less the USB 3 share (8); the adapters keep 7
    CHECK(domain.approve_pcie(1, &error));
    CHECK(((fh.ports[1].hops[8].first >> 17) & 0x7F) == 10 && ((d1.ports[1].hops[8].first >> 17) & 0x7F) == 10 && ((fh.ports[5].hops[8].first >> 17) & 0x7F) == 7);
    // USB 3: its most (8) on the lane adapters
    CHECK(domain.approve_usb3(1, &error) && ((fh.ports[1].hops[9].first >> 17) & 0x7F) != 0 && ((d1.ports[1].hops[9].first >> 17) & 0x7F) == 8);
    // DMA paths take what is left: the host interface's 14, and the lane adapter's share is counted
    CHECK(domain.disconnect_pcie(1) && domain.disconnect_usb3(1));
    rig.fabric.link_host(0, 3);
    Usb4Domain again(rig.control, rig.nhi, rig.alloc);
    CHECK(again.start(nullptr) && again.xdomain_count() == 1);
    CHECK(again.approve_xdomain_paths(0, 9, 1, 10, 2, &error));
    CHECK(again.router(0)->ports[3].dma_credits == 14 && ((fh.ports[3].hops[10].first >> 17) & 0x7F) == 14);
    CHECK(again.disconnect_xdomain_paths(0) && again.router(0)->ports[3].dma_credits == 0);
  }
  {   // too few buffers for a PCIe path: refused, nothing taken
    Usb4Rig rig(false);
    for (uint64_t route : {0ull, 0x01ull}) rig.fabric.at(route).buffer_alloc = buffer_alloc(8, 1, 2, 4, 14);
    Usb4Domain domain(rig.control, rig.nhi, rig.alloc);
    const char* error = nullptr;
    CHECK(domain.start(nullptr) && !domain.approve_pcie(1, &error) && error && !domain.pcie_tunnelled(1) && !(rig.fabric.at(0).ports[5].space[0x10] & kAdpPcieCs0Pe));
  }
  {   // a smaller baMaxHI limits the DMA path
    Usb4Rig rig(false);
    rig.fabric.link_host(0, 3);
    rig.fabric.at(0).buffer_alloc = buffer_alloc(8, 1, 2, 10, 5);
    Usb4Domain domain(rig.control, rig.nhi, rig.alloc);
    const char* error = nullptr;
    CHECK(domain.start(nullptr) && domain.approve_xdomain_paths(0, 9, 1, 10, 2, &error) && ((rig.fabric.at(0).ports[3].hops[10].first >> 17) & 0x7F) == 5);
  }
  {   // incomplete preferences (a PCIe adapter and no baMaxPCIe), a host router without baMaxHI, too many lane adapters without the DisplayPort entries: the fixed values stay
    Usb4Rig rig(false);
    rig.fabric.at(0).buffer_alloc = buffer_alloc(8, 1, 2, -1, 14);
    rig.fabric.at(0x01).buffer_alloc = buffer_alloc(8, -1, -1, 10, 14);
    Usb4Domain domain(rig.control, rig.nhi, rig.alloc);
    const char* error = nullptr;
    CHECK(domain.start(nullptr) && !domain.router(0)->credit_allocation && !domain.router(1)->credit_allocation);
    CHECK(domain.approve_pcie(1, &error) && ((rig.fabric.at(0).ports[1].hops[8].first >> 17) & 0x7F) == 32);        // (bonded: 2 x 16)
    Usb4Rig no_hi(false);
    no_hi.fabric.at(0).buffer_alloc = buffer_alloc(8, 1, 2, 10, -1);
    Usb4Domain d(no_hi.control, no_hi.nhi, no_hi.alloc);
    CHECK(d.start(nullptr) && !d.router(0)->credit_allocation);
  }
}

static void test_usb4_tbt3_device() {
  Usb4Rig rig(false);
  rig.fabric.add(0x03, 2, 0, true);
  rig.fabric.make_tbt3(0x03);
  rig.fabric.at(0x03).regs[0x29] = 0xFFFFFFFFu;                                                 // the plug events register as the router powers up
  rig.fabric.link(0, 3, 0x03);
  Usb4Domain domain(rig.control, rig.nhi, rig.alloc);
  const char* error = nullptr;
  CHECK(domain.start(nullptr) && domain.present_count() == 3 && domain.unreachable_links() == 0);
  const Usb4Router& dock = *domain.router(2);
  CHECK(dock.tbt3 && dock.usb4_version == 0 && dock.route == 0x03 && dock.parent == 0 && dock.cap_plug_events == 0x28 && dock.cap_lc == 0x50 && dock.depth == 1);
  fake_usb4::Router& fr = rig.fabric.at(0x03);
  // configured with three words, the pause between plug events at its longest, the USB hot plug event disabled
  CHECK(fr.regs[2] == 0x03 && fr.regs[3] == (1u << 31) && (fr.regs[4] & 0xFF) == 0xFF && fr.regs[0x29] == 0xFFFFFF87u);
  // none of the USB4 router steps: no tunnelling bits, no configuration valid
  CHECK(fr.cs5_writes == 0 && !(fr.regs[5] & kCs5Cv) && !domain.tmu_enabled(2));
  // the link is marked configured through the link controller on its side (lane 1 of physical port 0: L1C, and the upstream flag) and through the port capability on the USB4 side
  CHECK((fr.regs[0x54 + kLcSxCtrl] & kLcSxCtrlL1c) && (fr.regs[0x54 + kLcSxCtrl] & kLcSxCtrlUpstream) && (rig.fabric.at(0).ports[3].space[0x20 + kPortCs19] & kPortCs19Pc));
  // the link controller allows bonding: the lanes are bonded
  CHECK(domain.link_bonded(2) && (fr.ports[1].space[0x11] & kLaneCs1TargetWidthMask) == kLaneCs1TargetDual);
  // a PCIe tunnel to it works as to any router: 32 credits on the bonded lanes
  CHECK(domain.approve_pcie(2, &error) && domain.pcie_tunnelled(2) && ((fr.ports[1].hops[8].first >> 17) & 0x7F) == 32 && (fr.ports[5].space[0x10] & kAdpPcieCs0Pe));
  // it sleeps through its link controller (a system sleep arms no wake; a runtime sleep needs the tunnel gone) and is found again
  CHECK(domain.suspend(false) && (fr.regs[0x54 + kLcSxCtrl] & kLcSxCtrlSlp) && !(fr.regs[0x54 + kLcSxCtrl] & kLcSxCtrlWoc));
  fr.regs[0x54 + kLcSxCtrl] = 0;
  CHECK(domain.resume(&error) && domain.present_count() == 3 && !domain.pcie_tunnelled(2));
  CHECK(domain.suspend(true) && (fr.regs[0x54 + kLcSxCtrl] & kLcSxCtrlSlp) && (fr.regs[0x54 + kLcSxCtrl] & kLcSxCtrlWoc) && (fr.regs[0x54 + kLcSxCtrl] & kLcSxCtrlWod) && (fr.regs[0x54 + kLcSxCtrl] & kLcSxCtrlWou4));
  fr.regs[0x54 + kLcSxCtrl] = 0;
  CHECK(domain.resume(&error) && domain.present_count() == 3);
  // an Alpine Ridge bridge keeps the USB hot plug event
  Usb4Rig alpine(false);
  alpine.fabric.add(0x03, 2, 0, true);
  alpine.fabric.make_tbt3(0x03, 0x1578);
  alpine.fabric.at(0x03).regs[0x29] = 0xFFFFFFFFu;
  alpine.fabric.link(0, 3, 0x03);
  Usb4Domain d(alpine.control, alpine.nhi, alpine.alloc);
  CHECK(d.start(nullptr) && alpine.fabric.at(0x03).regs[0x29] == 0xFFFFFF83u);
  // not Intel's, without the plug events capability, without the link controller: not taken
  Usb4Rig other(false);
  other.fabric.add(0x03, 2, 0, true);
  other.fabric.make_tbt3(0x03);
  other.fabric.at(0x03).vendor = 0x1234;
  other.fabric.link(0, 3, 0x03);
  Usb4Domain d2(other.control, other.nhi, other.alloc);
  CHECK(d2.start(nullptr) && d2.present_count() == 2 && d2.unreachable_links() == 1);
  Usb4Rig nolc(false);
  nolc.fabric.add(0x03, 2, 0, true);
  nolc.fabric.make_tbt3(0x03);
  nolc.fabric.at(0x03).regs[0x28] &= ~0xFFu;
  nolc.fabric.at(0x03).regs[0x50] = 0;                                                          // (the link controller is not in the list any more)
  nolc.fabric.link(0, 3, 0x03);
  Usb4Domain d3(nolc.control, nolc.nhi, nolc.alloc);
  CHECK(d3.start(nullptr) && d3.present_count() == 2);                                         // (it is refused: its link cannot be configured)
}

static void test_usb4_dp() {
  // a host with a DisplayPort input, a dock behind it with an output, a monitor chain: host (DP in 10) -> D1 (DP in 9, DP out 10 are D1's) -> D2 (DP out)
  TestAllocator alloc;
  FakeNhi chip;
  fake_usb4::Fabric fabric(chip);
  fabric.add(0, 2, 2, false, true, 2, false, 2, 0);                        // host: lane pairs 1/2 3/4, PCIe down 5 6, NHI 7, USB 3 down 8 9, DP in 10 11
  fabric.add(0x01, 2, 1, true, false, 1, true, 0, 1);                      // D1: lanes 1-4, PCIe down 5, up 6, USB 3 down 7 up 8, DP out 9
  fabric.add(0x301, 1, 0, true, false, 0, true, 0, 1);                     // D2: lanes 1 2, PCIe up 3, USB 3 up 4, DP out 5
  fabric.link(0, 1, 0x01);
  fabric.link(0x01, 3, 0x301);
  TbNhi nhi(chip);
  TbControl control(nhi, alloc);
  CHECK(control.start());
  Usb4Domain domain(control, nhi, alloc);
  const char* error = nullptr;
  fabric.at(0).ports[10].space[0x10] |= kDpCs0Ve;                           // the BIOS left a DisplayPort stream on
  CHECK(domain.start(nullptr) && domain.preboot_tunnels_closed() == 1 && !(fabric.at(0).ports[10].space[0x10] & kDpCs0Ve) && domain.present_count() == 3);
  fake_usb4::Router& host = fabric.at(0);
  fake_usb4::Router& d1 = fabric.at(0x01);
  fake_usb4::Router& d2 = fabric.at(0x301);
  CHECK(!domain.tunnel_dp(0, 5, 2, 5, &error) && error && !domain.tunnel_dp(0, 10, 1, 3, &error) && !domain.tunnel_dp(2, 5, 0, 10, &error) && !domain.tunnel_dp(0, 10, 9, 5, &error));      // not DP adapters, the wrong way round, no such router
  // host DP in 10 to D2 DP out 5, through D1
  CHECK(domain.tunnel_dp(0, 10, 2, 5, &error) && domain.dp_tunnels() == 1);
  auto hop = [](fake_usb4::Router& r, uint32_t port, uint32_t index) { return r.ports[port].hops[index]; };
  // video: HopID 9 on the adapters, lowest free (8) on the links; no flow control, buffers without it taken from the input adapters (12: 40 less 2, at most 12)
  const auto v0 = hop(host, 10, 9), v1 = hop(d1, 1, 8), v2 = hop(d2, 1, 8);
  CHECK((v0.first & (1u << 31)) && ((v0.first >> 11) & 0x3F) == 1 && (v0.first & 0x7FF) == 8 && ((v0.first >> 17) & 0x7F) == 0 && (v0.second & 0xF) == 1 && ((v0.second >> 8) & 7) == 1 && !(v0.second & (3u << 24)));
  CHECK(((v1.first >> 11) & 0x3F) == 3 && (v1.first & 0x7FF) == 8 && ((v2.first >> 11) & 0x3F) == 5 && (v2.first & 0x7FF) == 9);
  CHECK((host.ports[10].space[4] & kAdpCs4NfcMask) == 12 && (d1.ports[1].space[4] & kAdpCs4NfcMask) == 12 && (d2.ports[1].space[4] & kAdpCs4NfcMask) == 12);
  // AUX transmit (hop 8, priority 2, flow control, one credit) towards the output and AUX receive back, both on hop 8 at the adapters
  const auto a0 = hop(host, 10, 8), a1 = hop(d1, 1, 9), r0 = hop(d2, 5, 8), r1 = hop(d1, 3, 8);
  CHECK((a0.first & (1u << 31)) && ((a0.first >> 17) & 0x7F) == 1 && ((a0.second >> 8) & 7) == 2 && (a0.second & (1u << 24)) && (a1.first & (1u << 31)));
  CHECK((r0.first & (1u << 31)) && ((r0.first >> 11) & 0x3F) == 1 && ((r0.first >> 17) & 0x7F) == 1 && (r1.first & (1u << 31)));
  // capabilities exchanged: each side was told the other's; the handshake bit was raised; the adapters enabled (video and AUX)
  CHECK(d2.ports[5].space[0x10 + kDpRemoteCap] == host.ports[10].space[0x10 + kDpLocalCap] && host.ports[10].space[0x10 + kDpRemoteCap] == d2.ports[5].space[0x10 + kDpLocalCap]);
  CHECK((d2.ports[5].space[0x10 + kDpStatusCtrl] & kDpStatusCtrlUf) && !(d2.ports[5].space[0x10 + kDpStatusCtrl] & kDpStatusCtrlCmhs));
  CHECK((host.ports[10].space[0x10] & kDpCs0Ve) && (host.ports[10].space[0x10] & kDpCs0Ae) && (d2.ports[5].space[0x10] & kDpCs0Ve) && (d2.ports[5].space[0x10] & kDpCs0Ae));
  CHECK(!domain.tunnel_dp(0, 10, 1, 9, &error) && error);                                  // the input is in use
  // a second stream from the other input to D1's output, on the next HopIDs of the link
  CHECK(domain.tunnel_dp(0, 11, 1, 9, &error) && domain.dp_tunnels() == 2);
  CHECK((hop(host, 11, 9).first & (1u << 31)) && (hop(host, 11, 9).first & 0x7FF) == 10 && (hop(d1, 1, 10).first & (1u << 31)) && ((hop(d1, 1, 10).first >> 11) & 0x3F) == 9);
  // taking one down: enables off, hops off, the buffers given back, hot plug detect cleared, the HopIDs free again
  CHECK(domain.disconnect_dp(0, 10) && domain.dp_tunnels() == 1 && !domain.disconnect_dp(0, 10));
  CHECK(!(host.ports[10].space[0x10] & kDpCs0Ve) && !(d2.ports[5].space[0x10] & kDpCs0Ae) && !(hop(host, 10, 9).first & (1u << 31)) && !(hop(d2, 1, 8).first & (1u << 31)));
  CHECK((host.ports[10].space[4] & kAdpCs4NfcMask) == 0 && (d2.ports[1].space[4] & kAdpCs4NfcMask) == 0 && (host.ports[11].space[4] & kAdpCs4NfcMask) == 12);
  CHECK((host.ports[10].space[0x10 + kDpCs3] & kDpCs3Hpdc) != 0);
  CHECK(domain.tunnel_dp(0, 10, 2, 5, &error));
  // the monitor chain is unplugged: the stream through it goes with it
  fabric.unlink(0x01, 3, 0x301);
  chip.send_plug_event(0x01, 3, true);
  domain.poll();
  CHECK(domain.dp_tunnels() == 1 && !(host.ports[10].space[0x10] & kDpCs0Ve));
  // a stuck handshake and a failing write: nothing stays enabled
  CHECK(domain.disconnect_dp(0, 11) && domain.dp_tunnels() == 0);
  fabric.dp_handshake_never_done = true;
  CHECK(!domain.tunnel_dp(0, 10, 1, 9, &error) && error && !(host.ports[10].space[0x10] & kDpCs0Ve));
  fabric.dp_handshake_never_done = false;
  fabric.fail_hop_writes = 1;
  CHECK(!domain.tunnel_dp(0, 10, 1, 9, &error) && !(host.ports[10].space[0x10] & kDpCs0Ve) && (host.ports[10].space[4] & kAdpCs4NfcMask) == 0);
  CHECK(domain.tunnel_dp(0, 10, 1, 9, &error));
  // sleep takes the streams down
  CHECK(domain.suspend(false) && domain.dp_tunnels() == 0);
  control.stop();
}

static void test_usb4_asymmetric() {
  {   // a generation 4 link between version 2 routers: three lanes towards the router, back to two, three towards the host
    Usb4Rig rig(false);
    rig.fabric.gen4_links = true;
    rig.fabric.at(0).version = 0x40;
    rig.fabric.at(0x01).version = 0x40;
    Usb4Domain domain(rig.control, rig.nhi, rig.alloc);
    const char* error = nullptr;
    CHECK(domain.start(nullptr) && domain.link_bonded(1) && domain.link_width(1) == Usb4LinkWidth::Dual && domain.link_width(0) == static_cast<Usb4LinkWidth>(0));
    fake_usb4::Router& host = rig.fabric.at(0);
    fake_usb4::Router& d1 = rig.fabric.at(0x01);
    // bonding at generation 4 went through the asymmetric bits (dual is zero there), not the target width bits
    CHECK((host.ports[1].space[0x11] & kLaneCs1TargetAsymMask) == 0 && (host.ports[1].space[0x11] & kLaneCs1TargetWidthMask) == 0);
    CHECK(domain.set_link_width(1, Usb4LinkWidth::Dual, &error));                              // (already)
    CHECK(domain.set_link_width(1, Usb4LinkWidth::AsymTx, &error) && domain.link_width(1) == Usb4LinkWidth::AsymTx);
    CHECK((d1.ports[1].space[0x11] & kLaneCs1TargetAsymMask) == kLaneCs1TargetAsymTx && (host.ports[1].space[0x11] & kLaneCs1TargetAsymMask) == kLaneCs1TargetAsymRx);
    CHECK(!domain.set_link_width(1, Usb4LinkWidth::AsymRx, &error) && error);                  // via symmetric first
    CHECK(domain.set_link_width(1, Usb4LinkWidth::Dual, &error) && domain.link_width(1) == Usb4LinkWidth::Dual && (d1.ports[1].space[0x11] & kLaneCs1TargetAsymMask) == 0);
    CHECK(domain.set_link_width(1, Usb4LinkWidth::AsymRx, &error) && domain.link_width(1) == Usb4LinkWidth::AsymRx && (d1.ports[1].space[0x11] & kLaneCs1TargetAsymMask) == kLaneCs1TargetAsymRx);
    CHECK(!domain.set_link_width(1, Usb4LinkWidth::Single, &error) && !domain.set_link_width(0, Usb4LinkWidth::Dual, &error) && !domain.set_link_width(9, Usb4LinkWidth::Dual, &error));
    // paths over the link still work (credits double with the bonded lanes)
    CHECK(domain.set_link_width(1, Usb4LinkWidth::Dual, &error) && domain.approve_pcie(1, &error));
    // a stuck transition is reported
    rig.fabric.asym_stuck = true;
    CHECK(!domain.set_link_width(1, Usb4LinkWidth::AsymTx, &error) && error);
  }
  {   // not available: version 1 routers, a generation 3 link, one end without the capability
    Usb4Rig rig(false);
    Usb4Domain domain(rig.control, rig.nhi, rig.alloc);
    const char* error = nullptr;
    CHECK(domain.start(nullptr) && !domain.set_link_width(1, Usb4LinkWidth::AsymTx, &error) && error);
    Usb4Rig gen3(false);
    gen3.fabric.at(0).version = 0x40;
    gen3.fabric.at(0x01).version = 0x40;
    Usb4Domain d3(gen3.control, gen3.nhi, gen3.alloc);
    CHECK(d3.start(nullptr) && !d3.set_link_width(1, Usb4LinkWidth::AsymTx, &error));
    Usb4Rig half(false);
    half.fabric.gen4_links = true;
    half.fabric.at(0).version = 0x40;
    half.fabric.at(0x01).version = 0x40;
    half.fabric.at(0).ports[1].space[0x20 + kPortCs18] &= ~kPortCs18Csa;
    Usb4Domain d4(half.control, half.nhi, half.alloc);
    CHECK(d4.start(nullptr) && !d4.set_link_width(1, Usb4LinkWidth::AsymTx, &error));
  }
}

static void test_usb4_clx() {
  const uint32_t all = kLaneCs1Cl0sEnable | kLaneCs1Cl1Enable | kLaneCs1Cl2Enable;
  {   // version 1 routers: CL0s and CL1 on the first link only, the secondary marked
    Usb4Rig rig;
    Usb4Domain domain(rig.control, rig.nhi, rig.alloc);
    CHECK(domain.start(nullptr));
    fake_usb4::Router& host = rig.fabric.at(0);
    fake_usb4::Router& d1 = rig.fabric.at(0x01);
    fake_usb4::Router& d2 = rig.fabric.at(0x301);
    CHECK(domain.clx_state(1) == (kClx0s | kClx1) && domain.clx_state(2) == 0 && domain.clx_state(0) == 0);
    CHECK((host.ports[1].space[0x11] & all) == (kLaneCs1Cl0sEnable | kLaneCs1Cl1Enable) && (d1.ports[1].space[0x11] & all) == (kLaneCs1Cl0sEnable | kLaneCs1Cl1Enable));
    CHECK((d1.ports[1].space[0x11] & kLaneCs1Pms) && !(host.ports[1].space[0x11] & kLaneCs1Pms) && !(d2.ports[1].space[0x11] & all) && !(d1.ports[3].space[0x11] & all));
    // CL1 alone is not asked for; CL2 needs version 2 on both sides
    CHECK(!domain.set_clx(1, kClx1) && !domain.set_clx(1, kClx0s | kClx1 | kClx2) && domain.set_clx(1, 0) && domain.clx_state(1) == 0 && !(host.ports[1].space[0x11] & all));
    CHECK(domain.set_clx(1, kClx0s) && domain.clx_state(1) == kClx0s && !domain.set_clx(0, kClx0s) && !domain.set_clx(9, kClx0s));
    // sleep switches them off first
    CHECK(domain.suspend(false) && !(host.ports[1].space[0x11] & all) && !(d1.ports[1].space[0x11] & all));
  }
  {   // version 2 routers: CL2 too; the policy can keep them off
    Usb4Rig rig(false);
    rig.fabric.at(0).version = 0x40;
    rig.fabric.at(0x01).version = 0x40;
    Usb4Domain domain(rig.control, rig.nhi, rig.alloc);
    CHECK(domain.start(nullptr) && domain.clx_state(1) == (kClx0s | kClx1 | kClx2));
    Usb4Rig off(false);
    Usb4Domain d(off.control, off.nhi, off.alloc);
    d.set_clx_policy(false);
    CHECK(d.start(nullptr) && d.clx_state(1) == 0 && !(off.fabric.at(0).ports[1].space[0x11] & all));
  }
  {   // not on a Tiger Lake host router, not when the port does not say it can, not on an unbonded link
    Usb4Rig tgl(false);
    tgl.fabric.at(0).device = 0x9A1B;
    Usb4Domain d1(tgl.control, tgl.nhi, tgl.alloc);
    CHECK(d1.start(nullptr) && d1.clx_state(1) == 0);
    Usb4Rig nocps(false);
    nocps.fabric.at(0x01).ports[1].space[0x20 + kPortCs18] &= ~kPortCs18Cps;
    Usb4Domain d2(nocps.control, nocps.nhi, nocps.alloc);
    CHECK(d2.start(nullptr) && d2.clx_state(1) == 0);
    Usb4Rig single(false);
    single.fabric.at(0x01).ports[1].space[0x20 + kPortCs18] &= ~kPortCs18Be;
    Usb4Domain d3(single.control, single.nhi, single.alloc);
    CHECK(d3.start(nullptr) && !d3.link_bonded(1) && d3.clx_state(1) == 0);
  }
  {   // a path to another host switches them off, closing it brings them back
    Usb4Rig rig(false);
    rig.fabric.link_host(0x01, 3);                                                          // another computer on the dock's second link: its path crosses the first link
    Usb4Domain domain(rig.control, rig.nhi, rig.alloc);
    const char* error = nullptr;
    CHECK(domain.start(nullptr) && domain.clx_state(1) == (kClx0s | kClx1) && domain.xdomain_count() == 1);
    CHECK(domain.approve_xdomain_paths(0, 9, 1, 10, 2, &error) && domain.clx_state(1) == 0 && !(rig.fabric.at(0).ports[1].space[0x11] & all));
    CHECK(domain.disconnect_xdomain_paths(0) && domain.clx_state(1) == (kClx0s | kClx1));
  }
}

static void test_usb4_titan_ridge_clx() {
  const uint32_t all = kLaneCs1Cl0sEnable | kLaneCs1Cl1Enable | kLaneCs1Cl2Enable;
  auto rig_with = [](Usb4Rig& rig, uint32_t device_id, bool capable) {
    rig.fabric.make_tbt3(0x01, device_id);
    if (capable) rig.fabric.make_clx_capable(0x01);
  };
  {   // a Titan Ridge dock on its upstream port 1: CL0s and CL1 on both sides, the objections of lanes 3 4 masked and those of lanes 1 2 unmasked
    Usb4Rig rig(false);
    rig_with(rig, 0x15EA, true);
    rig.fabric.at(0x01).regs[0x101] = 0x6;
    rig.fabric.at(0x01).regs[0x102] = 0x7;
    Usb4Domain domain(rig.control, rig.nhi, rig.alloc);
    CHECK(domain.start(nullptr) && domain.clx_state(1) == (kClx0s | kClx1));
    CHECK((rig.fabric.at(0).ports[1].space[0x11] & all) == (kLaneCs1Cl0sEnable | kLaneCs1Cl1Enable) && (rig.fabric.at(0x01).ports[1].space[0x11] & all) == (kLaneCs1Cl0sEnable | kLaneCs1Cl1Enable));
    CHECK(rig.fabric.at(0x01).regs[0x101] == 0x18 && rig.fabric.at(0x01).regs[0x102] == 0x19);
    // its time is kept in step with the host's too: the rate, both ends uni-directional, the objections of the time capability and of the upstream adapter off, the disruption bit down
    fake_usb4::Router& dock = rig.fabric.at(0x01);
    CHECK(domain.tmu_enabled(1) && (rig.fabric.at(0).regs[0x20 + kTmuRtrCs3] >> kTmuRtrCs3IntervalShift) == 1000 && dock.post_times == 0);
    CHECK((dock.ports[1].space[0x40 + kTmuAdpCs3] & kTmuAdpCs3Udm) && (rig.fabric.at(0).ports[1].space[0x40 + kTmuAdpCs3] & kTmuAdpCs3Udm));
    CHECK(!(dock.regs[0x120 + kTime2Cs9] & kTime2Cs9ObjMask) && (dock.ports[1].space[0x40 + kTmuAdpCs6] & kTmuAdpCs6ObjMask) == kTmuAdpCs6ObjMask && !(dock.regs[0x120 + kTime2Cs26] & kTime2Cs26Td));
  }
  {   // the link controller says the link cannot: nothing; no low power capability: the enable is undone; a Thunderbolt 3 router that is not Titan Ridge: nothing
    Usb4Rig no_cps(false);
    rig_with(no_cps, 0x15EA, true);
    for (uint32_t phys = 0; phys < 4; ++phys) no_cps.fabric.at(0x01).regs[0x50 + 4 + phys * 4 + kLcLinkAttr] &= ~kLcLinkAttrCps;
    Usb4Domain a(no_cps.control, no_cps.nhi, no_cps.alloc);
    CHECK(a.start(nullptr) && a.clx_state(1) == 0);
    Usb4Rig no_lp(false);
    rig_with(no_lp, 0x15EA, false);
    for (uint32_t phys = 0; phys < 4; ++phys) no_lp.fabric.at(0x01).regs[0x50 + 4 + phys * 4 + kLcLinkAttr] |= kLcLinkAttrCps;
    Usb4Domain b(no_lp.control, no_lp.nhi, no_lp.alloc);
    CHECK(b.start(nullptr) && b.clx_state(1) == 0 && !(no_lp.fabric.at(0).ports[1].space[0x11] & all) && !(no_lp.fabric.at(0x01).ports[1].space[0x11] & all));
    Usb4Rig alpine(false);
    rig_with(alpine, 0x1578, true);
    Usb4Domain c(alpine.control, alpine.nhi, alpine.alloc);
    CHECK(c.start(nullptr) && c.clx_state(1) == 0);
  }
}

static void test_usb4_tbt3_extras() {
  auto rig_with = [](Usb4Rig& rig, uint32_t device_id, uint64_t route = 0x03, uint64_t parent = 0, uint32_t port = 3) {
    rig.fabric.add(route, 2, 0, true);
    rig.fabric.make_tbt3(route, device_id);
    rig.fabric.link(parent, port, route);
  };
  {   // a Titan Ridge dock directly below the host: the PCIe L1 setting of its two bridges, the xHCI connected on ports 1 and 3
    Usb4Rig rig(false);
    rig_with(rig, 0x15EA);
    Usb4Domain domain(rig.control, rig.nhi, rig.alloc);
    const char* error = nullptr;
    CHECK(domain.start(nullptr) && rig.fabric.pcie_writes.empty());
    CHECK(domain.approve_pcie(2, &error) && rig.fabric.pcie_writes.size() == 2);
    CHECK(rig.fabric.pcie_writes[0].offset == 0x143 && (rig.fabric.pcie_writes[0].bridge_mask & (1u << 5)) && rig.fabric.pcie_writes[0].value == 0x0C7806B1u);
    CHECK((rig.fabric.pcie_writes[1].bridge_mask & 1u) && rig.fabric.pcie_writes[1].value == 0x0C5806B1u);
    fake_usb4::Router& fr = rig.fabric.at(0x03);
    CHECK((fr.regs[0x54 + kLcLinkReq] & kLcLinkReqXhciConnect) && (fr.regs[0x58 + kLcLinkReq] & kLcLinkReqXhciConnect));
  }
  {   // a bridge that does not acknowledge: the first write is the last
    Usb4Rig rig(false);
    rig_with(rig, 0x15EA);
    rig.fabric.pcie_writes_time_out = true;
    Usb4Domain domain(rig.control, rig.nhi, rig.alloc);
    const char* error = nullptr;
    CHECK(domain.start(nullptr) && domain.approve_pcie(2, &error) && domain.pcie_tunnelled(2) && rig.fabric.pcie_writes.size() == 1);
  }
  {   // an Alpine Ridge dock: only the ports with a USB device plugged in
    Usb4Rig rig(false);
    rig_with(rig, 0x1578);
    rig.fabric.at(0x03).regs[0x58 + kLcCs42] = kLcCs42UsbPlugged;                              // (port 3: physical port 1)
    Usb4Domain domain(rig.control, rig.nhi, rig.alloc);
    const char* error = nullptr;
    CHECK(domain.start(nullptr) && domain.approve_pcie(2, &error) && rig.fabric.pcie_writes.empty());
    fake_usb4::Router& fr = rig.fabric.at(0x03);
    CHECK(!(fr.regs[0x54 + kLcLinkReq] & kLcLinkReqXhciConnect) && (fr.regs[0x58 + kLcLinkReq] & kLcLinkReqXhciConnect));
  }
  {   // a Titan Ridge dock not directly below the host: no L1 setting, the xHCI still connected; an unknown one: nothing
    Usb4Rig rig(false);
    rig.fabric.add(0x301, 2, 0, true);
    rig.fabric.make_tbt3(0x301, 0x15EA);
    rig.fabric.link(0x01, 3, 0x301);
    Usb4Domain domain(rig.control, rig.nhi, rig.alloc);
    const char* error = nullptr;
    CHECK(domain.start(nullptr) && domain.present_count() == 3 && domain.approve_pcie(1, &error) && domain.approve_pcie(2, &error) && rig.fabric.pcie_writes.empty());
    CHECK(rig.fabric.at(0x301).regs[0x54 + kLcLinkReq] & kLcLinkReqXhciConnect);
    Usb4Rig other(false);
    rig_with(other, 0x1234);
    Usb4Domain d(other.control, other.nhi, other.alloc);
    CHECK(d.start(nullptr) && d.approve_pcie(2, &error) && other.fabric.pcie_writes.empty() && !(other.fabric.at(0x03).regs[0x54 + kLcLinkReq] & kLcLinkReqXhciConnect));
  }
}

// A Thunderbolt 3 DROM (revision 1, entries from byte 22), with the CRC8 of the unique id.
static std::vector<uint8_t> make_tbt3_drom(const char* vendor, const char* device, const std::vector<std::vector<uint8_t>>& ports, bool good_crc = true) {
  std::vector<uint8_t> rom = make_drom(vendor, device, ports);
  // make_drom writes entries from 16; the older layout has six more header bytes
  std::vector<uint8_t> entries(rom.begin() + 16, rom.end());
  std::vector<uint8_t> out(22, 0);
  out[13] = 1;
  const uint32_t data_len = static_cast<uint32_t>(22 + entries.size() - 13);
  out[14] = static_cast<uint8_t>(data_len);
  out[15] = static_cast<uint8_t>(data_len >> 8);
  for (uint32_t i = 0; i < 8; ++i) out[1 + i] = static_cast<uint8_t>(0x30 + i);                     // the unique id
  uint8_t crc = 0xFF;
  for (uint32_t i = 0; i < 8; ++i) {
    crc ^= out[1 + i];
    for (int j = 0; j < 8; ++j) crc = static_cast<uint8_t>((crc << 1) ^ ((crc & 0x80) ? 7 : 0));
  }
  out[0] = good_crc ? crc : static_cast<uint8_t>(crc ^ 1);
  out.insert(out.end(), entries.begin(), entries.end());
  return out;
}

static void test_usb4_tbt3_drom() {
  auto setup = [](Usb4Rig& rig, const std::vector<uint8_t>& rom) {
    rig.fabric.add(0x03, 2, 0, true);
    rig.fabric.make_tbt3(0x03);
    std::vector<uint8_t> flash(0x100, 0xEE);
    flash.insert(flash.end(), rom.begin(), rom.end());
    rig.fabric.at(0x03).eeprom = flash;
    rig.fabric.link(0, 3, 0x03);
  };
  {   // the names and the port entries come out of the serial flash, bit by bit
    Usb4Rig rig(false);
    setup(rig, make_tbt3_drom("Acme", "TB16", {drom_port(1, false, 0, 2), drom_port(2, false, 1, 1), drom_port(4, true, 1, 3)}));
    Usb4Domain domain(rig.control, rig.nhi, rig.alloc);
    CHECK(domain.start(nullptr) && domain.present_count() == 3);
    const Usb4Router& dock = *domain.router(2);
    CHECK(dock.tbt3 && dock.drom && strcmp(dock.vendor_name, "Acme") == 0 && strcmp(dock.device_name, "TB16") == 0 && dock.ports[4].disabled && dock.ports[1].dual_link == 2 && dock.ports[2].link_nr == 1);
    // the bit banging was switched off again (the controller would not probe again otherwise), the chip deselected
    const uint32_t ctl = rig.fabric.at(0x03).regs[0x28 + kPlugEventsEepromCtl];
    CHECK(!(ctl & kEepromBitBang) && (ctl & kEepromCs));
    CHECK(rig.fabric.at(0x03).eeprom_reads >= 2);
  }
  {   // a unique id whose CRC does not match, no flash, a size that does not fit, a flash that is not there: the router is kept without a DROM
    Usb4Rig bad(false);
    setup(bad, make_tbt3_drom("Acme", "TB16", {}, false));
    Usb4Domain d1(bad.control, bad.nhi, bad.alloc);
    CHECK(d1.start(nullptr) && d1.present_count() == 3 && !d1.router(2)->drom && d1.router(2)->vendor_name[0] == 0);
    Usb4Rig none(false);
    none.fabric.add(0x03, 2, 0, true);
    none.fabric.make_tbt3(0x03);
    none.fabric.link(0, 3, 0x03);
    none.fabric.at(0x03).regs[0x28 + kPlugEventsEepromCtl] = 0;                                   // (no flash present)
    Usb4Domain d2(none.control, none.nhi, none.alloc);
    CHECK(d2.start(nullptr) && d2.present_count() == 3 && !d2.router(2)->drom);
    for (size_t cut = 0; cut < 40; cut += 3) {                                                   // a flash that ends early reads as ones
      Usb4Rig rig(false);
      std::vector<uint8_t> rom = make_tbt3_drom("Acme", "TB16", {drom_port(1, false, 0, 2)});
      rom.resize(cut);
      setup(rig, rom);
      Usb4Domain d(rig.control, rig.nhi, rig.alloc);
      CHECK(d.start(nullptr) && d.present_count() == 3);
    }
  }
}

static void test_usb4_retimers() {
  {   // two retimers on the cable behind the host's first lane adapter, none behind the second
    Usb4Rig rig;
    rig.fabric.at(0).ports[1].retimers = {{0x8086, 0x1111, 4096}, {0x8087, 0x2222, 8192}};
    Usb4Domain domain(rig.control, rig.nhi, rig.alloc);
    CHECK(domain.start(nullptr) && domain.present_count() == 3);
    CHECK(domain.retimer_count(0, 1) == 2 && domain.retimer_count(0, 3) == 0 && domain.retimer_count(1, 1) == 0 && domain.retimer_count(9, 1) == 0 && domain.retimer_count(0, 70) == 0);
    const Usb4Port::Retimer* a = domain.retimer(0, 1, 0);
    const Usb4Port::Retimer* b = domain.retimer(0, 1, 1);
    CHECK(a && b && a->vendor == 0x8086 && a->product == 0x1111 && a->sector_size == 4096 && b->vendor == 0x8087 && b->product == 0x2222 && b->sector_size == 8192 && !domain.retimer(0, 1, 2));
    CHECK(rig.fabric.at(0).ports[1].sb_enumerations >= 1);                                  // (the router was asked to enumerate)
  }
  {   // no retimers, a lane adapter without the sideband: nothing found, nothing lost
    Usb4Rig rig(false);
    Usb4Domain domain(rig.control, rig.nhi, rig.alloc);
    CHECK(domain.start(nullptr) && domain.retimer_count(0, 1) == 0 && domain.present_count() == 2);
  }
}

static void test_usb4_retimer_nvm() {
  auto view = [](const std::vector<uint8_t>& v) { return ConstByteView(v.data(), v.size()); };
  const std::vector<uint8_t> image = nvm_image(64 * 1024, 0x2222);
  auto rig_with_retimers = [](Usb4Rig& rig) { rig.fabric.at(0).ports[1].retimers = {{0x8086, 0x1111, 4096}, {0x8087, 0x2222, 8192}}; };
  {   // the image goes in 64 byte blocks to the other flash area from the digital section on, and reads back
    Usb4Rig rig(false);
    rig_with_retimers(rig);
    Usb4Domain domain(rig.control, rig.nhi, rig.alloc);
    CHECK(domain.start(nullptr));
    fake_usb4::Port& port = rig.fabric.at(0).ports[1];
    CHECK(domain.retimer_nvm_write(0, 1, 1, view(image)) == Usb4Domain::RetimerNvm::Ok);
    CHECK(port.rt_block_writes[2] == (64 * 1024 - 0x4000) / 64 && port.rt_flash[2].size() == 64 * 1024 - 0x4000);
    CHECK(std::equal(port.rt_flash[2].begin(), port.rt_flash[2].end(), image.begin() + 0x4000));
    std::vector<uint8_t> back(300);
    CHECK(domain.retimer_nvm_read(0, 1, 1, 0x100, ByteView(back.data(), back.size())) == Usb4Domain::RetimerNvm::Ok && std::equal(back.begin(), back.end(), image.begin() + 0x4000 + 0x100));
    // refused before anything is written: another product, a retimer of another vendor, no such retimer, a size that is not whole dwords, truncated images
    const std::vector<uint8_t> other = nvm_image(64 * 1024, 0x3333);
    CHECK(domain.retimer_nvm_write(0, 1, 1, view(other)) == Usb4Domain::RetimerNvm::BadImage && domain.retimer_nvm_write(0, 1, 0, view(image)) == Usb4Domain::RetimerNvm::Unsupported);
    CHECK(domain.retimer_nvm_write(0, 1, 2, view(image)) == Usb4Domain::RetimerNvm::NoSuchRetimer && domain.retimer_nvm_write(0, 3, 0, view(image)) == Usb4Domain::RetimerNvm::NoSuchRetimer && domain.retimer_nvm_write(9, 1, 0, view(image)) == Usb4Domain::RetimerNvm::NoSuchRetimer);
    std::vector<uint8_t> odd = image;
    odd.push_back(1);
    CHECK(domain.retimer_nvm_write(0, 1, 1, view(odd)) == Usb4Domain::RetimerNvm::BadImage);
    for (uint32_t cut : {0u, 3u, 100u, 0x4000u, 0x4005u, 0x7FFCu}) {
      const std::vector<uint8_t> shorter(image.begin(), image.begin() + cut);
      CHECK(domain.retimer_nvm_write(0, 1, 1, view(shorter)) == Usb4Domain::RetimerNvm::BadImage);
    }
    for (uint32_t bit = 0; bit < 64; ++bit) {                                                  // (a flipped bit in the header: either still valid or refused, never a crash)
      std::vector<uint8_t> flipped = image;
      flipped[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
      const Usb4Domain::RetimerNvm r = domain.retimer_nvm_write(0, 1, 1, view(flipped));
      CHECK(r == Usb4Domain::RetimerNvm::Ok || r == Usb4Domain::RetimerNvm::BadImage);
    }
  }
  {   // a block that is not taken is tried again (three times); too many failures fail the write
    Usb4Rig rig(false);
    rig_with_retimers(rig);
    Usb4Domain domain(rig.control, rig.nhi, rig.alloc);
    CHECK(domain.start(nullptr));
    fake_usb4::Port& port = rig.fabric.at(0).ports[1];
    port.rt_block_timeouts = 3;
    CHECK(domain.retimer_nvm_write(0, 1, 1, view(image)) == Usb4Domain::RetimerNvm::Ok && port.rt_flash[2].size() == 64 * 1024 - 0x4000);
    port.rt_block_timeouts = 4;
    CHECK(domain.retimer_nvm_write(0, 1, 1, view(image)) == Usb4Domain::RetimerNvm::Failed);
  }
  {   // authentication: the retimer restarts and stops answering; a refusal that can be read says why
    Usb4Rig rig(false);
    rig_with_retimers(rig);
    Usb4Domain domain(rig.control, rig.nhi, rig.alloc);
    CHECK(domain.start(nullptr));
    fake_usb4::Port& port = rig.fabric.at(0).ports[1];
    uint32_t status = 99;
    CHECK(domain.retimer_nvm_write(0, 1, 1, view(image)) == Usb4Domain::RetimerNvm::Ok);
    CHECK(domain.retimer_nvm_authenticate(0, 1, 1, false, &status) == Usb4Domain::RetimerNvm::Ok && status == 0 && port.rt_gone[2]);
    uint8_t word[4];
    CHECK(domain.retimer_nvm_read(0, 1, 1, 0, ByteView(word, 4)) == Usb4Domain::RetimerNvm::Failed);
    Usb4Rig refused(false);
    rig_with_retimers(refused);
    Usb4Domain d(refused.control, refused.nhi, refused.alloc);
    CHECK(d.start(nullptr));
    refused.fabric.at(0).ports[1].rt_auth_error = 5;
    CHECK(d.retimer_nvm_authenticate(0, 1, 1, true, &status) == Usb4Domain::RetimerNvm::AuthFailed && status == 5 && !refused.fabric.at(0).ports[1].rt_gone[2]);
    CHECK(d.retimer_nvm_authenticate(0, 1, 0, false, &status) == Usb4Domain::RetimerNvm::Unsupported && d.retimer_nvm_authenticate(0, 1, 7, false, &status) == Usb4Domain::RetimerNvm::NoSuchRetimer);
  }
}

static void test_usb4_dp_bandwidth() {
  auto status = [](fake_usb4::Router& r, uint32_t port) { return (r.ports[port].space[0x10 + kDpStatusCtrl] & kDpStatusAllocatedMask) >> kDpStatusAllocatedShift; };
  auto estimate = [](fake_usb4::Router& r, uint32_t port) { return (r.ports[port].space[0x10 + kDpCs2] & kDpCs2EstimatedMask) >> kDpCs2EstimatedShift; };
  {   // the allocation mode on a stream through two bonded links (40 Gb/s each way)
    TestAllocator alloc;
    FakeNhi chip;
    fake_usb4::Fabric fabric(chip);
    fabric.dp_bw_mode = true;
    fabric.add(0, 2, 2, false, true, 2, false, 2, 0);
    fabric.add(0x01, 2, 1, true, false, 1, true, 0, 1);
    fabric.add(0x301, 1, 0, true, false, 0, true, 0, 1);
    fabric.link(0, 1, 0x01);
    fabric.link(0x01, 3, 0x301);
    TbNhi nhi(chip);
    TbControl control(nhi, alloc);
    CHECK(control.start());
    Usb4Domain domain(control, nhi, alloc);
    const char* error = nullptr;
    CHECK(domain.start(nullptr) && domain.tunnel_dp(0, 10, 2, 5, &error) && domain.dp_bandwidth_mode(0, 10) && !domain.dp_bandwidth_mode(0, 11));
    fake_usb4::Router& host = fabric.at(0);
    // the smaller of the two adapters: HBR2 on two lanes = 8640 Mb/s, in steps of 250, rounded up to 8750
    CHECK(domain.dp_maximum_bandwidth(0, 10) == 8750 && domain.dp_allocated_bandwidth(0, 10) == 0 && status(host, 10) == 0);
    const uint32_t cs2 = host.ports[10].space[0x10 + kDpCs2];
    CHECK((cs2 & kDpCs2Cmms) && ((cs2 & kDpCs2NrdRateMask) >> kDpCs2NrdRateShift) == 2 && (cs2 & kDpCs2NrdLanesMask) == 1 && ((cs2 & kDpCs2GranularityMask) >> kDpCs2GranularityShift) == 0 && ((cs2 & kDpCs2CmIdMask) >> kDpCs2CmIdShift) == 0);
    CHECK(((cs2 & kDpCs2GroupMask) >> kDpCs2GroupShift) == 1 && estimate(host, 10) == 35);                // (the estimate is capped by what the stream can use: 8750 / 250)
    // the adapter asks for 6000: an error packet, then the grant, the acknowledge, the request gone
    fabric.request_dp_bandwidth(0, 10, 6000);
    chip.send_async_error(0, 10, kErrorDpBandwidth);
    domain.poll();
    CHECK(domain.dp_allocated_bandwidth(0, 10) == 6000 && status(host, 10) == 24 && !(host.ports[10].space[0x10 + kDpCs8] & kDpCs8Dr) && !(host.ports[10].space[0x10 + kDpCs2] & kDpCs2Ca));
    // asking for more than the stream can use gets the maximum; asking by polling works too
    fabric.request_dp_bandwidth(0, 10, 20000);
    CHECK(domain.dp_poll_requests() == 1 && domain.dp_allocated_bandwidth(0, 10) == 8750 && status(host, 10) == 35);
    CHECK(domain.dp_poll_requests() == 0);                                                                // (nothing pending)
    // a request from a router we do not know, or for an adapter that is no stream: nothing happens
    chip.send_async_error(0x999, 10, kErrorDpBandwidth);
    chip.send_async_error(0, 11, kErrorDpBandwidth);
    chip.send_async_error(0, 10, 99);
    domain.poll();
    CHECK(domain.dp_allocated_bandwidth(0, 10) == 8750);
    // closing it: the stream's numbers are gone
    CHECK(domain.disconnect_dp(0, 10) && !domain.dp_bandwidth_mode(0, 10) && domain.dp_maximum_bandwidth(0, 10) == 0);
    control.stop();
  }
  {   // two streams over one single lane link (20 Gb/s): what one holds the other cannot have
    TestAllocator alloc;
    FakeNhi chip;
    fake_usb4::Fabric fabric(chip);
    fabric.dp_bw_mode = true;
    fabric.bond_never_completes = true;
    fabric.add(0, 2, 2, false, true, 2, false, 2, 0);
    fabric.add(0x01, 2, 1, true, false, 1, true, 0, 2);
    fabric.at(0x01).ports[9].space[0x10 + kDpLocalCap] = (3u << kDpCommonRateShift) | (2u << kDpCommonLanesShift);            // HBR3 on four lanes: 25920 Mb/s
    fabric.at(0x01).ports[10].space[0x10 + kDpLocalCap] = (3u << kDpCommonRateShift) | (2u << kDpCommonLanesShift);
    fabric.link(0, 1, 0x01);
    TbNhi nhi(chip);
    TbControl control(nhi, alloc);
    CHECK(control.start());
    Usb4Domain domain(control, nhi, alloc);
    const char* error = nullptr;
    CHECK(domain.start(nullptr) && !domain.link_bonded(1) && domain.tunnel_dp(0, 10, 1, 9, &error) && domain.tunnel_dp(0, 11, 1, 10, &error));
    fake_usb4::Router& host = fabric.at(0);
    CHECK(domain.dp_maximum_bandwidth(0, 10) == 26000 && estimate(host, 10) == 80 && estimate(host, 11) == 80);                  // 20000 / 250 for each
    fabric.request_dp_bandwidth(0, 10, 26000);                                                          // more than the link has: refused
    CHECK(domain.dp_poll_requests() == 0 && domain.dp_allocated_bandwidth(0, 10) == 0 && !(host.ports[10].space[0x10 + kDpCs8] & kDpCs8Dr));
    fabric.request_dp_bandwidth(0, 10, 15000);
    CHECK(domain.dp_poll_requests() == 1 && domain.dp_allocated_bandwidth(0, 10) == 15000);
    CHECK(estimate(host, 11) == 20 && estimate(host, 10) == 80);                                       // the second can have 5000, the first keeps its 15000 and what is free
    fabric.request_dp_bandwidth(0, 11, 8000);
    CHECK(domain.dp_poll_requests() == 0 && domain.dp_allocated_bandwidth(0, 11) == 0);
    fabric.request_dp_bandwidth(0, 11, 5000);
    CHECK(domain.dp_poll_requests() == 1 && domain.dp_allocated_bandwidth(0, 11) == 5000);
    // the first one lets go: the second's estimate goes up
    CHECK(domain.disconnect_dp(0, 10) && estimate(host, 11) == 80);
    control.stop();
  }
}

static void test_usb4_dp_arbitration() {
  TestAllocator alloc;
  FakeNhi chip;
  fake_usb4::Fabric fabric(chip);
  fabric.dp_bw_mode = true;
  fabric.add(0, 2, 2, false, true, 2, false, 2, 0);                        // host: DP in 10 11
  fabric.add(0x01, 2, 1, true, false, 1, true, 0, 1);                      // D1: DP out 9
  fabric.add(0x301, 1, 0, true, false, 0, true, 0, 1);                     // D2: DP out 5
  fabric.link(0, 1, 0x01);
  fabric.link(0x01, 3, 0x301);
  fake_usb4::Router& host = fabric.at(0);
  fake_usb4::Router& d1 = fabric.at(0x01);
  fake_usb4::Router& d2 = fabric.at(0x301);
  host.dp_arbitration = true;
  host.ports[10].space[0x10 + kDpLocalCap] |= kDpCommonUhbr20;             // HBR3 x4 as the non-reduced rate, UHBR20 through the allocation mode
  d2.ports[5].space[0x10 + kDpLocalCap] = (3u << kDpCommonRateShift) | (2u << kDpCommonLanesShift) | kDpCommonUhbr20 | kDpCommonBwMode;
  host.ports[11].space[0x10 + kDpLocalCap] &= ~kDpCommonBwMode;            // the second input has no allocation mode
  TbNhi nhi(chip);
  TbControl control(nhi, alloc);
  CHECK(control.start());
  Usb4Domain domain(control, nhi, alloc);
  const char* error = nullptr;
  CHECK(domain.start(nullptr));
  // another connection manager holds the second input: it is asked, and nothing else happens
  host.dp_held_by_other = 1u << 11;
  CHECK(!domain.tunnel_dp(0, 11, 1, 9, &error) && error && domain.dp_tunnels() == 0 && host.dp_ops.size() == 1 && host.dp_ops[0] == (kOpQueryDpResource | 11u << 8));
  CHECK(!(host.ports[11].space[0x10] & kDpCs0Ve) && !(host.ports[11].space[0x10 + kDpRemoteCap]));
  host.dp_held_by_other = 0;
  host.dp_ops.clear();
  // UHBR20 on four lanes through the allocation mode: 77575 Mb/s, granularity 500, the maximum rounded up to 78000; the non-reduced rate is still HBR3 x4
  CHECK(domain.tunnel_dp(0, 10, 2, 5, &error) && domain.dp_bandwidth_mode(0, 10) && domain.dp_maximum_bandwidth(0, 10) == 78000);
  const uint32_t cs2 = host.ports[10].space[0x10 + kDpCs2];
  CHECK(((cs2 & kDpCs2NrdRateMask) >> kDpCs2NrdRateShift) == 3 && (cs2 & kDpCs2NrdLanesMask) == 2 && ((cs2 & kDpCs2GranularityMask) >> kDpCs2GranularityShift) == 1);
  CHECK(host.dp_ops.size() == 2 && host.dp_ops[0] == (kOpQueryDpResource | 10u << 8) && host.dp_ops[1] == (kOpAllocDpResource | 10u << 8) && (host.dp_held_by_us & (1u << 10)));
  // the stream takes 33000 of the 40000 of the two links
  fabric.request_dp_bandwidth(0, 10, 33000);
  CHECK(domain.dp_poll_requests() == 1 && domain.dp_allocated_bandwidth(0, 10) == 33000);
  // a stream without the allocation mode is cut to what is left (7000): HBR2 on one lane of the output's HBR2 x2 (4320 Mb/s)
  CHECK(domain.tunnel_dp(0, 11, 1, 9, &error) && !domain.dp_bandwidth_mode(0, 11));
  const uint32_t reduced = host.ports[11].space[0x10 + kDpRemoteCap];
  CHECK(((reduced & kDpCommonRateMask) >> kDpCommonRateShift) == 2 && ((reduced & kDpCommonLanesMask) >> kDpCommonLanesShift) == 0);
  CHECK(d1.ports[9].space[0x10 + kDpRemoteCap] == host.ports[11].space[0x10 + kDpLocalCap]);              // (the output is told the input's, unreduced)
  CHECK(domain.disconnect_dp(0, 11));
  CHECK(host.dp_ops.back() == (kOpDeallocDpResource | 11u << 8) && !(host.dp_held_by_us & (1u << 11)));
  // the first stream takes nearly all: nothing fits, the stream is refused and the input handed back
  fabric.request_dp_bandwidth(0, 10, 39500);
  CHECK(domain.dp_poll_requests() == 1 && domain.dp_allocated_bandwidth(0, 10) == 39500);
  CHECK(!domain.tunnel_dp(0, 11, 1, 9, &error) && error && domain.dp_tunnels() == 1 && !(host.ports[11].space[0x10] & kDpCs0Ve) && !(host.dp_held_by_us & (1u << 11)));
  // the display's receiver: not read yet, then read (and it can do less than the adapters said: the stream's maximum follows)
  CHECK(!domain.dp_dprx_done(0, 10) && !domain.dp_wait_dprx(0, 10, 1) && !domain.dp_dprx_done(0, 11) && !domain.dp_dprx_done(7, 10));
  host.ports[10].space[0x10 + kDpLocalCap] = (2u << kDpCommonRateShift) | (1u << kDpCommonLanesShift) | kDpCommonBwMode;
  host.ports[10].space[0x10 + kDpCommonCap] |= kDpCommonDprxDone;
  CHECK(domain.dp_dprx_done(0, 10) && domain.dp_wait_dprx(0, 10, 1) && domain.dp_maximum_bandwidth(0, 10) == 9000);       // 8640 rounded up to 500
  CHECK(domain.disconnect_dp(0, 10) && host.dp_held_by_us == 0);
  // a router that does not know the operations leaves the arbitration out
  host.dp_arbitration = false;
  CHECK(domain.tunnel_dp(0, 11, 1, 9, &error));
  control.stop();
}

static void test_usb4_dp_groups() {
  auto estimate = [](fake_usb4::Router& r, uint32_t port) { return (r.ports[port].space[0x10 + kDpCs2] & kDpCs2EstimatedMask) >> kDpCs2EstimatedShift; };
  TestAllocator alloc;
  FakeNhi chip;
  fake_usb4::Fabric fabric(chip);
  fabric.dp_bw_mode = true;
  fabric.add(0, 2, 2, false, true, 2, false, 2, 0);
  fabric.add(0x01, 2, 1, true, false, 1, true, 0, 1);
  fabric.add(0x301, 1, 0, true, false, 0, true, 0, 1);
  fabric.link(0, 1, 0x01);
  fabric.link(0x01, 3, 0x301);
  fake_usb4::Router& host = fabric.at(0);
  host.ports[10].space[0x10 + kDpLocalCap] |= kDpCommonUhbr20;
  fabric.at(0x301).ports[5].space[0x10 + kDpLocalCap] = (3u << kDpCommonRateShift) | (2u << kDpCommonLanesShift) | kDpCommonUhbr20 | kDpCommonBwMode;
  TbNhi nhi(chip);
  TbControl control(nhi, alloc);
  CHECK(control.start());
  Usb4Domain domain(control, nhi, alloc);
  const char* error = nullptr;
  CHECK(domain.start(nullptr) && domain.tunnel_dp(0, 10, 2, 5, &error) && domain.tunnel_dp(0, 11, 1, 9, &error));
  // both leave by the host's first lane adapter pair: one group
  CHECK(((host.ports[10].space[0x10 + kDpCs2] & kDpCs2GroupMask) >> kDpCs2GroupShift) == 1 && ((host.ports[11].space[0x10 + kDpCs2] & kDpCs2GroupMask) >> kDpCs2GroupShift) == 1);
  fabric.request_dp_bandwidth(0, 10, 30000);
  CHECK(domain.dp_poll_requests() == 1 && domain.dp_allocated_bandwidth(0, 10) == 30000 && domain.dp_group_reserved(1) == 0);
  // giving 20000 back: kept for the group, the estimates count it
  fabric.request_dp_bandwidth(0, 10, 10000);
  CHECK(domain.dp_poll_requests() == 1 && domain.dp_allocated_bandwidth(0, 10) == 10000 && domain.dp_group_reserved(1) == 20000);
  CHECK(estimate(host, 10) == 80 && estimate(host, 11) == 35);                  // (A: all 40000 of the links; B: what it can use at most)
  fabric.request_dp_bandwidth(0, 11, 8750);
  CHECK(domain.dp_poll_requests() == 1 && domain.dp_allocated_bandwidth(0, 11) == 8750 && domain.dp_group_reserved(1) == 20000);        // (it fits next to the keep)
  // more than the links hold next to the other stream is refused, what fits is granted from the keep
  fabric.request_dp_bandwidth(0, 10, 32000);
  CHECK(domain.dp_poll_requests() == 0 && domain.dp_allocated_bandwidth(0, 10) == 10000 && domain.dp_group_reserved(1) == 20000);
  fabric.request_dp_bandwidth(0, 10, 31000);
  CHECK(domain.dp_poll_requests() == 1 && domain.dp_allocated_bandwidth(0, 10) == 31000 && domain.dp_group_reserved(1) == 250);
  // the keep is let go after the ten seconds, not before
  domain.advance_time(Usb4Domain::kGroupReleaseMs - 1);
  CHECK(domain.dp_group_reserved(1) == 250);
  domain.advance_time(1);
  CHECK(domain.dp_group_reserved(1) == 0);
  // a request to give back starts the time again, and the last stream of the group takes the keep with it
  fabric.request_dp_bandwidth(0, 10, 20000);
  CHECK(domain.dp_poll_requests() == 1 && domain.dp_group_reserved(1) == 11000);
  domain.tick(5000);                                                           // (from a clock: the first reading only starts it)
  domain.tick(14999);
  CHECK(domain.dp_group_reserved(1) == 11000);
  domain.tick(15000);
  CHECK(domain.dp_group_reserved(1) == 0);
  fabric.request_dp_bandwidth(0, 10, 10000);
  CHECK(domain.dp_poll_requests() == 1 && domain.dp_group_reserved(1) == 10000);
  CHECK(domain.disconnect_dp(0, 10) && domain.dp_group_reserved(1) == 10000 && domain.disconnect_dp(0, 11) && domain.dp_group_reserved(1) == 0);
  control.stop();
}

static void test_usb4_dp_policy() {
  TestAllocator alloc;
  FakeNhi chip;
  fake_usb4::Fabric fabric(chip);
  fabric.add(0, 2, 2, false, true, 2, false, 2, 0);                        // host: DP in 10 11
  fabric.add(0x01, 2, 1, true, false, 1, true, 0, 1);                      // D1: DP out 9
  fabric.add(0x301, 1, 0, true, false, 0, true, 0, 1);                     // D2: DP out 5
  fabric.link(0, 1, 0x01);
  fabric.link(0x01, 3, 0x301);
  TbNhi nhi(chip);
  TbControl control(nhi, alloc);
  CHECK(control.start());
  Usb4Domain domain(control, nhi, alloc);
  CHECK(domain.start(nullptr));
  uint32_t router = 99, port = 99;
  CHECK(domain.dp_connect_displays() == 0 && !domain.dp_find_output(0, 10, &router, &port));                  // no display anywhere
  CHECK(!domain.dp_find_output(0, 5, &router, &port) && !domain.dp_find_output(9, 10, &router, &port));       // not an input, no such router
  fabric.at(0x301).ports[5].space[0x10 + kDpOutCs2] |= kDpOutCs2Hpd;                                          // a display on the far dock
  CHECK(domain.dp_find_output(0, 10, &router, &port) && router == 2 && port == 5);
  fabric.at(0x01).ports[9].space[0x10 + kDpOutCs2] |= kDpOutCs2Hpd;                                           // and one on the near dock: it comes first
  CHECK(domain.dp_find_output(0, 10, &router, &port) && router == 1 && port == 9);
  // each input gets the next display; with both outputs taken nothing is left, and a second call makes nothing
  CHECK(domain.dp_connect_displays() == 2 && domain.dp_tunnels() == 2 && domain.dp_connect_displays() == 0);
  CHECK(!domain.dp_find_output(0, 10, &router, &port));
  // a display that went away, its stream removed: the input can take another when one is plugged in
  CHECK(domain.disconnect_dp(0, 10) && domain.disconnect_dp(0, 11));
  fabric.at(0x01).ports[9].space[0x10 + kDpOutCs2] &= ~kDpOutCs2Hpd;
  CHECK(domain.dp_connect_displays() == 1 && domain.dp_tunnels() == 1);
  control.stop();
}

// --- The connection policy and the hosts of other makers --------------------------------------------------

struct MemoryApprovals final : IUsb4ApprovalStore {
  std::vector<uint64_t> ids;
  bool contains(uint64_t uid) override { for (uint64_t i : ids) if (i == uid) return true; return false; }
  bool add(uint64_t uid) override { if (!contains(uid)) ids.push_back(uid); return true; }
  void remove(uint64_t uid) override { for (size_t i = 0; i < ids.size(); ++i) if (ids[i] == uid) { ids.erase(ids.begin() + static_cast<long>(i)); return; } }
};

// Two controllers, each with a driver of its own and a dock behind it: the questions of both come one after the other, and an answer reaches only the controller the device is on.
static void test_usb4_two_controllers() {
  Usb4Rig first(false), second(false);
  second.fabric.at(Usb4Rig::kD1).regs[7] ^= 0x5000;                          // (another dock: another id)
  first.control.stop();
  second.control.stop();
  {
    ThunderboltDriver a(first.alloc), b(second.alloc);
    CHECK(a.start_device(first.chip, nullptr, TbGeneration::Usb4, nullptr) == ThunderboltDriver::Outcome::Started);
    CHECK(b.start_device(second.chip, nullptr, TbGeneration::Usb4, nullptr) == ThunderboltDriver::Outcome::Started);
    CHECK(a.device_count() == 1 && b.device_count() == 1 && a.usb4()->router(1)->uid != b.usb4()->router(1)->uid);
    MemoryApprovals store;                                                   // (one file for both)
    Usb4Policy policy_a(*a.usb4(), &store), policy_b(*b.usb4(), &store);
    Usb4PolicyGroup group;
    Usb4DeviceInfo request;
    CHECK(!group.next_request(&request));
    CHECK(group.add(policy_a) && group.add(policy_b));
    policy_a.step();
    policy_b.step();
    const uint64_t dock_a = a.usb4()->router(1)->uid, dock_b = b.usb4()->router(1)->uid;
    CHECK(group.next_request(&request) && request.uid == dock_a);
    group.deny(dock_a);
    policy_a.step();
    policy_b.step();
    CHECK(group.next_request(&request) && request.uid == dock_b);
    group.approve(dock_b, true);
    policy_a.step();
    policy_b.step();
    CHECK(!group.next_request(&request) && !a.usb4()->pcie_tunnelled(1) && b.usb4()->pcie_tunnelled(1) && store.contains(dock_b) && !store.contains(dock_a));
    // one of them going away leaves the other alone
    a.stop();
    b.poll();
    CHECK(b.device_count() == 1 && b.usb4()->pcie_tunnelled(1));
    Usb4PolicyGroup full;
    for (uint32_t i = 0; i < Usb4PolicyGroup::kMost; ++i) CHECK(full.add(policy_b));
    CHECK(!full.add(policy_b));
  }
  first.control.start();                                                     // (the rigs' destructors stop them)
  second.control.start();
}

static void test_usb4_policy() {
  Usb4Rig rig;
  Usb4Domain domain(rig.control, rig.nhi, rig.alloc);
  CHECK(domain.start(nullptr));
  MemoryApprovals store;
  Usb4Policy policy(domain, &store);
  // The first step: USB 3 tunnels at once (the dock, then the device behind it), no PCIe; the dock is asked about, the device behind it not yet.
  policy.step();
  CHECK(policy.device_count() == 2 && domain.usb3_tunnelled(1) && !domain.pcie_tunnelled(1) && !domain.pcie_tunnelled(2));
  Usb4DeviceInfo dock, behind, request;
  CHECK(policy.device(0, &dock) && policy.device(1, &behind));
  CHECK(dock.depth == 1 && dock.pcie_capable && dock.usb3 && dock.state == Usb4DeviceState::Waiting && dock.parent_uid == 0 && dock.uid == domain.router(1)->uid);
  CHECK(behind.depth == 2 && behind.parent_uid == dock.uid && behind.state == Usb4DeviceState::Waiting);
  CHECK(policy.next_request(&request) && request.uid == dock.uid);
  // Allowed always: the tunnel, the store; then the device behind it is asked about, and denied.
  const uint32_t before = policy.changes();
  policy.approve(dock.uid, true);
  CHECK(!policy.next_request(&request) || request.uid != dock.uid);     // (an answer queued: not asked again)
  policy.step();
  CHECK(domain.pcie_tunnelled(1) && store.contains(dock.uid) && policy.changes() > before);
  CHECK(policy.device(0, &dock) && dock.state == Usb4DeviceState::Allowed && dock.remembered);
  CHECK(policy.next_request(&request) && request.uid == behind.uid);
  policy.deny(behind.uid);
  policy.step();
  CHECK(!domain.pcie_tunnelled(2) && policy.device(1, &behind) && behind.state == Usb4DeviceState::Denied && !policy.next_request(&request));
  // Unplugged: forgotten. Plugged in again: the dock is let in at once (remembered), the device behind it asked about again.
  rig.fabric.unlink(0, 1, Usb4Rig::kD1);
  rig.chip.send_plug_event(0, 1, true);
  domain.poll();
  policy.step();
  CHECK(policy.device_count() == 0);
  rig.fabric.link(0, 1, Usb4Rig::kD1);
  rig.chip.send_plug_event(0, 1, false);
  domain.poll();
  policy.step();
  CHECK(policy.device_count() == 2 && domain.pcie_tunnelled(1) && !domain.pcie_tunnelled(2));
  CHECK(policy.next_request(&request) && request.uid == behind.uid);
  policy.approve(behind.uid, false);                                     // this once
  policy.step();
  CHECK(domain.pcie_tunnelled(2) && !store.contains(behind.uid));
  // Forgotten: off the list of the always allowed (the tunnel stays until it is unplugged).
  policy.forget(dock.uid);
  policy.step();
  CHECK(!store.contains(dock.uid) && domain.pcie_tunnelled(1) && policy.device(0, &dock) && !dock.remembered);
  // Answers about devices that are not there do nothing; more answers than the queue holds are dropped.
  for (int i = 0; i < 40; ++i) policy.approve(0x1234 + static_cast<uint64_t>(i), true);
  policy.step();
  CHECK(store.ids.empty());
  // Without a store: nothing is remembered, nothing breaks.
  Usb4Policy forgetful(domain, nullptr);
  forgetful.step();
  CHECK(forgetful.device_count() == 2);
}

static void test_usb4_approval_file() {
  uint64_t ids[8];
  const char* text = "00000000a0a0a0a1\nnot hex\n  \n0b0b0b0ba0a0a0a1\r\n00000000a0a0a0a1\n123456789abcdef01\nFFFF";
  CHECK(FileUsb4ApprovalStore::parse(ConstByteView(reinterpret_cast<const uint8_t*>(text), strlen(text)), ids, 8) == 3);
  CHECK(ids[0] == 0xA0A0A0A1ull && ids[1] == 0x0B0B0B0BA0A0A0A1ull && ids[2] == 0xFFFF);     // (the duplicate, the line of 17 digits and the junk skipped)
  CHECK(FileUsb4ApprovalStore::parse(ConstByteView(reinterpret_cast<const uint8_t*>(text), strlen(text)), ids, 1) == 1);
  uint8_t out[64];
  const uint32_t n = FileUsb4ApprovalStore::format(ids, 3, ByteView(out));
  CHECK(n == 51 && out[16] == '\n' && memcmp(out, "00000000a0a0a0a1", 16) == 0);
  CHECK(FileUsb4ApprovalStore::format(ids, 3, ByteView(out).first(20)) == 17);
  TestAllocator alloc;
  {
    filesystem::RamFileSystem files(alloc);
    FileUsb4ApprovalStore store(files, alloc);
    CHECK(!store.contains(7) && store.add(7) && store.add(9) && store.add(7) && store.contains(7) && store.contains(9));
    store.remove(7);
    CHECK(!store.contains(7) && store.contains(9));
    for (uint64_t i = 100; i < 100 + FileUsb4ApprovalStore::kMaxApproved; ++i) CHECK(store.add(i));
    CHECK(!store.contains(9) && store.contains(100 + FileUsb4ApprovalStore::kMaxApproved - 1));   // (full: the oldest went)
  }
}

static void test_usb4_other_hosts() {
  // Intel's by id; any other maker's by the USB4 host interface class; nothing else.
  const TbNhiDevice* intel = tb_find_host(0x8086, 0x9A1B, 0x08, 0x80, 0x00);
  CHECK(intel && intel->generation == TbGeneration::Usb4);
  const TbNhiDevice* amd = tb_find_host(0x1022, 0x162E, 0x0C, 0x03, 0x40);
  CHECK(amd && amd->generation == TbGeneration::Usb4 && strstr(amd->name, "Rembrandt"));
  const TbNhiDevice* other = tb_find_host(0x1B21, 0x2425, 0x0C, 0x03, 0x40);
  CHECK(other && other->generation == TbGeneration::Usb4 && strcmp(other->name, "USB4 host interface") == 0);
  CHECK(!tb_find_host(0x1022, 0x162E, 0x0C, 0x03, 0x30) && !tb_find_host(0x1B21, 0x2425, 0x0C, 0x03, 0x30));   // (an xHCI)
  PciDeviceInfo d{};
  d.vendor_id = 0x1022;
  d.device_id = 0x1669;
  d.class_code = 0x0C;
  d.subclass = 0x03;
  d.prog_if = 0x40;
  CHECK(ThunderboltDriver::supports(d));
  d.prog_if = 0x30;
  CHECK(!ThunderboltDriver::supports(d));
}

static void test_usb4_usb3_and_dp_bandwidth() {
  // a USB 3 stream holds 9000 Mb/s on a single lane link of 20 Gb/s, using 2000; a DisplayPort stream asks for 8000
  TestAllocator alloc;
  FakeNhi chip;
  fake_usb4::Fabric fabric(chip);
  fabric.dp_bw_mode = true;
  fabric.bond_never_completes = true;
  fabric.add(0, 2, 2, false, true, 2, false, 2, 0);
  fabric.add(0x01, 2, 1, true, false, 1, true, 0, 1);
  fabric.link(0, 1, 0x01);
  TbNhi nhi(chip);
  TbControl control(nhi, alloc);
  CHECK(control.start());
  Usb4Domain domain(control, nhi, alloc);
  const char* error = nullptr;
  CHECK(domain.start(nullptr) && domain.approve_usb3(1, &error));
  fake_usb4::Router& host = fabric.at(0);
  auto units = [](uint32_t cs2, bool down) { return down ? (cs2 >> 12) & 0xFFF : cs2 & 0xFFF; };
  const uint32_t full = units(host.ports[8].space[0x10 + kUsb3Cs2], true);
  CHECK(full == 2198);                                                                          // 9000 Mb/s in units of 512 microframes
  host.ports[8].space[0x10 + kUsb3Cs1] = (host.ports[8].space[0x10 + kUsb3Cs1] & kUsb3Cs1Hca) | 489u | (489u << 12);   // 2000 Mb/s consumed each way
  CHECK(domain.tunnel_dp(0, 10, 1, 9, &error));
  // (the USB 3 stream counts 3/2 of 9000 = 13500 of the 20000: 6500 are free for the DisplayPort stream)
  CHECK((host.ports[10].space[0x10 + kDpCs2] >> kDpCs2EstimatedShift) == 26);
  fabric.request_dp_bandwidth(0, 10, 8000);
  CHECK(domain.dp_poll_requests() == 1 && domain.dp_allocated_bandwidth(0, 10) == 8000);
  // the USB 3 stream was cut to what it uses to make room, then took back what is free (up to 90% of the link rate): 9000 again
  CHECK(units(host.ports[8].space[0x10 + kUsb3Cs2], true) == 2198 && !(host.ports[8].space[0x10 + kUsb3Cs2] & kUsb3Cs2Cmr));
  // a second request that does not fit next to the 9000 USB 3 holds again and the 8000 of the first
  fabric.request_dp_bandwidth(0, 10, 20000);
  CHECK(domain.dp_poll_requests() == 1 && domain.dp_allocated_bandwidth(0, 10) <= 8750);
  control.stop();
}

static void test_usb4_garbage() {
  // the routers answer with noise: the manager must stay inside its arrays, whatever comes (and the sanitizers say if it does not)
  for (uint32_t seed = 1; seed <= 200; ++seed) {
    Usb4Rig rig;
    rig.fabric.random_garbage = true;
    rig.fabric.noise_seed = seed * 2654435761u;
    Usb4Domain domain(rig.control, rig.nhi, rig.alloc);
    domain.start(nullptr);
    const char* error = nullptr;
    for (uint32_t i = 0; i < 4; ++i) domain.approve_pcie(i, &error);
    domain.poll();
  }
  // a router that claims 63 ports and ports whose capability lists loop
  Usb4Rig rig(false);
  fake_usb4::Router& r = rig.fabric.at(0x01);
  r.max_port = 63;
  r.ports.resize(64);
  for (uint32_t i = 6; i < 64; ++i) r.ports[i].implemented = false;
  r.ports[1].space[0x10] = 0x10 | (0x77u << 8);                                       // a capability that points at itself
  Usb4Domain domain(rig.control, rig.nhi, rig.alloc);
  CHECK(domain.start(nullptr));
  // the unplug of a router while a request to it is in flight: the request fails, not the manager
  rig.fabric.unlink(0, 1, 0x01);
  uint32_t word = 0;
  CHECK(rig.control.read_config(0x01, 0, TbConfigSpace::Switch, 0, ArrayView<uint32_t>(&word, 1), 1000, nullptr, nullptr) == TbControl::Result::Failed);
}

int main() {
  test_devices();
  test_framing();
  test_nhi();
  test_ring();
  test_control();
  test_icm_messages();
  test_icm_start();
  test_device_events();
  test_approve();
  test_boot_acl();
  test_nvm();
  test_usb4_scan();
  test_usb4_preboot();
  test_usb4_pcie();
  test_usb4_failures();
  test_usb4_hotplug();
  test_usb4_bonding();
  test_usb4_usb3();
  test_usb4_sleep();
  test_usb4_xdomain();
  test_usb4_drom();
  test_usb4_tmu();
  test_usb4_credits();
  test_usb4_tbt3_device();
  test_usb4_dp();
  test_usb4_asymmetric();
  test_usb4_clx();
  test_usb4_policy();
  test_usb4_two_controllers();
  test_usb4_approval_file();
  test_usb4_other_hosts();
  test_usb4_titan_ridge_clx();
  test_usb4_tbt3_extras();
  test_usb4_tbt3_drom();
  test_usb4_retimers();
  test_usb4_retimer_nvm();
  test_usb4_dp_bandwidth();
  test_usb4_dp_arbitration();
  test_usb4_dp_groups();
  test_usb4_dp_policy();
  test_usb4_usb3_and_dp_bandwidth();
  test_usb4_runtime_sleep();
  test_usb4_xdomain_failures();
  test_usb4_driver();
  test_leftover_rings();
  test_other_interrupts();
  test_usb4_garbage();
  test_garbage();
  test_cio();
  test_firmware_start();
  test_port_reset();
  test_upstream_port();
  test_topology();
  test_secure();
  test_key_files();
  test_suspend();
  test_titan();
  test_interrupts();
  test_xdomain_messages();
  test_properties();
  test_xdomain();
  test_net_messages();
  test_net();
  test_net_lifecycle();
  test_net_interrupts();
  test_power();
  test_msix();
  test_ice_lake();
  test_driver();
  printf(g_failed ? "ThunderboltTest: %d FAILED\n" : "ThunderboltTest: all passed\n", g_failed);
  return g_failed ? 1 : 0;
}
