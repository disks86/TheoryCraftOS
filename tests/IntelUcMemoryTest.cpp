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

// Memory management with the GuC (GuCHuC/IntelUcTlb, GuCHuC/IntelUcPageFault; docs/Hardware/Intel/GuCHuC.md 9, 9.1, 9.2): the MMIO TLB flush
// per generation, range normalisation (worked examples of 9.1's four steps and its limits), every TLB request's dwords, in-order completion
// by seqno, the per-context form's special cases, page-reclaim pairing, the pending limit, page-fault descriptor decoding (fields,
// truncation, every single-bit flip), reply encoding and batching (one doorbell per batch), and access-counter decoding.
#include <stdint.h>
#include <stdio.h>
#include <utility>
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeIntelUcCtGuc.hpp"
#include "FakeIntelUcGgtt.hpp"
#include "FakeIntelUcGuc.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcPageFault.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcTlb.hpp"

using namespace hardware::intel_uc;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

using Message = FakeIntelUcCtGuc::Message;
using Dwords = std::vector<uint32_t>;
constexpr uint64_t kFloor = 0x200000, kTop = 0xFEE00000;

UcPlatform platform(UcPlatformId id, uint16_t graphics) {
  UcPlatform p;
  p.platform = id;
  p.graphics_ip = graphics;
  p.media_ip = graphics;
  return p;
}

struct Recorder final : hardware::driver::IRegisterSpace {
  std::vector<std::pair<uint64_t, uint64_t>> writes;
  uint64_t read(uint64_t, uint8_t) override { return 0; }
  void write(uint64_t offset, uint8_t, uint64_t value) override { writes.push_back({offset, value}); }
  uint64_t length() const override { return 0x400000; }
};

struct Done final : IUcTlbListener {
  std::vector<std::pair<uint64_t, bool>> done;
  void on_tlb_done(uint64_t cookie, bool cancelled) override { done.push_back({cookie, cancelled}); }
};

struct Rig : IUcCtListener {
  FakeDriverTime time;
  FakeIntelUcGuc guc;
  FakeIntelUcGgtt ggtt;
  FakeIntelUcCtGuc model;
  UcPlatform p;
  UcMmioTransport mmio;
  UcCtChannel ct;
  UcTlbInvalidator tlb;
  Done listener;
  std::vector<Dwords> sent;
  uint32_t doorbells = 0;
  std::vector<uint16_t> other_events;
  explicit Rig(UcVersion submission = UcVersion{1, 20, 0, 0}, UcTlbFeatures features = UcTlbFeatures{})
      : guc(time), model(guc, ggtt), p(platform(UcPlatformId::LunarLake, 2004)), mmio(guc.gt, time, p), ct(mmio, ggtt, time, p, kFloor, kTop),
        tlb(ct, time, submission, features) {
    model.on_message = [this](const Message& m) {
      sent.push_back(m.hxg);
      return std::vector<Message>();
    };
    auto inner = guc.mmio;
    guc.mmio = [this, inner](const std::vector<uint32_t>& request) {
      ++doorbells;
      return inner(request);
    };
    ct.set_listener(this);
    tlb.set_listener(&listener);
    CHECK(ct.enable() == UcCtStatus::Ok);
    doorbells = 0;
  }
  void on_event(uint16_t action, uint32_t, ArrayView<const uint32_t> payload) override {
    if (!tlb.handle_event(action, payload)) other_events.push_back(action);
  }
  void on_fast_request_failed(uint16_t, uint16_t, uint16_t, uint16_t) override {}
  void on_broken(UcCtBreak) override {}
  void done(uint16_t action, Dwords payload) {
    CHECK(model.post(FakeIntelUcCtGuc::event(action, payload)));
    ct.receive();
  }
};

