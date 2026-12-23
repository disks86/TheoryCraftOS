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

// Host test of the amdgpu core's MES (AmdgpuCore.md 10.9 with Navi3x.md 10.2 and Navi4x.md 10.4, frames of AmdgpuCore.Mes.md): the
// generation and version gates at every threshold, time-outs, pipe routing, the SET_HW_RESOURCES helpers, cooperative mode, the frame
// encoder (64-bit members at 4-byte offsets, bit fields, arrays, byte and half-word members, refusals), every command against a model
// MES (tests/FakeAmdCoreMes.hpp) with the field offsets checked against the document's tables, the fence frame after each command, the
// v11 and v12 failure reports, time-outs (normal, VF, emulation, no sleeping), a full ring, no write-back slot, a busy pipe, a ring that is
// not ready, and several threads sending at once.
#include <stdio.h>
#include <functional>
#include <memory>
#include <thread>
#include <vector>
#include "FakeAmdCoreMes.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreMes.hpp"
#include "RegisterModel.hpp"

using namespace hardware::amd_core;
using amdcoretest::FakeAmdCoreMes;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kWbGpu = 0x100000, kRingGpu = 0x200000;
constexpr uint32_t kDoorbellSlot = 0x16;   // the scheduler pipe's 64-bit doorbell 0x00B as a 32-bit slot index
constexpr uint32_t kRingWords = 1024;

IpVersion v(uint8_t major, uint8_t minor, uint8_t rev = 0) { return IpVersion{major, minor, rev, 0, 0}; }
constexpr uint32_t word(uint32_t api, uint32_t fw) { return api << 12 | fw; }

struct Bench {
  drivertest::RegisterModel bar{"mmio", 0x40000 * 4};
  drivertest::RegisterModel doorbells{"doorbell", 0x1000};
  drivertest::FakeDriverTime time;
  AmdCoreMmio mmio{bar, time};
  std::vector<uint32_t> wb_memory = std::vector<uint32_t>(AmdCoreWriteback::kWords, 0);
  std::vector<uint32_t> ring_memory = std::vector<uint32_t>(kRingWords, 0);
  AmdCoreWriteback wb{ArrayView<uint32_t>(wb_memory.data(), wb_memory.size()), kWbGpu};
  FakeAmdCoreMes fake;
  std::unique_ptr<AmdCoreRing> ring;
  std::unique_ptr<AmdCoreFences> fences;
  std::unique_ptr<AmdCoreMes> mes;
  std::function<void()> inside_doorbell;

  Bench(MesGeneration generation, uint32_t version, bool sriov = false, bool emulation = false)
      : fake(bar, generation != MesGeneration::kMes11) {
    RingConfig c;
    c.type = RingType::kMes;
    c.wptr_64 = true;
    c.use_doorbell = true;
    c.doorbell_slot = kDoorbellSlot;
    c.doorbell_64 = true;
    ring = std::make_unique<AmdCoreRing>(c, ArrayView<uint32_t>(ring_memory.data(), ring_memory.size()), kRingGpu, wb, mmio, &doorbells);
    CHECK(ring->init() == RingError::kNone);
    fences = std::make_unique<AmdCoreFences>(wb, ring->fence_slot(), ring_defaults(RingType::kMes).hw_submissions, time);
    AmdCoreMes::Config config;
    config.generation = generation;
    config.version_word = version;
    config.sriov = sriov;
    config.emulation = emulation;
    mes = std::make_unique<AmdCoreMes>(*ring, *fences, config);
    fake.map(kWbGpu, wb_memory.data(), wb_memory.size());
    fake.map(kRingGpu, ring_memory.data(), ring_memory.size());
    fake.attach_ring(kRingGpu, kRingWords, ring->slot_address(ring->rptr_slot()));
    doorbells.define(kDoorbellSlot * 4).width(8).on_write([this](uint64_t value) {
      if (inside_doorbell) inside_doorbell();
      fake.doorbell(value);
    });
  }
  FakeAmdCoreMes::Frame empty{0, std::vector<uint32_t>(64, 0)};
  const FakeAmdCoreMes::Frame& last_command() const {
    if (fake.frames.size() < 2) {
      printf("FAILED: no command frame yet\n");
      ++g_failed;
      return empty;
    }
    return fake.frames[fake.frames.size() - 2];
  }
  const FakeAmdCoreMes::Frame& last_fence() const { return fake.frames.empty() ? empty : fake.frames.back(); }
};

