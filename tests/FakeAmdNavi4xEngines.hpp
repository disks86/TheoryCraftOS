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

// The whole Navi 4x as the bring-up sees it (docs/Hardware/AMD/Navi4x.md 7.2-7.5), for the engine and device tests: the register model
// answering every poll of the bring-up (hub semaphores and acknowledges, the autoload status, the IMU, RLC safe mode, the cache operations
// of a direct load, the MES version), the PSP model (FakeAmdNavi4xPsp.hpp), both MES pipes, a command processor behind every kernel ring
// doorbell and an SDMA engine behind each SDMA doorbell, all reading the rings through the unit's own GART table. The firmware files of
// 8.1 for a Navi 48 come from navi4x_firmware_files().
#pragma once
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>
#include "FakeAmdNavi4xCp.hpp"
#include "FakeAmdNavi4xFirmware.hpp"
#include "FakeAmdNavi4xPsp.hpp"
#include "FakeAmdNavi4xSmu.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xEngines.hpp"

namespace drivertest {

// The segment bases of the register model, as the PSP registers are resolved from them (the PSP model needs them before the unit's own
// firmware device exists).
class FakeNavi4xSegments final : public hardware::amd_fw::IAmdFwDevice {
 public:
  explicit FakeNavi4xSegments(FakeNavi4xGpu& gpu) : gpu_(gpu), segments_(navi4x::fw_segments(gpu.mmio.bases())) {}
  hardware::driver::IRegisterSpace& registers() override { return gpu_.regs; }
  bool segment_base(hardware::amd_fw::Ip ip, uint8_t instance, uint8_t segment, uint32_t* base) const override {
    const uint32_t i = static_cast<uint32_t>(ip);
    if (instance != 0 || i >= navi4x::kFwIpCount || segment >= segments_.count[i]) return false;
    *base = segments_.base[i][segment];
    return true;
  }
  uint32_t smn_read32(uint32_t) override { return 0; }
  void smn_write32(uint32_t, uint32_t) override {}
  void hdp_flush() override {}
  void hdp_invalidate() override {}
  bool allocate(uint64_t, uint64_t, hardware::amd_fw::Placement, hardware::amd_fw::GpuBuffer*) override { return false; }
  void release(hardware::amd_fw::GpuBuffer&) override {}
  uint64_t vram_bytes() const override { return 0; }

 private:
  FakeNavi4xGpu& gpu_;
  navi4x::FwSegments segments_;
};

// An SDMA 7.0 engine: NOP, WRITE, INDIRECT, FENCE, TRAP on the kernel ring of `ring()`; every address through the GART.
class FakeNavi4xSdmaEngine {
 public:
  FakeNavi4xSdmaEngine(FakeNavi4xGartView& gart, std::function<navi4x::AmdNavi4xSdmaRing*()> ring) : gart_(gart), ring_(std::move(ring)) {}
  bool running = true;
  uint64_t doorbells = 0, traps = 0;
  std::vector<std::string> errors;

  void restart() {
    std::lock_guard<std::mutex> guard(mutex_);
    rptr_ = 0;
  }
  void rang(uint64_t pointer_bytes) {
    std::lock_guard<std::mutex> guard(mutex_);
    ++doorbells;
    navi4x::AmdNavi4xSdmaRing* ring = ring_();
    if (!running || !ring) return;
    if ((pointer_bytes >> 2) < rptr_) rptr_ = 0;   // the ring was started again from 0
    ArrayView<uint32_t> words = ring->ring_words();
    const uint64_t mask = words.size() - 1;
    while (rptr_ < (pointer_bytes >> 2)) {
      const uint64_t used = run(words, rptr_, mask, true);
      if (used == 0) return;
      rptr_ += used;
    }
    uint32_t* report = gart_.map(ring->writeback_gpu(navi4x::AmdNavi4xSdmaRing::kRptrOffset), 8, errors);
    if (!report) return;
    __atomic_store_n(report, static_cast<uint32_t>(rptr_ << 2), __ATOMIC_RELEASE);
    __atomic_store_n(report + 1, static_cast<uint32_t>((rptr_ << 2) >> 32), __ATOMIC_RELEASE);
  }

