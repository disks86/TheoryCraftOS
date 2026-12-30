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

// Host test of the Navi 4x bring-up as one call (docs/Hardware/AMD/Navi4x.md 7.2, 7.3 steps 1-11 per load path, 7.4, 7.5, 15.1, 15.5,
// 18 steps 3-13 and 16) against the whole-card model of FakeAmdNavi4xEngines.hpp (register model, PSP, both MES pipes, a command
// processor behind every kernel ring and an SDMA engine behind each SDMA doorbell, all reading through the unit's GART):
// - the PSP load path: the 7.2 order, every block's registers, the MES frames, every kernel ring mapped and tested, SDMA, clock gating,
//   the self-ring aperture last; end-of-pipe interrupts completing the fences of the ring they name; stop giving everything back;
// - the separate MES images, the RLC backdoor autoload and the direct load paths;
// - every missing file named, a bad file, refused configurations, and a failure in every block (PSP, autoload, MES, mapping, ring test,
//   SDMA) undone completely; allocation failure at every point;
// - suspend and resume (the GART table across the loss of video memory, the descriptors restored, the rings tested again) and the S3
//   check that refuses to resume a chip whose security OS kept running;
// - interrupts serviced on one thread while two others submit fenced work.
#include <stdio.h>
#include <string.h>
#include <algorithm>
#include <memory>
#include <atomic>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAmdNavi4xEngines.hpp"
#include "FakeAmdNavi4xMmVram.hpp"
#include "FakeAmdNavi4xVram.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xEngines.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xNbif.hpp"

using namespace hardware::amd_navi4x;
namespace amd_core = hardware::amd_core;
namespace amd_fw = hardware::amd_fw;
using drivertest::DmaArena;
using drivertest::FakeNavi4xFirmwareSource;
using drivertest::FakeNavi4xGpu;
using drivertest::FakeNavi4xMachine;
using drivertest::FakeNavi4xVram;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

constexpr uint64_t kApertureBytes = 64ull << 20;

struct BusMaster final : IIhBusMaster {
  int calls = 0;
  bool enable_bus_mastering() override {
    ++calls;
    return true;
  }
};

struct Rig {
  FakeNavi4xGpu gpu;
  FakeNavi4xVram vram{kApertureBytes};
  DmaArena arena{192ull << 20};
  drivertest::RegisterModel doorbells{"doorbells", 0x1000};
  amd_core::AmdCoreMmio core{gpu.regs, gpu.time};
  BusMaster bus;
  FakeNavi4xFirmwareSource firmware;
  AmdNavi4xEngines engines;
  FakeNavi4xMachine machine;
  uint64_t device_baseline = 0;
  uint32_t ih_wptr = 0;

  explicit Rig(bool unified = true)
      : engines(gpu.mmio, core, doorbells, vram, arena, bus), machine(gpu, doorbells, [this] { return &engines; }, unified) {
    drivertest::arm_navi4x_bringup(gpu);
    drivertest::put_navi4x_firmware(firmware, unified);
    machine.attach_smu(vram);
    device_baseline = arena.live_device_allocations();
  }
  // The models go before the engines (declared after them): the engines must stop while the models still answer.
  ~Rig() { engines.stop(); }
  static EngineInputs inputs() {
    EngineInputs in;
    in.firmware.chip = Chip::kNavi48;
    in.firmware.sdma = IpVersion{7, 0, 1};
    in.firmware.mp0 = IpVersion{14, 0, 3};
    in.firmware.mp1 = IpVersion{14, 0, 3};
    in.firmware.vcn = IpVersion{5, 0, 0};
    in.firmware.dcn = IpVersion{4, 0, 1};
    in.firmware.device = 0x7550;
    in.firmware.pci_revision = 0xC0;
    in.gc = IpVersion{12, 0, 1};
    in.mp0 = IpVersion{14, 0, 3};
    in.pci_revision = 0xC0;
    in.silicon_revision = 1;
    in.vram_bytes = 16384ull << 20;
    in.doorbell_bus = 0xE0000000ull;
    in.doorbell_bar_bytes = 2ull << 20;
    in.gc_info.present = true;
    in.gc_info.num_se = 4;
    in.gc_info.num_sa_per_se = 2;
    in.gc_info.max_cu_per_sa = 8;
    in.gc_info.num_rb_per_se = 4;
    return in;
  }
  EngineStep start(EngineConfig config = EngineConfig(), EngineReport* report = nullptr) {
    return engines.start(inputs(), firmware, config, report);
  }
  uint32_t peek(reg::Reg r) { return static_cast<uint32_t>(gpu.regs.peek(gpu.at(r))); }
  std::vector<uint64_t> writes(reg::Reg r) { return gpu.regs.writes_to(gpu.at(r)); }
  bool doorbell_aperture() { return (gpu.mmio.read(kDoorbellAperEn) & 1u) != 0; }
  // Everything the bring-up took is back.
  bool clean() { return arena.live_device_allocations() == device_baseline && !doorbell_aperture() && !engines.running(); }
  // The device side of 14.1: one 32-byte entry at ring 0's write pointer, then the write-pointer copy after the ring.
  void push_iv(uint8_t client, uint8_t source, uint8_t ring_id, uint32_t data0 = 0) {
    ArrayView<uint32_t> m = engines.ih().ring_memory(0);
    const uint32_t words[8] = {uint32_t{client} | uint32_t{source} << 8 | uint32_t{ring_id} << 16, 0, 0, 0x1234, data0, 0, 0, 0};
    for (uint32_t i = 0; i < 8; ++i) m[ih_wptr / 4 + i] = words[i];
    ih_wptr = (ih_wptr + 32) & (kIhRingBytes - 1);
    __atomic_store_n(&m[kIhRingBytes / 4], ih_wptr, __ATOMIC_RELEASE);
  }
  static uint8_t cp_ring_id(uint32_t me, uint32_t pipe, uint32_t queue) { return static_cast<uint8_t>(queue << 4 | me << 2 | pipe); }
};

bool no_errors(const Rig& rig) {
  const std::vector<std::string> errors = rig.machine.all_errors();
  for (const std::string& e : errors) printf("  model: %s\n", e.c_str());
  return errors.empty();
}

// --- the PSP path ----------------------------------------------------------------------------------------------------------------------------

