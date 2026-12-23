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

// Host test of the MANAGE path and the control clients (docs/Hardware/Qualcomm/CloudAi100.md 10.2.4, 10.2.5, 10.2.7-10.2.9, 10.3.3, 17) through the
// real MHI host controller, control channel and data path, against the MHI, control, QSM and DMA Bridge models: the 17 rules, passthrough and DMA
// transfers (pairs read back by the model from host memory), the DMA continuation over several messages and its failure paths, activate to a
// working DBC and a buffer submitted on it, deactivate (accepted, refused, not owned), the wait for a DBC's previous owner, TERMINATE, partitions,
// time-outs that keep memory the device may still use, and allocation failure at every index. Single-threaded (tests/KernelStubs.cpp).
#include <stdio.h>
#include <string.h>
#include <memory>
#include <string>
#include <vector>
#include "FakeQcomAicBench.hpp"
#include "FakeQcomAicControl.hpp"
#include "FakeQcomAicDbc.hpp"
#include "FakeQcomAicQsm.hpp"
#include "Hardware/NeuralProcessingUnit/Qualcomm/CloudAi100/QcomAicManage.hpp"

using namespace hardware::qcom_aic;
using drivertest::FakeQcomAicControl;
using drivertest::FakeQcomAicDbc;
using drivertest::FakeQcomAicQsm;
using drivertest::QcomAicBench;
using Bytes = std::vector<uint8_t>;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

// An allocator over the arena that gives device blocks of at most `limit` bytes: a fragmented memory, so DMA copies have many pairs.
struct Fragmented final : allocators::IAllocator {
  drivertest::DmaArena& arena;
  uint64_t limit;
  Fragmented(drivertest::DmaArena& a, uint64_t l) : arena(a), limit(l) {}
  void* allocate(uint64_t size) override { return arena.allocate(size); }
  void* allocate_aligned(uint64_t size, uint64_t alignment) override { return arena.allocate_aligned(size, alignment); }
  void* allocate_dma(uint64_t size, uint64_t alignment) override { return size > limit ? nullptr : arena.allocate_dma(size, alignment); }
  void* allocate_device(uint64_t size, uint64_t alignment) override { return size > limit ? nullptr : arena.allocate_device(size, alignment); }
  void deallocate(void* p) override { arena.deallocate(p); }
};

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
  std::unique_ptr<Fragmented> fragmented;
  std::unique_ptr<QcomAicManage> manage;
  std::unique_ptr<FakeQcomAicQsm> qsm;
  bool ok = false;

  explicit Rig(uint64_t fragment_limit = 0, uint64_t control_timeout_us = 2'000'000)
      : device(bench.model), dbcm(bench.arena), control(bench.mhi, bench.time, bench.arena, &forward, control_timeout_us),
        data(dbcm.regs, bench.time, bench.arena) {
    bench.router.bind(10, &control);
    ok = bench.up({10}) && control.open() == ControlStatus::Ok && control.bring_up() == ControlStatus::Ok;
    data.set_online(ok);
    allocators::IAllocator* a = &bench.arena;
    if (fragment_limit) {
      fragmented = std::make_unique<Fragmented>(bench.arena, fragment_limit);
      a = fragmented.get();
    }
    manage = std::make_unique<QcomAicManage>(control, data, bench.mhi, bench.time, *a, 100'000);
    forward.manage = manage.get();
    qsm = std::make_unique<FakeQcomAicQsm>(device, dbcm, bench.arena);
  }
  ManageStatus run(uint32_t handle, std::initializer_list<ManageTransaction> list, Bytes* out = nullptr, uint32_t* count = nullptr,
                   control::UserError* why = nullptr) {
    std::vector<ManageTransaction> v(list);
    ByteBuffer response(bench.arena);
    uint32_t n = 0;
    const ManageStatus s = manage->manage(handle, ArrayView<const ManageTransaction>(v.data(), v.size()), response, &n, why);
    if (out) out->assign(response.view().data(), response.view().data() + response.size());
    if (count) *count = n;
    return s;
  }
  bool clean(int line) {
    bool good = bench.clean(line);
    for (const auto* list : {&device.violations, &dbcm.violations, &qsm->violations}) {
      for (const std::string& v : *list) {
        printf("FAILED line %d: model violation: %s\n", line, v.c_str());
        good = false;
      }
    }
    return good;
  }
};