 private:
  uint64_t run(ArrayView<uint32_t> words, uint64_t at, uint64_t mask, bool in_ring) {
    auto w = [&](uint64_t i) { return words[(at + i) & mask]; };
    const uint32_t header = w(0);
    switch (header & 0xFF) {
      case 0: return ((header >> 16) & 0x3FFF) + 1;
      case 2: {
        const uint32_t count = w(3) + 1;
        uint32_t* target = gart_.map(w(1) | (uint64_t{w(2)} << 32), uint64_t{count} * 4, errors);
        if (!target) return 0;
        for (uint32_t i = 0; i < count; ++i) __atomic_store_n(target + i, w(4 + i), __ATOMIC_RELEASE);
        return 4 + count;
      }
      case 4: {
        if (!in_ring) {
          errors.push_back("indirect inside an indirect buffer");
          return 0;
        }
        const uint32_t size = w(3);
        uint32_t* ib = gart_.map(w(1) | (uint64_t{w(2)} << 32), uint64_t{size} * 4, errors);
        if (!ib) return 0;
        ArrayView<uint32_t> ib_words(ib, size);
        for (uint64_t i = 0; i < size;) {
          const uint64_t used = run(ib_words, i, ~uint64_t{0}, false);
          if (used == 0) return 0;
          i += used;
        }
        return 6;
      }
      case 5: {
        uint32_t* target = gart_.map(w(1) | (uint64_t{w(2)} << 32), 4, errors);
        if (!target) return 0;
        __atomic_store_n(target, w(3), __ATOMIC_RELEASE);
        return 4;
      }
      case 6:
        ++traps;
        return 2;
      default:
        errors.push_back("SDMA opcode " + std::to_string(header & 0xFF));
        return 0;
    }
  }