void test_mmio() {
  Recorder tgl;
  CHECK(uc_guc_tlb_invalidate_mmio(tgl, platform(UcPlatformId::TigerLake, 1200)) == UcTlbMmio::Done);
  CHECK(tgl.writes == (std::vector<std::pair<uint64_t, uint64_t>>{{0xCEE8, 1}}));
  Recorder dg2;
  CHECK(uc_guc_tlb_invalidate_mmio(dg2, platform(UcPlatformId::Dg2, 1255)) == UcTlbMmio::Done && dg2.writes.size() == 1 && dg2.writes[0].first == 0xCEE8);
  Recorder lnl;
  CHECK(uc_guc_tlb_invalidate_mmio(lnl, platform(UcPlatformId::LunarLake, 2004)) == UcTlbMmio::Done);
  CHECK(lnl.writes == (std::vector<std::pair<uint64_t, uint64_t>>{{0xCF80, 0x40}, {0xCF7C, 1}}));
  Recorder pvc;
  CHECK(uc_guc_tlb_invalidate_mmio(pvc, platform(UcPlatformId::Pvc, 1260)) == UcTlbMmio::Done && pvc.writes.size() == 2);
  Recorder icl;
  CHECK(uc_guc_tlb_invalidate_mmio(icl, platform(UcPlatformId::IceLake, 1100)) == UcTlbMmio::NotAvailable && icl.writes.empty());
}

void test_normalize() {
  auto norm = [](uint64_t s, uint64_t e) {
    UcTlbRange r;
    if (!uc_tlb_normalize(s, e, &r)) return std::pair<uint64_t, uint64_t>{~0ull, ~0ull};
    CHECK(r.start <= s && r.start + r.length >= e && (r.start & (r.length - 1)) == 0 && __builtin_popcountll(r.length) == 1);
    return std::pair<uint64_t, uint64_t>{r.start, r.length};
  };
  using P = std::pair<uint64_t, uint64_t>;
  CHECK(norm(0x1000, 0x2000) == P(0x1000, 0x1000));
  CHECK(norm(0x1000, 0x1001) == P(0x1000, 0x1000));        // at least a page
  CHECK(norm(0x1800, 0x2800) == P(0x0, 0x4000));            // 4 KiB unaligned: aligned 0x1000..0x3000 needs 0x2000 at 0 -> then 0x4000
  CHECK(norm(0x1000, 0x3000) == P(0x0, 0x4000));
  CHECK(norm(0x3000, 0x5000) == P(0x0, 0x8000));
  CHECK(norm(0x10000, 0x20000) == P(0x10000, 0x10000));
  CHECK(norm(0x0, 0x200000) == P(0x0, 0x1000000));         // 2 MiB -> 16 MiB
  CHECK(norm(0x1100000, 0x1200000) == P(0x1100000, 0x100000));     // 1 MiB stays
  CHECK(norm(0x1100000, 0x1300000) == P(0x1000000, 0x1000000));     // 2 MiB -> 16 MiB
  CHECK(norm(0x0, 0x2000000) == P(0x0, 0x2000000));        // 32 MiB stays
  CHECK(norm(0x0, 0x1FF000) == P(0x0, 0x1000000));         // rounds up to 2 MiB, hence 16 MiB
  CHECK(norm(0x0, 0x100000) == P(0x0, 0x100000));
  CHECK(norm(0xFFFFFFFFFFFFE000ull, 0xFFFFFFFFFFFFF000ull) == P(0xFFFFFFFFFFFFE000ull, 0x1000));
  CHECK(norm(0x2000, 0x2000).first == ~0ull && norm(0x3000, 0x2000).first == ~0ull);
  CHECK(norm(0, 0x8000000000000001ull).first == ~0ull);
  CHECK(norm(0x7FFFFFFFFFFFF000ull, 0x8000000000001000ull).first == ~0ull);   // crossing 2^63 needs 2^64
  CHECK(norm(0x0, 0x8000000000000000ull) == P(0, 0x8000000000000000ull));
  UcTlbRange r;
  CHECK(uc_tlb_normalize(0, 0x1000, &r) && r.size_code() == 0);
  CHECK(uc_tlb_normalize(0, 0x200000, &r) && r.size_code() == 12);
  CHECK(uc_tlb_op(UcTlbType::PageSelective) == 0x80000001 && uc_tlb_op(UcTlbType::Guc, false) == 3 && uc_tlb_op(UcTlbType::Full, true, 1) == 0x80000100);
}