void test_psp_bringup() {
  Rig rig;
  const amd_core::mes::MesLayout& L = amd_core::mes_layout(amd_core::MesGeneration::kMes12);
  EngineReport report;
  CHECK(rig.start(EngineConfig(), &report) == EngineStep::kNone && report.step == EngineStep::kNone && rig.engines.running());
  CHECK(no_errors(rig));
  CHECK(rig.start() == EngineStep::kNotReady);   // once

  // 7.2 step 1: the doorbell aperture, the HDP remap; the self-ring aperture enabled last (BAR 2's address).
  CHECK(rig.doorbell_aperture());
  CHECK(rig.peek(reg::kBifBxPf0DoorbellSelfringGpaAperBaseLow) == 0xE0000000u && rig.peek(reg::kBifBxPf0DoorbellSelfringGpaAperCntl) != 0);
  // Step 2: GART live; step 3: the IH with bus mastering.
  CHECK(rig.engines.memory().enabled() && rig.engines.ih().enabled() && rig.bus.calls == 1);
  // Step 4: the PSP loaded every image (the PSP model ran LOAD_IP_FW commands and AUTOLOAD_RLC) with the unified MES image.
  CHECK(rig.engines.unified_mes() && rig.engines.psp() && rig.engines.psp()->running());
  CHECK(rig.machine.psp->ring_alive && !rig.machine.psp->commands.empty());
  bool autoload = false;
  for (const auto& c : rig.machine.psp->commands) autoload |= c.id == 0x21;
  CHECK(autoload);
  // 7.2 step 5: the SMU started after the PSP (the combined table read, the PPTable_t sent back, features on), its sensors readable.
  using amd_fw::swsmu::Message;
  CHECK(rig.engines.smu() && rig.engines.smu()->running());
  CHECK(rig.machine.smu->count(Message::EnableAllSmuFeatures) == 1 && rig.machine.smu->uploaded.size() == 4468);
  CHECK(rig.engines.smu()->temperature_millicelsius() == 45000 && rig.engines.smu()->powerplay().shutdown_c == 118);
  CHECK(rig.engines.smu()->dpm_table(amd_fw::swsmu::Clock::Gfxclk) != nullptr);
  // 7.3 step 5: the RS64 start addresses from the headers (start >> 2 in the low register).
  CHECK(!rig.writes(reg::kCpPfpPrgrmCntrStart).empty() && !rig.writes(reg::kCpMePrgrmCntrStart).empty());
  CHECK(!rig.writes(reg::kCpMecRs64PrgrmCntrStart).empty());
  // Step 9 (PSP path: steps 4 and 5 only): the clear-state buffer and SRM; the RLC is not stopped.
  CHECK(rig.peek(reg::kRlcCsibLength) == kClearStateBytes && rig.peek(reg::kRlcCsibAddrLo) != 0);
  CHECK(rig.writes(reg::kRlcCntl).empty());
  // Step 10: doorbell ranges, constants.
  CHECK(rig.peek(reg::kCpRbDoorbellRangeLower) == 0x458 && rig.peek(reg::kCpMecDoorbellRangeUpper) == 0x450);
  CHECK(rig.peek(reg::kCpMaxContext) == 7 && rig.peek(reg::kCpDeviceId) == 1);
  // MES: the KIQ pipe sets its resources and maps the scheduler queue; the scheduler pipe sets its resources, answers the status query,
  // then the five kernel rings are added with map_legacy_kq.
  // Once MES runs, the GART's TLB flushes go to the KIQ pipe as MISC write-then-wait frames (6.7, 9.4 with unified MES): REQ of
  // engine 17 written, ACK awaited for VMID 0.
  std::vector<uint32_t> kiq_commands;
  uint32_t misc = 0;
  for (const auto& f : rig.machine.mes_kiq->frames) {
    if (f.opcode != L.op_misc) {
      kiq_commands.push_back(f.opcode);
      continue;
    }
    ++misc;
    // Both hubs' flushes take this route (GFXHUB and MMHUB, engine 17 of each).
    const uint64_t req = drivertest::FakeNavi4xMesEngine::field(f.words, L.misc.wrm_reg_offset1);
    const uint64_t ack = drivertest::FakeNavi4xMesEngine::field(f.words, L.misc.wrm_reg_offset2);
    bool known = false;
    for (const Hub hub : {Hub::kGfx, Hub::kMm}) {
      const HubRegisters& h = hub_registers(hub);
      known |= req == rig.gpu.word(engine_register(h, h.inv_req0, kCpuFlushEngine)) &&
               ack == rig.gpu.word(engine_register(h, h.inv_ack0, kCpuFlushEngine));
    }
    CHECK(known);
    CHECK(drivertest::FakeNavi4xMesEngine::field(f.words, L.misc.wrm_mask) == 1);
  }
  CHECK(kiq_commands == std::vector<uint32_t>({L.op_set_hw_resources, L.op_set_hw_resources_1, L.op_add_queue}));
  CHECK(misc > 0 && rig.engines.memory().tlb().firmware_flushes() == misc && rig.engines.memory().tlb().firmware_route());
  {
    // 9.4 flush by PASID: INV_TLBS on both hubs once unified MES is 0x84 or later; else each VMID holding the PASID, through MISC.
    AmdNavi4xTlb& tlb = rig.engines.memory().tlb();
    CHECK(tlb.map_pasid(Hub::kGfx, 3, 0x55) && tlb.pasid_of(Hub::kGfx, 3) == 0x55);
    CHECK(rig.peek(reg::Reg{kIhVmid0Lut.block, kIhVmid0Lut.segment, kIhVmid0Lut.index + 3}) == 0x55);
    CHECK(!tlb.map_pasid(Hub::kGfx, 16, 1) && tlb.flush_pasid(0, true) == HubStatus::kBadVmid);
    const size_t before = rig.machine.mes_kiq->frames.size();
    CHECK(tlb.flush_pasid(0x55, true) == HubStatus::kOk);
    const auto& frames = rig.machine.mes_kiq->frames;
    if (rig.engines.feature_gates().mes_pasid_tlb_flush) {
      CHECK(frames.size() == before + 2 && frames[before].opcode == L.op_inv_tlbs && frames[before + 1].opcode == L.op_inv_tlbs);
      CHECK(drivertest::FakeNavi4xMesEngine::field(frames[before].words, L.inv_tlbs.inv_sel_id) == 0x55);
      CHECK(drivertest::FakeNavi4xMesEngine::field(frames[before].words, L.inv_tlbs.hub_id) == 0 &&
            drivertest::FakeNavi4xMesEngine::field(frames[before + 1].words, L.inv_tlbs.hub_id) == 1);
    } else {
      CHECK(frames.size() == before + 1 && frames[before].opcode == L.op_misc &&
            drivertest::FakeNavi4xMesEngine::field(frames[before].words, L.misc.wrm_mask) == (1u << 3));
    }
  }
  const std::vector<uint32_t> scheduler = rig.machine.mes_scheduler->opcodes();
  CHECK(scheduler.size() == 8 && scheduler[0] == L.op_set_hw_resources && scheduler[2] == L.op_query_status);
  uint32_t gfx_adds = 0, compute_adds = 0;
  for (const auto& f : rig.machine.mes_scheduler->frames) {
    if (f.opcode != L.op_add_queue) continue;
    CHECK(drivertest::FakeNavi4xMesEngine::field(f.words, L.add_queue.map_legacy_kq) == 1);
    const uint64_t type = drivertest::FakeNavi4xMesEngine::field(f.words, L.add_queue.queue_type);
    gfx_adds += type == L.queue_gfx;
    compute_adds += type == L.queue_compute;
  }
  CHECK(gfx_adds == 1 && compute_adds == 4);
  // The aggregated doorbells in the page after the kernel's: 0x400 + 2 * level.
  CHECK((rig.peek(reg::kCpMesDoorbellControl1) & 0x0FFFFFFCu) == (0x400u << 2));
  CHECK((rig.peek(reg::kCpMesDoorbellControl5) & 0x0FFFFFFCu) == (0x408u << 2));
  // Steps 7-8: every kernel ring ran its ring test (register write) and IB test (WRITE_DATA in an indirect buffer).
  CHECK(rig.engines.compute_rings() == 4 && rig.engines.gfx_ring() && rig.engines.compute_ring(3) && !rig.engines.compute_ring(4));
  for (const auto& cp : rig.machine.cp) CHECK(cp->opcodes.size() >= 3 && cp->doorbells >= 2);
  // Step 11: the CP fault and end-of-pipe interrupts.
  CHECK((rig.peek(reg::kCpIntCntlRing0) & reg::kCpIntCntlRing0_TimeStampIntEnable.mask()) != 0);
  CHECK((rig.peek(reg::kCpIntCntlRing0) & reg::kCpIntCntlRing0_PrivRegIntEnable.mask()) != 0);
  // 7.5: both SDMA engines ran their tests; the trap enabled.
  for (uint32_t e = 0; e < kSdmaEngines; ++e) {
    CHECK(rig.engines.sdma_ring(e) && rig.engines.sdma_ring(e)->started() && rig.machine.sdma[e]->doorbells >= 2);
    CHECK((rig.peek(sdma_reg(reg::kSdma0Cntl, e)) & reg::kSdma0Cntl_TrapEnable.mask()) != 0);
  }
  // 15.1: graphics clock gating on, inside safe mode.
  CHECK((rig.peek(reg::kRlcCgcgCglsCtrl) & reg::kRlcCgcgCglsCtrl_CgcgEn.mask()) != 0 && rig.engines.safe_mode().depth() == 0);
  // 7.6: the topology read (no harvesting in the model: 4 x 2 arrays of 8 CUs).
  CHECK(rig.engines.topology().cu_count == 64);
  // The firmware versions of the headers.
  CHECK(rig.engines.firmware_versions().pfp != 0 && rig.engines.firmware_versions().mes[0] == rig.engines.firmware_versions().mes[1]);

  // 14.3: an end-of-pipe interrupt of ME 0 completes the graphics ring's fence; ME 1 pipe 0 queue 1 is compute ring 2; an unknown queue
  // only counts.
  uint64_t sequence = 0;
  AmdNavi4xCpRing& gfx = *rig.engines.gfx_ring();
  CHECK(gfx.emit_fence(true, &sequence) == CpStatus::kOk);
  CHECK(gfx.fences()->last_signalled() < sequence);
  rig.push_iv(ih_client::kGrbmCp, ih_source::kCpEndOfPipe, Rig::cp_ring_id(0, 0, 0));
  CHECK(rig.engines.service_interrupts() == 1 && gfx.fences()->last_signalled() == sequence);
  AmdNavi4xCpRing& compute2 = *rig.engines.compute_ring(2);
  CHECK(compute_ring_pipe(2) == 0 && compute_ring_queue(2) == 1);
  CHECK(compute2.emit_fence(true, &sequence) == CpStatus::kOk);
  rig.push_iv(ih_client::kGrbmCp, ih_source::kCpEndOfPipe, Rig::cp_ring_id(1, 0, 1));
  rig.push_iv(ih_client::kGrbmCp, ih_source::kCpEndOfPipe, Rig::cp_ring_id(1, 1, 3), 0x1F0);
  rig.push_iv(ih_client::kGfx, ih_source::kSdmaTrap, 0x10);
  rig.push_iv(ih_client::kGrbmCp, ih_source::kCpPrivilegedRegister, 0);
  CHECK(rig.engines.service_interrupts() == 4 && compute2.fences()->last_signalled() == sequence);
  const EngineEvents events = rig.engines.events();
  CHECK(events.end_of_pipe == 3 && events.unmatched_end_of_pipe == 1 && events.sdma_traps == 1 && events.queue_errors == 1);

  // Stop: everything back, the engines halted, MES and SDMA stopped, the kernel rings removed from MES first.
  const size_t frames = rig.machine.mes_scheduler->frames.size();
  rig.engines.stop();
  CHECK(rig.clean());
  uint32_t removes = 0;
  for (size_t i = frames; i < rig.machine.mes_scheduler->frames.size(); ++i) removes += rig.machine.mes_scheduler->frames[i].opcode == L.op_remove_queue;
  CHECK(removes == 5);
  CHECK((rig.peek(reg::kCpMeCntl) & (reg::kCpMeCntl_MeHalt.mask() | reg::kCpMeCntl_PfpHalt.mask())) ==
        (reg::kCpMeCntl_MeHalt.mask() | reg::kCpMeCntl_PfpHalt.mask()));
  CHECK((rig.peek(reg::kCpMesCntl) & (1u << 30)) != 0);                                   // MES_HALT
  CHECK((rig.peek(reg::kSdma0McuCntl) & reg::kSdma0McuCntl_Halt.mask()) != 0);
  CHECK((rig.peek(reg::kCpIntCntlRing0) & reg::kCpIntCntlRing0_TimeStampIntEnable.mask()) == 0);
  CHECK(rig.peek(reg::kBifBxPf0DoorbellSelfringGpaAperCntl) == 0 && !rig.engines.memory().enabled() && !rig.engines.ih().enabled());
  CHECK(rig.engines.gfx_ring() == nullptr && rig.engines.mes() == nullptr && rig.engines.psp() == nullptr);
  CHECK(rig.engines.service_interrupts() == 0);
  rig.engines.stop();   // twice is harmless
  CHECK(rig.clean() && no_errors(rig));
}