uint32_t w32(const Bytes& b, size_t at) { return FakeQcomAicControl::word(b, at); }
Bytes pattern(size_t n, uint8_t seed) {
  Bytes v(n);
  for (size_t i = 0; i < n; ++i) v[i] = static_cast<uint8_t>(seed + i * 13 + (i >> 9));
  return v;
}
ConstByteView view_of(const Bytes& b) { return ConstByteView(b.data(), b.size()); }

// --------------------------------------------------------------------------------------------------------------------------------------------------

void test_clients_and_status() {
  Rig r;
  CHECK(r.ok);
  uint32_t a = 99, b = 99;
  CHECK(r.manage->open_client(control::kNoPartition, &a) == ManageStatus::Ok && a == 0);   // 17: the counter starts at 0
  CHECK(r.manage->open_client(control::kNoPartition, &b) == ManageStatus::Ok && b == 1);
  Bytes out;
  uint32_t count = 0;
  CHECK(r.run(a, {ManageTransaction::status()}, &out, &count) == ManageStatus::Ok);
  CHECK(count == 1 && out.size() == 24 && w32(out, 0) == 14 && w32(out, 4) == 24 && w32(out, 8) == 5);
  const Bytes& sent = r.device.requests.back();
  CHECK(w32(sent, 20) == a && w32(sent, 24) == 0xffffffffu && w32(sent, 32) == 15);
  r.qsm->status_value = 3;
  CHECK(r.run(b, {ManageTransaction::status()}, &out, &count) == ManageStatus::Cancelled && out.size() == 24 && w32(out, 12) == 3);
  CHECK(r.run(77, {ManageTransaction::status()}) == ManageStatus::NoClient);
  r.manage->close_client(a);
  CHECK(r.qsm->terminated.size() == 1 && r.qsm->terminated[0] == a && !r.manage->client_open(a) && r.manage->clients() == 1);
  CHECK(r.device.requests.back().size() == 48);   // 10.2.9: the whole 48-byte message
  uint32_t c = 0;
  CHECK(r.manage->open_client(control::kNoPartition, &c) == ManageStatus::Ok && c == 2);
  r.manage->close_client(77);   // not open: nothing sent
  CHECK(r.qsm->terminated.size() == 1);
  // Too many clients.
  std::vector<uint32_t> handles;
  ManageStatus s = ManageStatus::Ok;
  while (s == ManageStatus::Ok) {
    uint32_t h = 0;
    s = r.manage->open_client(control::kNoPartition, &h);
    if (s == ManageStatus::Ok) handles.push_back(h);
  }
  CHECK(s == ManageStatus::TooManyClients && r.manage->clients() == QcomAicManage::kMaxClients);
  CHECK(r.clean(__LINE__));
}

void test_rules() {
  Rig r;
  uint32_t h = 0;
  CHECK(r.manage->open_client(control::kNoPartition, &h) == ManageStatus::Ok);
  control::UserError why = control::UserError::None;
  const size_t sent = r.device.requests.size();
  CHECK(r.run(h, {}, nullptr, nullptr, &why) == ManageStatus::BadMessage && why == control::UserError::BadCount);
  Bytes twelve(12), ok8(8), data(100), big(4096);
  CHECK(r.run(h, {ManageTransaction::passthrough(view_of(twelve))}, nullptr, nullptr, &why) == ManageStatus::BadMessage &&
        why == control::UserError::NotAligned);
  CHECK(r.run(h, {ManageTransaction::dma(1, ConstByteView())}, nullptr, nullptr, &why) == ManageStatus::BadMessage &&
        why == control::UserError::BadValue);
  CHECK(r.run(h, {ManageTransaction::activate(0)}, nullptr, nullptr, &why) == ManageStatus::BadMessage && why == control::UserError::BadValue);
  CHECK(r.run(h, {ManageTransaction::deactivate(16)}, nullptr, nullptr, &why) == ManageStatus::BadMessage && why == control::UserError::BadValue);
  // 17: at most 4096 bytes in the user layout (8 + 4088 fits, 8 + 4096 does not).
  Bytes fits(4088);
  CHECK(r.run(h, {ManageTransaction::passthrough(view_of(big))}, nullptr, nullptr, &why) == ManageStatus::BadMessage &&
        why == control::UserError::TooLong);
  r.qsm->passthrough = [](const Bytes&) { return Bytes(8, 1); };   // the echo of 4088 bytes would not fit one 4 KiB response
  CHECK(r.run(h, {ManageTransaction::passthrough(view_of(fits))}, nullptr, nullptr, &why) == ManageStatus::Ok && why == control::UserError::None);
  r.qsm->passthrough = nullptr;
  std::vector<ManageTransaction> many(513, ManageTransaction::status());
  ByteBuffer response(r.bench.arena);
  uint32_t n = 0;
  CHECK(r.manage->manage(h, ArrayView<const ManageTransaction>(many.data(), many.size()), response, &n, &why) == ManageStatus::BadMessage &&
        why == control::UserError::BadCount);
  // A queue whose buffer would not fit buf_len (9.3).
  CHECK(r.run(h, {ManageTransaction::activate(0xffffffffu)}, nullptr, nullptr, &why) == ManageStatus::BadMessage &&
        why == control::UserError::BadValue);
  CHECK(r.device.requests.size() == sent + 1);   // only the valid one went out
  (void)ok8;
  (void)data;
  CHECK(r.clean(__LINE__));
}