void test_requests() {
  Rig rig;
  const uint32_t total = rig.ct.credits_total();
  CHECK(rig.tlb.invalidate_all(100) == UcTlbStatus::Ok);
  CHECK(rig.tlb.invalidate_ggtt(101, true) == UcTlbStatus::Ok);
  CHECK(rig.tlb.invalidate_ggtt(102, false) == UcTlbStatus::Ok);
  CHECK(rig.tlb.invalidate_range(103, 0x55, 0x123401000ull, 0x123403000ull) == UcTlbStatus::Ok);
  CHECK(rig.sent.size() == 4);
  CHECK(rig.sent[0] == Dwords({0x20007002, 1, 0x80000000}));
  CHECK(rig.sent[1] == Dwords({0x20007000, 2, 0x80000003}));
  CHECK(rig.sent[2] == Dwords({0x20007000, 3, 0x80000000}));
  CHECK(rig.sent[3] == Dwords({0x20007000, 4, 0x80000001, 0x55, 0x23400000, 0x1, 2}));   // 0x123401000..0x123403000 -> 16 KiB at 0x123400000
  CHECK(rig.tlb.pending() == 4 && rig.ct.credits_available() == total - 12);
  // In order: seqno 2 completes 1 and 2.
  rig.done(0x7001, {2});
  CHECK(rig.listener.done == (std::vector<std::pair<uint64_t, bool>>{{100, false}, {101, false}}));
  CHECK(rig.tlb.pending() == 2 && rig.ct.credits_available() == total - 9);   // one done event came back
  // Malformed and unknown dones change nothing; the invalid seqno is ignored quietly.
  rig.done(0x7001, {2});
  rig.done(0x7001, {77});
  rig.done(0x7001, {3, 4});
  rig.done(0x7001, {0});
  rig.done(0x7001, {0x100000});
  CHECK(rig.tlb.bad_events() == 4 && rig.tlb.pending() == 2 && rig.listener.done.size() == 2);
  rig.done(0x7001, {4});
  CHECK(rig.listener.done.size() == 4 && rig.listener.done[3].first == 103 && rig.tlb.pending() == 0);
  rig.done(0x7005, {});
  CHECK(rig.other_events == std::vector<uint16_t>({0x7005}));
  // A range too long, and a device without range invalidation: the full form.
  rig.sent.clear();
  CHECK(rig.tlb.invalidate_range(104, 1, 0, 0x8000000000000001ull) == UcTlbStatus::Ok);
  CHECK(rig.sent.size() == 1 && rig.sent[0] == Dwords({0x20007000, 5, 0x80000000}));
  Rig plain(UcVersion{1, 20, 0, 0}, UcTlbFeatures{false, false});
  CHECK(plain.tlb.invalidate_range(1, 1, 0x1000, 0x2000) == UcTlbStatus::Ok && plain.sent[0] == Dwords({0x20007000, 1, 0x80000000}));
  // After a GT reset every request is complete.
  rig.tlb.reset();
  CHECK(rig.tlb.pending() == 0 && rig.listener.done.back().first == 104);
}

void test_contexts() {
  Rig rig;
  const uint32_t ids[3] = {7, 8, 9};
  CHECK(rig.tlb.invalidate_range_contexts(1, ArrayView<const uint32_t>(ids, 3), 0x10000, 0x11000) == UcTlbStatus::Ok);
  CHECK(rig.sent.size() == 3);
  CHECK(rig.sent[0] == Dwords({0x20007000, 0x100000, 0x80000002, 7, 0x10000, 0, 0}));
  CHECK(rig.sent[1] == Dwords({0x20007000, 0x100000, 0x80000002, 8, 0x10000, 0, 0}));
  CHECK(rig.sent[2] == Dwords({0x20007000, 1, 0x80000002, 9, 0x10000, 0, 0}));
  CHECK(rig.tlb.pending() == 1);
  // The done events of the first two carry the invalid seqno.
  rig.done(0x7001, {0x100000});
  rig.done(0x7001, {0x100000});
  CHECK(rig.listener.done.empty() && rig.tlb.bad_events() == 0);
  // Nothing registered while one is in flight: a GuC-view GGTT invalidation carries the seqno.
  rig.sent.clear();
  CHECK(rig.tlb.invalidate_range_contexts(2, ArrayView<const uint32_t>(), 0, 0x1000) == UcTlbStatus::Ok);
  CHECK(rig.sent.size() == 1 && rig.sent[0] == Dwords({0x20007000, 2, 0x80000003}));
  rig.done(0x7001, {2});
  CHECK(rig.listener.done.size() == 2);
  // Nothing registered and nothing in flight: cancelled at once.
  rig.sent.clear();
  CHECK(rig.tlb.invalidate_range_contexts(3, ArrayView<const uint32_t>(), 0, 0x1000) == UcTlbStatus::Cancelled);
  CHECK(rig.sent.empty() && rig.listener.done.back() == std::make_pair(uint64_t{3}, true));
  // Eight contexts: one full invalidation.
  const uint32_t eight[8] = {1, 2, 3, 4, 5, 6, 7, 8};
  CHECK(rig.tlb.invalidate_range_contexts(4, ArrayView<const uint32_t>(eight, 8), 0, 0x1000) == UcTlbStatus::Ok);
  CHECK(rig.sent.size() == 1 && rig.sent[0] == Dwords({0x20007000, 3, 0x80000000}));
}