void test_separate_mes_images() {
  Rig rig(false);
  EngineReport report;
  CHECK(rig.start(EngineConfig(), &report) == EngineStep::kNone && !rig.engines.unified_mes());
  if (report.step != EngineStep::kNone) printf("  separate MES: %s %s\n", engine_step_name(report.step), report.name.c_str());
  // Without unified firmware the KIQ pipe is a PM4 ring: the scheduler queue and the five kernel rings are mapped by MAP_QUEUES there.
  CHECK(rig.machine.mes_kiq->frames.empty() && rig.machine.kiq_pm4->mapped.size() == 6 && no_errors(rig));
  rig.engines.stop();
  CHECK(rig.clean());
  // The separate images are asked for only after the unified one is absent.
  bool uni = false, mes1 = false;
  for (const std::string& name : rig.firmware.asked) {
    uni |= name == "amdgpu/gc_12_0_1_uni_mes.bin";
    mes1 |= name == "amdgpu/gc_12_0_1_mes1.bin";
  }
  CHECK(uni && mes1);
}

// --- the other load paths ----------------------------------------------------------------------------------------------------------------------

void test_direct_load() {
  Rig rig;
  EngineConfig config;
  config.load = FirmwareLoad::kDirect;
  EngineReport report;
  CHECK(rig.start(config, &report) == EngineStep::kNone);
  CHECK(no_errors(rig));
  CHECK(rig.engines.psp() == nullptr && rig.machine.psp->commands.empty());   // no PSP on this path
  // 7.3 step 1: IMU started, GPA mode off.
  CHECK((rig.peek(reg::kCpcPspDebug) & reg::kCpcPspDebug_GpaOverride.mask()) != 0);
  // 7.3.1: stopped, cleared, the GPM code streamed, then started.
  CHECK(!rig.writes(reg::kRlcGpmUcodeData).empty() && rig.writes(reg::kRlcCntl).size() >= 2);
  CHECK((rig.peek(reg::kRlcCntl) & reg::kRlcCntl_RlcEnableF32.mask()) != 0);
  // 8.3: PFP / ME / MEC and MES code in video memory, MES start addresses written, SDMA loaded.
  CHECK(!rig.writes(reg::kCpMesPrgrmCntrStart).empty() && !rig.writes(reg::kCpPfpIcBaseLo).empty());
  CHECK(!rig.writes(reg::kSdma0IcBaseLo).empty());
  // No autoload wait and no RS64 start-address step 5 on this path (the loader writes them itself).
  rig.engines.stop();
  CHECK(rig.clean());
  // Direct load stops the RLC on the way down.
  CHECK((rig.peek(reg::kRlcCntl) & reg::kRlcCntl_RlcEnableF32.mask()) == 0);
}

void test_backdoor_autoload() {
  Rig rig;
  EngineConfig config;
  config.load = FirmwareLoad::kBackdoor;
  CHECK(rig.start(config) == EngineStep::kNone);
  CHECK(no_errors(rig));
  // 8.5 then 8.4: the IMU register RAM made valid, the boot loader pointed at RLC_G in video memory, the TOC asked for.
  CHECK(!rig.writes(reg::kGfxImuRlcBootloaderAddrLo).empty() && !rig.writes(reg::kGfxImuRlcRamData).empty());
  bool toc = false;
  for (const std::string& name : rig.firmware.asked) toc |= name == "amdgpu/gc_12_0_1_toc.bin";
  CHECK(toc && rig.engines.psp() == nullptr);
  // Without power management the SMU is not started on this path, and 8.4 step 5 starts the RLC threads.
  CHECK(rig.engines.smu() == nullptr && rig.machine.smu->messages.empty() && rig.writes(reg::kGfxImuCoreCtrl).empty());
  rig.engines.stop();
  CHECK(rig.clean());

  // With power management and a PMFW the PSP started before this driver: the SMU first, then 8.4 step 5 with DPM (the IMU loaded, set
  // up in the debug mode of discrete cards and started, then GPA mode off).
  Rig dpm;
  config.dpm = true;
  CHECK(dpm.start(config) == EngineStep::kNone);
  CHECK(no_errors(dpm));
  CHECK(dpm.engines.smu() && dpm.engines.smu()->running() && !dpm.engines.smu()->start_report().thermal_interrupts);
  CHECK(!dpm.writes(reg::kGfxImuCoreCtrl).empty() && !dpm.writes(reg::kGfxImuIRamData).empty());
  CHECK((dpm.peek(reg::kGfxImuC2pmsg16) & 1u) != 0);
  dpm.engines.stop();
  CHECK(dpm.clean() && dpm.machine.smu->count(amd_fw::swsmu::Message::PrepareMp1ForUnload) == 1);
}

// --- refusals and failures -----------------------------------------------------------------------------------------------------------------------

