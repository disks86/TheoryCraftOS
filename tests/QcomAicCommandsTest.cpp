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

// Host test of the NNC commands (docs/Hardware/Qualcomm/CloudAi100.md 10.3, 10.3.1, 10.3.2, 11.2) through the real MANAGE path, control channel,
// MHI host controller and data path, against the MHI, control, QSM, DMA Bridge and NNC firmware models: the encoders byte by byte against the
// companion's offsets, every decoder on every truncated prefix and every bit flip, the 11.2 sequence (constants, ELF, activate on a DBC, the
// state command, deactivate with the DBC teardown, unloads), queries, resource groups, SS_UNDER_SSR as try-again, injected NNC errors, long-
// running commands (WORK_IN_PROGRESS then PROGRESS_CHECK, a new ID per round, the activate answer arriving with the final answer, the limit
// running out), memory kept while the card may still read it, and allocation failure at every index. Single-threaded (tests/KernelStubs.cpp).
#include <stdio.h>
#include <string.h>
#include <memory>
#include <string>
#include <vector>
#include "FakeQcomAicBench.hpp"
#include "FakeQcomAicControl.hpp"
#include "FakeQcomAicDbc.hpp"
#include "FakeQcomAicNnc.hpp"
#include "FakeQcomAicQsm.hpp"
#include "Hardware/NeuralProcessingUnit/Qualcomm/CloudAi100/QcomAicCommands.hpp"

using namespace hardware::qcom_aic;
using drivertest::FakeQcomAicControl;
using drivertest::FakeQcomAicDbc;
using drivertest::FakeQcomAicNnc;
using drivertest::FakeQcomAicQsm;
using drivertest::QcomAicBench;
using Bytes = std::vector<uint8_t>;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

struct Forward final : IQcomAicControlEvents {
  QcomAicManage* manage = nullptr;
  void on_orphan_deactivate(uint32_t dbc) override {
    if (manage) manage->on_orphan_deactivate(dbc);
  }
};

struct Rig {
  QcomAicBench bench;
  FakeQcomAicControl device;
  FakeQcomAicDbc dbcm;
  Forward forward;
  QcomAicControl control;
  QcomAicDataPath data;
  std::unique_ptr<QcomAicManage> manage;
  std::unique_ptr<FakeQcomAicQsm> qsm;
  std::unique_ptr<FakeQcomAicNnc> nnc;
  std::unique_ptr<QcomAicCommands> commands;
  uint32_t handle = 0;
  bool ok = false;