void test_reclaim() {
  UcTlbFeatures assist;
  assist.page_reclaim_assist = true;
  {
    Rig rig(UcVersion{1, 14, 0, 0}, assist);
    CHECK(rig.tlb.reclaim_supported());
    CHECK(rig.tlb.invalidate_range_reclaim(9, 0x33, 0x200000, 0x201000, 0x1234567000ull) == UcTlbStatus::Ok);
    CHECK(rig.sent.size() == 2);
    CHECK(rig.sent[0] == Dwords({0x20007000, 0x100000, 0x00000001, 0x33, 0x200000, 0, 0}));
    CHECK(rig.sent[1] == Dwords({0x20007003, 1, 0x34567000, 0x12}));
    rig.done(0x7001, {0x100000});
    CHECK(rig.listener.done.empty());
    rig.done(0x7004, {1});
    CHECK(rig.listener.done.size() == 1 && rig.listener.done[0].first == 9);
  }
  {
    Rig rig(UcVersion{1, 13, 9, 0}, assist);   // too old for page reclamation
    CHECK(!rig.tlb.reclaim_supported());
    CHECK(rig.tlb.invalidate_range_reclaim(9, 0x33, 0x200000, 0x201000, 0x1234567000ull) == UcTlbStatus::Ok);
    CHECK(rig.sent.size() == 1 && rig.sent[0] == Dwords({0x20007000, 1, 0x80000001, 0x33, 0x200000, 0, 0}));
  }
}