void test_missing_and_bad_firmware() {
  const char* required[] = {"amdgpu/psp_14_0_3_sos.bin", "amdgpu/gc_12_0_1_pfp.bin", "amdgpu/gc_12_0_1_me.bin", "amdgpu/gc_12_0_1_mec.bin",
                            "amdgpu/gc_12_0_1_rlc.bin", "amdgpu/gc_12_0_1_imu.bin", "amdgpu/sdma_7_0_1.bin", "amdgpu/smu_14_0_3.bin"};
  for (const char* name : required) {
    Rig rig;
    rig.firmware.files.erase(name);
    EngineReport report;
    CHECK(rig.start(EngineConfig(), &report) == EngineStep::kNoFirmware && strcmp(report.name.c_str(), name) == 0);
    CHECK(rig.clean() && rig.gpu.regs.writes_to(rig.gpu.at(reg::kRlcCsibLength)).empty());
  }
  {
    // Neither MES form: the separate image is named.
    Rig rig;
    rig.firmware.files.erase("amdgpu/gc_12_0_1_uni_mes.bin");
    EngineReport report;
    CHECK(rig.start(EngineConfig(), &report) == EngineStep::kNoFirmware && strcmp(report.name.c_str(), "amdgpu/gc_12_0_1_mes.bin") == 0);
  }
  {
    // The backdoor path needs its TOC; the direct path does not.
    Rig rig;
    rig.firmware.files.erase("amdgpu/gc_12_0_1_toc.bin");
    EngineConfig config;
    config.load = FirmwareLoad::kBackdoor;
    EngineReport report;
    CHECK(rig.start(config, &report) == EngineStep::kNoFirmware && report.image == Image::kToc);
    config.load = FirmwareLoad::kDirect;
    CHECK(rig.start(config, &report) == EngineStep::kNone);
    rig.engines.stop();
  }
  {
    // A truncated header.
    Rig rig;
    std::vector<uint8_t>& mec = rig.firmware.files["amdgpu/gc_12_0_1_mec.bin"];
    mec.resize(20);
    EngineReport report;
    CHECK(rig.start(EngineConfig(), &report) == EngineStep::kBadFirmware && report.image == Image::kMec && rig.clean());
  }
}

void test_refused_configurations() {
  Rig rig;
  EngineConfig config;
  config.load = FirmwareLoad::kDirect;
  config.dpm = true;   // on MP1 14 only the PSP loads the SMU firmware: without a PMFW already running the SMU step fails
  rig.machine.smu->pmfw_running = false;
  EngineReport report;
  CHECK(rig.start(config, &report) == EngineStep::kSmu && report.smu == SmuStep::kNotRunning && rig.clean());
  rig.machine.smu->pmfw_running = true;
  config = EngineConfig();
  config.gfx_ring_dwords = 3000;
  CHECK(rig.start(config) == EngineStep::kConfig && rig.clean());
  EngineInputs small = Rig::inputs();
  small.doorbell_bar_bytes = 0x1000;   // no room for the MES doorbell page
  CHECK(rig.engines.start(small, rig.firmware, EngineConfig()) == EngineStep::kConfig && rig.clean());
  // Suspend and resume of engines that never started.
  CHECK(rig.engines.suspend() == EngineStep::kNotReady && rig.engines.resume() == EngineStep::kNotReady);
  // Compute rings cut to what the queues allow.
  config = EngineConfig();
  config.compute_rings = 9;
  CHECK(rig.start(config) == EngineStep::kNone && rig.engines.compute_rings() == 4);
  rig.engines.stop();
  config.compute_rings = 1;
  Rig one;
  CHECK(one.start(config) == EngineStep::kNone && one.engines.compute_rings() == 1 && !one.engines.compute_ring(1));
  one.engines.stop();
  CHECK(one.clean());
}

void test_block_failures() {
  const amd_core::mes::MesLayout& L = amd_core::mes_layout(amd_core::MesGeneration::kMes12);
  struct Case {
    const char* what;
    std::function<void(Rig&)> break_it;
    EngineStep step;
  };
  const Case cases[] = {
      {"PSP bootloader silent", [](Rig& r) { r.machine.psp->bootloader_hangs = true; }, EngineStep::kPsp},
      {"no PMFW", [](Rig& r) { r.machine.smu->pmfw_running = false; }, EngineStep::kSmu},
      {"SMU refuses the features", [](Rig& r) { r.machine.smu->failing.insert(amd_fw::swsmu::Message::EnableAllSmuFeatures); }, EngineStep::kSmu},
      {"autoload never completes", [](Rig& r) { r.gpu.regs.poke(r.gpu.at(reg::kRlcRlcsBootloadStatus), 0); }, EngineStep::kAutoloadWait},
      {"MES refuses its resources", [&L](Rig& r) { r.machine.mes_scheduler->fail_opcode = L.op_set_hw_resources; }, EngineStep::kMes},
      {"MES silent", [](Rig& r) { r.machine.mes_kiq->running = false; }, EngineStep::kMes},
      {"mapping refused", [&L](Rig& r) { r.machine.mes_scheduler->fail_opcode = L.op_add_queue; }, EngineStep::kKernelRings},
      {"compute ring 2 dead", [](Rig& r) { r.machine.cp[3]->running = false; }, EngineStep::kRingTest},
      {"SDMA engine 1 dead", [](Rig& r) { r.machine.sdma[1]->running = false; }, EngineStep::kSdma},
      {"safe mode refused", [](Rig& r) { r.gpu.regs.define(r.gpu.at(reg::kRlcSafeMode)).on_write([](uint64_t) {}); }, EngineStep::kClockGating},
      {"no video memory", [](Rig& r) { r.gpu.regs.poke(r.gpu.at(reg::kRccDev0Epf0RccConfigMemsize), 0); }, EngineStep::kMemory},
  };
  for (const Case& c : cases) {
    Rig rig;
    c.break_it(rig);
    EngineReport report;
    const EngineStep step = rig.start(EngineConfig(), &report);
    if (step != c.step || !rig.clean()) printf("  case %s: step %s\n", c.what, engine_step_name(step));
    CHECK(step == c.step && report.step == c.step && rig.clean());
    CHECK(rig.engines.gfx_ring() == nullptr && rig.engines.sdma_ring(0) == nullptr && rig.engines.mes() == nullptr);
  }
  // A failed ring test names the ring: compute ring 2 is ring 3 of the report (0 is graphics).
  Rig rig;
  rig.machine.cp[3]->running = false;
  EngineReport report;
  CHECK(rig.start(EngineConfig(), &report) == EngineStep::kRingTest && report.ring == 3 && report.cp == CpStatus::kTimeout);
  CHECK(rig.peek(reg::kCpMeCntl) & reg::kCpMeCntl_MeHalt.mask());   // halted again
}

void test_allocation_failures() {
  bool done = false;
  uint32_t n = 0;
  for (; n < 2000 && !done; ++n) {
    Rig rig;
    rig.arena.fail_after(n);
    EngineReport report;
    const EngineStep step = rig.start(EngineConfig(), &report);
    rig.arena.clear_failures();
    done = step == EngineStep::kNone;
    if (!done) {
      if (!rig.clean()) printf("  allocation %u: step %s left something\n", n, engine_step_name(step));
      CHECK(rig.clean());
    }
    rig.engines.stop();
    CHECK(rig.clean());
  }
  CHECK(done && n > 20);
}

// --- 15.5 ------------------------------------------------------------------------------------------------------------------------------------------

