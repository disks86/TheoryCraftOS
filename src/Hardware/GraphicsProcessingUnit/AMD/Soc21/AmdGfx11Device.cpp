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

#include "Hardware/GraphicsProcessingUnit/AMD/Soc21/AmdGfx11Device.hpp"

namespace hardware {

namespace {
// gc_11_5_0_offset.h; RLC_RLCS_BOOTLOAD_STATUS at its graphics 11.0.1 place, as gfx_v11_0.c reads it on 11.5.x.
constexpr uint8_t kGcSegment0 = 0, kGcSegment1 = 1;
constexpr uint32_t kCpStat = 0x0f40, kRlcBootloadStatus = 0x4e7e;
constexpr uint32_t kBootloadComplete = 0x80000000u;
constexpr uint64_t kBootloadWaitUs = 2000000;
// SMU 14.0.0 (smu_v14_0_0_ppt.c): the mailbox in MP1's first segment, the message that has the IMU power graphics up, and its argument.
constexpr uint32_t kSmuMessage = 0x0282, kSmuArgument = 0x0292, kSmuResponse = 0x029a;
constexpr uint16_t kSmuEnableGfxImu = 0x16;
constexpr uint32_t kSmuGfxoffEnable = 1;   // ENABLE_IMU_ARG_GFXOFF_ENABLE
constexpr uint32_t kSmuResponseOk = 1;
constexpr uint64_t kSmuWaitUs = 2000000;   // usec_timeout * 20   // gfx_v11_0_wait_for_rlc_autoload_complete: usec_timeout polls of 1 us in amdgpu; slower here is only time
}  // namespace

const char* AmdGfx11Device::step_name(Step step) {
  switch (step) {
    case Step::None: return "start";
    case Step::Blocks: return "blocks";
    case Step::Memory: return "memory hub";
    case Step::Psp: return "PSP ring";
    case Step::Toc: return "table of contents";
    case Step::Tmr: return "trusted memory";
    case Step::Firmware: return "firmware";
    case Step::Autoload: return "RLC autoload";
    case Step::Smu: return "SMU (graphics power-up)";
    case Step::Bootload: return "graphics boot";
    case Step::GraphicsHub: return "graphics hub";
    case Step::ClearState: return "clear state";
    case Step::Mes: return "MES";
    case Step::UserQueue: return "user queues";
    case Step::KiqRing: return "KIQ";
    case Step::KiqTest: return "KIQ ring test";
    case Step::ComputeRing: return "compute ring";
    case Step::ComputeTest: return "compute ring test";
    case Step::ComputeIb: return "compute IB test";
    case Step::Dispatch: return "compute dispatch";
    case Step::GfxRing: return "gfx ring";
    case Step::GfxTest: return "gfx ring test";
    case Step::SdmaRing: return "SDMA ring";
    case Step::SdmaTest: return "SDMA ring test";
    case Step::Draw: return "draw";
    case Step::Done: return "done";
  }
  return "?";
}

bool AmdGfx11Device::supported(const AmdIpDiscoveryInfo& d) {
  const AmdIpBlock* gc = d.find(kAmdHwIdGc);
  const AmdIpBlock* mp0 = d.find(kAmdHwIdMp0);
  const AmdIpBlock* mmhub = d.find(kAmdHwIdMmhub);
  const AmdIpBlock* mp1 = d.find(kAmdHwIdMp1);
  if (!mp1 || mp1->instance.base_count < 1 || mp1->version.major != 14) return false;   // (SMU 14.0: the mailbox smu_v14_0_0 uses)
  if (!d.valid || !gc || !mp0 || !mmhub || gc->instance.base_count < 2 || mp0->instance.base_count < 1 || mmhub->instance.base_count < 2) return false;
  if (mmhub->version.major != 3 || mmhub->version.minor != 3) return false;   // (MMHUB 3.3: the registers kAmdMmhub33 knows)
  const bool gc_11_5 = gc->version.major == 11 && gc->version.minor == 5;
  // MP0 versions amdgpu drives with psp_v13_0 and LOAD_TOC (psp_init_toc_microcode): 13.0.1/3/5/8/11, 14.0.0/1/4.
  const AmdIpVersion v = mp0->version;
  const bool psp13 = (v.major == 13 && v.minor == 0 && (v.revision == 1 || v.revision == 3 || v.revision == 5 || v.revision == 8 || v.revision == 11)) ||
                     (v.major == 14 && v.minor == 0 && (v.revision == 0 || v.revision == 1 || v.revision == 4));
  return gc_11_5 && psp13;
}

uint64_t AmdGfx11Device::mp0_base(const AmdIpDiscoveryInfo& d) {
  const AmdIpBlock* mp0 = d.find(kAmdHwIdMp0);
  return mp0 && mp0->instance.base_count ? mp0->instance.base[0] : 0;
}

AmdGfx11Rings::Bases AmdGfx11Device::gc_bases(const AmdIpDiscoveryInfo& d) {
  const AmdIpBlock* gc = d.find(kAmdHwIdGc);
  AmdGfx11Rings::Bases b;
  if (gc && gc->instance.base_count >= 2) {
    b.gc0 = gc->instance.base[0];
    b.gc1 = gc->instance.base[1];
  }
  // (amdgpu's reg_offset for SET_HW_RESOURCES: the bases the table lists, 0 past them.)
  auto copy = [&d](uint16_t id, uint64_t (&out)[5]) {
    const AmdIpBlock* block = d.find(id);
    for (uint32_t i = 0; block && i < 5 && i < block->instance.base_count; ++i) out[i] = block->instance.base[i];
  };
  copy(kAmdHwIdGc, b.gc);
  copy(kAmdHwIdMmhub, b.mmhub);
  copy(kAmdHwIdOsssys, b.osssys);
  return b;
}

bool AmdGfx11Device::register_address(uint16_t hw_id, uint8_t segment, uint32_t offset, uint32_t* dword) const {
  const AmdIpBlock* block = discovery_.find(hw_id);
  if (!block || segment >= block->instance.base_count) [[unlikely]] return false;
  const uint64_t address = block->instance.base[segment] + offset;
  if (address >= bar_dwords_) [[unlikely]] return false;
  *dword = static_cast<uint32_t>(address);
  return true;
}

AmdGfx11Device::Report AmdGfx11Device::start(const AmdGfx11Files& files, ConstByteView toc_file, const VideoMemory& vram) {
  Report r;
  const uint64_t began = now();
  auto finish = [&](Step step, AmdPspError e) {
    if (hub_on_) r.hub_after = AmdVmHub(regs_, mmhub_base_, kAmdMmhub33).state();
    if (gfxhub_on_) r.gfxhub_after = AmdVmHub(regs_, gc_bases(discovery_).gc0, kAmdGfxhub115).state();
    if (step != Step::Blocks) {
      const uint64_t mp0 = mp0_base(discovery_);
      r.psp_mailbox = regs_.read(static_cast<uint32_t>(mp0 + AmdPsp13::kC2pmsg64));
      r.psp_wptr = regs_.read(static_cast<uint32_t>(mp0 + AmdPsp13::kC2pmsg67));
    }
    r.step = step;
    r.error = e;
    r.psp_status = psp_.last_status();
    r.microseconds = now() - began;
    return r;
  };
  uint32_t cp_stat = 0, bootload = 0;
  const uint32_t mp0_end = static_cast<uint32_t>(mp0_base(discovery_) + AmdPsp13::kC2pmsg81);
  if (running_ || !supported(discovery_) || !register_address(kAmdHwIdGc, kGcSegment0, kCpStat, &cp_stat) ||
      !register_address(kAmdHwIdGc, kGcSegment1, kRlcBootloadStatus, &bootload) || mp0_end >= bar_dwords_ || !rings_.bases_valid()) [[unlikely]]
    return finish(Step::Blocks, AmdPspError::BadState);
  AmdFirmwareImage images[kAmdGfx11MostImages];
  const uint32_t count = amd_gfx11_images(files, ArrayView<AmdFirmwareImage>(images), &r.image);
  const ConstByteView toc = amd_psp_toc_image(toc_file);
  if (count == 0 || toc.empty()) [[unlikely]] {
    if (toc.empty()) r.image = "table of contents";
    return finish(Step::Firmware, AmdPspError::BadFirmware);
  }
  // The memory hub first, as gmc_v11_0_hw_init does before the PSP starts: the GART table (empty: every page faults to the dummy page), the scratch page
  // of the system aperture, and the dummy page, all in the video memory.
  {
    const AmdIpBlock* mmhub = discovery_.find(kAmdHwIdMmhub);
    mmhub_base_ = mmhub->instance.base[1];
    AmdVmHub hub(regs_, mmhub_base_, kAmdMmhub33);
    if (mmhub_base_ + hub.last_register() >= bar_dwords_ || vram.fb_end <= vram.fb_start) [[unlikely]] return finish(Step::Blocks, AmdPspError::BadState);
    r.hub_before = hub.state();
    const AmdCarveOut::Block table = memory_.allocate(AmdVmHub::gart_table_bytes(), 4096);
    const AmdCarveOut::Block scratch = memory_.allocate(4096, 4096), dummy = memory_.allocate(4096, 4096);
    if (!table.valid() || !scratch.valid() || !dummy.valid()) [[unlikely]] return finish(Step::Memory, AmdPspError::NoMemory);
    memory_.fill(table, 0, table.bytes, 0);
    memory_.fill(scratch, 0, scratch.bytes, 0);
    memory_.fill(dummy, 0, dummy.bytes, 0);
    AmdVmHubLayout& layout = layout_;
    layout.fb_start = vram.fb_start;
    layout.fb_end = vram.fb_end;
    layout.vram_base_offset = vram.system_base;
    layout.gart_start = AmdVmHub::gart_start();
    layout.gart_end = layout.gart_start + AmdVmHub::kGartBytes - 1;
    layout.gart_table_physical = table.physical;
    layout.scratch_physical = scratch.physical;
    layout.dummy_physical = dummy.physical;
    hub_on_ = true;
    if (!hub.enable(layout)) [[unlikely]] return finish(Step::Memory, AmdPspError::Timeout);
  }
  r.sos_version = psp_.trusted_os_version();
  AmdPspError e = psp_.start();
  if (e != AmdPspError::None) [[unlikely]] return finish(Step::Psp, e);
  running_ = true;
  e = psp_.load_toc(toc, &r.tmr_bytes);
  if (e != AmdPspError::None) [[unlikely]] return finish(Step::Toc, e);
  e = psp_.setup_tmr(r.tmr_bytes);
  r.tmr_mc = psp_.tmr().mc;
  if (e != AmdPspError::None) [[unlikely]] return finish(Step::Tmr, e);
  for (uint32_t i = 0; i < count; ++i) {
    e = psp_.load_firmware(images[i].type, images[i].bytes);
    if (e != AmdPspError::None) [[unlikely]] {
      r.image = images[i].name;
      return finish(Step::Firmware, e);
    }
    ++r.images;
  }
  e = psp_.autoload_rlc();
  if (e != AmdPspError::None) [[unlikely]] return finish(Step::Autoload, e);
  // smu_hw_init on an APU: smu_set_gfx_imu_enable has the SMU power graphics up through the IMU, which the RLC needs before it can boot. (amdgpu's first
  // message skips the check that a previous one is done: the SMU state is "init".)
  r.smu_response = smu_message(kSmuEnableGfxImu, kSmuGfxoffEnable, false);
  if (r.smu_response != kSmuResponseOk) [[unlikely]] return finish(Step::Smu, r.smu_response == 0 ? AmdPspError::Timeout : AmdPspError::Status);
  // gfx_v11_0_wait_for_rlc_autoload_complete: the command processor idle and the RLC's "boot load complete".
  const uint64_t start = now();
  for (uint64_t polls = 0;; ++polls) {
    r.cp_stat = regs_.read(cp_stat);
    r.bootload_status = regs_.read(bootload);
    if (r.cp_stat == 0 && (r.bootload_status & kBootloadComplete)) break;
    const uint64_t spent = clock_ ? now() - start : polls;
    if (spent >= kBootloadWaitUs) [[unlikely]] return finish(Step::Bootload, AmdPspError::Timeout);
  }

  // gfx_v11_0_hw_init after the autoload: the graphics hub (gfx_v11_0_gfxhub_enable, with the GART table the memory hub uses), the RLC's clear state
  // (gfx_v11_0_rlc_resume), then the rings (gfx_v11_0_cp_resume without async gfx rings or compute queues, and sdma_v6_0_start), each tested.
  const AmdGfx11Rings::Bases bases = gc_bases(discovery_);
  r.gc_base0 = bases.gc0;
  r.gc_base1 = bases.gc1;
  {
    AmdVmHub gfxhub(regs_, bases.gc0, kAmdGfxhub115);
    if (bases.gc0 + gfxhub.last_register() >= bar_dwords_) [[unlikely]] return finish(Step::Blocks, AmdPspError::BadState);
    r.gfxhub_before = gfxhub.state();
    gfxhub_on_ = true;
    if (!gfxhub.enable(layout_)) [[unlikely]] return finish(Step::GraphicsHub, AmdPspError::Timeout);
  }
  auto ring_step = [&](Step step, AmdGfx11Rings::Error e) {
    r.ring_error = e;
    return finish(step, e == AmdGfx11Rings::Error::NoMemory ? AmdPspError::NoMemory : e == AmdGfx11Rings::Error::Timeout ? AmdPspError::Timeout : AmdPspError::BadState);
  };
  // nbio_v7_11_enable_doorbell_aperture (soc21_common_hw_init), when there is a doorbell page to ring: NBIO's third base, RCC_DOORBELL_APER_EN bit 0.
  if (doorbells_) {
    r.doorbells = true;
    const AmdIpBlock* nbio = discovery_.find(kAmdHwIdNbif);
    constexpr uint32_t kDoorbellApertureEnable = 0x00c0;
    if (nbio && nbio->instance.base_count > 2 && nbio->instance.base[2] + kDoorbellApertureEnable < bar_dwords_) {
      const uint32_t reg = static_cast<uint32_t>(nbio->instance.base[2] + kDoorbellApertureEnable);
      r.nbio_doorbell_before = regs_.read(reg);
      regs_.write(reg, r.nbio_doorbell_before | 1);
      r.nbio_doorbell_after = regs_.read(reg);
    }
  }
  AmdGfx11Rings::Error re = rings_.init_clear_state();
  if (re != AmdGfx11Rings::Error::None) [[unlikely]] return ring_step(Step::ClearState, re);
  // The MES first, as amdgpu runs graphics 11 (gfx_v11_0_cp_resume with enable_mes_kiq): its KIQ, its scheduler, then the queues it maps. If
  // any of that fails, everything is stopped and the MEC's KIQ is brought up instead (gfx_v11_0_kiq_resume), so the rest is still tried.
  const uint64_t mes_sched = amd_gfx11_mes_start(files.mes), mes_kiq = amd_gfx11_mes_start(files.mes1);
  AmdGfx11Rings::Error mes_error = AmdGfx11Rings::Error::None;
  if (mes_sched != 0 && mes_kiq != 0) {
    r.mes_tried = true;
    rings_.set_mes_start(mes_sched, mes_kiq);
    mes_error = rings_.start_kiq(true);
    if (mes_error != AmdGfx11Rings::Error::None) [[unlikely]] {
      r.mes.step = AmdGfx11Rings::MesStep::KiqTest;
    } else if ((mes_error = rings_.test_kiq(&r.mes_kiq)) != AmdGfx11Rings::Error::None) [[unlikely]] {
      r.mes.step = AmdGfx11Rings::MesStep::KiqTest;
    } else {
      mes_error = rings_.start_mes(&r.mes);
    }
    r.mes_used = mes_error == AmdGfx11Rings::Error::None;
    if (!r.mes_used) [[unlikely]] rings_.stop();
  }
  // Then the gfx queues, then the compute queue (which needs only the MEC running); the first failure is reported, after the rest and SDMA
  // have been tried anyway: the engines are independent, and every result says more than one.
  Step cp_step = Step::None;
  AmdGfx11Rings::Error cp_error = AmdGfx11Rings::Error::None;
  if (r.mes_used) {
    r.kiq = r.mes_kiq;
  } else {
    cp_error = rings_.start_kiq(false);
  }
  if (cp_error != AmdGfx11Rings::Error::None) [[unlikely]] {
    cp_step = Step::KiqRing;
  } else if (!r.mes_used && (cp_error = rings_.test_kiq(&r.kiq)) != AmdGfx11Rings::Error::None) [[unlikely]] {
    cp_step = Step::KiqTest;
  } else if ((cp_error = rings_.start_gfx()) != AmdGfx11Rings::Error::None) [[unlikely]] {
    cp_step = Step::GfxRing;
  } else if (r.gfx_tested = true; (cp_error = rings_.test_gfx(&r.gfx)) != AmdGfx11Rings::Error::None) [[unlikely]] {
    cp_step = Step::GfxTest;
  }
  if (rings_.kiq_running()) {
    Step failed = Step::None;
    AmdGfx11Rings::Error e = rings_.start_compute(&r.compute_load);
    if (e != AmdGfx11Rings::Error::None) [[unlikely]] {
      failed = Step::ComputeRing;
    } else if (r.compute_tested = true; (e = rings_.test_compute(&r.compute)) != AmdGfx11Rings::Error::None) [[unlikely]] {
      failed = Step::ComputeTest;
    } else if (r.ib_tested = true; (e = rings_.test_ib(&r.ib)) != AmdGfx11Rings::Error::None) [[unlikely]] {
      failed = Step::ComputeIb;
    } else if (r.dispatch_tested = true; (e = rings_.test_dispatch(&r.dispatch)) != AmdGfx11Rings::Error::None) [[unlikely]] {
      failed = Step::Dispatch;
    }
    if (cp_step == Step::None && failed != Step::None) [[unlikely]] {
      cp_step = failed;
      cp_error = e;
    }
  }
  re = rings_.start_sdma();
  if (re == AmdGfx11Rings::Error::None) {
    r.sdma_tested = true;
    re = rings_.test_sdma(&r.sdma);
  }
  // Queues of processes, through the MES (a doorbell page is what moves them): the self-test of AmdGfx11Rings::test_user_queues.
  AmdGfx11Rings::Error user_error = AmdGfx11Rings::Error::None;
  if (r.mes_used && rings_.compute_running() && rings_.doorbells_mapped() && r.dispatch_tested && r.dispatch.mismatches == 0) {
    if (!user_pool_.valid() && !user_pool_.init(memory_, kUserPoolPages)) [[unlikely]] {
      r.user.step = AmdGfx11Rings::UserStep::Memory;
      user_error = AmdGfx11Rings::Error::NoMemory;
    } else {
      r.user_tried = true;
      HubFlusher hubs(*this);
      user_error = rings_.test_user_queues(user_pool_, hubs, &r.user);
    }
  }
  // Last, so a draw that hangs the graphics pipe cannot disturb the tests before it: one triangle through the NGG pipeline.
  AmdGfx11Rings::Error draw_error = AmdGfx11Rings::Error::None;
  if (cp_step == Step::None && rings_.gfx_running()) {
    r.draw_tried = true;
    draw_error = rings_.test_draw(&r.draw);
    draw_ok_ = draw_error == AmdGfx11Rings::Error::None && r.draw.step == AmdGfx11Rings::DrawStep::Done;
  }
  if (cp_step != Step::None) [[unlikely]] return ring_step(cp_step, cp_error);
  if (re != AmdGfx11Rings::Error::None) [[unlikely]] return ring_step(r.sdma_tested ? Step::SdmaTest : Step::SdmaRing, re);
  if (user_error != AmdGfx11Rings::Error::None) [[unlikely]] return ring_step(Step::UserQueue, user_error);
  if (draw_error != AmdGfx11Rings::Error::None) [[unlikely]] return ring_step(Step::Draw, draw_error);
  if (r.mes_tried && !r.mes_used) [[unlikely]] return ring_step(Step::Mes, mes_error);
  return finish(Step::Done, AmdPspError::None);
}

bool AmdGfx11Device::HubFlusher::flush_vmid(uint32_t vmid, uint32_t flush_type) {
  AmdVmHub gfxhub(device_.regs_, gc_bases(device_.discovery_).gc0, kAmdGfxhub115);
  AmdVmHub mmhub(device_.regs_, device_.mmhub_base_, kAmdMmhub33);
  const bool gfx = gfxhub.flush_tlb(vmid, flush_type);
  const bool mm = mmhub.flush_tlb(vmid, flush_type);
  return gfx && mm;
}

uint32_t AmdGfx11Device::smu_message(uint16_t message, uint32_t argument, bool wait_previous) {
  const AmdIpBlock* mp1 = discovery_.find(kAmdHwIdMp1);
  const uint64_t base = mp1->instance.base[0];
  if (base + kSmuResponse >= bar_dwords_) [[unlikely]] return 0;
  const uint32_t msg = static_cast<uint32_t>(base + kSmuMessage), arg = static_cast<uint32_t>(base + kSmuArgument), resp = static_cast<uint32_t>(base + kSmuResponse);
  auto poll = [&]() -> uint32_t {
    const uint64_t start = now();
    for (uint64_t polls = 0;; ++polls) {
      const uint32_t value = regs_.read(resp);
      if (value != 0) return value;
      const uint64_t spent = clock_ ? now() - start : polls;
      if (spent >= kSmuWaitUs) [[unlikely]] return 0;
    }
  };
  if (wait_previous && poll() == 0) [[unlikely]] return 0;
  regs_.write(resp, 0);
  regs_.write(arg, argument);
  regs_.write(msg, message);
  return poll();
}

void AmdGfx11Device::stop() {
  rings_.stop();
  if (running_) psp_.stop();
  running_ = false;
  draw_ok_ = false;
  // The hubs are left on: the PSP and whatever firmware it started may still be reading through it.
}

}  // namespace hardware