void test_passthrough_and_dma() {
  Rig r;
  uint32_t h = 0;
  CHECK(r.manage->open_client(control::kNoPartition, &h) == ManageStatus::Ok);
  const uint64_t dev0 = r.bench.arena.live_device_allocations();
  Bytes command(16, 0x42), elf = pattern(10000, 5);
  Bytes out;
  uint32_t count = 0;
  CHECK(r.run(h, {ManageTransaction::passthrough(view_of(command)), ManageTransaction::dma(100, view_of(elf))}, &out, &count) == ManageStatus::Ok);
  CHECK(r.qsm->received[100] == elf);
  CHECK(count == 1 && out.size() == 24 && w32(out, 0) == 3 && out[8] == 0x42);
  // On the wire: passthrough (type 4) then DMA_XFER_TO_DEV {tag 100, pairs, chunk 0}; 8-byte aligned.
  const Bytes& m = r.device.requests.back();
  CHECK(w32(m, 32) == 4 && w32(m, 36) == 24 && w32(m, 56) == 6 && w32(m, 64) == 100 && w32(m, 72) == 0 && w32(m, 60) == 24 + 16 * w32(m, 68));
  CHECK(r.bench.arena.live_device_allocations() == dev0);   // the copy is freed once answered
  CHECK(r.clean(__LINE__));
}

void test_dma_continuation() {
  // 4 KiB blocks only: 4100 pages need 4100 pairs, more than one 64 KiB message holds with 1 KiB kept free.
  Rig r(4096);
  uint32_t h = 0;
  CHECK(r.manage->open_client(control::kNoPartition, &h) == ManageStatus::Ok);
  const Bytes data = pattern(4100 * 4096 - 123, 9);
  r.qsm->expected[300] = data.size();
  const size_t before = r.device.requests.size();
  Bytes command(8, 1);
  CHECK(r.run(h, {ManageTransaction::passthrough(view_of(command)), ManageTransaction::dma(300, view_of(data))}) == ManageStatus::Ok);
  CHECK(r.qsm->received[300] == data);
  CHECK(r.device.requests.size() == before + 2 && r.qsm->chunks_seen.size() == 2 && r.qsm->chunks_seen[0] == 1 && r.qsm->chunks_seen[1] == 1);
  const Bytes& second = r.device.requests.back();
  CHECK(w32(second, 16) == 1 && w32(second, 32) == 6 && w32(second, 40) == 300 && w32(second, 48) == 1);   // only the DMA, same tag and chunk
  for (const auto& m : r.device.requests) CHECK(m.size() <= 65536);
  // The next transfer of this client takes the next chunk ID.
  r.qsm->received.clear();
  r.qsm->chunks_seen.clear();
  CHECK(r.run(h, {ManageTransaction::dma(300, view_of(data))}) == ManageStatus::Ok && r.qsm->chunks_seen.size() == 2 && r.qsm->chunks_seen[0] == 2);
  // A transfer after one that needs continuing (the first fills the message, so the second needs continuing too): refused before anything is
  // sent (only one partial transfer per message, 10.2.5).
  const size_t sent = r.device.requests.size();
  const Bytes small = pattern(8192, 1);
  CHECK(r.run(h, {ManageTransaction::dma(1, view_of(data)), ManageTransaction::dma(2, view_of(small))}) == ManageStatus::TooLarge);
  CHECK(r.device.requests.size() == sent);
  // A continuation that does not match (the device reports another byte count): the call fails; what the device may still read is kept.
  r.qsm->received.clear();
  r.qsm->expected[300] = data.size() + 4096;   // the model keeps asking for more after the end: the host has nothing to describe
  CHECK(r.run(h, {ManageTransaction::dma(300, view_of(data))}) == ManageStatus::BadResponse);
  CHECK(r.manage->retired() == 1);
  r.manage->drop_retired();
  CHECK(r.manage->retired() == 0);
  CHECK(r.clean(__LINE__));
}