  FakeNavi4xGartView& gart_;
  std::function<navi4x::AmdNavi4xSdmaRing*()> ring_;
  std::mutex mutex_;
  uint64_t rptr_ = 0;
};

inline navi4x::reg::Reg navi4x_nth(navi4x::reg::Reg r, uint32_t stride, uint32_t n) {
  return navi4x::reg::Reg{r.block, r.segment, r.index + stride * n};
}

// The register answers of a healthy card at bring-up (the pokes before the unit runs; the hooks for what it starts).
inline void arm_navi4x_bringup(FakeNavi4xGpu& gpu, uint32_t vram_mib = 16384, uint32_t fb_base_field = 0x8000) {
  namespace reg = navi4x::reg;
  gpu.regs.poke(gpu.at(reg::kMmmcVmFbLocationBase), fb_base_field);
  gpu.regs.poke(gpu.at(reg::kMmmcVmFbOffset), 0);
  gpu.regs.poke(gpu.at(reg::kRccDev0Epf0RccConfigMemsize), vram_mib);
  for (navi4x::Hub h : {navi4x::Hub::kGfx, navi4x::Hub::kMm}) {
    const navi4x::HubRegisters& r = navi4x::hub_registers(h);
    gpu.regs.define(gpu.at(navi4x_nth(r.inv_sem0, 1, 17))).on_read([](uint64_t) -> uint64_t { return 1; });
    gpu.regs.poke(gpu.at(navi4x_nth(r.inv_ack0, 1, 17)), 0xFFFF);
  }
  gpu.regs.poke(gpu.at(reg::kRlcRlcsBootloadStatus), 0x80000000u);   // autoload done (PSP or backdoor)
  gpu.regs.poke(gpu.at(reg::kGfxImuGfxResetCtrl), 0x1F);              // the IMU releases the core
  const uint64_t safe = gpu.at(reg::kRlcSafeMode);
  gpu.regs.define(safe).on_write([&gpu, safe](uint64_t value) {
    if (value == 3) gpu.regs.poke_bits(safe, 0, 1);   // the RLC acknowledges entering safe mode by clearing CMD
  });
  gpu.regs.define(gpu.at(reg::kCpMesGp3Lo)).on_read([&gpu](uint64_t) -> uint64_t {
    const uint32_t pipe = reg::kGrbmGfxCntl_Pipeid.take(static_cast<uint32_t>(gpu.regs.peek(gpu.at(reg::kGrbmGfxCntl))));
    return pipe == 1 ? 0x0000C07Au : 0x0000C08Cu;   // KIQ pipe 0x7A, scheduler 0x8C
  });
  // 8.3 cache operations (direct load): invalidates complete, primes prime, SDMA reports UCODE_INIT_DONE.
  struct Gfx {
    reg::Reg op;
    uint32_t complete, prime, primed;
  };
  const Gfx gfx[2] = {
      {reg::kCpPfpIcOpCntl, reg::kCpPfpIcOpCntl_InvalidateCacheComplete.mask(), reg::kCpPfpIcOpCntl_PrimeIcache.mask(),
       reg::kCpPfpIcOpCntl_IcachePrimed.mask()},
      {reg::kCpMeIcOpCntl, reg::kCpMeIcOpCntl_InvalidateCacheComplete.mask(), reg::kCpMeIcOpCntl_PrimeIcache.mask(),
       reg::kCpMeIcOpCntl_IcachePrimed.mask()},
  };
  for (const Gfx& g : gfx) {
    const uint64_t at = gpu.at(g.op);
    const uint32_t prime = g.prime, primed = g.primed;
    gpu.regs.define(at).reset_value(g.complete).on_write([&gpu, at, prime, primed](uint64_t v) {
      if (v & prime) gpu.regs.poke_bits(at, primed);
    });
  }
  struct Invalidate {
    reg::Reg op;
    uint32_t go, done;
  };
  const Invalidate inv[3] = {
      {reg::kCpGfxRs64DcOpCntl, reg::kCpGfxRs64DcOpCntl_InvalidateDcache.mask(), reg::kCpGfxRs64DcOpCntl_InvalidateDcacheComplete.mask()},
      {reg::kCpMecDcOpCntl, reg::kCpMecDcOpCntl_InvalidateDcache.mask(), reg::kCpMecDcOpCntl_InvalidateDcacheComplete.mask()},
      {reg::kCpCpcIcOpCntl, reg::kCpCpcIcOpCntl_InvalidateCache.mask(), reg::kCpCpcIcOpCntl_InvalidateCacheComplete.mask()},
  };
  for (const Invalidate& i : inv) {
    const uint64_t at = gpu.at(i.op);
    const uint32_t go = i.go, done = i.done;
    gpu.regs.define(at).on_write([&gpu, at, go, done](uint64_t v) {
      if (v & go) gpu.regs.poke_bits(at, done);
    });
  }
  for (uint32_t engine = 0; engine < navi4x::kSdmaEngines; ++engine) {
    const uint64_t op = gpu.at(navi4x::sdma_reg(reg::kSdma0IcOpCntl, engine)), status = gpu.at(navi4x::sdma_reg(reg::kSdma0StatusReg, engine));
    gpu.regs.define(op).on_write([&gpu, op, status](uint64_t v) {
      if (!(v & reg::kSdma0IcOpCntl_PrimeIcache.mask())) return;
      gpu.regs.poke_bits(op, reg::kSdma0IcOpCntl_IcachePrimed.mask());
      gpu.regs.poke_bits(status, reg::kSdma0StatusReg_UcodeInitDone.mask());
    });
  }
}

// The 8.1 files of a Navi 48 (GC 12.0.1, MP0 14.0.3, MP1 14.0.3, SDMA 7.0.1) in a firmware source, with the unified MES image or the two
// separate ones, and the RLC autoload TOC.
inline void put_navi4x_firmware(FakeNavi4xFirmwareSource& source, bool unified = true) {
  source.files["amdgpu/gc_12_0_1_pfp.bin"] = navi4x_rs64_file(1);
  source.files["amdgpu/gc_12_0_1_me.bin"] = navi4x_rs64_file(2);
  source.files["amdgpu/gc_12_0_1_mec.bin"] = navi4x_rs64_file(3);
  source.files["amdgpu/gc_12_0_1_rlc.bin"] = navi4x_rlc_file(2, 4);
  source.files["amdgpu/gc_12_0_1_imu.bin"] = navi4x_imu_file(5);
  source.files["amdgpu/sdma_7_0_1.bin"] = navi4x_sdma_file(6);
  if (unified) {
    source.files["amdgpu/gc_12_0_1_uni_mes.bin"] = navi4x_mes_file(7);
  } else {
    source.files["amdgpu/gc_12_0_1_mes.bin"] = navi4x_mes_file(7);
    source.files["amdgpu/gc_12_0_1_mes1.bin"] = navi4x_mes_file(8);
  }
  source.files["amdgpu/gc_12_0_1_toc.bin"] = navi4x_autoload_toc_file();
  source.files["amdgpu/smu_14_0_3.bin"] = navi4x_smc_file(9);
  source.files["amdgpu/psp_14_0_3_sos.bin"] =
      navi4x_sos_file({{3, 0x40, 0x11}, {5, 0x30, 0x01003A00}, {2, 0x80, 0x22}, {7, 0x40, 0x33}, {1, 0x100, 0x3A0E20}, {4, 0x60, 0x44}});
}

// Every engine model behind its doorbell. `engines` finds the unit's engines (inside a device they exist only from start() on).
class FakeNavi4xMachine {
  FakeNavi4xGpu& gpu_;
  std::function<navi4x::AmdNavi4xEngines*()> engines_;