void test_gates() {
  CHECK(mes_generation(v(11, 0, 3)).value() == MesGeneration::kMes11 && mes_generation(v(11, 5, 1)).value() == MesGeneration::kMes11);
  CHECK(mes_generation(v(12, 0, 1)).value() == MesGeneration::kMes12 && mes_generation(v(12, 1, 0)).value() == MesGeneration::kMes12_1);
  CHECK(!mes_generation(v(10, 3, 0)).has_value() && !mes_generation(v(13, 0, 0)).has_value() && !mes_generation(v(12, 2, 0)).has_value());
  CHECK(&mes_layout(MesGeneration::kMes11) == &mes::kMesLayoutV11 && &mes_layout(MesGeneration::kMes12_1) == &mes::kMesLayoutV12);

  const auto f11 = [](uint32_t fw, uint32_t api = 1) { return mes_features(MesGeneration::kMes11, word(api, fw)); };
  CHECK(!f11(0x46).map_legacy_queues && f11(0x47).map_legacy_queues);
  CHECK(!f11(0x51).set_hw_resources_1 && f11(0x52).set_hw_resources_1);
  CHECK(!f11(0x5F).remove_queue_after_reset && f11(0x60).remove_queue_after_reset);
  CHECK(!f11(0x62).suspend_resume_all && f11(0x63).suspend_resume_all && !f11(0x62).change_config && f11(0x63).change_config);
  CHECK(!f11(0x6F).notify_work_on_unmapped && f11(0x70).notify_work_on_unmapped);
  CHECK(!f11(0x8B).queue_reset && f11(0x8C).queue_reset);
  CHECK(!f11(0x80, 1).wptr_mc_address && f11(0x80, 2).wptr_mc_address);
  CHECK(!f11(0x80, 13).debugger_trap_flag && f11(0x80, 14).debugger_trap_flag);
  CHECK(!f11(0xFFF, 0xFFF).invalidate_tlbs && !f11(0xFFF).suspend_sdma_with_all);

  const auto f12 = [](uint32_t fw) { return mes_features(MesGeneration::kMes12, word(1, fw)); };
  CHECK(!f12(0x4A).set_hw_resources_1 && f12(0x4B).set_hw_resources_1);
  CHECK(!f12(0x59).remove_queue_after_reset && f12(0x5A).remove_queue_after_reset);
  CHECK(!f12(0x8C).queue_reset && f12(0x8D).queue_reset);
  CHECK(f12(0).suspend_resume_all && f12(0).map_legacy_queues && f12(0).invalidate_tlbs && f12(0).wptr_mc_address && !f12(0xFFF).suspend_sdma_with_all);

  const auto f121 = [](uint32_t fw) { return mes_features(MesGeneration::kMes12_1, word(1, fw)); };
  CHECK(f121(0).set_hw_resources_1);
  CHECK(!f121(0x7A).queue_reset && f121(0x7B).queue_reset);
  CHECK(!f121(0x70).suspend_sdma_with_all && f121(0x71).suspend_sdma_with_all);

  CHECK(mes_command_timeout_us(false, false) == 2'100'000 && mes_command_timeout_us(true, false) == 9'000'000);
  CHECK(mes_command_timeout_us(false, true) == 210'000'000 && mes_command_timeout_us(true, true) == 900'000'000);

  CHECK(mes_pipe_for(MesCommand::kMisc, false) == MesPipe::kScheduler && mes_pipe_for(MesCommand::kInvalidateTlbs, false) == MesPipe::kScheduler);
  CHECK(mes_pipe_for(MesCommand::kMisc, true) == MesPipe::kKiq && mes_pipe_for(MesCommand::kInvalidateTlbs, true) == MesPipe::kKiq);
  CHECK(mes_pipe_for(MesCommand::kMapMesQueue, true) == MesPipe::kKiq && mes_pipe_for(MesCommand::kSetShaderDebugger, true) == MesPipe::kScheduler);
  CHECK(mes_pipe_for(MesCommand::kAddQueue, true) == MesPipe::kScheduler && mes_pipe_for(MesCommand::kSetHwResources, true) == MesPipe::kScheduler);

  CHECK(mes_hqd_mask(8, 4, 4).value() == 0xFE && mes_hqd_mask(8, 2, 4).value() == 0xFE && mes_hqd_mask(8, 5, 4).value() == 0xFC);
  CHECK(mes_hqd_mask(8, 0, 4).value() == 0xFF && mes_hqd_mask(2, 2, 1).value() == 0 && mes_hqd_mask(32, 1, 1).value() == 0xFFFFFFFEu);
  CHECK(mes_hqd_mask(8, 100, 1).value() == 0);
  CHECK(!mes_hqd_mask(8, 4, 0).has_value() && !mes_hqd_mask(33, 1, 1).has_value() && !mes_hqd_mask(0, 1, 1).has_value());
  CHECK(mes_aggregated_doorbell(0x100, 0) == 0x100 && mes_aggregated_doorbell(0x100, 4) == 0x108);
  CHECK(mes_oversubscription_timer(MesGeneration::kMes11, true, 0) == 50 && mes_oversubscription_timer(MesGeneration::kMes11, false, 0xFFF) == 0);
  CHECK(mes_oversubscription_timer(MesGeneration::kMes12, false, 0x8A) == 0 && mes_oversubscription_timer(MesGeneration::kMes12, false, 0x8B) == 50);

  CHECK(!mes_sends_hw_resources_1(MesGeneration::kMes11, MesPipe::kScheduler, 0x51, false));
  CHECK(mes_sends_hw_resources_1(MesGeneration::kMes11, MesPipe::kScheduler, 0x52, false));
  CHECK(!mes_sends_hw_resources_1(MesGeneration::kMes11, MesPipe::kKiq, 0xFFF, true));
  CHECK(!mes_sends_hw_resources_1(MesGeneration::kMes12, MesPipe::kScheduler, 0x4A, true));
  CHECK(mes_sends_hw_resources_1(MesGeneration::kMes12, MesPipe::kScheduler, 0x4B, false));
  CHECK(mes_sends_hw_resources_1(MesGeneration::kMes12, MesPipe::kKiq, 0, true) && !mes_sends_hw_resources_1(MesGeneration::kMes12, MesPipe::kKiq, 0xFFF, false));
  CHECK(mes_sends_hw_resources_1(MesGeneration::kMes12_1, MesPipe::kKiq, 0, false) && mes_sends_hw_resources_1(MesGeneration::kMes12_1, MesPipe::kScheduler, 0, false));

  CHECK(mes_cooperative_mode(MesGeneration::kMes12_1, 8, XccPartition::kSpx) && mes_cooperative_mode(MesGeneration::kMes12_1, 8, XccPartition::kQpx));
  CHECK(!mes_cooperative_mode(MesGeneration::kMes12_1, 8, XccPartition::kCpx) && !mes_cooperative_mode(MesGeneration::kMes12_1, 1, XccPartition::kSpx));
  CHECK(!mes_cooperative_mode(MesGeneration::kMes12, 8, XccPartition::kSpx) && !mes_cooperative_mode(MesGeneration::kMes12_1, 8, XccPartition::kTpx));
  CHECK(mes_master_xcc(XccPartition::kSpx, 7, 8).value() == 0);
  CHECK(mes_master_xcc(XccPartition::kDpx, 3, 8).value() == 0 && mes_master_xcc(XccPartition::kDpx, 5, 8).value() == 4);
  CHECK(mes_master_xcc(XccPartition::kQpx, 3, 8).value() == 2 && mes_master_xcc(XccPartition::kQpx, 7, 8).value() == 6);
  CHECK(!mes_master_xcc(XccPartition::kQpx, 8, 8).has_value() && !mes_master_xcc(XccPartition::kQpx, 1, 6).has_value());
  CHECK(!mes_master_xcc(XccPartition::kCpx, 0, 8).has_value() && !mes_master_xcc(XccPartition::kTpx, 0, 6).has_value());

  CHECK(mes_mqd_buffer_bytes(0).value() == 4096 && mes_mqd_buffer_bytes(4064).value() == 4096 && mes_mqd_buffer_bytes(4065).value() == 8192);
  CHECK(mes_mqd_buffer_bytes(2048).value() == 4096 && !mes_mqd_buffer_bytes(0xFFFFFFF0u).has_value());

  const mes::MesLayout& l = mes::kMesLayoutV11;
  CHECK(mes_priority_of_user_queue(l, 0) == l.priority_normal && mes_priority_of_user_queue(l, 1) == l.priority_low);
  CHECK(mes_priority_of_user_queue(l, 2) == l.priority_medium && mes_priority_of_user_queue(l, 3) == l.priority_high);
  CHECK(mes_priority_of_user_queue(l, 4 | 3) == l.priority_high);

  const MesError e = decode_mes_error(0x81020E05u);
  CHECK(e.reported && e.detail == 5 && e.opcode == 0x0E && e.misc_opcode == 2 && e.category == 1);
  CHECK(!decode_mes_error(0).reported);
}