void test_dma_continuation_out_of_memory() {
  // Memory runs out at every allocation index of a continued transfer: the result is Ok or NoMemory, an abort follows a failure after the first
  // message, and nothing leaks.
  bool succeeded = false;
  for (uint32_t k = 0; k < 20000 && !succeeded; k += (k < 16 ? 1 : 397)) {
    Rig r(4096);
    uint32_t h = 0;
    CHECK(r.manage->open_client(control::kNoPartition, &h) == ManageStatus::Ok);
    const Bytes data = pattern(4100 * 4096, 2);
    // Warm-up: the retired list keeps the room it reserved for one DMA copy (capacity, not a leak).
    CHECK(r.run(h, {ManageTransaction::dma(8, view_of(pattern(4096, 1)))}) == ManageStatus::Ok);
    r.qsm->expected[7] = data.size();
    const uint64_t heap0 = r.bench.arena.live_heap_allocations(), dev0 = r.bench.arena.live_device_allocations();
    r.bench.arena.fail_after(k);
    const ManageStatus s = r.run(h, {ManageTransaction::dma(7, view_of(data))});
    r.bench.arena.clear_failures();
    if (s != ManageStatus::Ok && s != ManageStatus::NoMemory) printf("k=%u: %s\n", k, manage_status_name(s));
    CHECK(s == ManageStatus::Ok || s == ManageStatus::NoMemory);
    succeeded = s == ManageStatus::Ok;
    if (s == ManageStatus::NoMemory && !r.qsm->chunks_seen.empty()) CHECK(r.qsm->aborts == 1);
    if (s == ManageStatus::Ok) CHECK(r.qsm->received[7] == data);
    r.manage->drop_retired();
    if (r.bench.arena.live_heap_allocations() != heap0 || r.bench.arena.live_device_allocations() != dev0)
      printf("k=%u %s heap %lld device %lld aborts %u chunks %zu\n", k, manage_status_name(s), (long long)(r.bench.arena.live_heap_allocations() - heap0),
             (long long)(r.bench.arena.live_device_allocations() - dev0), r.qsm->aborts, r.qsm->chunks_seen.size());
    CHECK(r.bench.arena.live_heap_allocations() == heap0 && r.bench.arena.live_device_allocations() == dev0);
  }
  CHECK(succeeded);
}