void test_limits() {
  Rig rig;
  for (uint32_t i = 0; i < UcTlbInvalidator::kMaxPending; ++i) CHECK(rig.tlb.invalidate_all(i) == UcTlbStatus::Ok);
  const uint64_t before = rig.time.now_us();
  CHECK(rig.tlb.invalidate_all(999) == UcTlbStatus::TooManyPending);
  CHECK(rig.time.now_us() - before >= 1'000'000);
  // A done arriving while the sender waits lets it through.
  rig.model.post_later(5'000, FakeIntelUcCtGuc::event(0x7001, {1}));
  CHECK(rig.tlb.invalidate_all(1000) == UcTlbStatus::Ok);
  CHECK(rig.tlb.pending() == UcTlbInvalidator::kMaxPending && rig.listener.done.size() == 1);
  // The channel down.
  CHECK(rig.ct.disable(true) == UcCtStatus::Ok);
  CHECK(rig.tlb.invalidate_ggtt(5, true) == UcTlbStatus::Transport);
}

void test_page_fault_decode() {
  // level 5, source 0xAB, TRVA, instance 0x2A, class 6, pdata 0x5A3 (low 3, high 0x5A), ASID 0x12345, write, fault type 2, VF 0x21,
  // prefetch, address 0xFEDCBA987654_3000.
  const uint32_t d[4] = {5u | 0xABu << 3 | 1u << 18 | 0x2Au << 19 | 6u << 25 | 3u << 28, 0x5Au | 0x12345u << 12,
                         1u | 2u << 2 | 0x21u << 4 | 1u << 11 | 0x76543000u, 0xFEDCBA98u};
  UcPageFault f;
  CHECK(uc_decode_page_fault(ArrayView<const uint32_t>(d, 4), &f));
  CHECK(f.level == 5 && f.source_id == 0xAB && f.trva && f.engine_instance == 0x2A && f.engine_class == 6 && f.pdata == 0x5A3 && f.asid == 0x12345 &&
        f.access == UcFaultAccess::Write && f.fault_type == 2 && f.vf_id == 0x21 && f.prefetch && f.address == 0xFEDCBA9876543000ull);
  CHECK(uc_page_fault_must_nack(platform(UcPlatformId::LunarLake, 2004), f) && !uc_page_fault_must_nack(platform(UcPlatformId::Dg2, 1255), f));
  // Truncation.
  for (uint32_t n = 0; n < 4; ++n) CHECK(!uc_decode_page_fault(ArrayView<const uint32_t>(d, n), &f));
  const uint32_t five[5] = {0, 0, 0, 0, 0};
  CHECK(!uc_decode_page_fault(ArrayView<const uint32_t>(five, 5), &f));
  // Every single-bit flip decodes, and changes the decoded fault unless it is a reserved bit.
  UcPageFault base;
  CHECK(uc_decode_page_fault(ArrayView<const uint32_t>(d, 4), &base));
  uint32_t changed = 0;
  for (uint32_t bit = 0; bit < 128; ++bit) {
    uint32_t flipped[4] = {d[0], d[1], d[2], d[3]};
    flipped[bit / 32] ^= 1u << (bit % 32);
    UcPageFault g;
    CHECK(uc_decode_page_fault(ArrayView<const uint32_t>(flipped, 4), &g));
    const bool same = g.level == base.level && g.source_id == base.source_id && g.trva == base.trva && g.engine_instance == base.engine_instance &&
                      g.engine_class == base.engine_class && g.pdata == base.pdata && g.asid == base.asid && g.access == base.access &&
                      g.fault_type == base.fault_type && g.vf_id == base.vf_id && g.prefetch == base.prefetch && g.address == base.address;
    changed += !same;
  }
  CHECK(changed == 128 - 7 - 1);   // reserved: dw0 bits 17:11 and dw2 bit 10

  // Replies.
  uint32_t reply[3];
  uc_encode_page_fault_reply(f, false, reply);
  CHECK(reply[0] == 0x20006003 && reply[1] == (1u | 1u << 10 | 0x12345u << 12) && reply[2] == (0x21u | 0x2Au << 7 | 6u << 13 | 0x5A3u << 16));
  uc_encode_page_fault_reply(f, true, reply);
  CHECK(reply[1] == (1u | 2u | 1u << 10 | 0x12345u << 12) && reply[2] == (0x21u | 1u << 6 | 0x2Au << 7 | 6u << 13 | 0x5A3u << 16));
}

void test_reply_batching() {
  Rig rig;
  UcPageFault f;
  f.asid = 1;
  UcPageFaultReplier replier(rig.ct);
  for (uint32_t i = 0; i < 15; ++i) {
    f.pdata = static_cast<uint16_t>(i);
    CHECK(replier.add(f, false) == UcCtStatus::Ok);
  }
  CHECK(rig.doorbells == 0 && replier.waiting() == 15);
  f.pdata = 15;
  CHECK(replier.add(f, false) == UcCtStatus::Ok);
  CHECK(rig.doorbells == 1 && rig.sent.size() == 16 && replier.waiting() == 0);
  for (uint32_t i = 0; i < 16; ++i) CHECK(rig.sent[i].size() == 3 && rig.sent[i][0] == 0x20006003 && rig.sent[i][2] >> 16 == i);
  CHECK(replier.flush() == UcCtStatus::Ok && rig.doorbells == 1);   // nothing waiting: no doorbell
  CHECK(replier.add(f, true) == UcCtStatus::Ok && replier.add(f, false) == UcCtStatus::Ok && replier.flush() == UcCtStatus::Ok);
  CHECK(rig.doorbells == 2 && rig.sent.size() == 18);
  // Batches that are not well formed send nothing.
  const uint32_t ok[3] = {0x20006003, 0, 0}, request[3] = {0x00006003, 0, 0};
  const uint8_t three[1] = {3}, zero[1] = {0}, four[1] = {4}, two[1] = {2};
  CHECK(rig.ct.send_fast_batch(ArrayView<const uint32_t>(request, 3), ArrayView<const uint8_t>(three, 1)) == UcCtStatus::BadRequest);
  CHECK(rig.ct.send_fast_batch(ArrayView<const uint32_t>(ok, 3), ArrayView<const uint8_t>(zero, 1)) == UcCtStatus::BadRequest);
  CHECK(rig.ct.send_fast_batch(ArrayView<const uint32_t>(ok, 3), ArrayView<const uint8_t>(four, 1)) == UcCtStatus::BadRequest);
  CHECK(rig.ct.send_fast_batch(ArrayView<const uint32_t>(ok, 3), ArrayView<const uint8_t>(two, 1)) == UcCtStatus::BadRequest);
  std::vector<uint32_t> many;
  std::vector<uint8_t> lengths;
  for (uint32_t i = 0; i < 17; ++i) {
    many.insert(many.end(), {0x20006003, 0, 0});
    lengths.push_back(3);
  }
  CHECK(rig.ct.send_fast_batch(ArrayView<const uint32_t>(many.data(), many.size()), ArrayView<const uint8_t>(lengths.data(), lengths.size())) ==
        UcCtStatus::BadRequest);
  CHECK(rig.doorbells == 2 && rig.sent.size() == 18);
  // A batch that wraps the H2G ring: the wrap's zero fill and the messages all arrive.
  for (uint32_t round = 0; round < 200; ++round) {
    CHECK(rig.ct.send_fast_batch(ArrayView<const uint32_t>(many.data(), 48), ArrayView<const uint8_t>(lengths.data(), 16)) == UcCtStatus::Ok);
  }
  CHECK(rig.sent.size() == 18 + 200 * 16 && rig.ct.counters().wraps > 0);
  CHECK(rig.model.violations().empty());
  // The channel down.
  CHECK(rig.ct.disable(true) == UcCtStatus::Ok);
  CHECK(replier.add(f, false) == UcCtStatus::Ok && replier.flush() == UcCtStatus::NotEnabled && replier.waiting() == 0);
}

void test_access_counters() {
  // Trigger, sub-granularity bits 3 and 31, instance 5, class 2, ASID 0xABCDE, VF 7, 2 MiB granules, range 0x12_3456_0000.
  const uint32_t d[4] = {0u | (1u << 3) << 1, 1u | 5u << 3 | 2u << 9 | 0xABCDEu << 12, 7u | 1u << 8 | 0x34560000u, 0x12};
  UcAccessCounter c;
  CHECK(uc_decode_access_counter(ArrayView<const uint32_t>(d, 4), &c));
  CHECK(c.type == UcAccessCounterType::Trigger && c.sub_granularity == (1u << 3 | 1u << 31) && c.engine_instance == 5 && c.engine_class == 2 &&
        c.asid == 0xABCDE && c.vf_id == 7 && c.granularity_code == 1 && c.granule_bytes == (2u << 20) && c.base == 0x1234560000ull);
  uint64_t address = 0;
  CHECK(uc_access_counter_address(c, &address) && address == 0x1234560000ull + 3 * (64 << 10));
  // Granularities.
  const uint64_t expect[4] = {128ull << 10, 2ull << 20, 16ull << 20, 64ull << 20};
  for (uint32_t code = 0; code < 8; ++code) {
    uint32_t e[4] = {d[0], d[1], (d[2] & ~0x700u) | code << 8, d[3]};
    const bool ok = uc_decode_access_counter(ArrayView<const uint32_t>(e, 4), &c);
    CHECK(ok == (code < 4));
    if (ok) CHECK(c.granule_bytes == expect[code]);
  }
  // Notify descriptors and empty masks are not serviced.
  uint32_t notify[4] = {d[0] | 1, d[1], d[2], d[3]};
  CHECK(uc_decode_access_counter(ArrayView<const uint32_t>(notify, 4), &c) && c.type == UcAccessCounterType::Notify && !uc_access_counter_address(c, &address));
  uint32_t empty[4] = {0, d[1] & ~1u, d[2], d[3]};
  CHECK(uc_decode_access_counter(ArrayView<const uint32_t>(empty, 4), &c) && !uc_access_counter_address(c, &address));
  // The high sub-granularity bit alone.
  uint32_t high[4] = {0, d[1], d[2], d[3]};
  CHECK(uc_decode_access_counter(ArrayView<const uint32_t>(high, 4), &c) && uc_access_counter_address(c, &address) &&
        address == 0x1234560000ull + 31 * (64 << 10));
  for (uint32_t n = 0; n < 4; ++n) CHECK(!uc_decode_access_counter(ArrayView<const uint32_t>(d, n), &c));
  // Bit flips: every flip decodes unless it makes the granularity code 4..7.
  for (uint32_t bit = 0; bit < 128; ++bit) {
    uint32_t flipped[4] = {d[0], d[1], d[2], d[3]};
    flipped[bit / 32] ^= 1u << (bit % 32);
    const bool ok = uc_decode_access_counter(ArrayView<const uint32_t>(flipped, 4), &c);
    CHECK(ok == (bit != 64 + 10));
  }
}

}  // namespace

int main() {
  test_mmio();
  test_normalize();
  test_requests();
  test_contexts();
  test_reclaim();
  test_limits();
  test_page_fault_decode();
  test_reply_batching();
  test_access_counters();
  if (g_failed) {
    printf("IntelUcMemoryTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelUcMemoryTest: all passed\n");
  return 0;
}
