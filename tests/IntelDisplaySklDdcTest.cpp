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

// The DDC paths of document 12.16.1 against the models of tests/FakeIntelDisplaySklDdc.hpp:
//   AUX     register table per version, the control word, packing, the five tries, every failure kind, the power hooks and the DC rule,
//           the Skylake DDI_AUX_MUTEX, native DPCD access with DEFER/NACK/short writes, I2C over AUX with the EDID reader
//   GMBUS   pin tables, index cycles (1 and 2 bytes), chunked writes, burst reads with the override and the 512-byte dummy byte, NAK
//           recovery and the first-message retry, clock gating, the time-out fallback to bit-banging, Wa_16025573575, a stuck clock
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeIntelDisplaySklDdc.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklAux.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklGmbus.hpp"
#include "RegisterModel.hpp"
#include "Utility/ByteBuffer.hpp"

using namespace hardware::intel_display_skl;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;
using ddcfake::FakeAuxSink;
using Outcome = ddcfake::FakeAuxSink::Outcome;
using Aux = IntelDisplaySklAux;
using G = IntelDisplaySklGmbus;
using Message = hardware::II2cBus::Message;

static int g_failed = 0;
#define CHECK(...)                                                        \
  do {                                                                    \
    if (!(__VA_ARGS__)) {                                                 \
      printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__);             \
      __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED);                 \
    }                                                                     \
  } while (0)