void test_activate_submit_deactivate() {
  Rig r;
  uint32_t h = 0;
  CHECK(r.manage->open_client(control::kNoPartition, &h) == ManageStatus::Ok);
  Bytes out;
  uint32_t count = 0;
  Bytes nnc_activate(24, 0x09);
  CHECK(r.run(h, {ManageTransaction::passthrough(view_of(nnc_activate)), ManageTransaction::activate(16, 0x10000)}, &out, &count) == ManageStatus::Ok);
  CHECK(count == 2 && out.size() == 32 + 24 && w32(out, 32) == 8 && w32(out, 40) == 0 && w32(out, 44) == 0 && w32(out, 48) == 0x10000);
  const Bytes& m = r.device.requests.back();
  CHECK(w32(m, 64) == 9 && w32(m, 68) == 40 && w32(m, 88) == 16 && w32(m, 92) == 16 && w32(m, 96) == 4096 && w32(m, 100) == 0x10000);
  CHECK(r.data.owned_by(0, h) && r.data.queue_size(0) == 16 && r.data.state(0) == DbcState::Assigned);
  // The DBC works: a buffer to the card.
  QcomAicBufferObject* bo = nullptr;
  CHECK(r.data.create_bo(h, 8192, &bo) == DataStatus::Ok);
  const Bytes payload = pattern(8192, 4);
  CHECK(bo->write(0, view_of(payload)));
  dbc::Slice s;
  s.size = 8192;
  s.dev_addr = 0x4000;
  CHECK(r.data.attach_slices(h, bo, 0, dbc::Direction::ToDevice, ArrayView<const dbc::Slice>(&s, 1)) == DataStatus::Ok);
  const ExecuteEntry e{bo, 0};
  CHECK(r.data.execute(h, 0, ArrayView<const ExecuteEntry>(&e, 1)) == DataStatus::Ok);
  CHECK(r.data.wait(h, bo, 0, 0) == DataStatus::Ok && memcmp(r.dbcm.card.data() + 0x4000, payload.data(), 8192) == 0);

  // Deactivate of a DBC another client owns: refused, nothing sent.
  uint32_t other = 0;
  CHECK(r.manage->open_client(control::kNoPartition, &other) == ManageStatus::Ok);
  const size_t sent = r.device.requests.size();
  CHECK(r.run(other, {ManageTransaction::deactivate(0)}) == ManageStatus::NoPermission && r.device.requests.size() == sent && r.data.owned_by(0, h));
  // Refused by the device: the DBC is the client's again.
  Bytes nnc_deactivate(16, 0x0b);
  r.qsm->extra = FakeQcomAicControl::deactivate(5, 0);
  CHECK(r.run(h, {ManageTransaction::passthrough(view_of(nnc_deactivate)), ManageTransaction::deactivate(0)}, &out, &count) == ManageStatus::Cancelled);
  CHECK(r.data.owned_by(0, h) && count == 2 && out.size() == 24);   // the DEACTIVATE_FROM_DEV is consumed, the count includes it
  // Accepted: the queue freed, IDLE.
  r.qsm->extra = FakeQcomAicControl::deactivate(0, 0);
  CHECK(r.run(h, {ManageTransaction::passthrough(view_of(nnc_deactivate)), ManageTransaction::deactivate(0)}, &out, &count) == ManageStatus::Ok);
  CHECK(!r.data.has_queue(0) && r.data.state(0) == DbcState::Idle && count == 2 && out.size() == 24);
  CHECK(r.data.wait(h, bo, 0, 0) == DataStatus::NoPermission);   // its slices went with the DBC
  // An activate the device refuses, and one with an impossible DBC.
  const uint64_t dev0 = r.bench.arena.live_device_allocations();
  r.qsm->activate_status = 7;
  CHECK(r.run(h, {ManageTransaction::activate(8)}, &out) == ManageStatus::Cancelled && out.size() == 24 && w32(out, 8) == 7);
  r.qsm->activate_status = 0;
  r.qsm->activate_dbc = 16;
  CHECK(r.run(h, {ManageTransaction::activate(8)}) == ManageStatus::NoDevice);
  CHECK(r.bench.arena.live_device_allocations() == dev0);
  r.qsm->activate_dbc = -1;
  // Closing the client: TERMINATE, then its DBCs and BOs released.
  r.qsm->dbc_used[0] = false;
  CHECK(r.run(h, {ManageTransaction::activate(8)}) == ManageStatus::Ok && r.data.owned_by(0, h));
  r.manage->close_client(h);
  CHECK(!r.data.has_queue(0) && r.qsm->terminated.back() == h);
  CHECK(r.clean(__LINE__));
}