void test_frame() {
  AmdCoreMesFrame f(mes::kMesLayoutV11);
  CHECK(!f.ok());   // not begun
  f.begin(2);
  CHECK(f.ok() && f.words()[0] == (1u | 2u << 4 | 64u << 12) && f.opcode() == 2);
  const auto& A = mes::kMesLayoutV11.add_queue;
  f.put(A.mqd_addr, 0x1122334455667788ull);                  // 0x04C: 4-byte aligned 64-bit member
  CHECK(f.words()[0x4C / 4] == 0x55667788u && f.words()[0x50 / 4] == 0x11223344u);
  f.put(A.trap_handler_addr, 0xAABBCCDD00112233ull);         // 0x084
  CHECK(f.words()[0x84 / 4] == 0x00112233u && f.words()[0x88 / 4] == 0xAABBCCDDu);
  f.put_flag(A.trap_en, true);                               // 0x090 bit 10
  f.put_flag(A.map_legacy_kq, true);                         // bit 13
  CHECK(f.words()[0x90 / 4] == (1u << 10 | 1u << 13));
  f.put_flag(A.trap_en, false);
  CHECK(f.words()[0x90 / 4] == 1u << 13 && f.get(A.map_legacy_kq) == 1 && f.get(A.mqd_addr) == 0x1122334455667788ull);
  CHECK(f.ok());
  f.put(A.trap_en, 2);                                       // wider than the 1-bit field
  CHECK(!f.ok());

  AmdCoreMesFrame h(mes::kMesLayoutV11);
  h.begin(0);
  const auto& H = mes::kMesLayoutV11.set_hw_resources;
  h.put(H.compute_hqd_mask, 0xFC, 7);                        // 0x014 + 7 * 4
  CHECK(h.ok() && h.words()[0x30 / 4] == 0xFC && h.get(H.compute_hqd_mask, 7) == 0xFC);
  h.put(H.compute_hqd_mask, 1, 8);                           // beyond the array
  CHECK(!h.ok());

  AmdCoreMesFrame g(mes::kMesLayoutV11);
  g.begin(0);
  g.put(H.vmid_mask_gfxhub, 0x1'0000'0000ull);               // 33 bits into a 32-bit member
  CHECK(!g.ok());
  g.begin(0);
  CHECK(g.ok() && g.words()[2] == 0);                        // begin() starts over
  g.put(mes::kMesLayoutV11.inv_tlbs.flush_type, 1);          // API v11 has no INV_TLBS
  CHECK(!g.ok());
  g.begin(0);
  g.put_optional(H.unmapped_doorbell_handling, 0);           // absent in v11: 0 is fine
  CHECK(g.ok());
  g.put_optional(H.unmapped_doorbell_handling, 2);
  CHECK(!g.ok());
  g.begin(0x100);                                            // not an 8-bit opcode
  CHECK(!g.ok());

  AmdCoreMesFrame t(mes::kMesLayoutV12);
  t.begin(20);
  const auto& T = mes::kMesLayoutV12.inv_tlbs;
  t.put(T.inv_sel, 0);
  t.put(T.flush_type, 2);                                    // byte 0x19
  t.put(T.inv_sel_id, 0x1234);                               // half-word 0x1A
  t.put(T.hub_id, 1);                                        // 0x1C
  CHECK(t.ok() && t.words()[0x18 / 4] == (2u << 8 | 0x1234u << 16) && t.words()[0x1C / 4] == 1);
  CHECK(t.get(T.inv_sel_id) == 0x1234 && t.get(T.flush_type) == 2);
  t.put(T.inv_sel_id, 0x10000);                              // a PASID wider than the 16-bit member
  CHECK(!t.ok());
  const auto& U = mes::kMesLayoutV12.set_hw_resources;
  AmdCoreMesFrame u(mes::kMesLayoutV12);
  u.begin(0);
  u.put(U.unmapped_doorbell_handling, 2);                    // bits 20:19 of 0x0D8
  u.put_flag(U.limit_single_process, true);                  // bit 18
  CHECK(u.ok() && u.words()[0xD8 / 4] == (2u << 19 | 1u << 18));
  u.put(U.unmapped_doorbell_handling, 4);                    // three bits into two
  CHECK(!u.ok());
}