 public:
  // `unified`: the MES firmware is the unified image, whose KIQ pipe takes MES frames; without it the KIQ pipe is a PM4 ring.
  FakeNavi4xMachine(FakeNavi4xGpu& gpu, RegisterModel& doorbells, std::function<navi4x::AmdNavi4xEngines*()> engines, bool unified = true,
                    navi4x::IpVersion mp0 = navi4x::IpVersion{14, 0, 3})
      : gpu_(gpu),
        engines_(std::move(engines)),
        gart([this]() -> navi4x::AmdNavi4xMemory* {
          navi4x::AmdNavi4xEngines* e = engines_();
          return e ? &e->memory() : nullptr;
        }),
        segments_(gpu) {
    hardware::amd_fw::PspRegisters regs;
    if (!hardware::amd_fw::resolve_psp_registers(segments_, hardware::amd_fw::IpVersion{mp0.major, mp0.minor, mp0.revision}, false, &regs)) {
      errors.push_back("PSP registers not resolved");
    }
    psp = std::make_unique<FakeNavi4xPsp>(gpu, gart, regs);
    mes_kiq = std::make_unique<FakeNavi4xMesEngine>(gart, [this] { return mes_ring(navi4x::kMesPipeKiq).first; },
                                                    [this] { return mes_ring(navi4x::kMesPipeKiq).second; });
    mes_scheduler = std::make_unique<FakeNavi4xMesEngine>(gart, [this] { return mes_ring(navi4x::kMesPipeScheduler).first; },
                                                          [this] { return mes_ring(navi4x::kMesPipeScheduler).second; });
    kiq_pm4 = std::make_unique<FakeNavi4xCpEngine>(gpu, gart, [this] { return mes_ring(navi4x::kMesPipeKiq).first; },
                                                   [this] { return mes_ring(navi4x::kMesPipeKiq).second; });
    if (unified) {
      attach(doorbells, navi4x::doorbell::kMesRing1, [this](uint64_t v) { mes_kiq->rang(v); });
    } else {
      attach(doorbells, navi4x::doorbell::kMesRing1, [this](uint64_t v) { kiq_pm4->rang(v); });
    }
    attach(doorbells, navi4x::doorbell::kMesRing0, [this](uint64_t v) { mes_scheduler->rang(v); });
    for (uint32_t i = 0; i <= navi4x::kMaxKernelComputeRings; ++i) {
      auto ring = [this, i]() -> navi4x::AmdNavi4xCpRing* {
        navi4x::AmdNavi4xEngines* e = engines_();
        if (!e) return nullptr;
        return i == 0 ? e->gfx_ring() : e->compute_ring(i - 1);
      };
      cp.push_back(std::make_unique<FakeNavi4xCpEngine>(
          gpu, gart, [ring] { return ring() ? ring()->ring_words() : ArrayView<uint32_t>(); },
          [ring] { return ring() ? ring()->rptr_address() : 0; }));
      FakeNavi4xCpEngine* engine = cp.back().get();
      attach(doorbells, i == 0 ? navi4x::doorbell::kGfxRing0 : navi4x::doorbell::kComputeRing0 + i - 1,
             [engine](uint64_t v) { engine->rang(v); });
    }
    for (uint32_t e = 0; e < navi4x::kSdmaEngines; ++e) {
      sdma.push_back(std::make_unique<FakeNavi4xSdmaEngine>(gart, [this, e]() -> navi4x::AmdNavi4xSdmaRing* {
        navi4x::AmdNavi4xEngines* engines = engines_();
        return engines ? engines->sdma_ring(e) : nullptr;
      }));
      FakeNavi4xSdmaEngine* engine = sdma.back().get();
      attach(doorbells, navi4x::doorbell::kSdmaEngine[e], [engine](uint64_t v) { engine->rang(v); });
    }
  }