  explicit Rig(uint64_t progress_limit_us = QcomAicCommands::kProgressLimitUs)
      : device(bench.model), dbcm(bench.arena), control(bench.mhi, bench.time, bench.arena, &forward, 2'000'000),
        data(dbcm.regs, bench.time, bench.arena) {
    bench.router.bind(10, &control);
    ok = bench.up({10}) && control.open() == ControlStatus::Ok && control.bring_up() == ControlStatus::Ok;
    data.set_online(ok);
    manage = std::make_unique<QcomAicManage>(control, data, bench.mhi, bench.time, bench.arena, 100'000);
    forward.manage = manage.get();
    qsm = std::make_unique<FakeQcomAicQsm>(device, dbcm, bench.arena);
    nnc = std::make_unique<FakeQcomAicNnc>(*qsm);
    ok = ok && manage->open_client(control::kNoPartition, &handle) == ManageStatus::Ok;
    commands = std::make_unique<QcomAicCommands>(*manage, bench.time, bench.arena, handle, QcomAicCommands::kProgressIntervalUs, progress_limit_us);
  }
  bool clean(int line) {
    bool good = bench.clean(line);
    for (const auto* list : {&device.violations, &dbcm.violations, &qsm->violations, &nnc->violations}) {
      for (const std::string& v : *list) {
        printf("FAILED line %d: model violation: %s\n", line, v.c_str());
        good = false;
      }
    }
    return good;
  }
};

uint32_t w32(const Bytes& b, size_t at) { return FakeQcomAicControl::word(b, at); }
uint32_t w32(ConstByteView b, size_t at) { return uint32_t(b[at]) | uint32_t(b[at + 1]) << 8 | uint32_t(b[at + 2]) << 16 | uint32_t(b[at + 3]) << 24; }
uint64_t w64(ConstByteView b, size_t at) { return w32(b, at) | uint64_t{w32(b, at + 4)} << 32; }
Bytes pattern(size_t n, uint8_t seed) {
  Bytes v(n);
  for (size_t i = 0; i < n; ++i) v[i] = static_cast<uint8_t>(seed + i * 7 + (i >> 8));
  return v;
}
ConstByteView view_of(const Bytes& b) { return ConstByteView(b.data(), b.size()); }
// The PASSTHROUGH_TO_DEV payloads of a request message.
std::vector<Bytes> passthroughs(const Bytes& m) {
  std::vector<Bytes> out;
  for (size_t at = 32; at + 8 <= m.size();) {
    const uint32_t type = w32(m, at), len = w32(m, at + 4);
    if (len < 8 || at + len > m.size()) break;
    if (type == 4) out.emplace_back(m.begin() + static_cast<long>(at + 8), m.begin() + static_cast<long>(at + len));
    at += len;
  }
  return out;
}
uint32_t transactions_of_type(const Bytes& m, uint32_t wanted) {
  uint32_t n = 0;
  for (size_t at = 32; at + 8 <= m.size();) {
    const uint32_t type = w32(m, at), len = w32(m, at + 4);
    if (len < 8) break;
    n += type == wanted;
    at += len;
  }
  return n;
}

// --------------------------------------------------------------------------------------------------------------------------------------------------
// Encoders against the companion's offsets (CloudAi100.Nnc.md)

void test_encoders() {
  drivertest::DmaArena arena;
  ByteBuffer b(arena);
  CHECK(nnc_command::encode_status(3, b) && b.size() == 8 && w32(b.view(), 0) == 13 && b.view()[4] == 3);
  CHECK(nnc_command::encode_delayed_status(0x1234, b) && b.size() == 8 && w32(b.view(), 0) == 62 && w32(b.view(), 4) == 0x1234);

  NncLoadElf elf{7, "resnet50", 0xC0FFEE, 0x12345678};
  CHECK(nnc_command::encode_load_elf(elf, kElfTag, 0x1'0000'0002ull, b) && b.size() == 96);
  CHECK(w32(b.view(), 0) == 3 && w32(b.view(), 4) == 100 && w32(b.view(), 8) == 7 && w32(b.view(), 12) == 0xC0FFEE);
  CHECK(memcmp(b.view().data() + 16, "resnet50", 9) == 0 && w64(b.view(), 80) == 0x1'0000'0002ull && w32(b.view(), 88) == 0x12345678);
  std::string long_name(63, 'n');
  NncLoadElf fits{1, StringView(long_name.c_str())};
  CHECK(nnc_command::encode_load_elf(fits, kElfTag, 1, b) && b.view()[16 + 62] == 'n' && b.view()[16 + 63] == 0);
  long_name.push_back('x');
  NncLoadElf too_long{1, StringView(long_name.c_str())};
  CHECK(!nnc_command::encode_load_elf(too_long, kElfTag, 1, b));
  const char with_nul[] = {'a', '\0', 'b'};
  NncLoadElf nul{1, StringView(with_nul, 3)};
  CHECK(!nnc_command::encode_load_elf(nul, kElfTag, 1, b));

  CHECK(nnc_command::encode_load_constants(9, kConstantsTag, 0xAB, 4096, "c", b) && b.size() == 88);
  CHECK(w32(b.view(), 0) == 1 && w32(b.view(), 4) == 9 && w32(b.view(), 8) == 300 && w32(b.view(), 12) == 0xAB && w64(b.view(), 16) == 4096 &&
        b.view()[24] == 'c');
  const Bytes descriptor = pattern(13, 1);
  CHECK(nnc_command::encode_load_constants_ex(5, "desc", view_of(descriptor), b) && b.size() == 96);   // 80 + 13 rounded up to 8
  CHECK(w32(b.view(), 0) == 15 && w32(b.view(), 4) == 5 && w32(b.view(), 72) == 13 && memcmp(b.view().data() + 80, descriptor.data(), 13) == 0 &&
        b.view()[93] == 0 && b.view()[95] == 0 && b.view()[8] == 'd');
  CHECK(nnc_command::encode_load_constants_ex(5, "", ConstByteView(), b) && b.size() == 80 && w32(b.view(), 72) == 0);
  CHECK(nnc_command::encode_load_constants_payload(2, kConstantsTag, 44, 1000, 64, b) && b.size() == 32);
  CHECK(w32(b.view(), 0) == 16 && w32(b.view(), 4) == 2 && w32(b.view(), 8) == 300 && w32(b.view(), 12) == 44 && w64(b.view(), 16) == 1000 &&
        w64(b.view(), 24) == 64);

  NncActivate a;
  a.process_id = 11;
  a.constants_id = 12;
  a.elf_id = 13;
  a.initial_state = nnc::kNncActivationStateCmdStandby;
  a.dma_type = 1;
  a.datapath_switching = true;
  CHECK(nnc_command::encode_activate(a, b) && b.size() == 48);
  CHECK(w32(b.view(), 0) == 9 && w32(b.view(), 4) == 11 && w32(b.view(), 8) == 12 && w32(b.view(), 12) == 13 && w32(b.view(), 16) == 0 &&
        w32(b.view(), 20) == 0xffffffffu && w32(b.view(), 24) == 1 && w32(b.view(), 28) == 0xffffffffu && w32(b.view(), 32) == 0 &&
        w32(b.view(), 36) == 1 && b.view()[40] == 1 && b.view()[41] == 0);
  CHECK(nnc_command::encode_deactivate(0x55, true, b) && b.size() == 16 && w32(b.view(), 0) == 11 && w32(b.view(), 4) == 0x55 &&
        w32(b.view(), 8) == 1 && w32(b.view(), 12) == 0);
  CHECK(nnc_command::encode_unload_elf(3, b) && b.size() == 8 && w32(b.view(), 0) == 7 && w32(b.view(), 4) == 3);
  CHECK(nnc_command::encode_unload_constants(4, b) && b.size() == 8 && w32(b.view(), 0) == 5 && w32(b.view(), 4) == 4);
  const NncStateCommand states[] = {{1, 0}, {2, 2}};
  CHECK(nnc_command::encode_activation_state(ArrayView<const NncStateCommand>(states, 2), b) && b.size() == 72);
  CHECK(w32(b.view(), 0) == 36 && w32(b.view(), 4) == 2 && w32(b.view(), 8) == 1 && w32(b.view(), 12) == 0 && w32(b.view(), 16) == 2 &&
        w32(b.view(), 20) == 2 && w32(b.view(), 24) == 0);
  const NncStateCommand bad_state[] = {{1, 3}};
  CHECK(!nnc_command::encode_activation_state(ArrayView<const NncStateCommand>(bad_state, 1), b));
  NncStateCommand nine[9];
  CHECK(!nnc_command::encode_activation_state(ArrayView<const NncStateCommand>(nine, 9), b));
  CHECK(!nnc_command::encode_activation_state(ArrayView<const NncStateCommand>(), b));
  CHECK(nnc_command::encode_resource_info(8, -1, b) && b.size() == 16 && w32(b.view(), 0) == 32 && w32(b.view(), 4) == 8 &&
        w32(b.view(), 8) == 0xffffffffu);
  CHECK(nnc_command::encode_performance_info(b) && b.size() == 8 && w32(b.view(), 0) == 34 && w32(b.view(), 4) == 0);
  NncResourceGroup g{3, -1, 4, 5, 6, 7, 0x10, 0x20, 0x30, 0x40, 2};
  CHECK(nnc_command::encode_create_resource_group(g, b) && b.size() == 72);
  CHECK(w32(b.view(), 0) == 28 && w32(b.view(), 4) == 3 && w32(b.view(), 8) == 0xffffffffu && w32(b.view(), 12) == 4 && w32(b.view(), 16) == 5 &&
        w32(b.view(), 20) == 6 && w32(b.view(), 24) == 7 && w64(b.view(), 32) == 0x10 && w64(b.view(), 40) == 0x20 && w64(b.view(), 48) == 0x30 &&
        w64(b.view(), 56) == 0x40 && b.view()[64] == 2 && b.view()[65] == 0);
  CHECK(nnc_command::encode_release_resource_group(9, b) && b.size() == 8 && w32(b.view(), 0) == 30 && w32(b.view(), 4) == 9);
  CHECK(nnc_command::encode_progress_check(0xdeadbeef, b) && b.size() == 8 && w32(b.view(), 0) == 64 && w32(b.view(), 4) == 0xdeadbeef);
}

// --------------------------------------------------------------------------------------------------------------------------------------------------
// Decoders: valid answers, every truncated prefix, every bit flip

template <class F>
void fuzz(const Bytes& valid, uint32_t type, F&& decode) {
  CHECK(decode(view_of(valid)));
  for (size_t n = 0; n < valid.size(); ++n) CHECK(!decode(ConstByteView(valid.data(), n)));   // shorter than the layout
  for (size_t bit = 0; bit < valid.size() * 8; ++bit) {
    Bytes flipped = valid;
    flipped[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    const bool accepted = decode(view_of(flipped));
    if (bit < 32) CHECK(!accepted);   // the type word: an answer of another type is refused
    else CHECK(accepted);             // any other field: decoded (what it says is the firmware's)
  }
  (void)type;
}

void test_decoders() {
  // STATUS (504 bytes) with every field set.
  Bytes status(504, 0);
  auto put = [](Bytes& b, size_t at, uint64_t v, int n) {
    for (int i = 0; i < n; ++i) b[at + i] = static_cast<uint8_t>(v >> (8 * i));
  };
  put(status, 0, 14, 4);
  put(status, 4, 0xfffffff5, 4);   // -11
  status[8] = 12;                  // format version
  const size_t dev = 16;
  for (int i = 0; i < 4; ++i) status[dev + i] = static_cast<uint8_t>(1 + i);
  memcpy(&status[dev + 4], "QC.1.2", 6);
  memset(&status[dev + 42], 'O', 38);   // full field, no NUL: the decoder still terminates
  memcpy(&status[dev + 80], "aic100.x", 8);
  put(status, dev + 96, 0x60110200, 4);
  memcpy(&status[dev + 100], "SN123", 5);
  memcpy(&status[dev + 116], "BOARD42", 7);
  put(status, dev + 148, 77, 4);
  put(status, dev + 152, 1000, 4);   // dram_total
  status[dev + 152 + 15] = 9;        // nsp_free
  put(status, dev + 192, 1'400'000'000, 4);
  put(status, dev + 192 + 24, 0x1122334455667788ull, 8);
  put(status, dev + 262, 5, 2);
  put(status, dev + 264, 3, 2);
  memcpy(&status[dev + 266], "sbl.elf", 7);
  status[dev + 290] = 1;
  put(status, dev + 304, 0xABCDEF, 8);
  status[dev + 316] = 2;
  const size_t nsp = 8 + 328;
  status[nsp] = 68;
  memcpy(&status[nsp + 120], "aic100.nsp", 10);
  NncDeviceInfo info;
  int32_t code = 0;
  CHECK(nnc_command::decode_status(view_of(status), &code, &info));
  CHECK(code == -11 && info.format_version == 12 && info.firmware.major == 1 && info.firmware.build == 4 && strcmp(info.qc_image, "QC.1.2") == 0);
  CHECK(strlen(info.oem_image) == 38 && info.oem_image[38] == 0 && strcmp(info.image_variant, "aic100.x") == 0 && info.hw_version == 0x60110200);
  CHECK(strcmp(info.serial, "SN123") == 0 && strcmp(info.board_serial, "BOARD42") == 0 && info.compiler_version == 77);
  CHECK(info.resources.dram_total == 1000 && info.resources.nsp_free == 9 && info.performance.nsp_hz == 1'400'000'000 &&
        info.performance.peak_compute == 0x1122334455667788ull);
  CHECK(info.nnc_major == 5 && info.nnc_minor == 3 && strcmp(info.sbl_image, "sbl.elf") == 0 && info.need_reset_to_retire_pages &&
        info.qts_time_offset_us == 0xABCDEF && info.sku == 2 && info.nsp_firmware.major == 68 && strcmp(info.nsp_variant, "aic100.nsp") == 0);
  fuzz(status, 14, [](ConstByteView v) {
    NncDeviceInfo i;
    int32_t c;
    return nnc_command::decode_status(v, &c, &i);
  });

  Bytes load = {2, 0, 0, 0, 9, 0, 0, 0, 0xff, 0xff, 0xff, 0xff, 0, 0, 0, 0};
  uint32_t id = 0;
  CHECK(nnc_command::decode_load_constants(view_of(load), &code, &id) && id == 9 && code == -1);
  fuzz(load, 2, [](ConstByteView v) {
    int32_t c;
    uint32_t i;
    return nnc_command::decode_load_constants(v, &c, &i);
  });
  Bytes elf = {4, 0, 0, 0, 3, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
  CHECK(nnc_command::decode_load_elf(view_of(elf), &code, &id) && id == 3 && code == 0);
  fuzz(elf, 4, [](ConstByteView v) {
    int32_t c;
    uint32_t i;
    return nnc_command::decode_load_elf(v, &c, &i);
  });
  Bytes act(96, 0);
  put(act, 0, 10, 4);
  put(act, 8, 21, 4);
  put(act, 12, 5, 4);
  put(act, 16, 0x1000, 8);
  put(act, 32, 0x3000, 8);
  put(act, 72, 0x6000, 8);
  act[80] = 4;
  act[81] = 1;
  put(act, 84, 0xf0, 4);
  NncActivation activation;
  CHECK(nnc_command::decode_activate(view_of(act), &code, &activation) && activation.activation_id == 21 && activation.virtual_channel == 5 &&
        activation.static_ddr_base == 0x1000 && activation.mcid_base == 0x3000 && activation.doorbell_address == 0x6000 &&
        activation.doorbell_length == 4 && activation.doorbell_valid && activation.nsp_mask == 0xf0);
  fuzz(act, 10, [](ConstByteView v) {
    int32_t c;
    NncActivation a;
    return nnc_command::decode_activate(v, &c, &a);
  });
  for (uint32_t type : {12u, 8u, 6u, 37u, 31u}) {
    Bytes plain = {static_cast<uint8_t>(type), 0, 0, 0, 0xdc, 0xff, 0xff, 0xff};   // -36
    CHECK(nnc_command::decode_plain(view_of(plain), type, &code) && code == -36);
    fuzz(plain, type, [type](ConstByteView v) {
      int32_t c;
      return nnc_command::decode_plain(v, type, &c);
    });
  }
  Bytes res(56, 0);
  put(res, 0, 33, 4);
  put(res, 4, 0xffffffff, 4);
  put(res, 8, 500, 4);
  res[8 + 13] = 3;
  res[8 + 32] = 8;
  put(res, 48, 0, 4);
  NncResourceInfo ri;
  int32_t group = 0;
  CHECK(nnc_command::decode_resource_info(view_of(res), &code, &group, &ri) && group == -1 && ri.dram_total == 500 && ri.vc_free == 3 &&
        ri.physical_channels == 8);
  fuzz(res, 33, [](ConstByteView v) {
    int32_t c, g;
    NncResourceInfo r;
    return nnc_command::decode_resource_info(v, &c, &g, &r);
  });
  Bytes perf(64, 0);
  put(perf, 0, 35, 4);
  put(perf, 8, 1'000'000, 4);
  put(perf, 8 + 32, 99, 8);
  NncPerformanceInfo pi;
  CHECK(nnc_command::decode_performance_info(view_of(perf), &code, &pi) && pi.nsp_hz == 1'000'000 && pi.dram_bandwidth == 99);
  fuzz(perf, 35, [](ConstByteView v) {
    int32_t c;
    NncPerformanceInfo p;
    return nnc_command::decode_performance_info(v, &c, &p);
  });
  Bytes grp = {29, 0, 0, 0, 0, 0, 0, 0, 7, 0, 0, 0, 0, 0, 0, 0};
  CHECK(nnc_command::decode_create_resource_group(view_of(grp), &code, &group) && group == 7);
  fuzz(grp, 29, [](ConstByteView v) {
    int32_t c, g;
    return nnc_command::decode_create_resource_group(v, &c, &g);
  });
  Bytes wip = {63, 0, 0, 0, 0x44, 0x33, 0x22, 0x11, 0, 0, 0, 0, 0, 0, 0, 0};
  CHECK(nnc_command::decode_work_in_progress(view_of(wip), &id) && id == 0x11223344);
  fuzz(wip, 63, [](ConstByteView v) {
    uint32_t i;
    return nnc_command::decode_work_in_progress(v, &i);
  });
  uint32_t type = 0;
  CHECK(!nnc_command::answer_type(ConstByteView(wip.data(), 3), &type) && nnc_command::answer_type(view_of(wip), &type) && type == 63);
}

// --------------------------------------------------------------------------------------------------------------------------------------------------
// 11.2 end to end

void test_network_life_cycle() {
  Rig r;
  CHECK(r.ok);
  QcomAicCommands& c = *r.commands;
  const uint64_t dev0 = r.bench.arena.live_device_allocations();

  const Bytes descriptor = pattern(200, 3);
  uint32_t constants = 0;
  CHECK(c.load_constants_ex(42, "net.constants", view_of(descriptor), &constants) == CommandStatus::Ok && constants != 0);
  CHECK(r.nnc->constants[constants] == descriptor);
  const Bytes data = pattern(150'000, 9);
  CHECK(c.load_constants_payload(42, constants, 0, view_of(data)) == CommandStatus::Ok);
  CHECK(r.qsm->received[300] == data && r.nnc->constants_bytes[constants] == data.size());
  // The payload command and the DMA transfer went in one message, the command first (11.2 step 2).
  const Bytes& payload_message = r.device.requests.back();
  CHECK(transactions_of_type(payload_message, 4) == 1 && transactions_of_type(payload_message, 6) == 1 && w32(payload_message, 32) == 4);

  const Bytes image = pattern(300'000, 1);
  uint32_t elf = 0;
  NncLoadElf load{42, "network", 0x1234, 0};
  CHECK(c.load_elf(load, view_of(image), &elf) == CommandStatus::Ok && elf != 0 && r.nnc->elfs[elf] == "network");
  CHECK(r.qsm->received[100] == image);
  CHECK(r.bench.arena.live_device_allocations() == dev0);   // the DMA copies are freed once answered

  NncActivate a;
  a.process_id = 42;
  a.constants_id = constants;
  a.elf_id = elf;
  NncActivation got;
  CHECK(c.activate(a, &got) == CommandStatus::Ok);
  CHECK(got.dbc_assigned && got.dbc_id == got.virtual_channel && got.virtual_channel == 0 && got.activation_id != 0);
  CHECK(got.static_ddr_base == 0x1000'0000ull && got.mcid_base == 0x3000'0000ull && got.doorbell_valid && got.nsp_mask == 0xf0);
  CHECK(r.data.owned_by(got.dbc_id, r.handle) && r.data.queue_size(got.dbc_id) == 512);
  const Bytes& activate_message = r.device.requests.back();
  CHECK(transactions_of_type(activate_message, 4) == 1 && transactions_of_type(activate_message, 9) == 1);

  const NncStateCommand standby[] = {{got.activation_id, nnc::kNncActivationStateCmdStandby}};
  CHECK(c.activation_state(ArrayView<const NncStateCommand>(standby, 1)) == CommandStatus::Ok && r.nnc->activations[got.activation_id].state == 0);
  const NncStateCommand unknown[] = {{9999, nnc::kNncActivationStateCmdReady}};
  CHECK(c.activation_state(ArrayView<const NncStateCommand>(unknown, 1)) == CommandStatus::DeviceError && c.last_nnc_status() == -6);

  // Unloading while the network is active is refused by the firmware; deactivate first (with the DBC teardown), then unload.
  CHECK(c.unload_elf(elf) == CommandStatus::DeviceError && c.last_nnc_status() == -9);
  CHECK(c.deactivate(got.activation_id, got.dbc_id) == CommandStatus::Ok);
  CHECK(!r.data.owned_by(got.dbc_id, r.handle) && !r.data.has_queue(got.dbc_id));   // DEACTIVATE_FROM_DEV freed the queue
  CHECK(c.deactivate(got.activation_id, QcomAicCommands::kNoDbc) == CommandStatus::DeviceError && c.last_nnc_status() == -87);
  CHECK(c.unload_elf(elf) == CommandStatus::Ok && r.nnc->elfs.empty());
  CHECK(c.unload_constants(constants) == CommandStatus::Ok && r.nnc->constants.empty());
  CHECK(c.unload_constants(constants) == CommandStatus::DeviceError && c.last_nnc_status() == -11);

  // The plain LOAD_CONSTANTS with its data.
  uint32_t plain = 0;
  CHECK(c.load_constants(42, "plain", 0x99, view_of(data), &plain) == CommandStatus::Ok && r.nnc->constants_bytes[plain] == data.size());
  CHECK(r.bench.arena.live_device_allocations() == dev0);
  CHECK(r.manage->retired() == 0 && r.manage->parked() == 0);
  CHECK(r.clean(__LINE__));
}

void test_queries_and_groups() {
  Rig r;
  CHECK(r.ok);
  QcomAicCommands& c = *r.commands;
  Bytes info(496, 0);
  info[0] = 12;
  memcpy(&info[8 + 80], "aic100.prod", 11);
  info[328 + 0] = 2;
  r.nnc->status_info = info;
  NncDeviceInfo d;
  CHECK(c.status(0, &d) == CommandStatus::Ok && d.format_version == 12 && strcmp(d.image_variant, "aic100.prod") == 0 && d.nsp_firmware.major == 2);
  CHECK(passthroughs(r.device.requests.back()).size() == 1 && passthroughs(r.device.requests.back())[0].size() == 8);
  NncResourceInfo ri;
  CHECK(c.resource_info(1, -1, &ri) == CommandStatus::Ok && ri.dram_total == 16 * 1024 * 1024 && ri.nsp_free == 14 && ri.semaphore_free == 30 &&
        ri.physical_channels_reserved == 2);
  NncPerformanceInfo pi;
  CHECK(c.performance_info(&pi) == CommandStatus::Ok && pi.nsp_hz == 1'450'000'000u && pi.dram_bandwidth == 136'000'000'000ull);
  NncResourceGroup g;
  g.nsps = 4;
  g.vcs = 2;
  g.networks = 3;
  int32_t group = -1;
  CHECK(c.create_resource_group(g, &group) == CommandStatus::Ok && r.nnc->groups[group] == "nsp=4 vc=2 networks=3");
  CHECK(c.resource_info(1, group, &ri) == CommandStatus::Ok);
  CHECK(c.release_resource_group(group) == CommandStatus::Ok && r.nnc->groups.empty());
  CHECK(c.release_resource_group(group) == CommandStatus::DeviceError && c.last_nnc_status() == -11);
  // A partition client: the group is validated (10.3.3) and its ID carried in its messages.
  r.qsm->partitions.insert(5);
  uint32_t part = 0;
  CHECK(r.manage->open_client(5, &part) == ManageStatus::Ok);
  QcomAicCommands pc(*r.manage, r.bench.time, r.bench.arena, part);
  CHECK(pc.performance_info(&pi) == CommandStatus::Ok && w32(r.device.requests.back(), 24) == 5 && w32(r.device.requests.back(), 20) == part);
  CHECK(r.clean(__LINE__));
}

void test_errors_and_ssr() {
  Rig r;
  CHECK(r.ok);
  QcomAicCommands& c = *r.commands;
  const Bytes image = pattern(1000, 2);
  uint32_t elf = 0, constants = 0;
  CHECK(c.load_elf(NncLoadElf{1, "n"}, view_of(image), &elf) == CommandStatus::Ok);
  CHECK(c.load_constants_ex(1, "k", ConstByteView(), &constants) == CommandStatus::Ok);
  NncActivate a;
  a.constants_id = constants;
  a.elf_id = elf;
  NncActivation got;

  // 10.3.2: SS_UNDER_SSR on ACTIVATE or DEACTIVATE is "try again".
  r.nnc->status_for[9] = nnc::kNncStatusSsUnderSsrError;
  CHECK(c.activate(a, &got) == CommandStatus::TryAgain && c.last_nnc_status() == -36);
  r.nnc->status_for.erase(9);
  CHECK(c.activate(a, &got) == CommandStatus::Ok && got.dbc_assigned);
  r.nnc->status_for[11] = nnc::kNncStatusSsUnderSsrError;
  CHECK(c.deactivate(got.activation_id, got.dbc_id) == CommandStatus::TryAgain);
  CHECK(r.data.owned_by(got.dbc_id, r.handle));   // the firmware refused: the DBC the deactivate transaction disabled is the client's again
  r.nnc->status_for.erase(11);
  CHECK(c.deactivate(got.activation_id, got.dbc_id) == CommandStatus::Ok && !r.data.has_queue(got.dbc_id));
  // On other commands the same code is an error.
  r.nnc->status_for[3] = nnc::kNncStatusSsUnderSsrError;
  CHECK(c.load_elf(NncLoadElf{1, "n"}, view_of(image), &elf) == CommandStatus::DeviceError && c.last_nnc_status() == -36);
  r.nnc->status_for.clear();
  r.nnc->status_for[15] = nnc::kNncStatusMemAllocError;
  CHECK(c.load_constants_ex(1, "k", ConstByteView(), &constants) == CommandStatus::DeviceError && c.last_nnc_status() == -4);
  r.nnc->status_for.clear();

  // The firmware names a virtual channel above 15: refused (11.2), and so is an activate whose DBC transaction the QSM refused.
  r.nnc->vc_override = 16;
  CHECK(c.activate(a, &got) == CommandStatus::BadResponse && c.last_nnc_status() == 0);
  r.nnc->vc_override = -1;
  r.qsm->activate_status = 3;
  CHECK(c.activate(a, &got) == CommandStatus::DeviceError && !got.dbc_assigned);
  r.qsm->activate_status = 0;

  // Answers of the wrong type, or too short.
  r.qsm->passthrough = [](const Bytes&) { return Bytes{2, 0, 0, 0, 0, 0, 0, 0}; };
  NncPerformanceInfo pi;
  CHECK(c.performance_info(&pi) == CommandStatus::BadResponse);
  r.qsm->passthrough = [](const Bytes&) { return Bytes{35, 0, 0, 0, 0, 0, 0, 0}; };
  CHECK(c.performance_info(&pi) == CommandStatus::BadResponse);
  r.qsm->passthrough = [](const Bytes&) { return Bytes{}; };   // a passthrough answer with no command at all
  CHECK(c.performance_info(&pi) == CommandStatus::BadResponse);

  // Arguments refused before anything is sent.
  const size_t sent = r.device.requests.size();
  CHECK(c.load_elf(NncLoadElf{1, "n"}, ConstByteView(), &elf) == CommandStatus::BadArgument);
  CHECK(c.load_constants_payload(1, 1, 0, ConstByteView()) == CommandStatus::BadArgument);
  const Bytes big(4009, 1);
  CHECK(c.load_constants_ex(1, "k", view_of(big), &constants) == CommandStatus::BadArgument);
  NncStateCommand nine[9];
  CHECK(c.activation_state(ArrayView<const NncStateCommand>(nine, 9)) == CommandStatus::BadArgument);
  CHECK(c.deactivate(1, 16) == CommandStatus::BadArgument);
  a.queue_size = 0;
  CHECK(c.activate(a, &got) == CommandStatus::BadArgument);
  a.queue_size = 512;
  a.initial_state = 3;
  CHECK(c.activate(a, &got) == CommandStatus::BadArgument);
  CHECK(r.device.requests.size() == sent);
  // A descriptor that just fits one MANAGE message.
  r.qsm->passthrough = nullptr;
  r.nnc = std::make_unique<FakeQcomAicNnc>(*r.qsm);
  const Bytes fits(4008, 1);
  CHECK(c.load_constants_ex(1, "k", view_of(fits), &constants) == CommandStatus::Ok);
  // Not ONLINE.
  r.control.set_offline();
  CHECK(c.performance_info(&pi) == CommandStatus::NoDevice);
  CHECK(r.clean(__LINE__));
}

// --------------------------------------------------------------------------------------------------------------------------------------------------
// 10.3.1 long-running commands

void test_long_running() {
  Rig r;
  CHECK(r.ok);
  QcomAicCommands& c = *r.commands;
  // STATUS answered WORK_IN_PROGRESS, then two checks: the second carries the real answer.
  r.nnc->long_running = {13};
  r.nnc->rounds = 2;
  const size_t before = r.device.requests.size();
  const uint64_t t0 = r.bench.time.now_us();
  NncDeviceInfo d;
  CHECK(c.status(0, &d) == CommandStatus::Ok && c.progress_checks() == 2);
  CHECK(r.bench.time.now_us() - t0 >= 2 * QcomAicCommands::kProgressIntervalUs);
  CHECK(r.device.requests.size() == before + 3);   // each PROGRESS_CHECK is a message of its own
  for (size_t i = before + 1; i < r.device.requests.size(); ++i) {
    const std::vector<Bytes> p = passthroughs(r.device.requests[i]);
    CHECK(p.size() == 1 && p[0].size() == 8 && w32(p[0], 0) == 64 && w32(p[0], 4) == r.nnc->progress_ids.front());
  }
  // A new ID on every round is followed.
  r.nnc->new_id_each_round = true;
  r.nnc->rounds = 4;
  r.nnc->progress_ids.clear();
  CHECK(c.status(0, &d) == CommandStatus::Ok && r.nnc->progress_ids.size() == 4);
  for (size_t i = 1; i < r.nnc->progress_ids.size(); ++i) CHECK(r.nnc->progress_ids[i] != r.nnc->progress_ids[i - 1]);
  r.nnc->new_id_each_round = false;
  // DELAYED_STATUS runs the same flow for its delay.
  r.nnc->long_running.clear();
  r.nnc->progress_ids.clear();
  CHECK(c.delayed_status(3, &d) == CommandStatus::Ok && r.nnc->progress_ids.size() == 3);
  CHECK(c.delayed_status(0, &d) == CommandStatus::Ok && r.nnc->progress_ids.size() == 3);

  // LOAD_ELF in progress: the DMA copy is parked (the card may still read it) and freed with the final answer.
  const uint64_t dev0 = r.bench.arena.live_device_allocations();
  r.nnc->long_running = {3};
  r.nnc->rounds = 3;
  const Bytes image = pattern(70'000, 4);
  uint32_t elf = 0;
  CHECK(c.load_elf(NncLoadElf{1, "slow"}, view_of(image), &elf) == CommandStatus::Ok && elf != 0 && r.qsm->received[100] == image);
  CHECK(r.manage->parked() == 0 && r.manage->retired() == 0 && r.bench.arena.live_device_allocations() == dev0);

  // ACTIVATE in progress, the QSM holding the DBC answer until the final one: the parked queue is installed then.
  uint32_t constants = 0;
  r.nnc->long_running.clear();
  CHECK(c.load_constants_ex(1, "k", ConstByteView(), &constants) == CommandStatus::Ok);
  r.nnc->long_running = {9};
  r.qsm->hold_vc_in_progress = true;
  NncActivate a;
  a.constants_id = constants;
  a.elf_id = elf;
  NncActivation got;
  CHECK(c.activate(a, &got) == CommandStatus::Ok && got.dbc_assigned && r.data.owned_by(got.dbc_id, r.handle));
  CHECK(r.manage->parked() == 0 && r.qsm->held.empty());
  // The WORK_IN_PROGRESS answer of the first message carried no ACTIVATE_FROM_DEV; the last progress check's answer did.
  r.nnc->long_running.clear();
  CHECK(c.deactivate(got.activation_id, got.dbc_id) == CommandStatus::Ok);
  r.qsm->hold_vc_in_progress = false;

  // The limit runs out: the call is abandoned, its memory retired (the card may still use it) until the reset.
  Rig s(5 * QcomAicCommands::kProgressIntervalUs);
  CHECK(s.ok);
  s.nnc->long_running = {3};
  s.nnc->rounds = 1000;
  CHECK(s.commands->load_elf(NncLoadElf{1, "stuck"}, view_of(image), &elf) == CommandStatus::Timeout);
  CHECK(s.manage->parked() == 0 && s.manage->retired() == 1);
  s.manage->drop_retired();
  CHECK(s.manage->retired() == 0);
  s.nnc->violations.clear();   // the model still waits for checks that never come: not a violation of the host

  // A progress check answered with something else than the command's answer.
  Rig t;
  CHECK(t.ok);
  t.nnc->long_running = {34};
  t.nnc->rounds = 1;
  int calls = 0;
  auto original = t.qsm->passthrough;
  t.qsm->passthrough = [&](const Bytes& p) {
    ++calls;
    if (calls == 1) return original(p);
    return Bytes{12, 0, 0, 0, 0, 0, 0, 0};
  };
  NncPerformanceInfo pi;
  CHECK(t.commands->performance_info(&pi) == CommandStatus::BadResponse);
  CHECK(t.manage->parked() == 0);

  // A client that closes with a call parked: its memory is retired.
  Rig u;
  CHECK(u.ok);
  u.nnc->long_running = {3};
  u.nnc->rounds = 1000;
  ByteBuffer response(u.bench.arena);
  uint32_t count = 0;
  ByteBuffer command(u.bench.arena);
  CHECK(nnc_command::encode_load_elf(NncLoadElf{1, "x"}, kElfTag, image.size(), command));
  const ManageTransaction list[] = {ManageTransaction::passthrough(command.view()), ManageTransaction::dma(kElfTag, view_of(image))};
  CHECK(u.manage->manage(u.handle, ArrayView<const ManageTransaction>(list, 2), response, &count) == ManageStatus::Ok);
  CHECK(u.manage->parked() == 1 && u.manage->retired() == 0);
  u.control.set_offline();   // no TERMINATE needed for this check
  u.manage->close_client(u.handle);
  CHECK(u.manage->parked() == 0 && u.manage->retired() == 1);
  u.nnc->violations.clear();
  CHECK(r.clean(__LINE__) && s.clean(__LINE__) && u.clean(__LINE__));
}

// --------------------------------------------------------------------------------------------------------------------------------------------------

void test_out_of_memory() {
  const Bytes image = pattern(40'000, 5);
  for (uint32_t k = 0;; ++k) {
    Rig r;
    CHECK(r.ok);
    r.nnc->long_running = {3};
    r.nnc->rounds = 2;
    uint32_t warm = 0;
    CHECK(r.commands->load_elf(NncLoadElf{1, "warm"}, view_of(image), &warm) == CommandStatus::Ok);   // the lists' capacity, kept for good
    const uint64_t heap0 = r.bench.arena.live_heap_allocations(), dev0 = r.bench.arena.live_device_allocations();
    r.bench.arena.fail_after(k);
    uint32_t elf = 0;
    const CommandStatus s = r.commands->load_elf(NncLoadElf{1, "oom"}, view_of(image), &elf);
    r.bench.arena.fail_after(UINT32_MAX);
    // Whatever failed, nothing is left behind except memory the card may still use (retired).
    r.manage->drop_retired();
    CHECK(r.manage->parked() == 0);
    if (r.bench.arena.live_heap_allocations() != heap0 || r.bench.arena.live_device_allocations() != dev0)
      printf("k=%u %s heap %lld device %lld\n", k, command_status_name(s), (long long)(r.bench.arena.live_heap_allocations() - heap0),
             (long long)(r.bench.arena.live_device_allocations() - dev0));
    CHECK(r.bench.arena.live_heap_allocations() == heap0 && r.bench.arena.live_device_allocations() == dev0);
    if (s == CommandStatus::Ok) break;
    if (!(s == CommandStatus::NoMemory || s == CommandStatus::BadResponse || s == CommandStatus::Timeout || s == CommandStatus::TryAgain))
      printf("k=%u %s\n", k, command_status_name(s));
    CHECK(s == CommandStatus::NoMemory || s == CommandStatus::BadResponse || s == CommandStatus::Timeout || s == CommandStatus::TryAgain);
    if (k > 400) {
      CHECK(false);
      break;
    }
  }
}

}  // namespace

int main() {
  test_encoders();
  test_decoders();
  test_network_life_cycle();
  test_queries_and_groups();
  test_errors_and_ssr();
  test_long_running();
  test_out_of_memory();
  if (g_failed) {
    printf("QcomAicCommandsTest: %d failed\n", g_failed);
    return 1;
  }
  printf("QcomAicCommandsTest: all passed\n");
  return 0;
}