void test_previous_owner_and_timeouts() {
  Rig r;
  uint32_t a = 0, b = 0;
  CHECK(r.manage->open_client(control::kNoPartition, &a) == ManageStatus::Ok && r.manage->open_client(control::kNoPartition, &b) == ManageStatus::Ok);
  CHECK(r.run(a, {ManageTransaction::activate(8)}) == ManageStatus::Ok && r.data.owned_by(0, a));
  // The device gives DBC 0 to b while the host still has a's queue on it: b waits until it is released.
  r.qsm->activate_dbc = 0;
  const uint64_t t0 = r.bench.time.total_delay_us();
  r.bench.time.at(30'000, [&] { r.manage->on_orphan_deactivate(0); });
  CHECK(r.run(b, {ManageTransaction::activate(8)}) == ManageStatus::Ok && r.data.owned_by(0, b));
  CHECK(r.bench.time.total_delay_us() - t0 >= 30'000);
  // Nobody releases it: the wait ends after the install timeout, and the queue the device was given is kept.
  uint32_t c = 0;
  CHECK(r.manage->open_client(control::kNoPartition, &c) == ManageStatus::Ok);
  CHECK(r.run(c, {ManageTransaction::activate(8)}) == ManageStatus::Timeout && r.manage->retired() == 1 && r.data.owned_by(0, b));
  r.manage->drop_retired();
  r.qsm->activate_dbc = -1;
  // The device does not answer: the request times out and its queue buffer is kept.
  r.device.silent = true;
  CHECK(r.run(c, {ManageTransaction::activate(8), ManageTransaction::dma(3, view_of(pattern(5000, 1)))}) == ManageStatus::Timeout);
  CHECK(r.manage->retired() == 2);
  r.manage->drop_retired();
  CHECK(r.manage->retired() == 0);
  r.device.silent = false;
}

void test_partitions_and_bad_responses() {
  Rig r;
  r.qsm->partitions.insert(5);
  uint32_t p = 0, q = 0;
  CHECK(r.manage->open_client(5, &p) == ManageStatus::Ok);
  const Bytes& v = r.device.requests.back();
  CHECK(w32(v, 32) == 20 && w32(v, 36) == 16 && w32(v, 40) == 5 && w32(v, 24) == 0xffffffffu);
  CHECK(r.run(p, {ManageTransaction::status()}) == ManageStatus::Ok && w32(r.device.requests.back(), 24) == 5);   // tagged with the partition
  CHECK(r.manage->open_client(6, &q) == ManageStatus::InvalidPartition && r.manage->clients() == 1);
  // Something the host did not ask for in the answer.
  uint32_t h = 0;
  CHECK(r.manage->open_client(control::kNoPartition, &h) == ManageStatus::Ok);
  r.qsm->extra = {16, 0, 0, 0, 16, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};   // TERMINATE_FROM_DEV
  Bytes out;
  CHECK(r.run(h, {ManageTransaction::status()}, &out) == ManageStatus::BadResponse && out.size() == 24);
  // Offline.
  r.control.set_offline();
  CHECK(r.run(h, {ManageTransaction::status()}) == ManageStatus::NoDevice);
  CHECK(r.manage->open_client(control::kNoPartition, &q) == ManageStatus::NoDevice);
  r.manage->close_client(h);   // no TERMINATE while offline, released all the same
  CHECK(!r.manage->client_open(h));
  CHECK(r.clean(__LINE__));
}

void test_out_of_memory() {
  bool succeeded = false;
  for (uint32_t k = 0; k < 80 && !succeeded; ++k) {
    Rig r;
    uint32_t h = 0;
    CHECK(r.manage->open_client(control::kNoPartition, &h) == ManageStatus::Ok);
    const Bytes data = pattern(20000, 3);
    Bytes command(16, 2);
    // Warm the retired lists' and data path's containers so the baseline holds them.
    r.manage->drop_retired();
    const uint64_t heap0 = r.bench.arena.live_heap_allocations(), dev0 = r.bench.arena.live_device_allocations();
    r.bench.arena.fail_after(k);
    const ManageStatus s =
        r.run(h, {ManageTransaction::passthrough(view_of(command)), ManageTransaction::dma(100, view_of(data)), ManageTransaction::activate(8)});
    r.bench.arena.clear_failures();
    if (s != ManageStatus::Ok && s != ManageStatus::NoMemory && s != ManageStatus::TryAgain) printf("k=%u: %s\n", k, manage_status_name(s));
    CHECK(s == ManageStatus::Ok || s == ManageStatus::NoMemory || s == ManageStatus::TryAgain);
    succeeded = s == ManageStatus::Ok;
    if (succeeded) CHECK(r.data.owned_by(0, h) && r.qsm->received[100] == data);
    r.data.release_client(h);
    r.manage->drop_retired();
    (void)heap0;
    CHECK(r.bench.arena.live_device_allocations() == dev0);
  }
  CHECK(succeeded);
}

}  // namespace

int main() {
  test_clients_and_status();
  test_rules();
  test_passthrough_and_dma();
  test_dma_continuation();
  test_dma_continuation_out_of_memory();
  test_activate_submit_deactivate();
  test_previous_owner_and_timeouts();
  test_partitions_and_bad_responses();
  test_out_of_memory();
  if (g_failed) {
    printf("QcomAicManageTest: %d failed\n", g_failed);
    return 1;
  }
  printf("QcomAicManageTest: all passed\n");
  return 0;
}