MesHwResources sample_resources(bool v12) {
  MesHwResources r;
  r.vmid_mask_mmhub = 0xFF00;
  r.vmid_mask_gfxhub = 0xFF00;
  r.gds_size = 0x1000;
  r.compute_hqd_mask[0] = r.compute_hqd_mask[1] = r.compute_hqd_mask[2] = r.compute_hqd_mask[3] = mes_hqd_mask(8, 4, 4).value();
  r.gfx_hqd_mask[0] = mes_hqd_mask(8, 1, 1).value();
  r.sdma_hqd_mask[0] = r.sdma_hqd_mask[1] = kMesSdmaHqdMask;
  for (uint32_t i = 0; i < 5; ++i) r.aggregated_doorbells[i] = mes_aggregated_doorbell(0x180, i);
  r.scheduler_context_address = 0x8000'1000;
  r.query_status_fence_address = 0x8000'2000;
  for (uint32_t i = 0; i < 5; ++i) {
    r.gc_base[i] = 0x1260 + i;
    r.mmhub_base[i] = 0x1A00 + i;
    r.osssys_base[i] = 0x10A0 + i;
  }
  r.limit_single_process = true;
  r.unmapped_doorbell_handling = v12 ? 2 : 0;
  r.oversubscription_timer = 50;
  return r;
}

void check_fence(Bench& b, uint64_t sequence) {
  const FakeAmdCoreMes::Frame& fence = b.last_fence();
  CHECK(fence.opcode == 11);
  CHECK(fence.qword(0x008) == b.ring->slot_address(b.ring->fence_slot()) && fence.qword(0x010) == sequence);
}