  // The SMU (MP1 14.0.x) on the frame-buffer BAR `vram`: a running PMFW with the default tables of navi4x_smu_defaults().
  FakeNavi4xSmu& attach_smu(FakeNavi4xVram& vram, hardware::amd_fw::IpVersion mp1 = hardware::amd_fw::IpVersion{14, 0, 3}) {
    hardware::amd_fw::SmuTraits traits;
    hardware::amd_fw::ResolvedMailbox mailbox, debug;
    if (!hardware::amd_fw::smu_traits(hardware::amd_fw::Chip::Other, mp1, false, &traits) ||
        !hardware::amd_fw::resolve_mailbox(segments_, traits.mailbox, &mailbox) || !hardware::amd_fw::resolve_mailbox(segments_, traits.debug, &debug))
      errors.push_back("SMU mailbox not resolved");
    smu = std::make_unique<FakeNavi4xSmu>(gpu_, vram, [this]() -> uint64_t {
      navi4x::AmdNavi4xEngines* e = engines_();
      return e ? e->memory().plan().mc.vram_start : 0;
    }, mailbox, debug, hardware::amd_fw::mp1_smn(traits.firmware_flags));
    navi4x_smu_defaults(*smu);
    return *smu;
  }

  // MES was stopped and started again (resume): both pipes start over on their new rings.
  void restart_mes() {
    kiq_pm4->restart();
    mes_kiq->restart();
    mes_scheduler->restart();
  }
  // Every model's complaints, joined (empty when all went as the document says).
  std::vector<std::string> all_errors() const {
    std::vector<std::string> out = errors;
    auto add = [&](const std::vector<std::string>& more, const char* who) {
      for (const std::string& e : more) out.push_back(std::string(who) + ": " + e);
    };
    add(psp->errors, "psp");
    if (smu) add(smu->errors, "smu");
    add(mes_kiq->errors, "mes kiq");
    add(mes_scheduler->errors, "mes scheduler");
    add(kiq_pm4->errors, "kiq pm4");
    for (const auto& c : cp) add(c->errors, "cp");
    for (const auto& s : sdma) add(s->errors, "sdma");
    return out;
  }

  FakeNavi4xGartView gart;
  std::unique_ptr<FakeNavi4xPsp> psp;
  std::unique_ptr<FakeNavi4xSmu> smu;   // attach_smu()
  std::unique_ptr<FakeNavi4xMesEngine> mes_kiq, mes_scheduler;
  std::unique_ptr<FakeNavi4xCpEngine> kiq_pm4;   // the KIQ pipe without unified firmware
  std::vector<std::unique_ptr<FakeNavi4xCpEngine>> cp;   // [0] graphics ring 0, [1 + n] compute ring n
  std::vector<std::unique_ptr<FakeNavi4xSdmaEngine>> sdma;
  std::vector<std::string> errors;

 private:
  std::pair<ArrayView<uint32_t>, uint64_t> mes_ring(uint32_t pipe) {
    navi4x::AmdNavi4xEngines* e = engines_();
    if (!e || !e->mes()) return {ArrayView<uint32_t>(), 0};
    const navi4x::AmdNavi4xCpRing& ring = e->mes()->ring(pipe);
    return {ring.ring_words(), ring.rptr_address()};
  }
  static void attach(RegisterModel& doorbells, uint32_t index, std::function<void(uint64_t)> hook) {
    doorbells.define(navi4x::doorbell::byte_offset(index)).width(8).on_write(std::move(hook));
  }

  FakeNavi4xSegments segments_;
};

}  // namespace drivertest