void test_suspend_resume() {
  const amd_core::mes::MesLayout& L = amd_core::mes_layout(amd_core::MesGeneration::kMes12);
  Rig rig;
  CHECK(rig.start() == EngineStep::kNone);
  AmdNavi4xGart& gart = rig.engines.memory().gart();
  std::vector<uint64_t> entries;
  for (uint64_t page = 0; page < 4096; ++page) entries.push_back(gart.entry(page));
  const uint64_t gfx_ring = rig.engines.gfx_ring()->gpu_address();

  // 18 step 12 (15.2): GFXOFF allowed once everything works; the RLC was started with the SMU handshake.
  CHECK(rig.engines.gfxoff_used() && rig.engines.gfxoff().allowed() && rig.machine.smu->count(amd_fw::swsmu::Message::AllowGfxOff) == 1);
  CHECK(rig.engines.cs_device() != nullptr && rig.engines.cs_device()->scheduler_count() == 1 + rig.engines.compute_rings());
  const size_t smu_messages = rig.machine.smu->messages.size();
  CHECK(rig.engines.suspend() == EngineStep::kNone && rig.engines.suspended() && !rig.engines.running());
  // 15.10 on MP1 14.0.3: the PMFW keeps its features, so the SMU is sent nothing but DisallowGfxOff (15.2: the core kept on for the
  // teardown's register writes).
  CHECK(rig.machine.smu->messages.size() == smu_messages + 1 && rig.engines.smu() == nullptr);
  CHECK(rig.machine.smu->messages.back() == amd_fw::swsmu::Message::DisallowGfxOff && !rig.engines.gfxoff().attached());
  // Down in reverse: SDMA halted, the kernel queues removed, MES halted, PFP/ME halted, IH and hubs off, the apertures closed.
  CHECK((rig.peek(reg::kSdma0McuCntl) & reg::kSdma0McuCntl_Halt.mask()) != 0 && (rig.peek(reg::kCpMesCntl) & (1u << 30)) != 0);
  CHECK(!rig.engines.ih().enabled() && !rig.engines.memory().enabled() && !rig.doorbell_aperture());
  CHECK(rig.peek(reg::kBifBxPf0DoorbellSelfringGpaAperCntl) == 0);
  CHECK(rig.engines.suspend() == EngineStep::kNotReady);
  // The rings and their memory stay; video memory does not: the GART table is lost.
  CHECK(rig.engines.gfx_ring() && rig.engines.gfx_ring()->gpu_address() == gfx_ring);
  for (uint64_t page = 0; page < 4096; ++page) rig.vram.write64(rig.engines.memory().plan().gart_table_offset + page * 8, 0xDEAD);

  rig.machine.restart_mes();
  const size_t adds_before = rig.machine.mes_scheduler->frames.size();
  const uint64_t before = rig.gpu.time.total_delay_us();
  EngineReport report;
  CHECK(rig.engines.resume(&report) == EngineStep::kNone && rig.engines.running() && !rig.engines.suspended());
  CHECK(no_errors(rig));
  CHECK(rig.gpu.time.total_delay_us() - before >= 100'000);   // the S3 check: two reads 100 ms apart
  bool same = true;
  for (uint64_t page = 0; page < 4096; ++page) same &= gart.entry(page) == entries[page];
  CHECK(same);
  // The same rings, mapped again through MES and tested again.
  CHECK(rig.engines.gfx_ring()->gpu_address() == gfx_ring);
  uint32_t adds = 0;
  for (size_t i = adds_before; i < rig.machine.mes_scheduler->frames.size(); ++i) adds += rig.machine.mes_scheduler->frames[i].opcode == L.op_add_queue;
  CHECK(adds == 5);
  uint64_t sequence = 0;
  CHECK(rig.engines.compute_ring(0)->emit_fence(false, &sequence) == CpStatus::kOk && rig.engines.compute_ring(0)->wait(sequence) == CpStatus::kOk);
  CHECK(rig.engines.sdma_ring(1)->ring_test() == SdmaStatus::kOk);
  CHECK(rig.doorbell_aperture() && rig.engines.ih().enabled());
  // The SMU again, from the combined table on (video memory lost its tables).
  CHECK(rig.engines.smu() && rig.machine.smu->count(amd_fw::swsmu::Message::EnableAllSmuFeatures) == 2);
  CHECK(rig.engines.smu()->temperature_millicelsius() == 45000);
  CHECK(rig.machine.smu->count(amd_fw::swsmu::Message::AllowGfxOff) == 2 && rig.engines.gfxoff().allowed());
  CHECK(rig.engines.cs_device() && !rig.engines.cs_device()->suspended() && rig.engines.vram_losses() == 1);

  // A security OS that kept running across the sleep: the chip needs the reset of 15.4, so nothing comes up and everything goes back.
  CHECK(rig.engines.suspend() == EngineStep::kNone);
  rig.gpu.regs.define(rig.gpu.at(reg::kMpaspSmnC2pmsg81)).script({1, 2});
  CHECK(rig.engines.resume(&report) == EngineStep::kResetNeeded && report.step == EngineStep::kResetNeeded);
  CHECK(rig.clean() && !rig.engines.suspended());
}

// --- FirmwarePspSmu 8.11: GDDR6 memory training in step 1 of the PSP load ------------------------------------------------------------------

void test_memory_training() {
  constexpr uint64_t kBist = amd_fw::kTrainingBistBytes;
  const uint64_t area = (16384ull << 20) - (32ull << 20);   // beyond the 64 MiB aperture: the area is reached through MM_INDEX
  const uint64_t data = area + amd_fw::kGddr6TrainingDataOffset;
  std::vector<uint8_t> trained(amd_fw::kGddr6TrainingDataBytes);
  for (size_t i = 0; i < trained.size(); ++i) trained[i] = static_cast<uint8_t>(i * 13 + 5);
  EngineInputs in = Rig::inputs();
  in.memory_training = true;
  in.training_area = TrainingArea{area, 1ull << 20};
  {
    Rig rig;
    drivertest::FakeNavi4xMmVram mm(rig.gpu.regs, rig.vram);
    rig.vram.fill(0, kBist, 0x3C);
    std::vector<uint8_t> low_before;
    size_t stages_at_training = 99;
    // The PSP plays the BIST (the lowest 32 MiB overwritten) and writes the training data into the area.
    rig.machine.psp->on_training = [&](const drivertest::FakeNavi4xPsp::Training& t) {
      stages_at_training = rig.machine.psp->stages.size();
      low_before = rig.vram.snapshot(0, kBist);
      rig.vram.fill(0, kBist, 0xEE);
      if (t.long_train) mm.put(t.offset + amd_fw::kGddr6TrainingDataOffset, trained);
    };
    EngineReport report;
    CHECK(rig.engines.start(in, rig.firmware, EngineConfig(), &report) == EngineStep::kNone && rig.engines.running());
    CHECK(no_errors(rig) && mm.errors.empty());
    // Step 1, before any bootloader stage: one long training at the area (offset >> 20 in C2PMSG_36), then saved into the cache.
    CHECK(rig.machine.psp->trainings.size() == 1 && rig.machine.psp->trainings[0].long_train && rig.machine.psp->trainings[0].offset == area);
    CHECK(stages_at_training == 0 && !rig.machine.psp->stages.empty());
    CHECK(report.training_operations == (amd_fw::kTrainLong | amd_fw::kTrainSave) && report.training_step == amd_fw::TrainingStep::None);
    CHECK(rig.engines.psp()->training_cache_valid());
    const ConstByteView cache = rig.engines.psp()->training_cache();
    CHECK(cache.size() == trained.size() && memcmp(cache.data(), trained.data(), trained.size()) == 0);
    // The BIST range was saved before the training and written back after it.
    CHECK(low_before.size() == kBist && low_before[0] == 0x3C && rig.vram.snapshot(0, kBist) == low_before);
    // The area is kept out of the video memory allocator.
    CHECK(!rig.engines.memory().vram().reserve(area, 0x1000) && !rig.engines.memory().vram().reserve(area + 0xFF000, 0x1000));
    CHECK(rig.engines.memory().vram().reserve(area + (1ull << 20), 0x1000));

    // Resume: a short training from the cache, which is written to the area first; nothing saved again.
    CHECK(rig.engines.suspend() == EngineStep::kNone);
    mm.put(data, std::vector<uint8_t>(trained.size(), 0x00));
    std::vector<uint8_t> at_short;
    rig.machine.psp->on_training = [&](const drivertest::FakeNavi4xPsp::Training& t) {
      at_short = mm.get(t.offset + amd_fw::kGddr6TrainingDataOffset, trained.size());
    };
    rig.machine.restart_mes();
    CHECK(rig.engines.resume(&report) == EngineStep::kNone && rig.engines.running());
    CHECK(rig.machine.psp->trainings.size() == 2 && !rig.machine.psp->trainings[1].long_train && rig.machine.psp->trainings[1].offset == area);
    CHECK(at_short == trained);
    CHECK(report.training_operations == (amd_fw::kTrainShort | amd_fw::kTrainRestore) && rig.engines.psp()->training_cache_valid());

    // A short training the PSP refuses: the resume fails at the training, the cache is no longer trusted.
    CHECK(rig.engines.suspend() == EngineStep::kNone);
    rig.machine.psp->training_status = 0x0017;
    rig.machine.restart_mes();
    CHECK(rig.engines.resume(&report) == EngineStep::kPsp && report.psp == PspBootError::kLoad);
    CHECK(report.psp_load == amd_fw::PspLoadStep::Training && report.training_step == amd_fw::TrainingStep::Command);
    CHECK(rig.clean());
  }
  {
    // A long training the PSP refuses: the start fails at step 1, the BIST range is written back all the same, nothing is kept.
    Rig rig;
    drivertest::FakeNavi4xMmVram mm(rig.gpu.regs, rig.vram);
    rig.vram.fill(0, kBist, 0x5A);
    rig.machine.psp->training_status = 1;
    rig.machine.psp->on_training = [&](const drivertest::FakeNavi4xPsp::Training&) { rig.vram.fill(0, kBist, 0xEE); };
    EngineReport report;
    CHECK(rig.engines.start(in, rig.firmware, EngineConfig(), &report) == EngineStep::kPsp && report.psp == PspBootError::kLoad);
    CHECK(report.psp_load == amd_fw::PspLoadStep::Training && report.training_step == amd_fw::TrainingStep::Command);
    CHECK(report.training_operations == (amd_fw::kTrainLong | amd_fw::kTrainSave));
    const std::vector<uint8_t> low = rig.vram.snapshot(0, kBist);
    CHECK(low.size() == kBist && std::all_of(low.begin(), low.end(), [](uint8_t v) { return v == 0x5A; }));
    CHECK(rig.machine.psp->stages.empty() && rig.clean());
  }
  {
    // Out of device memory at each allocation up to the training: the one that fails the 32 MiB copy of the BIST range stops the
    // training before its command; every failure gives everything back.
    bool bist_refused = false;
    for (uint32_t n = 0; n < 64 && !bist_refused; ++n) {
      Rig rig;
      drivertest::FakeNavi4xMmVram mm(rig.gpu.regs, rig.vram);
      rig.arena.fail_after(n, true);
      EngineReport report;
      const EngineStep step = rig.engines.start(in, rig.firmware, EngineConfig(), &report);
      rig.arena.clear_failures();
      if (report.training_step == amd_fw::TrainingStep::BistSave) {
        bist_refused = true;
        CHECK(step == EngineStep::kPsp && rig.machine.psp->trainings.empty() && rig.clean());
      }
      if (!rig.machine.psp->trainings.empty()) break;   // past the training without meeting it
    }
    CHECK(bist_refused);
  }
  {
    // An area that is not free video memory (it overlaps the pre-OS reservation at offset 0): refused at step 2.
    Rig rig;
    EngineInputs bad = in;
    bad.training_area = TrainingArea{0, 1ull << 20};
    EngineReport report;
    CHECK(rig.engines.start(bad, rig.firmware, EngineConfig(), &report) == EngineStep::kMemory && report.memory == MemoryStatus::kBadLayout);
    CHECK(rig.machine.psp->trainings.empty() && rig.clean());
  }
  {
    // Only the PSP trains: a direct load ignores the request.
    Rig rig;
    EngineConfig config;
    config.load = FirmwareLoad::kDirect;
    CHECK(rig.engines.start(in, rig.firmware, config) == EngineStep::kNone && rig.machine.psp->trainings.empty());
    CHECK(rig.engines.memory().vram().reserve(area, 0x1000));   // and the area is not reserved
  }
  {
    // Training not asked for: no bootloader training command, no cache.
    Rig rig;
    CHECK(rig.start() == EngineStep::kNone && rig.machine.psp->trainings.empty() && rig.engines.psp()->training_cache().empty());
    CHECK(!rig.engines.psp()->training_cache_valid());
  }
}

// --- 15.8 RAS and 13.2 LSDMA in the bring-up ------------------------------------------------------------------------------------------------------

void test_ras_and_lsdma() {
  constexpr uint32_t kUmcBase = 0x00054000;
  auto table = std::make_unique<amd_core::DiscoveryTable>();
  table->valid = true;
  for (uint8_t i = 0; i < 2; ++i) {
    amd_core::IpEntry& e = table->entries[table->entry_count++];
    e.hw_id = amd_core::hwid::kUmc;
    e.instance = i;
    e.base_count = 1;
    e.base[0] = kUmcBase;
  }
  const uint32_t first_counter = (kUmcBase + umc::kGeccErrCnt) * 4;
  auto umc_index_writes = [&](Rig& rig) {
    uint32_t n = 0;
    for (uint64_t v : rig.writes(reg::kBifBx0PcieIndex)) n += v == first_counter;
    return n;
  };
  {
    Rig rig;
    EngineInputs in = Rig::inputs();
    in.table = table.get();
    in.lsdma = amd_core::IpVersion{7, 0, 0};
    EngineConfig config;
    config.ras_df = true;
    CHECK(rig.engines.start(in, rig.firmware, config) == EngineStep::kNone && no_errors(rig));
    // MP0 14.0.3: the UMC counters are set up (2 instances, 4 channels), the ATHUB event enabled, LSDMA memory power on with the gating.
    CHECK(rig.engines.umc() != nullptr && rig.engines.umc()->layout().channels() == 4);
    CHECK(umc_index_writes(rig) == 1);
    CHECK(rig.engines.athub_fatal().enabled() && (rig.peek(reg::kBifBx0BifDoorbellIntCntl) & (1u << 26)) == 0);
    CHECK((rig.peek(reg::kLsdmaMemPowerCtrl) & 1u) == 1 && rig.engines.lsdma().present());
    // A DF ECC interrupt runs the query (the counter read and written back).
    rig.push_iv(ih_client::kDf, ih_source::kEcc, 0);
    CHECK(rig.engines.service_interrupts() == 1);
    EngineEvents events = rig.engines.events();
    CHECK(events.ras == 1 && events.ecc_queries == 1 && umc_index_writes(rig) == 3);   // init, query read, write-back
    // The ATHUB fatal-error status is seen after a pass: cleared, counted, a reset requested once.
    rig.gpu.regs.poke_bits(rig.gpu.at(reg::kBifBx0BifDoorbellIntCntl), 1u << 2);
    (void)rig.engines.service_interrupts();
    events = rig.engines.events();
    CHECK(events.fatal_events == 1 && events.reset_requested);
    CHECK((rig.peek(reg::kBifBx0BifDoorbellIntCntl) & (1u << 18)) != 0);
    rig.engines.stop();
    CHECK(rig.clean() && rig.engines.umc() == nullptr && !rig.engines.athub_fatal().enabled());
    CHECK((rig.peek(reg::kLsdmaMemPowerCtrl) & 1u) == 0);
  }
  {
    // RAS turned off by the configuration.
    Rig rig;
    EngineInputs in = Rig::inputs();
    in.table = table.get();
    EngineConfig config;
    config.ras = false;
    CHECK(rig.engines.start(in, rig.firmware, config) == EngineStep::kNone);
    CHECK(rig.engines.umc() == nullptr && umc_index_writes(rig) == 0 && !rig.engines.athub_fatal().enabled());
    // No LSDMA version given: the block is treated as absent, its memory power untouched.
    CHECK(!rig.engines.lsdma().present() && rig.writes(reg::kLsdmaMemPowerCtrl).empty());
    // The ECC interrupt then only counts.
    rig.push_iv(ih_client::kDf, ih_source::kEcc, 0);
    CHECK(rig.engines.service_interrupts() == 1 && rig.engines.events().ras == 1 && rig.engines.events().ecc_queries == 0);
  }
}

// --- 15.4 BACO runtime power management (FirmwarePspSmu 15.8, 15.10) ------------------------------------------------------------------------

void test_runtime_pm() {
  using Message = amd_fw::swsmu::Message;
  constexpr uint32_t kScratch0 = 0x5C9;
  const uint64_t scratch6 = (uint64_t{kScratch0} + 6) * 4;
  const uint32_t smc = amd_fw::psp_fw_type(amd_fw::IpVersion{14, 0, 3}, amd_fw::UcodeId::Smc);
  auto smc_loads = [&](const Rig& rig) {
    uint32_t n = 0;
    for (uint32_t type : rig.machine.psp->loaded_types()) n += type == smc;
    return n;
  };
  {   // No BIOS scratch base (no video BIOS): no runtime PM, nothing touched.
    Rig rig;
    CHECK(rig.start() == EngineStep::kNone && !rig.engines.runtime_pm_available());
    EngineReport report;
    CHECK(rig.engines.runtime_suspend(false, &report) == EngineStep::kSmu && report.smu_status == amd_fw::SmuStatus::NotSupported);
    CHECK(rig.engines.running() && !rig.engines.suspended() && rig.machine.smu->count(Message::EnterBaco) == 0);
    CHECK(rig.engines.runtime_resume() == EngineStep::kNotReady);
  }
  Rig rig;
  EngineInputs in = Rig::inputs();
  in.bios_scratch0 = kScratch0;
  CHECK(rig.engines.runtime_suspend(false) == EngineStep::kNotReady);   // not started
  CHECK(rig.engines.start(in, rig.firmware, EngineConfig()) == EngineStep::kNone && rig.engines.runtime_pm_available());
  CHECK(smc_loads(rig) == 1);
  // Down as for S3, then BAMACO (the table has BACO and MACO).
  CHECK(rig.engines.runtime_suspend(false) == EngineStep::kNone);
  CHECK(rig.engines.suspended() && rig.engines.runtime_suspended() && !rig.engines.running() && !rig.engines.runtime_pm_available());
  CHECK(rig.machine.smu->arguments_of(Message::EnterBaco) == std::vector<uint32_t>({2}));
  CHECK(!rig.engines.ih().enabled() && !rig.engines.memory().enabled() && !rig.doorbell_aperture());
  CHECK(rig.engines.runtime_suspend(false) == EngineStep::kNotReady);
  CHECK(rig.engines.resume() == EngineStep::kNotReady);   // out of BACO only through runtime_resume()
  // Out: ExitBaco and the scratch registers, then the bring-up without the S3 check (no 100 ms double read: the driver powered the chip
  // down itself) and without loading the PMFW again.
  rig.gpu.regs.poke(scratch6, 0x77);
  rig.machine.restart_mes();
  EngineReport report;
  const uint64_t reads81 = rig.gpu.regs.read_count(rig.gpu.at(reg::kMpaspSmnC2pmsg81));
  CHECK(rig.engines.runtime_resume(&report) == EngineStep::kNone && rig.engines.running() && !rig.engines.runtime_suspended());
  CHECK(rig.gpu.regs.read_count(rig.gpu.at(reg::kMpaspSmnC2pmsg81)) - reads81 < 2);
  CHECK(no_errors(rig));
  CHECK(rig.machine.smu->count(Message::ExitBaco) == 1 && rig.gpu.regs.peek(scratch6) == 0);
  CHECK(smc_loads(rig) == 1);   // PspLoadOptions::runtime_pm_baco
  CHECK(rig.engines.smu() && rig.engines.smu()->temperature_millicelsius() == 45000 && rig.engines.runtime_pm_available());
  CHECK(rig.engines.sdma_ring(0)->ring_test() == SdmaStatus::kOk);
  // With audio: ArmD3 in and out.
  CHECK(rig.engines.runtime_suspend(true) == EngineStep::kNone && rig.machine.smu->count(Message::EnterBaco) == 1);
  rig.machine.restart_mes();
  const EngineStep audio_step = rig.engines.runtime_resume(&report);
  if (audio_step != EngineStep::kNone) printf("  runtime resume: %s, smu %s\n", engine_step_name(audio_step), amd_fw::smu_status_name(report.smu_status));
  CHECK(no_errors(rig));
  CHECK(audio_step == EngineStep::kNone && rig.machine.smu->arguments_of(Message::ArmD3) == std::vector<uint32_t>({2, 3}));
  // The SMU refuses BACO: the blocks are down as for S3 and resume() brings them back.
  rig.machine.smu->failing.insert(Message::EnterBaco);
  CHECK(rig.engines.runtime_suspend(false, &report) == EngineStep::kSmu && report.smu_status != amd_fw::SmuStatus::Ok);
  CHECK(rig.engines.suspended() && !rig.engines.runtime_suspended());
  rig.machine.smu->failing.clear();
  rig.machine.restart_mes();
  CHECK(rig.engines.resume() == EngineStep::kNone && rig.engines.running());
  // ExitBaco refused: the engines stop.
  CHECK(rig.engines.runtime_suspend(false) == EngineStep::kNone);
  rig.machine.restart_mes();
  rig.machine.smu->failing.insert(Message::ExitBaco);
  CHECK(rig.engines.runtime_resume(&report) == EngineStep::kSmu && rig.clean());
  rig.machine.smu->failing.clear();
  // stop() while in BACO leaves BACO first.
  Rig other;
  CHECK(other.engines.start(in, other.firmware, EngineConfig()) == EngineStep::kNone && other.engines.runtime_suspend(false) == EngineStep::kNone);
  other.engines.stop();
  CHECK(other.machine.smu->count(Message::ExitBaco) == 1 && other.clean() && !other.engines.runtime_suspended());
}

// --- threads -----------------------------------------------------------------------------------------------------------------------------------

void test_threads() {
  Rig rig;
  CHECK(rig.start() == EngineStep::kNone);
  std::mutex device_side;   // one device writes the IH ring
  std::atomic<int> submitted{0}, failed{0};
  std::atomic<bool> stop{false};
  std::thread service([&] {
    while (!stop.load()) (void)rig.engines.service_interrupts();
    (void)rig.engines.service_interrupts();
  });
  auto submitter = [&](AmdNavi4xCpRing& ring, uint32_t me, uint32_t pipe, uint32_t queue) {
    for (int i = 0; i < 40; ++i) {
      uint64_t sequence = 0;
      CpStatus status = ring.emit_fence(true, &sequence);
      while (status == CpStatus::kFull) status = ring.emit_fence(true, &sequence);
      {
        std::lock_guard<std::mutex> guard(device_side);
        rig.push_iv(ih_client::kGrbmCp, ih_source::kCpEndOfPipe, Rig::cp_ring_id(me, pipe, queue));
      }
      if (status != CpStatus::kOk || ring.wait(sequence, 10'000'000) != CpStatus::kOk) failed.fetch_add(1);
      submitted.fetch_add(1);
    }
  };
  std::thread a([&] { submitter(*rig.engines.gfx_ring(), 0, 0, 0); });
  std::thread b([&] { submitter(*rig.engines.compute_ring(1), 1, 1, 0); });
  a.join();
  b.join();
  stop.store(true);
  service.join();
  CHECK(submitted.load() == 80 && failed.load() == 0);
  const EngineEvents events = rig.engines.events();
  CHECK(events.end_of_pipe == 80 && events.unmatched_end_of_pipe == 0);
  rig.engines.stop();
  CHECK(rig.clean() && no_errors(rig));
}

// --- 15.4: a hung kernel ring recovered through the CS schedulers' time-out ----------------------------------------------------------------
struct CsJobs {
  Rig& rig;
  AmdNavi4xGartBuffer ibuf;
  explicit CsJobs(Rig& r) : rig(r), ibuf(r.arena, r.engines.memory().gart()) {
    CHECK(ibuf.allocate(4096) == CpStatus::kOk);
    for (uint32_t& word : ibuf.words(0, 1024)) word = amd_core::pm4::kPaddingNop;
  }
  ~CsJobs() { ibuf.release(); }
  amd_core::AmdFenceRef push(amd_core::AmdCoreScheduler& sched, amd_core::AmdCoreScheduler::Entity* entity) {
    AmdNavi4xCsDevice* cs = rig.engines.cs_device();
    amd_core::AmdCsJob* job = cs->jobs().create();
    CHECK(job != nullptr);
    CHECK(job->ibs.push_back(amd_core::AmdCsIb{ibuf.gpu_address(), 256, 0}));
    job->vm.owner = 1;
    job->vm.pd_address = 0x0000000200000001ull;
    job->vm.pasid = 0x101;
    amd_core::AmdFenceRef done = job->finished;
    uint64_t fence = 0;
    CHECK(sched.push(entity, amd_core::AmdCoreCsJobs::cookie_of(job), ArrayView<const amd_core::SchedDependency>(), &fence) == 0);
    return done;
  }
};

void test_ring_recovery() {
  const amd_core::mes::MesLayout& L = amd_core::mes_layout(amd_core::MesGeneration::kMes12);
  Rig rig;
  CHECK(rig.start() == EngineStep::kNone);
  AmdNavi4xCsDevice* cs = rig.engines.cs_device();
  CHECK(cs != nullptr);
  if (!cs) return;
  // The graphics command processor comes back at the driver's write pointer once its queue is mapped again (15.4: the descriptor
  // restored, the ring cleared).
  bool hung = false;
  uint32_t resets = 0;
  rig.machine.mes_scheduler->on_frame = [&](uint32_t opcode, const std::vector<uint32_t>&) {
    resets += opcode == L.op_reset;
    if (opcode == L.op_add_queue && hung) {
      hung = false;
      rig.machine.cp[0]->skip_to(rig.engines.gfx_ring()->ring()->write_pointer());
    }
  };
  // The GFXHUB acknowledges every job's invalidation at once (the model has no hub behind the CP's register waits).
  const HubRegisters& h = hub_registers(Hub::kGfx);
  for (uint32_t engine = 0; engine <= kCpuFlushEngine; ++engine) rig.gpu.regs.poke(rig.gpu.at(engine_register(h, h.inv_ack0, engine)), 0xFFFF);
  // CP_VMID_RESET's request bits clear once the CP has carried the reset out.
  const uint64_t vmid_reset = rig.gpu.at(reg::kCpVmidReset);
  rig.gpu.regs.define(vmid_reset).on_write([&rig, vmid_reset](uint64_t) { rig.gpu.regs.poke(vmid_reset, 0); });
  CsJobs jobs(rig);
  amd_core::AmdCoreScheduler& sched = *cs->scheduler(0);
  amd_core::AmdCoreScheduler::Entity* entity = sched.create_entity(amd_core::SchedPriority::kNormal, nullptr);
  CHECK(entity != nullptr);
  // A job runs normally.
  amd_core::AmdFenceRef first = jobs.push(sched, entity);
  cs->run();
  cs->run();
  CHECK(first->signaled() && first->error() == 0);

  // 1. The queue level through MES (RESET with reset_legacy_gfx, then ADD_QUEUE again and the ring test).
  rig.machine.cp[0]->running = false;
  hung = true;
  amd_core::AmdFenceRef stuck = jobs.push(sched, entity);
  amd_core::AmdFenceRef behind = jobs.push(sched, entity);
  cs->run();
  rig.gpu.time.advance(60'000'000);
  cs->run();
  cs->run();
  // The model's scheduler firmware (version 0x8C) is below the MES reset gate, the RS64 images above the register-reset gate: the
  // register form of 15.4 (the graphics index mutex, CP_VMID_RESET for VMID 0 and queue 0 of pipe 0).
  CHECK(!rig.engines.feature_gates().mes_queue_reset && rig.engines.feature_gates().kernel_queue_reset);
  CHECK(resets == 0 && !hung);
  const std::vector<uint64_t> vmid_resets = rig.writes(reg::kCpVmidReset);
  CHECK(!vmid_resets.empty() && vmid_resets.back() == cp_vmid_reset_value(0, 0, 0));
  CHECK(stuck->signaled() && stuck->error() == amd_core::sched_err::kEtime);
  CHECK(behind->signaled() && behind->error() == 0);
  EngineEvents events = rig.engines.events();
  CHECK(events.queue_recoveries == 1 && events.pipe_recoveries == 0 && !events.reset_requested && rig.engines.gpu_resets() == 1);
  CHECK(rig.engines.ring_recovery().last().level == RingRecoveryLevel::kQueue);
  CHECK(no_errors(rig));

  // 2. The graphics index mutex is never granted (the queue form fails with kMutex): the graphics pipe is reset by registers (PFP and ME
  // pipe 0 resets set then cleared) and mapped again.
  rig.gpu.regs.define(rig.gpu.at(reg::kCpGfxIndexMutex)).on_read([](uint64_t) -> uint64_t { return 0x3; });
  const size_t cntl_writes = rig.writes(reg::kCpMeCntl).size();
  rig.machine.cp[0]->running = false;
  hung = true;
  stuck = jobs.push(sched, entity);
  cs->run();
  rig.gpu.time.advance(60'000'000);
  cs->run();
  cs->run();
  CHECK(stuck->signaled() && stuck->error() == amd_core::sched_err::kEtime && !hung);
  const std::vector<uint64_t> cntl = rig.writes(reg::kCpMeCntl);
  const uint32_t pipe0 = reg::kCpMeCntl_PfpPipe0Reset.mask() | reg::kCpMeCntl_MePipe0Reset.mask();
  CHECK(cntl.size() >= cntl_writes + 2 && (cntl[cntl_writes] & pipe0) == pipe0 && (cntl[cntl_writes + 1] & pipe0) == 0);
  events = rig.engines.events();
  CHECK(events.queue_recoveries == 1 && events.pipe_recoveries == 1 && rig.engines.gpu_resets() == 2 && !events.reset_requested);
  CHECK(rig.engines.ring_recovery().last().level == RingRecoveryLevel::kPipe &&
        rig.engines.ring_recovery().last().queue == QueueResetStatus::kMutex);
  amd_core::AmdFenceRef after = jobs.push(sched, entity);
  cs->run();
  cs->run();
  CHECK(after->signaled() && after->error() == 0);

  // 3. The pipe does not go idle either: the ring is lost and the full reset is asked for; the compute rings run on.
  rig.machine.cp[0]->running = false;
  hung = true;
  rig.gpu.regs.poke(rig.gpu.at(reg::kCpGfxHqdActive), 1);
  stuck = jobs.push(sched, entity);
  cs->run();
  rig.gpu.time.advance(60'000'000);
  cs->run();
  CHECK(stuck->signaled() && stuck->error() == amd_core::sched_err::kEnodev && sched.dead());
  events = rig.engines.events();
  CHECK(events.ring_reset_failed && events.reset_requested && rig.engines.gpu_resets() == 2);
  CHECK(rig.engines.ring_recovery().last().level == RingRecoveryLevel::kFailed &&
        rig.engines.ring_recovery().last().pipe == QueueResetStatus::kTimeout);
  amd_core::AmdCoreScheduler& compute = *cs->scheduler(1);
  amd_core::AmdCoreScheduler::Entity* centity = compute.create_entity(amd_core::SchedPriority::kNormal, nullptr);
  amd_core::AmdFenceRef cjob = jobs.push(compute, centity);
  cs->run();
  cs->run();
  CHECK(cjob->signaled() && cjob->error() == 0);
  compute.destroy_entity(centity, 0);
  sched.destroy_entity(entity, 0);
  rig.machine.mes_scheduler->on_frame = nullptr;
  rig.gpu.regs.poke(rig.gpu.at(reg::kCpGfxHqdActive), 0);
  jobs.ibuf.release();
  rig.engines.stop();
  CHECK(rig.clean());

  // Scheduler firmware at the MES reset gate (0x8D): the queue is reset through the RESET message (reset_legacy_gfx) instead.
  Rig mes;
  mes.gpu.regs.define(mes.gpu.at(reg::kCpMesGp3Lo)).on_read([&mes](uint64_t) -> uint64_t {
    const uint32_t pipe = reg::kGrbmGfxCntl_Pipeid.take(static_cast<uint32_t>(mes.gpu.regs.peek(mes.gpu.at(reg::kGrbmGfxCntl))));
    return pipe == 1 ? 0x0000C07Au : 0x0000C08Du;
  });
  CHECK(mes.start() == EngineStep::kNone && mes.engines.feature_gates().mes_queue_reset);
  AmdNavi4xCsDevice* mcs = mes.engines.cs_device();
  CHECK(mcs != nullptr);
  if (!mcs) return;
  for (uint32_t engine = 0; engine <= kCpuFlushEngine; ++engine) mes.gpu.regs.poke(mes.gpu.at(engine_register(h, h.inv_ack0, engine)), 0xFFFF);
  bool mes_hung = true;
  std::vector<uint32_t> reset_frame;
  mes.machine.mes_scheduler->on_frame = [&](uint32_t opcode, const std::vector<uint32_t>& frame) {
    if (opcode == L.op_reset) reset_frame = frame;
    if (opcode == L.op_add_queue && mes_hung) {
      mes_hung = false;
      mes.machine.cp[0]->skip_to(mes.engines.gfx_ring()->ring()->write_pointer());
    }
  };
  const size_t mutex_writes = mes.writes(reg::kCpGfxIndexMutex).size();
  {
    CsJobs mjobs(mes);
    amd_core::AmdCoreScheduler& msched = *mcs->scheduler(0);
    amd_core::AmdCoreScheduler::Entity* mentity = msched.create_entity(amd_core::SchedPriority::kNormal, nullptr);
    mes.machine.cp[0]->running = false;
    amd_core::AmdFenceRef mstuck = mjobs.push(msched, mentity);
    amd_core::AmdFenceRef mbehind = mjobs.push(msched, mentity);
    mcs->run();
    mes.gpu.time.advance(60'000'000);
    mcs->run();
    mcs->run();
    CHECK(!reset_frame.empty() && !mes_hung);
    CHECK(mes.writes(reg::kCpGfxIndexMutex).size() == mutex_writes);   // no register form
    CHECK(mstuck->signaled() && mstuck->error() == amd_core::sched_err::kEtime && mbehind->signaled() && mbehind->error() == 0);
    CHECK(mes.engines.events().queue_recoveries == 1 && mes.engines.gpu_resets() == 1);
    CHECK(no_errors(mes));
    msched.destroy_entity(mentity, 0);
  }
  mes.machine.mes_scheduler->on_frame = nullptr;
  mes.engines.stop();
  CHECK(mes.clean());
}

}  // namespace

int main() {
  setvbuf(stdout, nullptr, _IONBF, 0);
  test_psp_bringup();
  test_separate_mes_images();
  test_direct_load();
  test_backdoor_autoload();
  test_missing_and_bad_firmware();
  test_refused_configurations();
  test_block_failures();
  test_allocation_failures();
  test_suspend_resume();
  test_memory_training();
  test_ras_and_lsdma();
  test_runtime_pm();
  test_threads();
  test_ring_recovery();
  if (g_failed != 0) {
    printf("AmdNavi4xEnginesTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi4xEnginesTest: all passed\n");
  return 0;
}