void test_v11_commands() {
  Bench b(MesGeneration::kMes11, word(2, 0x8C));
  const uint32_t used = b.wb.used();

  CHECK(b.mes->set_hw_resources(sample_resources(false)) == MesStatus::kOk);
  CHECK(b.fake.error.empty() && b.fake.frames.size() == 2);
  const FakeAmdCoreMes::Frame& s = b.last_command();
  CHECK(s.opcode == 0 && s.dword(0x004) == 0xFF00 && s.dword(0x008) == 0xFF00 && s.dword(0x00C) == 0x1000 && s.dword(0x010) == 0);
  CHECK(s.dword(0x014) == 0xFE && s.dword(0x020) == 0xFE && s.dword(0x024) == 0 && s.dword(0x034) == 0xFE && s.dword(0x03C) == 0xFC);
  CHECK(s.dword(0x040) == 0xFC && s.dword(0x044) == 0x180 && s.dword(0x054) == 0x188);
  CHECK(s.qword(0x058) == 0x8000'1000 && s.qword(0x060) == 0x8000'2000);
  CHECK(s.dword(0x068) == 0x1260 && s.dword(0x078) == 0x1264 && s.dword(0x07C) == 0 && s.dword(0x088) == 0x1A00 && s.dword(0x0A8) == 0x10A0);
  // disable_reset 0, use_different_vmid_compute 1, disable_mes_log 2, quantum check 6, reg_active_poll 10, limit_single_process 17
  CHECK(s.dword(0x0D8) == (1u << 0 | 1u << 1 | 1u << 2 | 1u << 6 | 1u << 10 | 1u << 17) && s.dword(0x0DC) == 50);
  check_fence(b, 1);
  CHECK(b.wb.used() == used);   // the completion slot came back

  MesHwResources logged = sample_resources(false);
  logged.event_logging = true;
  logged.disable_mes_log = false;
  logged.event_log_address = 0x9000'0000;
  CHECK(b.mes->set_hw_resources(logged) == MesStatus::kOk);
  CHECK((b.last_command().dword(0x0D8) & (1u << 9 | 1u << 2)) == 1u << 9 && b.last_command().qword(0x0E8) == 0x9000'0000);
  MesHwResources bad = sample_resources(false);
  bad.unmapped_doorbell_handling = 2;   // v12 only
  CHECK(b.mes->set_hw_resources(bad) == MesStatus::kBadRequest && b.fake.frames.size() == 4);

  MesHwResources1 r1;
  r1.resource_page = 0x7000'0000;
  CHECK(b.mes->set_hw_resources_1(r1) == MesStatus::kOk);
  const FakeAmdCoreMes::Frame& h = b.last_command();
  CHECK(h.opcode == 19 && h.dword(0x01C) == 1 && h.qword(0x020) == 0 && h.dword(0x028) == 0 && h.qword(0x02C) == 0 && h.qword(0x034) == 0x7000'0000);
  r1.sriov_mes_info = true;
  CHECK(b.mes->set_hw_resources_1(r1) == MesStatus::kOk);
  CHECK(b.last_command().qword(0x020) == 0x7000'1000 && b.last_command().dword(0x028) == 512 * 1024);
  r1.kiq_pipe = true;
  CHECK(b.mes->set_hw_resources_1(r1) == MesStatus::kUnsupported);   // MES 11: scheduler pipe only

  MesUserQueue q;
  q.pasid = 0x8001;
  q.page_table_base = 0x0000'00F0'0012'3001ull;
  q.va_end_pages = (1ull << 36) - 1;
  q.process_context_address = 0x5000'0000;
  q.gang_context_address = 0x5000'1000;
  q.gang_priority = mes_priority_of_user_queue(b.mes->layout(), 3);
  q.doorbell_offset = 0x1234;
  q.mqd_address = 0x6000'0000;
  q.wptr_mc_address = 0x7FFF'0000;
  q.wptr_va = 0x1'0000'0000;
  q.type = MesQueueType::kGfx;
  q.vm_context_cntl = 0x00FF'FED8;
  q.ring_size_dwords = 16384;
  q.trap_handler_address = 0xAA00'0000'1000ull;
  q.tma_address = 0xAA00'0000'2000ull;
  q.trap_enable = true;
  q.aql_queue = true;
  q.context_indices = true;
  q.process_index = 127;
  q.gang_index = 511;
  CHECK(b.mes->add_queue(q) == MesStatus::kOk);
  const FakeAmdCoreMes::Frame& a = b.last_command();
  CHECK(a.opcode == 2 && a.dword(0x004) == 0x8001 && a.qword(0x008) == q.page_table_base && a.qword(0x010) == 0);
  CHECK(a.qword(0x018) == q.va_end_pages && a.qword(0x020) == 100000 && a.qword(0x028) == 0x5000'0000 && a.qword(0x030) == 10000);
  CHECK(a.qword(0x038) == 0x5000'1000 && a.dword(0x040) == 1 && a.dword(0x044) == 3 && a.dword(0x048) == 0x1234);
  CHECK(a.qword(0x04C) == 0x6000'0000 && a.qword(0x054) == 0x7FFF'0000 && a.dword(0x06C) == 0 && a.dword(0x074) == 16384);
  CHECK(a.qword(0x084) == q.trap_handler_address && a.dword(0x08C) == 0x00FF'FED8 && a.dword(0x090) == (1u << 10 | 1u << 11));
  CHECK(a.qword(0x0A4) == q.tma_address && a.dword(0x0B8) == 127 && a.dword(0x0BC) == 511);
  q.gang_index = 512;
  CHECK(b.mes->add_queue(q) == MesStatus::kBadRequest);
  q.gang_index = 0;
  q.process_index = 128;
  CHECK(b.mes->add_queue(q) == MesStatus::kBadRequest);

  MesLegacyQueue k;
  k.pipe = 1;
  k.queue = 2;
  k.doorbell_offset = 0x30;
  k.mqd_address = 0x6100'0000;
  k.wptr_address = 0x7000'0040;
  k.type = MesQueueType::kCompute;
  CHECK(b.mes->map_legacy_queue(k) == MesStatus::kOk);
  const FakeAmdCoreMes::Frame& m = b.last_command();
  CHECK(m.dword(0x0C0) == 1 && m.dword(0x0C4) == 2 && m.dword(0x048) == 0x30 && m.qword(0x04C) == 0x6100'0000);
  CHECK(m.qword(0x054) == 0x7000'0040 && m.dword(0x06C) == 1 && m.dword(0x090) == 1u << 13 && m.dword(0x004) == 0);
  k.scheduler_queue = true;
  CHECK(b.mes->map_legacy_queue(k) == MesStatus::kUnsupported);   // queue type 3 is API v12's

  CHECK(b.mes->remove_queue(0x1234, 0x5000'1000, MesQueueType::kSdma, true, true, 9) == MesStatus::kOk);
  const FakeAmdCoreMes::Frame& rq = b.last_command();
  CHECK(rq.opcode == 3 && rq.dword(0x004) == 0x1234 && rq.qword(0x008) == 0x5000'1000 && rq.dword(0x010) == 1u << 4);
  CHECK(rq.dword(0x038) == 2 && rq.dword(0x044) == 9);
  CHECK(b.mes->unmap_legacy_queue(0, 1, 0x34, MesQueueType::kGfx, false) == MesStatus::kOk);
  CHECK(b.last_command().dword(0x010) == 1u << 3 && b.last_command().dword(0x024) == 0 && b.last_command().dword(0x028) == 1);
  CHECK(b.mes->preempt_legacy_gfx_queue(0, 0, 0x20, 0x7000'0080, 77) == MesStatus::kOk);
  CHECK(b.last_command().dword(0x010) == 1u << 2 && b.last_command().qword(0x02C) == 0x7000'0080 && b.last_command().dword(0x034) == 77);

  CHECK(b.mes->reset_queue(MesQueueType::kCompute, 0x44) == MesStatus::kOk);
  CHECK(b.last_command().opcode == 8 && b.last_command().dword(0x004) == 1 && b.last_command().dword(0x010) == 0x44 && b.last_command().dword(0x01C) == 1);
  MesLegacyGfxReset g;
  g.pipe = 1;
  g.queue = 0;
  g.vmid = 0;
  g.mqd_address = 0x6200'0000;
  g.doorbell_offset = 0x22;
  g.wptr_address = 0x7000'00C0;
  CHECK(b.mes->reset_legacy_gfx_queue(g) == MesStatus::kOk);
  CHECK(b.last_command().dword(0x004) == 1u << 3);
  b.fake.hung_queues[0] = 0x1234;
  b.fake.hung_queues[4] = 0xABCD;
  uint32_t hung[8] = {1, 1, 1, 1, 1, 1, 1, 1};
  CHECK(b.mes->detect_hung_queues(MesQueueType::kCompute, false, hung) == MesStatus::kOk);
  CHECK(hung[0] == 0x1234 && hung[1] == 0 && hung[4] == 0xABCD && b.last_command().dword(0x004) == 1u << 2);
  CHECK(b.mes->detect_hung_queues(MesQueueType::kGfx, true, hung) == MesStatus::kOk && b.last_command().dword(0x004) == 1u << 1);

  CHECK(b.mes->suspend_all(0x7000'0100, 5) == MesStatus::kOk);
  CHECK(b.last_command().opcode == 6 && b.last_command().dword(0x004) == 1 && b.last_command().qword(0x010) == 0x7000'0100 && b.last_command().dword(0x018) == 5);
  CHECK(b.mes->suspend_all(0x7000'0100, 5, true) == MesStatus::kUnsupported);   // GC 12.1 only
  CHECK(b.mes->suspend_gang(0x5000'1000, 0x1234, 0x7000'0100, 6) == MesStatus::kOk);
  CHECK(b.last_command().dword(0x004) == 0 && b.last_command().qword(0x008) == 0x5000'1000);
  CHECK(b.mes->resume_all() == MesStatus::kOk && b.last_command().opcode == 7 && b.last_command().dword(0x004) == 1);
  CHECK(b.mes->resume_gang(0x5000'1000, 0x1234) == MesStatus::kOk && b.last_command().qword(0x008) == 0x5000'1000);

  CHECK(b.mes->write_register(0x2040, 0xDEADBEEF) == MesStatus::kOk);
  CHECK(b.last_command().opcode == 14 && b.last_command().dword(0x004) == 0 && b.bar.peek(0x2040 * 4) == 0xDEADBEEF);
  b.bar.poke(0x3000 * 4, 0x55AA);
  uint32_t value = 0;
  CHECK(b.mes->read_register(0x3000, &value) == MesStatus::kOk && value == 0x55AA && b.last_command().dword(0x004) == 3);
  CHECK(b.mes->wait_register(0x3000, 0xAA, 0xFF) == MesStatus::kOk && b.last_command().dword(0x018) == 0);
  CHECK(b.mes->wait_register(0x3000, 0xAB, 0xFF) == MesStatus::kFailed);       // the model fails a wait that does not hold
  CHECK(!b.mes->last_error().reported);                                          // v11 reports no error word
  // 9.7 through the MES: REQ written, ACK awaited (the model's ACK already shows the VMID's bit).
  RingVmFlush flush;
  flush.req_reg = 0x1A40;
  flush.ack_reg = 0x1A52;
  flush.vmid = 3;
  flush.request = 0x0001'0008;
  b.bar.poke(0x1A52 * 4, 1u << 3);
  CHECK(b.mes->flush_vmid(flush) == MesStatus::kOk);
  const FakeAmdCoreMes::Frame& w = b.last_command();
  CHECK(w.dword(0x018) == 1 && w.dword(0x01C) == 0x0001'0008 && w.dword(0x020) == 1u << 3 && w.dword(0x024) == 0x1A40 && w.dword(0x028) == 0x1A52);
  CHECK(b.bar.peek(0x1A40 * 4) == 0x0001'0008);
  b.bar.poke(0x1A52 * 4, 0);
  CHECK(b.mes->flush_vmid(flush) == MesStatus::kFailed);
  flush.vmid = 16;
  CHECK(b.mes->flush_vmid(flush) == MesStatus::kBadRequest);

  CHECK(b.mes->change_config_limit_single_process(true) == MesStatus::kOk);
  CHECK(b.last_command().dword(0x004) == 8 && b.last_command().dword(0x018) == 0 && b.last_command().dword(0x01C) == 1);
  CHECK(b.mes->notify_work_on_unmapped_queue() == MesStatus::kOk && b.last_command().dword(0x004) == 6);
  MesShaderDebugger d;
  d.process_context_address = 0x5000'0000;
  d.single_memop = true;
  d.spi_gdbg_per_vmid_cntl = 0x11;
  d.tcp_watch_cntl[3] = 0x44;
  CHECK(b.mes->set_shader_debugger(d) == MesStatus::kOk);
  CHECK(b.last_command().dword(0x004) == 5 && b.last_command().qword(0x018) == 0x5000'0000 && b.last_command().dword(0x020) == 1);
  CHECK(b.last_command().dword(0x024) == 0x11 && b.last_command().dword(0x034) == 0x44);
  d.trap_enable = true;
  CHECK(b.mes->set_shader_debugger(d) == MesStatus::kUnsupported);   // API version 2 < 14
  CHECK(b.mes->update_root_page_table(0xF0'0012'3001ull, 0x5000'0000) == MesStatus::kOk);
  CHECK(b.last_command().opcode == 15 && b.last_command().qword(0x004) == 0xF0'0012'3001ull && b.last_command().qword(0x00C) == 0x5000'0000);
  CHECK(b.mes->invalidate_tlbs(0x8001, 0, MesHub::kGfx) == MesStatus::kUnsupported);

  uint32_t processes = 0, gangs = 0, healthy = 0;
  CHECK(b.mes->query_context_array_sizes(&processes, &gangs) == MesStatus::kOk && processes == 128 && gangs == 512);
  CHECK(b.last_command().dword(0x004) == 0);
  CHECK(b.mes->query_healthy(&healthy) == MesStatus::kOk && healthy == 1 && b.last_command().dword(0x004) == 1);
  CHECK(b.mes->query_status() == MesStatus::kOk);
  CHECK(b.mes->query_context_array_sizes(nullptr, &gangs) == MesStatus::kBadRequest);
  CHECK(b.fake.error.empty() && b.wb.used() == used);

  // Older firmware: the gated commands are refused before anything reaches the ring.
  Bench old(MesGeneration::kMes11, word(1, 0x46));
  const size_t before = old.fake.frames.size();
  CHECK(old.mes->map_legacy_queue(k) == MesStatus::kUnsupported && old.mes->reset_queue(MesQueueType::kGfx, 1) == MesStatus::kUnsupported);
  CHECK(old.mes->suspend_all(0, 0) == MesStatus::kUnsupported && old.mes->resume_all() == MesStatus::kUnsupported);
  CHECK(old.mes->change_config_limit_single_process(true) == MesStatus::kUnsupported);
  CHECK(old.mes->notify_work_on_unmapped_queue() == MesStatus::kUnsupported && old.mes->set_hw_resources_1(MesHwResources1{}) == MesStatus::kUnsupported);
  CHECK(old.mes->detect_hung_queues(MesQueueType::kGfx, false, hung) == MesStatus::kUnsupported && old.fake.frames.size() == before);
  q.process_index = 0;
  CHECK(old.mes->add_queue(q) == MesStatus::kOk && old.last_command().qword(0x054) == 0x1'0000'0000);   // API 1: the virtual address
  CHECK(old.mes->remove_queue(1, 2, MesQueueType::kGfx, true) == MesStatus::kOk && old.last_command().dword(0x010) == 0);   // no after-reset bit
  old.mes->set_version_word(word(14, 0x8C));
  CHECK(old.mes->features().queue_reset && old.mes->set_shader_debugger(d) == MesStatus::kOk && old.last_command().dword(0x038) == 1);
}

void test_v12_commands() {
  Bench b(MesGeneration::kMes12, word(0x40, 0x8D));
  CHECK(b.mes->set_hw_resources(sample_resources(true)) == MesStatus::kOk);
  CHECK(b.last_command().dword(0x0D8) == (1u << 0 | 1u << 1 | 1u << 2 | 1u << 6 | 1u << 10 | 1u << 18 | 2u << 19));
  MesHwResources1 r1;
  r1.resource_page = 0x7000'0000;
  CHECK(b.mes->set_hw_resources_1(r1) == MesStatus::kOk);
  const FakeAmdCoreMes::Frame& h = b.last_command();
  CHECK(h.qword(0x008) != 0 && h.dword(0x020) == 0 && h.qword(0x028) == 0 && h.dword(0x030) == 0 && h.dword(0x034) == 10);
  CHECK(h.qword(0x038) == 0 && h.qword(0x040) == 0x7000'0000);
  r1.kiq_pipe = true;   // the unified MES's KIQ pipe
  CHECK(b.mes->set_hw_resources_1(r1) == MesStatus::kOk);

  CHECK(b.mes->invalidate_tlbs(0x8001, 2, MesHub::kMm) == MesStatus::kOk);
  const FakeAmdCoreMes::Frame& t = b.last_command();
  CHECK(t.opcode == 20 && t.dword(0x018) == (2u << 8 | 0x8001u << 16) && t.dword(0x01C) == 1);
  CHECK(b.mes->invalidate_tlbs(0x10000, 0, MesHub::kGfx) == MesStatus::kBadRequest);   // PASIDs are 16 bits
  CHECK(b.mes->invalidate_tlbs(1, 3, MesHub::kGfx) == MesStatus::kBadRequest);

  MesLegacyQueue k;
  k.scheduler_queue = true;
  k.pipe = 0;
  k.doorbell_offset = 0x0B * 2;
  CHECK(b.mes->map_legacy_queue(k) == MesStatus::kOk && b.last_command().dword(0x070) == 3 && b.last_command().dword(0x094) == 1u << 13);
  uint32_t value = 0;
  b.bar.poke(0x3000 * 4, 0x77);
  CHECK(b.mes->read_register(0x3000, &value) == MesStatus::kOk && value == 0x77);   // buffer_addr at 0x020 in v12

  // A failed command: the low word stays 0, the high word carries the error.
  b.fake.fail_opcodes.insert(2);
  MesUserQueue q;
  q.type = MesQueueType::kSdma;
  uint64_t completion = 1;
  AmdCoreMesFrame f(b.mes->layout());
  f.begin(b.mes->layout().op_add_queue);
  f.put(b.mes->layout().add_queue.queue_type, 2);
  CHECK(b.mes->submit(f, b.mes->layout().add_queue.status_addr, b.mes->layout().add_queue.status_value, true, &completion) == MesStatus::kFailed);
  CHECK(static_cast<uint32_t>(completion) == 0 && (completion >> 63) == 1);
  CHECK(b.mes->add_queue(q) == MesStatus::kFailed);
  const MesError e = b.mes->last_error();
  CHECK(e.reported && e.opcode == 2 && e.category == 1 && e.detail == 5);
  b.fake.fail_opcodes = {14};
  CHECK(b.mes->write_register(1, 2) == MesStatus::kFailed && b.mes->last_error().opcode == 14 && b.mes->last_error().misc_opcode == 0);
  // A frame built for the other API is refused.
  AmdCoreMesFrame other(mes::kMesLayoutV11);
  other.begin(11);
  CHECK(b.mes->submit(other, mes::kMesLayoutV11.query_mes_status.status_addr, mes::kMesLayoutV11.query_mes_status.status_value) ==
        MesStatus::kBadRequest);
  CHECK(b.fake.error.empty());

  // GC 12.1: cooperative fields, 10 s KIQ unmap time-out, no cleaner fence; on the KIQ pipe cooperative only from firmware 0x74.
  Bench c(MesGeneration::kMes12_1, word(0x40, 0x7B));
  MesHwResources1 co;
  co.resource_page = 0x7000'0000;
  co.cooperative = true;
  co.coop_shared_address = 0x9100'0000;
  CHECK(c.mes->set_hw_resources_1(co) == MesStatus::kOk);
  CHECK(c.last_command().dword(0x020) == 2 && c.last_command().dword(0x034) == 100 && c.last_command().qword(0x038) == 0x9100'0000);
  CHECK(c.last_command().qword(0x040) == 0);
  co.kiq_pipe = true;
  co.kiq_firmware_version = 0x73;
  CHECK(c.mes->set_hw_resources_1(co) == MesStatus::kOk && c.last_command().dword(0x020) == 0 && c.last_command().qword(0x038) == 0);
  co.kiq_firmware_version = 0x74;
  CHECK(c.mes->set_hw_resources_1(co) == MesStatus::kOk && c.last_command().dword(0x020) == 2);
  CHECK(c.mes->suspend_all(0x7000'0100, 9, true) == MesStatus::kOk && c.last_command().dword(0x004) == (1u | 1u << 2));
  CHECK(c.mes->reset_queue(MesQueueType::kSdma, 0x50) == MesStatus::kOk && c.last_command().dword(0x020) == 2);
}

void test_failures() {
  {   // v11: a failed command leaves its slot as it was
    Bench b(MesGeneration::kMes11, word(2, 0x8C));
    b.fake.fail_opcodes.insert(3);
    const uint32_t used = b.wb.used();
    CHECK(b.mes->remove_queue(1, 2, MesQueueType::kGfx, false) == MesStatus::kFailed && b.wb.used() == used);
    CHECK(b.mes->resume_all() == MesStatus::kOk);   // the fence frame came anyway: the pipe goes on
  }
  {   // a hung MES: 2.1 s, then the slot stays taken; the ring fills up; then no room
    Bench b(MesGeneration::kMes11, word(2, 0x8C));
    b.fake.hung = true;
    const uint32_t used = b.wb.used();
    const uint64_t t0 = b.time.now_us();
    CHECK(b.mes->write_register(1, 2) == MesStatus::kTimeout);
    CHECK(b.time.now_us() - t0 >= 2'100'000 && b.time.now_us() - t0 < 2'200'000);
    CHECK(b.wb.used() == used + 1);
    for (int i = 0; i < 6; ++i) CHECK(b.mes->query_status() == MesStatus::kTimeout);   // 7 commands of 128 words in a 1024-word ring
    CHECK(b.mes->query_status() == MesStatus::kNoRoom && b.wb.used() == used + 7);
    uint32_t value = 0;
    CHECK(b.mes->read_register(1, &value) == MesStatus::kNoRoom && b.wb.used() == used + 7);
  }
  {   // the completion never written: VF time-out 9 s
    Bench b(MesGeneration::kMes12, word(1, 0x8D), true);
    b.fake.skip_completion = true;
    const uint64_t t0 = b.time.now_us();
    CHECK(b.mes->resume_all() == MesStatus::kTimeout && b.time.now_us() - t0 >= 9'000'000 && b.time.now_us() - t0 < 9'100'000);
  }
  {   // emulation: 210 s
    Bench b(MesGeneration::kMes11, word(2, 0x8C), false, true);
    b.fake.hung = true;
    const uint64_t t0 = b.time.now_us();
    CHECK(b.mes->query_status() == MesStatus::kTimeout && b.time.now_us() - t0 >= 210'000'000 && b.time.now_us() - t0 < 211'000'000);
  }
  {   // without sleeping: 10 us polls all the way
    Bench b(MesGeneration::kMes11, word(2, 0x8C));
    b.fake.hung = true;
    const uint64_t delays = b.time.delay_count();
    CHECK(b.mes->write_register(1, 2, false) == MesStatus::kTimeout);
    CHECK(b.time.delay_count() - delays >= 2'100'000 / 10);
  }
  {   // no write-back slot; ring not ready; pipe busy for a caller that cannot sleep
    Bench b(MesGeneration::kMes11, word(2, 0x8C));
    std::vector<uint32_t> taken;
    while (Optional<uint32_t> s = b.wb.allocate()) taken.push_back(s.value());
    CHECK(b.mes->query_status() == MesStatus::kNoWriteback && b.fake.frames.empty());
    uint32_t value = 0;
    CHECK(b.mes->read_register(1, &value) == MesStatus::kNoWriteback);
    uint32_t p = 0, g = 0;
    CHECK(b.mes->query_context_array_sizes(&p, &g) == MesStatus::kNoWriteback);
    b.wb.free(taken.back());   // one slot: a query of two addresses still cannot run, and gives its one slot back
    CHECK(b.mes->query_context_array_sizes(&p, &g) == MesStatus::kNoWriteback && b.wb.allocate().has_value());
    for (uint32_t s : taken) b.wb.free(s);
    b.ring->set_ready(false);
    CHECK(b.mes->query_status() == MesStatus::kNotReady);
    b.ring->set_ready(true);
    MesStatus nested = MesStatus::kOk;
    bool once = true;
    b.inside_doorbell = [&]() {
      if (!once) return;
      once = false;
      nested = b.mes->write_register(5, 6, false);   // the pipe's lock is held by the commit in progress
    };
    CHECK(b.mes->query_status() == MesStatus::kOk && nested == MesStatus::kBusy);
    CHECK(b.fake.error.empty());
  }
  {   // forced completion during a reset: the waiter is released as not ready
    Bench b(MesGeneration::kMes11, word(2, 0x8C));
    b.fake.hung = true;
    b.time.at(1000, [&]() { b.fences->force_completion(); });
    CHECK(b.mes->query_status() == MesStatus::kNotReady);
  }
}

void test_threads() {
  Bench b(MesGeneration::kMes12, word(1, 0x8D));
  const uint32_t used = b.wb.used();
  std::vector<std::thread> threads;
  int failures[4] = {};
  for (int t = 0; t < 4; ++t) {
    threads.emplace_back([&, t]() {
      for (uint32_t i = 0; i < 200; ++i) {
        uint32_t value = 0;
        if (b.mes->write_register(0x100 + t, i) != MesStatus::kOk) ++failures[t];
        if (b.mes->read_register(0x100 + t, &value) != MesStatus::kOk || value != i) ++failures[t];
      }
    });
  }
  for (std::thread& th : threads) th.join();
  for (int f : failures) CHECK(f == 0);
  CHECK(b.fake.frames.size() == 2 * 1600 && b.fake.error.empty() && b.wb.used() == used);
  // Every second frame is a fence frame, with sequence numbers in ring order.
  uint64_t expected = 1;
  for (size_t i = 1; i < b.fake.frames.size(); i += 2) {
    CHECK(b.fake.frames[i].opcode == 11 && b.fake.frames[i].qword(0x010) == expected);
    ++expected;
  }
}

}  // namespace

int main() {
  test_gates();
  test_frame();
  test_v11_commands();
  test_v12_commands();
  test_failures();
  test_threads();
  if (g_failed != 0) {
    printf("AmdCoreMesTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdCoreMesTest: all passed\n");
  return 0;
}