namespace {

struct TestAllocator final : allocators::IAllocator {
  void* allocate(uint64_t size) override { return malloc(size); }
  void* allocate_aligned(uint64_t size, uint64_t alignment) override {
    const uint64_t al = alignment < 16 ? 16 : alignment;
    return aligned_alloc(al, (size + al - 1) / al * al);
  }
  void deallocate(void* p) override { free(p); }
};
TestAllocator g_alloc;

DisplayInfo info_of(Platform platform, uint8_t version, uint8_t release = 0) {
  DisplayInfo info;
  info.platform = platform;
  info.version = version;
  info.release = release;
  return info;
}

struct Hooks final : IntelDisplaySklAuxHooks {
  bool allow = true;
  int depth = 0, begins = 0, ends = 0;
  std::vector<std::pair<uint8_t, bool>> calls;
  bool aux_begin(uint8_t channel, bool block_dc) override {
    calls.push_back({channel, block_dc});
    if (!allow) return false;
    ++begins;
    ++depth;
    return true;
  }
  void aux_end(uint8_t, bool) override {
    ++ends;
    --depth;
  }
};

struct AuxRig {
  RegisterModel r{"aux", 0x200000};
  FakeDriverTime time;
  Hooks hooks;
  DisplayInfo info;
  Aux aux;
  FakeAuxSink sink;
  IntelDisplaySklAuxChannel channel;
  AuxRig(DisplayInfo i, uint8_t ch) : info(i), aux(r, time, info, hooks), sink(r, Aux::ctl_offset(info, ch)), channel(aux, time, ch) {
    sink.on_transfer = [this] { CHECK(hooks.depth == 1); };
  }
};

// ---------------------------------------------------------------------------------------------------------------- AUX

void test_aux_registers() {
  const DisplayInfo skl = info_of(Platform::Skylake, 9), icl = info_of(Platform::IceLake, 11), tgl = info_of(Platform::TigerLake, 12);
  const DisplayInfo mtl = info_of(Platform::MeteorLake, 14), lnl = info_of(Platform::LunarLake, 20), nvl = info_of(Platform::NovaLake, 35);
  CHECK(Aux::ctl_offset(skl, 0) == 0x64010 && Aux::ctl_offset(skl, 1) == 0x64110 && Aux::ctl_offset(skl, 5) == 0x64510);
  CHECK(Aux::ctl_offset(skl, 6) == 0xFFFFFFFFu && Aux::ctl_offset(icl, 6) == 0xFFFFFFFFu);
  CHECK(Aux::ctl_offset(tgl, 3) == 0x64310 && Aux::ctl_offset(tgl, 8) == 0x64810 && Aux::ctl_offset(tgl, 9) == 0xFFFFFFFFu);
  CHECK(Aux::ctl_offset(mtl, 0) == 0x64010 && Aux::ctl_offset(mtl, 1) == 0x64110 && Aux::ctl_offset(mtl, 2) == 0xFFFFFFFFu);
  CHECK(Aux::ctl_offset(mtl, 3) == 0x16F210 && Aux::ctl_offset(mtl, 4) == 0x16F410 && Aux::ctl_offset(mtl, 6) == 0x16F810);
  CHECK(Aux::ctl_offset(mtl, 7) == 0xFFFFFFFFu);
  CHECK(Aux::ctl_offset(lnl, 0) == 0x16FA10 && Aux::ctl_offset(lnl, 1) == 0x16FC10 && Aux::ctl_offset(lnl, 3) == 0x16F210);
  CHECK(Aux::ctl_offset(nvl, 6) == 0x16F810);

  // The control word of step 4.
  RegisterModel r("aux", 0x200000);
  FakeDriverTime time;
  Hooks hooks;
  Aux a9(r, time, skl, hooks), a12(r, time, tgl, hooks), a14(r, time, mtl, hooks);
  CHECK(a9.send_control(0, 4, false) == 0xFE40023Fu);
  CHECK(a9.set_fast_wake_quirk(0, true));
  CHECK(a9.send_control(0, 4, false) == 0xFE40027Fu);
  CHECK(a9.send_control(1, 20, true) == (0xFE00023Fu | (20u << 20) | (1u << 15)));
  CHECK(!a9.set_thunderbolt(1, true));          // no Thunderbolt before version 11
  CHECK(a12.set_thunderbolt(3, true));
  CHECK(a12.send_control(3, 3, false) == (0xFE30023Fu | (1u << 11)));
  CHECK(a14.send_control(0, 3, false) == (0xFE30023Fu | (1u << 19)));   // the AUX power request on 14+
  CHECK(!a14.set_fast_wake_quirk(2, true));       // no channel C on 14
  // The DC rule: DDI A's channel below 12, every channel from 12.
  CHECK(a9.blocks_dc(0) && !a9.blocks_dc(1) && a12.blocks_dc(1));
  // The hardware mutex exists on Skylake class DDI A-D only.
  CHECK(a9.has_hw_mutex(3) && !a9.has_hw_mutex(4) && !a12.has_hw_mutex(0));
  CHECK(!a12.set_hw_mutex(0, true));
  CHECK(aux_status_name(AuxStatus::Deferred)[0] != '?');
}

void test_aux_native_read() {
  AuxRig rig(info_of(Platform::Skylake, 9), 1);
  for (uint32_t i = 0; i < 64; ++i) rig.sink.dpcd[0x100 + i] = uint8_t(0xA0 + i);
  uint8_t out[4] = {};
  CHECK(rig.channel.native_read(0x101, ByteView(out, 4)) == AuxStatus::Ok);
  CHECK(out[0] == 0xA1 && out[3] == 0xA4);
  CHECK(rig.sink.requests.size() == 1 && rig.sink.requests[0] == std::vector<uint8_t>({0x90, 0x01, 0x01, 0x03}));
  // DATA1 is the four header bytes big-endian; only the words the request covers are written.
  CHECK(rig.r.writes_to(0x64114).size() == 1 && rig.r.writes_to(0x64114)[0] == 0x90010103u);
  CHECK(rig.r.writes_to(0x64118).empty());
  CHECK(rig.sink.controls[0] == 0xFE40023Fu);
  CHECK(rig.hooks.calls.size() == 1 && rig.hooks.calls[0] == std::make_pair(uint8_t(1), false));
  CHECK(rig.hooks.begins == 1 && rig.hooks.ends == 1);
  // 40 bytes: requests of 16, 16 and 8.
  uint8_t big[40] = {};
  rig.sink.requests.clear();
  CHECK(rig.channel.dpcd_read(0x100, ByteView(big, 40)));
  CHECK(rig.sink.requests.size() == 3 && rig.sink.requests[1][2] == 0x10 && rig.sink.requests[1][3] == 15 && rig.sink.requests[2][3] == 7);
  bool same = true;
  for (uint32_t i = 0; i < 40; ++i) same &= big[i] == uint8_t(0xA0 + i);
  CHECK(same);
  // A 20-bit address fills the low nibble of byte 0.
  rig.sink.dpcd[0x68005] = 0x5A;
  uint8_t one = 0;
  CHECK(rig.channel.dpcd_read(0x68005, ByteView(&one, 1)) && one == 0x5A);
  CHECK(rig.sink.requests.back()[0] == 0x96);
  // Zero bytes: nothing on the wire.
  const uint32_t before = rig.sink.transfers;
  CHECK(rig.channel.dpcd_read(0x0, ByteView()) && rig.sink.transfers == before);
}

void test_aux_native_write() {
  AuxRig rig(info_of(Platform::TigerLake, 12), 4);
  uint8_t data[20];
  for (uint32_t i = 0; i < 20; ++i) data[i] = uint8_t(i + 1);
  CHECK(rig.channel.dpcd_write(0x200, ConstByteView(data, 20)));
  CHECK(rig.sink.requests.size() == 2 && rig.sink.requests[0].size() == 20 && rig.sink.requests[1].size() == 8);
  CHECK(rig.sink.requests[0][0] == 0x80 && rig.sink.requests[0][3] == 15 && rig.sink.requests[1][2] == 0x10);
  CHECK(rig.sink.dpcd[0x200] == 1 && rig.sink.dpcd[0x213] == 20);
  CHECK(rig.hooks.calls[0] == std::make_pair(uint8_t(4), true));   // version 12: DC off on every channel
  // A short ACK (the sink took 3 bytes): the rest is sent again from where it stopped.
  rig.sink.requests.clear();
  rig.sink.script = {Outcome::ShortWrite};
  rig.sink.short_write_count = 3;
  CHECK(rig.channel.native_write(0x300, ConstByteView(data, 8)) == AuxStatus::Ok);
  CHECK(rig.sink.requests.size() == 2 && rig.sink.requests[1][2] == 0x03 && rig.sink.requests[1][3] == 4 && rig.sink.requests[1][4] == 4);
  CHECK(rig.sink.dpcd[0x307] == 8);
}

void test_aux_defer_nack() {
  AuxRig rig(info_of(Platform::IceLake, 11), 0);
  rig.sink.dpcd[0] = 0x14;
  rig.sink.script = {Outcome::NativeDefer, Outcome::NativeDefer};
  uint8_t v = 0;
  const uint64_t t0 = rig.time.now_us();
  CHECK(rig.channel.native_read(0, ByteView(&v, 1)) == AuxStatus::Ok && v == 0x14);
  CHECK(rig.sink.transfers == 3 && rig.time.now_us() - t0 >= 1000);
  rig.sink.script.assign(32, Outcome::NativeDefer);
  CHECK(rig.channel.native_read(0, ByteView(&v, 1)) == AuxStatus::Deferred);
  rig.sink.script = {Outcome::NativeNack};
  CHECK(rig.channel.native_read(0, ByteView(&v, 1)) == AuxStatus::Nack);
  rig.sink.script = {Outcome::NativeNack};
  CHECK(!rig.channel.dpcd_write(0, ConstByteView(&v, 1)));
  CHECK(rig.hooks.depth == 0);
}

void test_aux_hardware_failures() {
  {
    // Four time-outs, then an answer: five tries, the last one done.
    AuxRig rig(info_of(Platform::Skylake, 9), 0);
    rig.sink.script = {Outcome::TimeOut, Outcome::TimeOut, Outcome::TimeOut, Outcome::TimeOut};
    uint8_t v = 0;
    uint8_t reply = 0;
    uint32_t done = 0;
    CHECK(rig.aux.message(0, Aux::kNativeRead, 0, {}, ByteView(&v, 1), &reply, &done) == AuxStatus::Ok);
    CHECK(rig.sink.transfers == 5 && done == 1 && reply == 0);
    CHECK(rig.r.writes_to(0x64014).size() == 5);   // the request reloaded on every try (the reply overwrote it)
    CHECK(rig.hooks.calls[0] == std::make_pair(uint8_t(0), true));   // DDI A's channel keeps DC off below 12
    // Step 6 wrote the status back with DONE and both error bits, never with SEND_BUSY.
    bool no_busy = true;
    uint32_t clears = 0;
    for (uint64_t w : rig.r.writes_to(0x64010)) {
      if (!(w & (1u << 31))) {
        ++clears;
        no_busy &= (w & ((1u << 30) | (1u << 28) | (1u << 25))) == ((1u << 30) | (1u << 28) | (1u << 25));
      }
    }
    CHECK(no_busy && clears == 5);
    // Five time-outs: TimedOut, immediately (no pauses).
    rig.sink.script.assign(5, Outcome::TimeOut);
    const uint64_t before = rig.time.total_delay_us();
    CHECK(rig.aux.message(0, Aux::kNativeRead, 0, {}, ByteView(&v, 1), &reply, &done) == AuxStatus::TimedOut);
    CHECK(rig.time.total_delay_us() == before);
    // Five receive errors: ReceiveError after a pause before each retry.
    rig.sink.script.assign(5, Outcome::ReceiveError);
    const uint64_t t = rig.time.total_delay_us();
    CHECK(rig.aux.message(0, Aux::kNativeRead, 0, {}, ByteView(&v, 1), &reply, &done) == AuxStatus::ReceiveError);
    CHECK(rig.time.total_delay_us() - t >= 5 * Aux::kReceiveErrorPauseUs);
    // Sizes 0 and 21 are invalid.
    rig.sink.script = {Outcome::Size0};
    CHECK(rig.aux.message(0, Aux::kNativeRead, 0, {}, ByteView(&v, 1), &reply, &done) == AuxStatus::InvalidReply);
    rig.sink.script = {Outcome::Size21};
    CHECK(rig.aux.message(0, Aux::kNativeRead, 0, {}, ByteView(&v, 1), &reply, &done) == AuxStatus::InvalidReply);
    // A channel that never finishes: Busy after five tries of 10 ms; the next request finds SEND_BUSY set and is refused at step 2.
    rig.sink.script.assign(5, Outcome::NeverDone);
    CHECK(rig.aux.message(0, Aux::kNativeRead, 0, {}, ByteView(&v, 1), &reply, &done) == AuxStatus::Busy);
    rig.r.clear_log();
    CHECK(rig.aux.message(0, Aux::kNativeRead, 0, {}, ByteView(&v, 1), &reply, &done) == AuxStatus::Busy);
    CHECK(rig.r.writes_to(0x64014).empty());
    CHECK(rig.hooks.begins == rig.hooks.ends);
  }
  {
    // Requests too long, no channel, a dead device, the power hook refusing.
    AuxRig rig(info_of(Platform::Skylake, 9), 0);
    uint8_t big[17] = {};
    uint8_t reply = 0;
    uint32_t done = 0;
    CHECK(rig.aux.message(0, Aux::kNativeWrite, 0, ConstByteView(big, 17), {}, &reply, &done) == AuxStatus::TooLong);
    CHECK(rig.aux.message(0, Aux::kNativeRead, 0x100000, {}, ByteView(big, 1), &reply, &done) == AuxStatus::TooLong);
    uint32_t got = 0;
    CHECK(rig.aux.transfer(0, ConstByteView(big, 0), ByteView(big, 1), &got) == AuxStatus::TooLong);
    CHECK(rig.aux.transfer(7, ConstByteView(big, 3), ByteView(big, 1), &got) == AuxStatus::NoChannel);
    rig.hooks.allow = false;
    CHECK(rig.aux.transfer(0, ConstByteView(big, 3), ByteView(big, 1), &got) == AuxStatus::PowerFailed);
    CHECK(rig.r.accesses().empty() && rig.hooks.ends == 0);
    rig.hooks.allow = true;
    rig.r.set_dead(true);
    CHECK(rig.aux.transfer(0, ConstByteView(big, 3), ByteView(big, 1), &got) == AuxStatus::DeviceNotAnswering);
    CHECK(rig.hooks.begins == rig.hooks.ends);
  }
  {
    // The reply is truncated to the receive buffer; AKSV select is passed through.
    AuxRig rig(info_of(Platform::KabyLake, 9), 2);
    const uint8_t send[4] = {0x90, 0x00, 0x00, 0x0F};
    uint8_t recv[4] = {};
    uint32_t got = 0;
    CHECK(rig.aux.transfer(2, ConstByteView(send, 4), ByteView(recv, 4), &got, true) == AuxStatus::Ok && got == 4);
    CHECK(rig.sink.controls[0] & (1u << 15));
  }
}

void test_aux_hw_mutex() {
  AuxRig rig(info_of(Platform::Skylake, 9), 0);
  CHECK(rig.aux.set_hw_mutex(0, true));
  uint8_t v = 0;
  CHECK(rig.channel.native_read(0, ByteView(&v, 1)) == AuxStatus::Ok);
  const auto writes = rig.r.writes_to(0x6402C);
  CHECK(writes.size() == 2 && writes[0] == 0x80000000u && writes[1] == 0xC0000000u);
  CHECK(rig.sink.mutex_takes == 1 && rig.sink.mutex_releases == 1 && rig.sink.mutex_enabled);
  // Enabled already: not written again before taking it.
  rig.r.clear_log();
  CHECK(rig.channel.native_read(0, ByteView(&v, 1)) == AuxStatus::Ok);
  CHECK(rig.r.writes_to(0x6402C).size() == 1 && rig.sink.mutex_takes == 2);
  // PSR holds it for 2 ms: the transaction waits for it.
  rig.sink.mutex_other = true;
  rig.time.at(2000, [&] { rig.sink.mutex_other = false; });
  CHECK(rig.channel.native_read(0, ByteView(&v, 1)) == AuxStatus::Ok);
  CHECK(rig.sink.mutex_takes == 3);
  // Held for good: MutexTimeout, the channel untouched, the hooks balanced.
  rig.sink.mutex_other = true;
  const uint32_t before = rig.sink.transfers;
  uint8_t reply = 0;
  uint32_t done = 0;
  CHECK(rig.aux.message(0, Aux::kNativeRead, 0, {}, ByteView(&v, 1), &reply, &done) == AuxStatus::MutexTimeout);
  CHECK(rig.sink.transfers == before && rig.hooks.begins == rig.hooks.ends);
  // Turned off: 01b releases and disables it; transactions no longer touch it.
  rig.sink.mutex_other = false;
  rig.r.clear_log();
  CHECK(rig.aux.set_hw_mutex(0, false));
  CHECK(rig.r.writes_to(0x6402C).size() == 1 && rig.r.writes_to(0x6402C)[0] == 0x40000000u && !rig.sink.mutex_enabled);
  rig.r.clear_log();
  CHECK(rig.channel.native_read(0, ByteView(&v, 1)) == AuxStatus::Ok);
  CHECK(rig.r.read_count(0x6402C) == 0);
}

void test_aux_i2c() {
  AuxRig rig(info_of(Platform::AlderLakeP, 13), 3);
  rig.sink.i2c.add_edid(ddcfake::make_edid(2));
  ByteBuffer edid(g_alloc);
  CHECK(hardware::i2c_edid::read(rig.channel, &edid));
  const std::vector<uint8_t> want = ddcfake::make_edid(2);
  CHECK(edid.size() == want.size() && edid.view().equals(ConstByteView(want.data(), want.size())));
  // Every transfer ends with an address-only request without MOT (a stop).
  CHECK(rig.sink.i2c.stops >= 3);
  CHECK((rig.sink.requests.back()[0] >> 4) == Aux::kI2cRead && rig.sink.requests.back().size() == 3);
  // A missing device: NACK, and still a stop.
  Message probe;
  probe.address = 0x37;
  uint8_t b = 0;
  probe.data = ByteView(&b, 1);
  probe.read = true;
  const uint32_t stops = rig.sink.i2c.stops;
  CHECK(rig.channel.i2c_transfer(ArrayView<Message>(&probe, 1)) == AuxStatus::Nack);
  CHECK(rig.sink.requests.back().size() == 3 && !((rig.sink.requests.back()[0] >> 4) & Aux::kI2cMot));
  (void)stops;
  // I2C DEFER, then the answer.
  ddcfake::FakeI2cDevice reg;
  reg.memory.assign(256, 0);
  reg.memory[0x10] = 0x77;
  rig.sink.i2c.devices[0x3A] = reg;
  uint8_t index = 0x10, value = 0;
  Message msgs[2];
  msgs[0].address = 0x3A;
  msgs[0].data = ByteView(&index, 1);
  msgs[1].address = 0x3A;
  msgs[1].read = true;
  msgs[1].data = ByteView(&value, 1);
  rig.sink.script = {Outcome::Normal, Outcome::Normal, Outcome::Normal, Outcome::I2cDefer};
  CHECK(rig.channel.transfer(ArrayView<Message>(msgs, 2)) && value == 0x77);
  // A partial I2C write: WRITE_STATUS_UPDATE (with MOT) re-sends the rest.
  uint8_t bytes[6] = {0x20, 1, 2, 3, 4, 5};
  Message w;
  w.address = 0x3A;
  w.data = ByteView(bytes, 6);
  rig.sink.requests.clear();
  rig.sink.script = {Outcome::Normal, Outcome::ShortWrite};
  rig.sink.short_write_count = 2;
  CHECK(rig.channel.transfer(ArrayView<Message>(&w, 1)));
  CHECK(rig.sink.requests.size() == 4 && (rig.sink.requests[2][0] >> 4) == (Aux::kI2cWriteStatusUpdate | Aux::kI2cMot));
  CHECK(rig.sink.i2c.devices[0x3A].memory[0x20] == 1 && rig.sink.i2c.devices[0x3A].memory[0x24] == 5);
  // An I2C NACK on data.
  rig.sink.i2c.devices[0x3A].nak_data = true;
  CHECK(!rig.channel.transfer(ArrayView<Message>(&w, 1)));
  CHECK(rig.hooks.begins == rig.hooks.ends);
  // Nothing to do: no request at all.
  const uint32_t before = rig.sink.transfers;
  CHECK(rig.channel.transfer(ArrayView<Message>()) && rig.sink.transfers == before);
}

// ---------------------------------------------------------------------------------------------------------------- GMBUS

struct GmbusHooks final : IntelDisplaySklGmbusHooks {
  bool allow = true;
  int on = 0, offs = 0;
  bool gmbus_power(bool power) override {
    if (power) {
      if (!allow) return false;
      ++on;
    } else {
      ++offs;
    }
    return true;
  }
};

struct GmbusRig {
  RegisterModel r{"gmbus", 0x200000};
  FakeDriverTime time;
  GmbusHooks hooks;
  DisplayInfo info;
  IntelDisplaySklClockGating gating;
  G gmbus;
  ddcfake::FakeGmbus fake{r};
  GmbusRig(DisplayInfo i, PchType pch) : info(i), gating(r, info, pch), gmbus(r, time, info, pch, gating, hooks) {}
};

void test_gmbus_pins() {
  RegisterModel r("g", 0x200000);
  FakeDriverTime time;
  GmbusHooks hooks;
  struct Row {
    DisplayInfo info;
    PchType pch;
    std::vector<uint8_t> pins;
  };
  const Row rows[] = {
      {info_of(Platform::Skylake, 9), PchType::Spt, {4, 5, 6}},
      {info_of(Platform::Broxton, 9), PchType::None, {1, 2, 3}},
      {info_of(Platform::CoffeeLake, 9), PchType::Cnp, {1, 2, 3, 4}},
      {info_of(Platform::TigerLake, 12), PchType::Tgp, {1, 2, 3, 9, 10, 11, 12, 13, 14}},
      {info_of(Platform::Dg1, 12), PchType::Dg1, {1, 2, 3, 4}},
      {info_of(Platform::Dg2, 13), PchType::Dg2, {1, 2, 3, 4, 9}},
      {info_of(Platform::MeteorLake, 14), PchType::Mtl, {1, 2, 3, 4, 5, 9, 10, 11, 12}},
      {info_of(Platform::Skylake, 9), PchType::None, {}},
  };
  for (const Row& row : rows) {
    IntelDisplaySklClockGating gating(r, row.info, row.pch);
    G g(r, time, row.info, row.pch, gating, hooks);
    std::vector<uint8_t> valid;
    for (uint8_t pin = 0; pin < 32; ++pin)
      if (g.pin_valid(pin)) valid.push_back(pin);
    CHECK(valid == row.pins);
  }
  IntelDisplaySklClockGating gating(r, info_of(Platform::Skylake, 9), PchType::Spt);
  G spt(r, time, info_of(Platform::Skylake, 9), PchType::Spt, gating, hooks);
  CHECK(spt.pin_gpio(5) == 4 && spt.pin_gpio(4) == 3 && spt.pin_gpio(6) == 5 && spt.pin_gpio(1) == 0xFF);
  CHECK(spt.max_transfer() == 511 && !spt.burst_read());
  G kbl(r, time, info_of(Platform::KabyLake, 9), PchType::Spt, gating, hooks);
  G glk(r, time, info_of(Platform::GeminiLake, 10), PchType::None, gating, hooks);
  CHECK(kbl.burst_read() && glk.burst_read() && glk.pin_gpio(2) == 2);
  G ptl(r, time, info_of(Platform::PantherLake, 30, 2), PchType::Lnl, gating, hooks);
  G ptl1(r, time, info_of(Platform::PantherLake, 30, 1), PchType::Lnl, gating, hooks);
  G nvl(r, time, info_of(Platform::NovaLake, 35, 0), PchType::Lnl, gating, hooks);
  CHECK(ptl.gpio_mask_workaround() && !ptl1.gpio_mask_workaround() && nvl.gpio_mask_workaround() && !kbl.gpio_mask_workaround());
  CHECK(gmbus_status_name(GmbusStatus::BusStuck)[0] != '?');
}

void test_gmbus_edid() {
  GmbusRig rig(info_of(Platform::Skylake, 9), PchType::Spt);
  rig.fake.pins[5].add_edid(ddcfake::make_edid(1));
  IntelDisplaySklGmbusBus bus(rig.gmbus, 5);
  ByteBuffer edid(g_alloc);
  CHECK(hardware::i2c_edid::read(bus, &edid));
  const std::vector<uint8_t> want = ddcfake::make_edid(1);
  CHECK(edid.size() == 256 && edid.view().equals(ConstByteView(want.data(), want.size())));
  // The first block: GMBUS0 = pin, one index cycle (offset 0) reading 128 bytes from 0x50, the stop, GMBUS0 = 0.
  const auto g1 = rig.r.writes_to(G::kGmbus1);
  CHECK(g1.size() >= 2);
  CHECK(g1[0] == (G::kSwReady | G::kCycleIndex | G::kCycleWait | (128u << 16) | (0x50u << 1) | 1u));
  CHECK(g1[1] == (G::kCycleStop | G::kSwReady));
  const auto g0 = rig.r.writes_to(G::kGmbus0);
  CHECK(g0.size() >= 2 && g0[0] == 5 && g0[1] == 0);
  CHECK(rig.r.writes_to(G::kGmbus5).empty());
  // #0868 on a Sunrise Point: the GMBUS unit gate held off for each transfer and given back after.
  const auto gate = rig.r.writes_to(0xC2020);
  CHECK(gate.size() == 4 && (gate[0] & (1u << 31)) && !(gate[1] & (1u << 31)));
  CHECK(rig.hooks.on == 2 && rig.hooks.offs == 2);
}

void test_gmbus_index_and_write() {
  GmbusRig rig(info_of(Platform::TigerLake, 12), PchType::Tgp);
  ddcfake::FakeI2cDevice dev;
  dev.memory.assign(0x10000, 0);
  dev.index_bytes = 2;
  for (uint32_t i = 0; i < 16; ++i) dev.memory[0x1234 + i] = uint8_t(0xC0 + i);
  rig.fake.pins[2].devices[0x54] = dev;
  // A 2-byte index goes in GMBUS5 (bit 31), cleared afterwards; GMBUS1 carries no index cycle.
  uint8_t index[2] = {0x12, 0x34};
  uint8_t out[6] = {};
  Message m[2];
  m[0].address = 0x54;
  m[0].data = ByteView(index, 2);
  m[1].address = 0x54;
  m[1].read = true;
  m[1].data = ByteView(out, 6);
  CHECK(rig.gmbus.transfer(2, ArrayView<Message>(m, 2)) == GmbusStatus::Ok);
  CHECK(out[0] == 0xC0 && out[5] == 0xC5);
  const auto g5 = rig.r.writes_to(G::kGmbus5);
  CHECK(g5.size() == 2 && g5[0] == (G::kTwoByteIndexEnable | 0x1234u) && g5[1] == 0);
  CHECK(rig.r.writes_to(G::kGmbus1)[0] == (G::kSwReady | G::kCycleWait | (6u << 16) | (0x54u << 1) | 1u));
  // No gating writes on a Tiger Point.
  CHECK(rig.r.writes_to(0xC2020).empty());
  // A plain write of 10 bytes (2-byte index then 8 data): words little-endian, the first before the command.
  rig.r.clear_log();
  uint8_t data[10] = {0x00, 0x40, 1, 2, 3, 4, 5, 6, 7, 8};
  Message w;
  w.address = 0x54;
  w.data = ByteView(data, 10);
  CHECK(rig.gmbus.transfer(2, ArrayView<Message>(&w, 1)) == GmbusStatus::Ok);
  const auto g3 = rig.r.writes_to(G::kGmbus3);
  CHECK(g3.size() == 3 && g3[0] == 0x02014000u && g3[2] == 0x0807u);
  CHECK(rig.fake.pins[2].devices[0x54].memory[0x40] == 1 && rig.fake.pins[2].devices[0x54].memory[0x47] == 8);
  const auto acc = rig.r.writes();
  CHECK(acc.size() > 2 && acc[1].offset == G::kGmbus3 && acc[2].offset == G::kGmbus1);
  // 600 bytes: cycles of 511 and 89.
  rig.r.clear_log();
  std::vector<uint8_t> blob(602, 0x5C);
  blob[0] = 0x00;
  blob[1] = 0x00;
  Message big;
  big.address = 0x54;
  big.data = ByteView(blob.data(), blob.size());
  CHECK(rig.gmbus.transfer(2, ArrayView<Message>(&big, 1)) == GmbusStatus::Ok);
  const auto g1 = rig.r.writes_to(G::kGmbus1);
  CHECK(g1.size() == 3 && ((g1[0] >> 16) & 0x1FF) == 511 && ((g1[1] >> 16) & 0x1FF) == 91);
}

void test_gmbus_burst() {
  for (uint32_t length : {600u, 512u, 767u, 1000u}) {
    GmbusRig rig(info_of(Platform::KabyLake, 9), PchType::Spt);
    ddcfake::FakeI2cDevice dev;
    dev.memory.resize(0x10000);
    dev.index_bytes = 2;
    for (uint32_t i = 0; i < dev.memory.size(); ++i) dev.memory[i] = uint8_t(i ^ (i >> 8));
    rig.fake.pins[4].devices[0x3C] = dev;
    std::vector<uint8_t> out(length, 0);
    uint8_t index[2] = {0, 0};
    Message m[2];
    m[0].address = 0x3C;
    m[0].data = ByteView(index, 2);
    m[1].address = 0x3C;
    m[1].read = true;
    m[1].data = ByteView(out.data(), out.size());
    CHECK(rig.gmbus.transfer(4, ArrayView<Message>(m, 2)) == GmbusStatus::Ok);
    bool same = true;
    for (uint32_t i = 0; i < length; ++i) same &= out[i] == uint8_t(i ^ (i >> 8));
    CHECK(same);
    // The override is set for a read beyond 511 bytes and dropped later; the programmed size is len % 256 + 256.
    const auto g0 = rig.r.writes_to(G::kGmbus0);
    CHECK(g0.size() >= 3 && g0[1] == (4u | G::kByteCountOverride) && g0[2] == 4u);
    const uint32_t chunk = length > 767 ? 767 : length;
    const uint32_t programmed = (chunk == 512 ? 513 : chunk) % 256 + 256;
    CHECK(((rig.r.writes_to(G::kGmbus1)[0] >> 16) & 0x1FF) == programmed);
    // GMBUS5 carries the index for the first cycle only, and is cleared at the end.
    const auto g5 = rig.r.writes_to(G::kGmbus5);
    CHECK(g5.front() == G::kTwoByteIndexEnable && g5.back() == 0 && g5.size() == (length > 767 ? 3u : 2u));
  }
  // Skylake: no burst reads, so 600 bytes are two plain cycles without the override.
  GmbusRig rig(info_of(Platform::Skylake, 9), PchType::Spt);
  rig.fake.pins[6].add_edid(std::vector<uint8_t>(256, 0x11));
  std::vector<uint8_t> out(600, 0);
  uint8_t zero = 0;
  Message m[2];
  m[0].address = 0x50;
  m[0].data = ByteView(&zero, 1);
  m[1].address = 0x50;
  m[1].read = true;
  m[1].data = ByteView(out.data(), out.size());
  CHECK(rig.gmbus.transfer(6, ArrayView<Message>(m, 2)) == GmbusStatus::Ok);
  for (uint64_t v : rig.r.writes_to(G::kGmbus0)) CHECK(!(v & G::kByteCountOverride));
  CHECK(rig.r.writes_to(G::kGmbus1).size() == 3 && out[599] == 0x11);
}

void test_gmbus_nak() {
  GmbusRig rig(info_of(Platform::CoffeeLake, 9), PchType::Cnp);
  uint8_t b = 0;
  Message probe;
  probe.address = 0x50;
  probe.read = true;
  probe.data = ByteView(&b, 1);
  // Nothing on the pin: NAK, retried once (it was the first message), each time recovered with SW_CLR_INT, 0, GMBUS0 = 0.
  CHECK(rig.gmbus.transfer(1, ArrayView<Message>(&probe, 1)) == GmbusStatus::Nak);
  CHECK(rig.fake.cycles == 2 && rig.fake.nak_clears == 2);
  const auto g1 = rig.r.writes_to(G::kGmbus1);
  CHECK(g1.size() == 6 && g1[1] == G::kSwClearInterrupt && g1[2] == 0);
  CHECK(rig.r.writes_to(G::kGmbus0).back() == 0);
  // A passive adaptor that NAKs the first probe only: the retry gets it.
  rig.fake.pins[1].add_edid(std::vector<uint8_t>(128, 0x42));
  rig.fake.nak_first_n = 1;
  CHECK(rig.gmbus.transfer(1, ArrayView<Message>(&probe, 1)) == GmbusStatus::Ok && b == 0x42);
  // A NAK on the second message is not retried.
  Message two[2];
  uint8_t seg = 1;
  two[0].address = 0x50;
  two[0].read = true;
  two[0].data = ByteView(&b, 1);
  two[1].address = 0x31;
  two[1].data = ByteView(&seg, 1);
  rig.fake.cycles = 0;
  CHECK(rig.gmbus.transfer(1, ArrayView<Message>(two, 2)) == GmbusStatus::Nak && rig.fake.cycles == 2);
  // Not a pin of this PCH, power refused, a dead device.
  CHECK(rig.gmbus.transfer(9, ArrayView<Message>(&probe, 1)) == GmbusStatus::NoPin);
  rig.hooks.allow = false;
  CHECK(rig.gmbus.transfer(1, ArrayView<Message>(&probe, 1)) == GmbusStatus::PowerFailed);
  rig.hooks.allow = true;
  rig.r.set_dead(true);
  CHECK(rig.gmbus.transfer(1, ArrayView<Message>(&probe, 1)) == GmbusStatus::DeviceNotAnswering);
  CHECK(!rig.gmbus.bit_banging(1));
}

void test_gmbus_bit_bang() {
  GmbusRig rig(info_of(Platform::AlderLakeS, 12), PchType::Adp);
  rig.fake.hang = true;
  ddcfake::FakeGpioI2c gpio(rig.r, G::gpio_register(2));
  gpio.bus.add_edid(ddcfake::make_edid(1));
  IntelDisplaySklGmbusBus bus(rig.gmbus, 2);
  ByteBuffer edid(g_alloc);
  // GMBUS hangs on the first try: the transfer is repeated bit-banged, and the pin stays bit-banged.
  CHECK(hardware::i2c_edid::read(bus, &edid));
  const std::vector<uint8_t> want = ddcfake::make_edid(1);
  CHECK(edid.size() == 256 && edid.view().equals(ConstByteView(want.data(), want.size())));
  CHECK(rig.gmbus.bit_banging(2) && rig.fake.cycles == 0);
  const size_t g1_count = rig.r.writes_to(G::kGmbus1).size();
  CHECK(g1_count == 1);   // only the first, hung, command
  CHECK(gpio.bus.starts >= 4 && gpio.mask_violations == 0);
  // A bit-banged failure (nothing at the address) switches the pin back to GMBUS.
  uint8_t b = 0;
  Message probe;
  probe.address = 0x3F;
  probe.read = true;
  probe.data = ByteView(&b, 1);
  CHECK(rig.gmbus.transfer(2, ArrayView<Message>(&probe, 1)) == GmbusStatus::Nak);
  CHECK(!rig.gmbus.bit_banging(2));
  // Forced: stays bit-banged after a failure.
  CHECK(rig.gmbus.force_bit(2, true));
  CHECK(rig.gmbus.transfer(2, ArrayView<Message>(&probe, 1)) == GmbusStatus::Nak && rig.gmbus.bit_banging(2));
  // A write bit-banged.
  uint8_t data[3] = {0x10, 0xAB, 0xCD};
  Message w;
  w.address = 0x50;
  w.data = ByteView(data, 3);
  CHECK(rig.gmbus.transfer(2, ArrayView<Message>(&w, 1)) == GmbusStatus::Ok);
  CHECK(gpio.bus.devices[0x50].memory[0x10] == 0xAB && gpio.bus.devices[0x50].memory[0x11] == 0xCD);
  // A slave holding the clock low: BusStuck after the 2.2 ms time-out.
  gpio.clock_stuck = true;
  CHECK(rig.gmbus.transfer(2, ArrayView<Message>(&w, 1)) == GmbusStatus::BusStuck);
  gpio.clock_stuck = false;
  CHECK(rig.gmbus.force_bit(2, false) && !rig.gmbus.bit_banging(2));
  CHECK(!rig.gmbus.force_bit(8, true));
}

void test_gmbus_mask_workaround() {
  for (uint8_t release : {uint8_t(0), uint8_t(1)}) {
    GmbusRig rig(info_of(Platform::PantherLake, 30, release), PchType::Lnl);
    ddcfake::FakeGpioI2c gpio(rig.r, G::gpio_register(1));
    gpio.require_all_masks = true;
    gpio.bus.add_edid(ddcfake::make_edid(0));
    CHECK(rig.gmbus.force_bit(1, true));
    uint8_t zero = 0, out[8] = {};
    Message m[2];
    m[0].address = 0x50;
    m[0].data = ByteView(&zero, 1);
    m[1].address = 0x50;
    m[1].read = true;
    m[1].data = ByteView(out, 8);
    CHECK(rig.gmbus.transfer(1, ArrayView<Message>(m, 2)) == GmbusStatus::Ok);
    CHECK(out[0] == 0x00 && out[1] == 0xFF && out[7] == 0x00);
    CHECK(gpio.writes > 50);
    CHECK(release == 0 ? gpio.mask_violations == 0 : gpio.mask_violations > 0);
  }
}

}  // namespace

int main() {
  test_aux_registers();
  test_aux_native_read();
  test_aux_native_write();
  test_aux_defer_nack();
  test_aux_hardware_failures();
  test_aux_hw_mutex();
  test_aux_i2c();
  test_gmbus_pins();
  test_gmbus_edid();
  test_gmbus_index_and_write();
  test_gmbus_burst();
  test_gmbus_nak();
  test_gmbus_bit_bang();
  test_gmbus_mask_workaround();
  if (g_failed) {
    printf("IntelDisplaySklDdcTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelDisplaySklDdcTest: all passed\n");
  return 0;
}
