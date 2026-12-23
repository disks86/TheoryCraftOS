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

// The LS RTOS queues of the NvFalcon unit (Falcon.md 7.9, 8.7, 8.8) against the RTOS firmware model of tests/FakeNvFalconRtos.hpp: the
// queue registers by chip, the init message of the Tegra PMU, SEC2 and the GA102 SEC2 (and every way it can be wrong), commands with
// their sequence numbers and the REWIND wrap in both directions, a full queue and running out of sequence numbers, late and unsolicited
// replies, malformed messages, the ACR commands with their failure replies, the SEC2 start and stop and the PMU start, and several
// threads sending at once.
#include <stdio.h>
#include <string.h>
#include <atomic>
#include <memory>
#include <thread>
#include <vector>
#include "FakeNvFalconRtos.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalconAcr.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalconRtos.hpp"

using namespace hardware::nv_falcon;
using drivertest::FakeNvFalcon;
using drivertest::FakeNvFalconRtos;
using drivertest::FakeNvGpu;
using Bytes = std::vector<uint8_t>;

static std::atomic<int> g_failed{0};
#define CHECK(cond)                                                    \
  do {                                                                 \
    if (!(cond)) {                                                     \
      printf("FAILED line %d: %s\n", __LINE__, #cond);                 \
      ++g_failed;                                                      \
    }                                                                  \
  } while (0)

namespace {

NvFalconChip chip_of(uint32_t chipset) {
  NvFalconChip chip;
  (void)nv_falcon_chip(chipset, &chip);
  return chip;
}

bool no_violations(const FakeNvFalcon& falcon) {
  const auto list = falcon.violations();
  for (const auto& v : list) printf("  violation: %s\n", v.c_str());
  return list.empty();
}

// A falcon with its RTOS: GM20B PMU, GP102 / TU102 SEC2, GA102 SEC2 (queues in EMEM).
struct Rig {
  FakeNvGpu gpu;
  NvFalconChip chip;
  NvFalconConfig config;
  std::unique_ptr<FakeNvFalcon> model;
  std::unique_ptr<FakeNvFalconRtos> fw;
  std::unique_ptr<NvFalcon> falcon;
  std::unique_ptr<NvFalconRtos> rtos;

  explicit Rig(uint32_t chipset, FakeNvFalconRtos::Queue command = {0x1000, 0x100, 0}, FakeNvFalconRtos::Queue message = {0x1800, 0x100, 0})
      : gpu(chipset << 20), chip(chip_of(chipset)) {
    const bool pmu = chipset == 0x12b || chipset == 0x13b;
    NvFalconEngineSpec spec;
    spec.ptop_base = 0x087000;
    spec.enable_mask = chip.ga102_or_later ? 1u << 22 : 0;
    (void)nv_falcon_config(chip, pmu ? NvFalconEngine::Pmu : NvFalconEngine::Sec2, spec, &config);
    FakeNvFalcon::Options o;
    o.base = config.base;
    o.falcon2 = config.falcon2;
    o.pmc_mask = config.pmc_enable;
    o.engine_reset = config.engine_reset;
    o.dmem_bytes = 0x4000;
    o.emem_bytes = pmu ? 0 : 0x2000;
    if (chip.ga102_or_later) {
      o.scrub = FakeNvFalcon::Scrub::Hwcfg2;
      o.ga102 = true;
      o.riscv = true;
      o.security = 2;
    }
    model = std::make_unique<FakeNvFalcon>(gpu, o);
    NvFalconQueueRegisters r;
    (void)nv_falcon_queue_registers(chip, config.engine, &r);
    FakeNvFalconRtos::Options f;
    f.kind = pmu ? FakeNvFalconRtos::Kind::Pmu : chip.ga102_or_later ? FakeNvFalconRtos::Kind::Sec2V1 : FakeNvFalconRtos::Kind::Sec2;
    f.base = config.base;
    // (worked out from Falcon.Registers.md here, so that a wrong table in the unit shows up)
    if (pmu) {
      f.command_head = 0x4a0, f.command_tail = 0x4b0, f.command_stride = 4, f.message_head = 0x4c8, f.message_tail = 0x4cc;
    } else if (chipset < 0x162) {
      f.command_head = 0xa00, f.command_tail = 0xa04, f.command_stride = 8, f.message_head = 0xa30, f.message_tail = 0xa34, f.message_stride = 8;
    } else {
      f.command_head = 0xc00, f.command_tail = 0xc04, f.command_stride = 8, f.message_head = 0xc80, f.message_tail = 0xc84, f.message_stride = 8;
    }
    f.command = command;
    f.command_low = {command.offset + command.size, 0x80, 1};
    f.message = message;
    fw = std::make_unique<FakeNvFalconRtos>(gpu, *model, f);
    falcon = std::make_unique<NvFalcon>(gpu.bar, gpu.time, config);
    rtos = std::make_unique<NvFalconRtos>(*falcon, chip);
  }
  // Configure and start the RTOS (SEC2 or PMU bring-up).
  NvFalconStatus start() {
    if (config.engine == NvFalconEngine::Pmu) {
      // The HS ACR left the PMU out of reset with its LS image loaded (8.4); the host only starts it.
      if (falcon->enable() != NvFalconStatus::Ok) return NvFalconStatus::DeviceLost;
      return nv_falcon_pmu_rtos_start(*rtos);
    }
    return nv_falcon_sec2_rtos_start(*rtos, true);
  }
};

// An echo firmware: replies {unit, size 8, 0, seq, body[4..8) + 1}.
Bytes echo(const Bytes& c) {
  Bytes r = {c[0], 8, 0, 0, 0, 0, 0, 0};
  if (c.size() >= 8)
    for (int i = 4; i < 8; ++i) r[i] = static_cast<uint8_t>(c[i] + 1);
  return r;
}

// send() with test vectors.
NvFalconStatus send(NvFalconRtos& rtos, const Bytes& c, Bytes& reply, uint32_t* size, uint64_t timeout, NvFalconRtosQueue q = NvFalconRtosQueue::High,
                    size_t reply_bytes = 128) {
  return rtos.send(ConstByteView(c.data(), c.size()), ByteView(reply.data(), reply_bytes), size, timeout, q);
}

Bytes command(uint8_t unit, uint8_t size, uint8_t fill) {
  Bytes c(size, fill);
  c[0] = unit;
  c[1] = size;
  c[2] = 0;
  c[3] = 0;
  return c;
}

// --- The register tables

void test_queue_registers() {
  NvFalconQueueRegisters r;
  CHECK(nv_falcon_queue_registers(chip_of(0x12b), NvFalconEngine::Pmu, &r) == NvFalconStatus::Ok);
  CHECK(r.command_head == 0x4a0 && r.command_tail == 0x4b0 && r.command_stride == 4 && r.message_head == 0x4c8 && r.message_tail == 0x4cc);
  CHECK(nv_falcon_queue_registers(chip_of(0x13b), NvFalconEngine::Pmu, &r) == NvFalconStatus::Ok);
  CHECK(nv_falcon_queue_registers(chip_of(0x120), NvFalconEngine::Pmu, &r) == NvFalconStatus::Unsupported);   // GM200: no LS PMU RTOS
  CHECK(nv_falcon_queue_registers(chip_of(0x132), NvFalconEngine::Pmu, &r) == NvFalconStatus::Unsupported);
  CHECK(nv_falcon_queue_registers(chip_of(0x140), NvFalconEngine::Sec2, &r) == NvFalconStatus::Ok);
  CHECK(r.command_head == 0xa00 && r.command_tail == 0xa04 && r.command_stride == 8 && r.message_head == 0xa30 && r.message_stride == 8);
  CHECK(nv_falcon_queue_registers(chip_of(0x166), NvFalconEngine::Sec2, &r) == NvFalconStatus::Ok);
  CHECK(r.command_head == 0xc00 && r.command_tail == 0xc04 && r.message_head == 0xc80 && r.message_tail == 0xc84);
  CHECK(nv_falcon_queue_registers(chip_of(0x177), NvFalconEngine::Sec2, &r) == NvFalconStatus::Ok && r.command_head == 0xc00);
  CHECK(nv_falcon_queue_registers(chip_of(0x12b), NvFalconEngine::Sec2, &r) == NvFalconStatus::Unsupported);
  CHECK(nv_falcon_queue_registers(chip_of(0x170), NvFalconEngine::Sec2, &r) == NvFalconStatus::Unsupported);
  CHECK(nv_falcon_queue_registers(chip_of(0x162), NvFalconEngine::Gsp, &r) == NvFalconStatus::Unsupported);
  CHECK(nv_falcon_queue_registers(chip_of(0x162), NvFalconEngine::Sec2, nullptr) == NvFalconStatus::BadArgument);
  CHECK(nv_falcon_sec2_acr_unit(chip_of(0x132)) == 0x08 && nv_falcon_sec2_acr_unit(chip_of(0x162)) == 0x07 && nv_falcon_sec2_acr_unit(chip_of(0x172)) == 0x07);
  CHECK(nv_falcon_sec2_unload_unit(chip_of(0x140)) == 0x06 && nv_falcon_sec2_unload_unit(chip_of(0x164)) == 0x05);
}

// --- Init message and commands, per falcon

void test_exchange(uint32_t chipset, FakeNvFalconRtos::Queue command_queue, FakeNvFalconRtos::Queue message_queue) {
  Rig rig(chipset, command_queue, message_queue);
  rig.fw->on_command = echo;
  Bytes c = command(0x42, 12, 0x10);
  Bytes reply(128);
  uint32_t size = 0;
  CHECK(send(*rig.rtos, c, reply, &size, 1000) == NvFalconStatus::BadArgument);   // not configured
  const NvFalconStatus started = rig.start();
  if (started != NvFalconStatus::Ok) printf("  chip %x: start %d\n", chipset, static_cast<int>(started));
  CHECK(started == NvFalconStatus::Ok && rig.rtos->initialized());
  CHECK(rig.model->starts() == 1 && no_violations(*rig.model));
  if (started != NvFalconStatus::Ok) return;
  // The init message was consumed: the message tail moved past it.
  const uint32_t init = chipset == 0x12b || chipset == 0x13b ? 44 : chipset >= 0x172 ? 64 : 32;
  CHECK(rig.gpu.bar.peek(rig.fw->message_tail()) == message_queue.offset + init);

  for (int i = 0; i < 40; ++i) {   // several laps of both rings
    c[4] = static_cast<uint8_t>(i);
    CHECK(send(*rig.rtos, c, reply, &size, 1000) == NvFalconStatus::Ok);
    CHECK(size == 8 && reply[0] == 0x42 && reply[1] == 8 && reply[4] == static_cast<uint8_t>(i + 1) && reply[5] == 0x11);
  }
  const auto seen = rig.fw->commands();
  CHECK(seen.size() == 40);
  if (seen.size() == 40) {
    // ctrl_flags STATUS | INTR, sequence numbers going round all sixteen.
    CHECK(seen[0][2] == 3 && seen[0][3] == 0 && seen[15][3] == 15 && seen[16][3] == 0 && seen[39][4] == 39 && seen[39][11] == 0x10);
  }
  CHECK(rig.fw->rewinds() > 0);   // 40 x 12 bytes went round the command ring
  CHECK(rig.rtos->unsolicited() == 0 && no_violations(*rig.model));

  // A firmware reply larger than the caller's buffer: BadArgument, the sequence released.
  CHECK(send(*rig.rtos, c, reply, &size, 1000, NvFalconRtosQueue::High, 4) == NvFalconStatus::BadArgument);
  CHECK(send(*rig.rtos, c, reply, &size, 1000) == NvFalconStatus::Ok);
}

void test_commands_rejected() {
  Rig rig(0x162);
  rig.fw->on_command = echo;
  CHECK(rig.start() == NvFalconStatus::Ok);
  Bytes reply(128);
  uint32_t size = 0;
  Bytes c = command(0x42, 8, 0);
  c[1] = 12;   // the size byte does not match
  CHECK(send(*rig.rtos, c, reply, &size, 1000) == NvFalconStatus::BadArgument);
  CHECK(send(*rig.rtos, command(0x00, 8, 0), reply, &size, 1000) == NvFalconStatus::BadArgument);   // REWIND is no command
  CHECK(send(*rig.rtos, Bytes{0x42, 3, 0}, reply, &size, 1000) == NvFalconStatus::BadArgument);
  Bytes big(132, 0);
  big[0] = 0x42;
  big[1] = 132;
  CHECK(send(*rig.rtos, big, reply, &size, 1000) == NvFalconStatus::BadArgument);
  CHECK(send(*rig.rtos, command(0x42, 8, 0), reply, nullptr, 1000) == NvFalconStatus::BadArgument);
  CHECK(send(*rig.rtos, command(0x42, 8, 0), reply, &size, 1000, NvFalconRtosQueue::Low) == NvFalconStatus::BadArgument);   // SEC2: one queue
  CHECK(rig.fw->commands().empty());
}

void test_pmu_low_queue() {
  Rig rig(0x12b);
  rig.fw->on_command = echo;
  CHECK(rig.start() == NvFalconStatus::Ok);
  // nv_pmu_args at the top of DMEM with secure_mode = 1.
  const Bytes args = rig.model->dmem(0x4000 - 44, 44);
  CHECK(args[0x18] == 1);
  Bytes reply(128);
  uint32_t size = 0;
  CHECK(send(*rig.rtos, command(0x42, 8, 5), reply, &size, 1000, NvFalconRtosQueue::Low) == NvFalconStatus::Ok && reply[4] == 6);
  CHECK(rig.gpu.bar.peek(rig.config.base + 0x4a4) == 0x1100 + 8 && rig.gpu.bar.peek(rig.config.base + 0x4a0) == 0x1000);
}

// --- Init message failures

void test_init_failures() {
  struct Case {
    const char* name;
    std::function<void(Bytes&)> edit;
  };
  const Case cases[] = {
      {"size", [](Bytes& m) { m[1] = 28; }},
      {"unit", [](Bytes& m) { m[0] = 0x02; }},
      {"type", [](Bytes& m) { m[4] = 1; }},
      {"queue past DMEM", [](Bytes& m) { FakeNvFalconRtos::put32(m, 0x08, 0x3f80); }},
      {"queue misaligned", [](Bytes& m) { FakeNvFalconRtos::put32(m, 0x08, 0x1002); }},
      {"queue tiny", [](Bytes& m) { FakeNvFalconRtos::put16(m, 0x0c, 4); }},
      {"bad id", [](Bytes& m) { m[0x0f] = 2; }},
      {"two command queues", [](Bytes& m) { m[0x17] = 0; }},
      {"index", [](Bytes& m) { m[0x0e] = 9; }},
  };
  for (const Case& k : cases) {
    Rig rig(0x162);
    rig.fw->edit_init = k.edit;
    const NvFalconStatus status = rig.start();
    if (status != NvFalconStatus::Protocol) printf("  init case %s: %d\n", k.name, static_cast<int>(status));
    CHECK(status == NvFalconStatus::Protocol && !rig.rtos->initialized());
  }
  // A PMU init message with a message queue outside DMEM.
  {
    Rig rig(0x12b);
    rig.fw->edit_init = [](Bytes& m) { FakeNvFalconRtos::put16(m, 0x0a + 6 * 4, 0x3fc0); };
    CHECK(rig.start() == NvFalconStatus::Protocol);
  }
  // No init message: Timeout after 1 s, and a command waits as long.
  {
    Rig rig(0x162);
    rig.fw->auto_init = false;
    const uint64_t t0 = rig.gpu.time.now_us();
    CHECK(rig.start() == NvFalconStatus::Timeout && rig.gpu.time.now_us() - t0 >= kRtosInitTimeoutUs);
    Bytes reply(128);
    uint32_t size = 0;
    CHECK(send(*rig.rtos, command(0x42, 8, 0), reply, &size, 1000) == NvFalconStatus::Timeout);
    // It comes late: receive() (the SWGEN0 path) sets the queues up and clears the interrupt.
    rig.fw->post_init();
    CHECK(rig.rtos->receive() == NvFalconStatus::Ok && rig.rtos->initialized());
    CHECK(rig.gpu.bar.writes_to(rig.config.base + 0x004).back() & 0x40);
  }
  // The GPU fell off the bus.
  {
    Rig rig(0x162);
    CHECK(rig.rtos->configure() == NvFalconStatus::Ok);
    rig.gpu.bar.set_dead(true);
    CHECK(rig.rtos->receive() == NvFalconStatus::DeviceLost);
  }
  // A falcon without an RTOS of 8.7.
  {
    Rig rig(0x162);
    NvFalconRtos gm200(*rig.falcon, chip_of(0x120));
    CHECK(gm200.configure() == NvFalconStatus::Unsupported);
  }
}

// --- Queue full, sequences, late and unsolicited replies, bad messages

void test_flow() {
  Rig rig(0x162, {0x1000, 0x40, 0}, {0x1800, 0x100, 0});
  rig.fw->on_command = echo;
  CHECK(rig.start() == NvFalconStatus::Ok);
  Bytes reply(128);
  uint32_t size = 0;
  // The firmware stops reading: three 16-byte commands fit (the fourth would need the REWIND room and the start, which the tail holds).
  rig.fw->hold = true;
  for (int i = 0; i < 3; ++i) CHECK(send(*rig.rtos, command(0x42, 16, 0), reply, &size, 500) == NvFalconStatus::Timeout);
  const uint64_t t0 = rig.gpu.time.now_us();
  CHECK(send(*rig.rtos, command(0x42, 16, 0), reply, &size, 500) == NvFalconStatus::QueueFull);
  CHECK(rig.gpu.time.now_us() - t0 >= kRtosQueueSpaceTimeoutUs);
  // The firmware catches up: the three late replies free their sequences and are not counted as unsolicited.
  rig.fw->hold = false;
  rig.fw->consume();
  CHECK(rig.rtos->receive() == NvFalconStatus::Ok && rig.rtos->unsolicited() == 0);
  CHECK(send(*rig.rtos, command(0x42, 16, 7), reply, &size, 500) == NvFalconStatus::Ok && reply[4] == 8);
  CHECK(rig.fw->rewinds() == 1);
  // The REWIND header the host left at the old head.
  CHECK(rig.model->dmem(0x1030, 4) == (Bytes{0x00, 0x04, 0x00, 0x00}));

  // Unsolicited: a sequence nobody waits for, and one out of range.
  rig.fw->post({0x42, 8, 0, 9, 0, 0, 0, 0});
  rig.fw->post({0x42, 4, 0, 200});
  CHECK(rig.rtos->receive() == NvFalconStatus::Ok && rig.rtos->unsolicited() == 2);

  // Malformed messages: the queue resynchronises to the head and the next exchange works.
  rig.fw->post({0x42, 0x90, 0, 0});
  CHECK(rig.rtos->receive() == NvFalconStatus::Protocol);
  CHECK(rig.gpu.bar.peek(rig.fw->message_tail()) == rig.gpu.bar.peek(rig.fw->message_head()));
  rig.fw->post({0x42, 2, 0, 0});
  CHECK(rig.rtos->receive() == NvFalconStatus::Protocol);
  CHECK(send(*rig.rtos, command(0x42, 8, 1), reply, &size, 500) == NvFalconStatus::Ok && reply[4] == 2);
  // The firmware puts its head outside the queue.
  const uint64_t tail = rig.gpu.bar.peek(rig.fw->message_tail());
  rig.gpu.bar.poke(rig.fw->message_head(), 0x1800 + 0x200);
  CHECK(rig.rtos->receive() == NvFalconStatus::Protocol && rig.gpu.bar.peek(rig.fw->message_tail()) == tail);
  rig.gpu.bar.poke(rig.fw->message_head(), tail);
  CHECK(send(*rig.rtos, command(0x42, 8, 3), reply, &size, 500) == NvFalconStatus::Ok && reply[4] == 4);

  // Sixteen commands nobody answers use up the sequence numbers: the seventeenth fails at once.
  Rig big(0x162, {0x1000, 0x400, 0}, {0x1800, 0x100, 0});
  CHECK(big.start() == NvFalconStatus::Ok);
  big.fw->hold = true;
  for (int i = 0; i < 16; ++i) CHECK(send(*big.rtos, command(0x42, 8, 0), reply, &size, 10) == NvFalconStatus::Timeout);
  const uint64_t t1 = big.gpu.time.now_us();
  CHECK(send(*big.rtos, command(0x42, 8, 0), reply, &size, 10) == NvFalconStatus::QueueFull && big.gpu.time.now_us() == t1);
  // A reset (the falcon was stopped) forgets them all.
  big.rtos->reset();
  CHECK(!big.rtos->initialized());
}

// --- ACR commands (8.8)

void test_pmu_acr() {
  Rig rig(0x12b);
  uint32_t error = 0, id_delta = 0, mask_delta = 0;
  uint8_t reply_unit = 0x0a;
  size_t reply_size = 12;
  rig.fw->on_command = [&](const Bytes& c) {
    Bytes r(12, 0);
    r[0] = reply_unit;
    r[4] = c[4];
    if (c[4] == 0x00) FakeNvFalconRtos::put32(r, 8, error);
    if (c[4] == 0x01) FakeNvFalconRtos::put32(r, 8, FakeNvFalconRtos::get32(c, 0x0c) + id_delta);
    if (c[4] == 0x03) FakeNvFalconRtos::put32(r, 8, FakeNvFalconRtos::get32(c, 0x0c) + mask_delta);
    r.resize(reply_size);
    return r;
  };
  CHECK(rig.start() == NvFalconStatus::Ok);
  CHECK(nv_falcon_pmu_acr_init_wpr_region(*rig.rtos) == NvFalconStatus::Ok);
  CHECK(nv_falcon_pmu_acr_bootstrap_falcon(*rig.rtos, kLsfFecs, true) == NvFalconStatus::Ok);
  CHECK(nv_falcon_pmu_acr_bootstrap_falcon(*rig.rtos, kLsfGpccs, false) == NvFalconStatus::Ok);
  CHECK(nv_falcon_pmu_acr_bootstrap_falcons(*rig.rtos, 0xc, 0x8, 0x123456789000ull, false) == NvFalconStatus::Ok);
  const auto seen = rig.fw->commands();
  CHECK(seen.size() == 4);
  if (seen.size() == 4) {
    CHECK(seen[0] == (Bytes{0x0a, 16, 3, seen[0][3], 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0}));
    CHECK(seen[1].size() == 16 && seen[1][4] == 1 && FakeNvFalconRtos::get32(seen[1], 8) == 0 && FakeNvFalconRtos::get32(seen[1], 12) == kLsfFecs);
    CHECK(FakeNvFalconRtos::get32(seen[2], 8) == 1 && FakeNvFalconRtos::get32(seen[2], 12) == kLsfGpccs);
    CHECK(seen[3].size() == 28 && seen[3][4] == 3 && FakeNvFalconRtos::get32(seen[3], 8) == 1 && FakeNvFalconRtos::get32(seen[3], 12) == 0xc);
    CHECK(FakeNvFalconRtos::get32(seen[3], 16) == 0x8 && FakeNvFalconRtos::get32(seen[3], 20) == 0x56789000 && FakeNvFalconRtos::get32(seen[3], 24) == 0x1234);
  }
  // Failure replies.
  error = 0x10;
  CHECK(nv_falcon_pmu_acr_init_wpr_region(*rig.rtos) == NvFalconStatus::FirmwareError);
  id_delta = 1;
  CHECK(nv_falcon_pmu_acr_bootstrap_falcon(*rig.rtos, kLsfPmu, true) == NvFalconStatus::FirmwareError);
  mask_delta = 1;
  CHECK(nv_falcon_pmu_acr_bootstrap_falcons(*rig.rtos, 0x4, 0, 0, true) == NvFalconStatus::FirmwareError);
  reply_unit = 0x07;
  CHECK(nv_falcon_pmu_acr_init_wpr_region(*rig.rtos) == NvFalconStatus::Protocol);
  reply_unit = 0x0a;
  reply_size = 8;
  CHECK(nv_falcon_pmu_acr_bootstrap_falcon(*rig.rtos, kLsfFecs, true) == NvFalconStatus::Protocol);
  // Falcons the PMU cannot bootstrap; masks that make no sense.
  const size_t before = rig.fw->commands().size();
  CHECK(nv_falcon_pmu_acr_bootstrap_falcon(*rig.rtos, kLsfSec2, true) == NvFalconStatus::BadArgument);
  CHECK(nv_falcon_pmu_acr_bootstrap_falcons(*rig.rtos, 0, 0, 0, true) == NvFalconStatus::BadArgument);
  CHECK(nv_falcon_pmu_acr_bootstrap_falcons(*rig.rtos, 1u << kLsfSec2, 0, 0, true) == NvFalconStatus::BadArgument);
  CHECK(nv_falcon_pmu_acr_bootstrap_falcons(*rig.rtos, 0x4, 0x8, 0, true) == NvFalconStatus::BadArgument);
  CHECK(rig.fw->commands().size() == before);
  // No answer at all: Timeout after the 1 s ACR limit.
  rig.fw->on_command = nullptr;
  const uint64_t t0 = rig.gpu.time.now_us();
  CHECK(nv_falcon_pmu_acr_bootstrap_falcon(*rig.rtos, kLsfFecs, true) == NvFalconStatus::Timeout);
  CHECK(rig.gpu.time.now_us() - t0 >= kRtosAcrTimeoutUs);
}

void test_sec2_acr(uint32_t chipset) {
  Rig rig(chipset);
  const bool v1 = chipset >= 0x172;
  const uint8_t unit = chipset < 0x162 ? 0x08 : 0x07;
  uint32_t error = 0;
  bool halt_on_unload = true;
  rig.fw->on_command = [&](const Bytes& c) {
    if (c[0] == (chipset < 0x162 ? 0x06 : 0x05)) {   // UNLOAD
      if (halt_on_unload) rig.model->halt(0);
      return Bytes{c[0], 4, 0, 0};
    }
    Bytes r(v1 ? 20 : 16, 0);
    r[0] = c[0];
    FakeNvFalconRtos::put32(r, 8, error);
    FakeNvFalconRtos::put32(r, 12, FakeNvFalconRtos::get32(c, 12));
    return r;
  };
  CHECK(rig.start() == NvFalconStatus::Ok);
  // The start: SEC2 reset, every interrupt masked, the CPU started.
  CHECK(rig.model->resets() >= 1 && rig.gpu.bar.writes_to(rig.config.base + 0x014).back() == 0xffffffffu);
  CHECK(nv_falcon_sec2_acr_bootstrap_falcon(*rig.rtos, kLsfFecs, true) == NvFalconStatus::Ok);
  CHECK(nv_falcon_sec2_acr_bootstrap_falcon(*rig.rtos, kLsfGpccs, false) == NvFalconStatus::Ok);
  const auto seen = rig.fw->commands();
  CHECK(seen.size() == 2);
  if (seen.size() == 2) {
    CHECK(seen[0].size() == (v1 ? 24u : 16u) && seen[0][0] == unit && seen[0][4] == 0 && FakeNvFalconRtos::get32(seen[0], 8) == 0);
    CHECK(FakeNvFalconRtos::get32(seen[0], 12) == kLsfFecs && FakeNvFalconRtos::get32(seen[1], 8) == 1);
    if (v1) CHECK(FakeNvFalconRtos::get32(seen[0], 16) == 0 && FakeNvFalconRtos::get32(seen[0], 20) == 0);
  }
  error = 3;
  CHECK(nv_falcon_sec2_acr_bootstrap_falcon(*rig.rtos, kLsfFecs, true) == NvFalconStatus::FirmwareError);
  error = 0;
  CHECK(nv_falcon_sec2_acr_bootstrap_falcon(*rig.rtos, kLsfPmu, true) == NvFalconStatus::BadArgument);
  // Stop: UNLOAD, the halt, the falcon held in reset, the queues forgotten.
  // (7.1: the disable holds the falcon in reset through its PMC bit where it has one, otherwise pulses the engine reset)
  const bool pmc = rig.config.pmc_enable != 0;
  uint32_t resets = rig.model->resets();
  CHECK(nv_falcon_sec2_rtos_stop(*rig.rtos) == NvFalconStatus::Ok);
  CHECK(!rig.rtos->initialized() && (pmc ? rig.model->in_reset() : rig.model->resets() > resets));
  CHECK(rig.fw->commands().back() == (Bytes{static_cast<uint8_t>(chipset < 0x162 ? 0x06 : 0x05), 4, 3, rig.fw->commands().back()[3]}));
  // Start again (resume), then a stop whose RTOS never halts: Timeout, but the falcon is disabled all the same.
  CHECK(rig.start() == NvFalconStatus::Ok && rig.model->starts() == 2);
  halt_on_unload = false;
  resets = rig.model->resets();
  CHECK(nv_falcon_sec2_rtos_stop(*rig.rtos) == NvFalconStatus::Timeout && !rig.rtos->initialized());
  CHECK(pmc ? rig.model->in_reset() : rig.model->resets() > resets);
  // A stop of an RTOS that never came up: no UNLOAD, just the disable.
  const size_t count = rig.fw->commands().size();
  CHECK(nv_falcon_sec2_rtos_stop(*rig.rtos) == NvFalconStatus::Ok && rig.fw->commands().size() == count);
  CHECK(no_violations(*rig.model));
}

// --- Several threads (N1)

void test_threads() {
  Rig rig(0x166, {0x1000, 0x80, 0}, {0x1800, 0x80, 0});
  rig.fw->on_command = echo;
  CHECK(rig.start() == NvFalconStatus::Ok);
  constexpr int kThreads = 6, kEach = 200;
  std::atomic<int> ok{0};
  std::vector<std::thread> threads;
  for (int t = 0; t < kThreads; ++t) {
    threads.emplace_back([&, t] {
      Bytes reply(128);
      uint32_t size = 0;
      for (int i = 0; i < kEach; ++i) {
        Bytes c = command(static_cast<uint8_t>(0x40 + t), 8 + 4 * (i % 3), static_cast<uint8_t>(i));
        const NvFalconStatus s = send(*rig.rtos, c, reply, &size, 1'000'000);
        // Each thread gets its own answer: the unit and the payload it sent.
        if (s == NvFalconStatus::Ok && size == 8 && reply[0] == 0x40 + t && reply[4] == static_cast<uint8_t>(i + 1)) ++ok;
      }
    });
  }
  // The interrupt half drains alongside.
  std::atomic<bool> stop{false};
  std::thread irq([&] {
    while (!stop) {
      const NvFalconStatus s = rig.rtos->receive();
      if (s != NvFalconStatus::Ok) ++g_failed;
      std::this_thread::yield();
    }
  });
  for (auto& t : threads) t.join();
  stop = true;
  irq.join();
  CHECK(ok == kThreads * kEach);
  CHECK(rig.rtos->unsolicited() == 0 && rig.fw->commands().size() == kThreads * kEach);
}

}  // namespace

int main() {
  setvbuf(stdout, nullptr, _IONBF, 0);
  test_queue_registers();
  test_exchange(0x12b, {0x1000, 0x100, 0}, {0x1800, 0x100, 0});
  test_exchange(0x13b, {0x1000, 0x100, 2}, {0x1800, 0xc0, 0});
  test_exchange(0x132, {0x1000, 0x100, 0}, {0x1800, 0x100, 0});
  test_exchange(0x162, {0x1000, 0x100, 1}, {0x1800, 0x100, 0});   // (the init message comes through message queue 0)
  test_exchange(0x172, {0x01000000, 0x100, 0}, {0x01000800, 0x100, 0});   // GA102: the queues in EMEM
  test_commands_rejected();
  test_pmu_low_queue();
  test_init_failures();
  test_flow();
  test_pmu_acr();
  test_sec2_acr(0x132);
  test_sec2_acr(0x162);
  test_sec2_acr(0x172);
  test_threads();
  if (g_failed) {
    printf("NvFalconRtosTest: %d failure(s)\n", g_failed.load());
    return 1;
  }
  printf("NvFalconRtosTest: all passed\n");
  return 0;
}
