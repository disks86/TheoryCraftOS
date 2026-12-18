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

// Host tests for the graphics 11.5 bring-up (Strix Halo and its relatives): the firmware files the repository ships are cut into the images the
// PSP takes, checked against the layouts amdgpu reads (and every truncation and header bit flip must be refused or stay inside the file); then the
// whole bring-up runs against a model of the PSP's trusted OS and of the RLC, which checks each command buffer, ring frame, alignment and image, and
// of the command processor and SDMA, which parse every packet the driver puts in their rings.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/AMD/Soc21/AmdGfx11Device.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Soc21/AmdGfx11Firmware.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Soc21/AmdSoc21Probe.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Soc21/AmdGfx11ClearState.hpp"

using namespace hardware;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

static std::vector<uint8_t> read_file(const char* name) {
  char path[256];
  snprintf(path, sizeof path, "firmware/%s", name);
  std::vector<uint8_t> out;
  FILE* f = fopen(path, "rb");
  if (!f) { printf("missing %s\n", path); ++g_failed; return out; }
  uint8_t buffer[65536];
  size_t n;
  while ((n = fread(buffer, 1, sizeof buffer, f)) > 0) out.insert(out.end(), buffer, buffer + n);
  fclose(f);
  return out;
}

static uint32_t le32(const std::vector<uint8_t>& v, size_t at) { uint32_t x; memcpy(&x, v.data() + at, 4); return x; }
static ConstByteView view(const std::vector<uint8_t>& v) { return ConstByteView(v.data(), v.size()); }

struct Files {
  std::vector<uint8_t> sdma, pfp, me, mec, mes, mes1, imu, rlc, toc;
  Files() : sdma(read_file("sdma_6_1_1.bin")), pfp(read_file("gc_11_5_1_pfp.bin")), me(read_file("gc_11_5_1_me.bin")), mec(read_file("gc_11_5_1_mec.bin")),
            mes(read_file("gc_11_5_1_mes_2.bin")), mes1(read_file("gc_11_5_1_mes1.bin")), imu(read_file("gc_11_5_1_imu.bin")), rlc(read_file("gc_11_5_1_rlc.bin")),
            toc(read_file("psp_14_0_1_toc.bin")) {}
  AmdGfx11Files views() const { return AmdGfx11Files{view(sdma), view(pfp), view(me), view(mec), view(mes), view(mes1), view(imu), view(rlc)}; }
};

// The images of the shipped files: the order amdgpu loads them in, and where each one is.
static void test_images(const Files& f) {
  AmdFirmwareImage images[kAmdGfx11MostImages];
  const char* problem = nullptr;
  const uint32_t n = amd_gfx11_images(f.views(), ArrayView<AmdFirmwareImage>(images), &problem);
  using T = AmdPspFirmwareType;
  const T expected[] = {T::SdmaTh0, T::SdmaTh1, T::CpPfp, T::CpMe, T::CpMec, T::CpMes, T::MesStack, T::CpMesKiq, T::MesKiqStack, T::ImuI, T::ImuD,
                        T::RlcRestoreListGpmMem, T::RlcRestoreListSrmMem, T::RlcIram, T::RlcDramBoot, T::RlcP, T::RlcG};
  CHECK(n == sizeof expected / sizeof expected[0]);
  for (uint32_t i = 0; i < n && i < sizeof expected / sizeof expected[0]; ++i) CHECK(images[i].type == expected[i]);
  if (n != 17) return;
  // Sizes and places from the files' own headers, read here independently of the cutter.
  CHECK(images[0].bytes.data() == f.sdma.data() + le32(f.sdma, 24) && images[0].bytes.size() == le32(f.sdma, 36));
  CHECK(images[1].bytes.data() == f.sdma.data() + le32(f.sdma, 48) && images[1].bytes.size() == le32(f.sdma, 52));
  CHECK(images[2].bytes.size() == le32(f.pfp, 20) && images[2].bytes.data() == f.pfp.data() + le32(f.pfp, 24));
  CHECK(images[4].bytes.size() == le32(f.mec, 20) - le32(f.mec, 40) * 4);   // the jump table is left out
  CHECK(images[9].bytes.size() == le32(f.imu, 32) && images[10].bytes.data() == images[9].bytes.data() + images[9].bytes.size());
  CHECK(images[16].bytes.size() == 25088);   // RLC_G of gc_11_5_1_rlc.bin
  CHECK(images[15].bytes.size() == 8704 && images[15].bytes.data() + 8704 == f.rlc.data() + f.rlc.size());   // RLC_P: the file's last bytes
  CHECK(images[13].bytes.size() == 66048 && images[14].bytes.size() == 33280);
  const ConstByteView toc = amd_psp_toc_image(view(f.toc));
  CHECK(toc.size() == 2304 && toc.data() == f.toc.data() + 256);
}

// Every truncation of every file, and every single-bit flip of every header: refused, or images that stay inside their file.
static void test_damage(const Files& f) {
  const std::vector<uint8_t>* files[] = {&f.sdma, &f.pfp, &f.me, &f.mec, &f.mes, &f.mes1, &f.imu, &f.rlc};
  uint32_t refused = 0, cases = 0;
  for (size_t which = 0; which < 8; ++which) {
    const std::vector<uint8_t>& original = *files[which];
    auto run = [&](const std::vector<uint8_t>& damaged) {
      AmdGfx11Files views = f.views();
      ConstByteView* targets[] = {&views.sdma, &views.pfp, &views.me, &views.mec, &views.mes, &views.mes1, &views.imu, &views.rlc};
      *targets[which] = view(damaged);
      AmdFirmwareImage images[kAmdGfx11MostImages];
      const char* problem = nullptr;
      const uint32_t n = amd_gfx11_images(views, ArrayView<AmdFirmwareImage>(images), &problem);
      ++cases;
      if (n == 0) { ++refused; CHECK(problem != nullptr); return; }
      for (uint32_t i = 0; i < n; ++i) {
        bool inside = false;
        for (ConstByteView* t : targets)
          inside |= images[i].bytes.data() >= t->data() && images[i].bytes.data() + images[i].bytes.size() <= t->data() + t->size();
        CHECK(inside);
      }
    };
    for (size_t length = 0; length < 512 && length < original.size(); length += 3) run(std::vector<uint8_t>(original.begin(), original.begin() + length));
    run(std::vector<uint8_t>(original.begin(), original.end() - 1));
    for (size_t bit = 0; bit < 256 * 8 && bit / 8 < original.size(); ++bit) {
      std::vector<uint8_t> flipped = original;
      flipped[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
      run(flipped);
    }
  }
  CHECK(refused > 0 && refused < cases);
}

// --- A model of the PSP's trusted OS and of the RLC, behind the register BAR, with the carve-out as host memory.
struct FakeClock final : IClock {
  mutable uint64_t now = 0;
  uint64_t now_us() const override { return now += 50; }
  const char* name() const override { return "test clock"; }
  bool initialize() override { return true; }
  void shutdown() override {}
};

constexpr uint64_t kMp1 = 0x16800, kMp0 = 0x16000, kGc0 = 0x1260, kGc1 = 0xA000, kMm1 = 0x1A000;
constexpr uint32_t kSem17 = kAmdMmhub33.invalidate_eng0_sem + 17, kAck17 = kAmdMmhub33.invalidate_eng0_ack + 17, kReq17 = kAmdMmhub33.invalidate_eng0_req + 17;   // dword bases (Strix Halo's own come from its table)
constexpr uint32_t kGfxAck17 = kAmdGfxhub115.invalidate_eng0_ack + 17, kGfxReq17 = kAmdGfxhub115.invalidate_eng0_req + 17;
using Rings = AmdGfx11Rings;
constexpr uint32_t gc(Rings::Reg r) { return static_cast<uint32_t>((r.segment ? kGc1 : kGc0) + r.offset); }
constexpr uint64_t kMcBase = 0x8000000000ull, kPhysical = 0x2060000000ull;

struct FakeGpu final : IVcnRegisters {
  std::vector<uint8_t>& memory;   // the window: offset 0 is kMcBase + window_offset
  uint64_t window_mc;
  std::vector<uint32_t> regs = std::vector<uint32_t>(0x20000, 0);
  // What the PSP was given.
  uint64_t ring_mc = 0;
  uint32_t ring_bytes = 0, frames = 0;
  std::vector<uint32_t> loaded;
  std::vector<std::vector<uint8_t>> loaded_bytes;
  bool toc_loaded = false, tmr_set = false, autoloaded = false;
  uint32_t flushes = 0, smu_messages = 0, smu_answer = 0;
  uint64_t tmr_mc = 0, tmr_physical = 0;
  uint32_t tmr_size = 0;
  // Faults to inject.
  uint32_t refuse_type = 0;        // LOAD_IP_FW of this type answers status 7
  bool silent = false;             // no fence is ever written
  bool never_boots = false;        // the RLC never says "boot complete"
  bool cp_dead = false, sdma_dead = false, mec_dead = false;   // the engine never fetches (cp: the gfx queues; mec: the KIQ)
  bool doorbell_only = false;      // the engines ignore their write-pointer registers and move only on a doorbell
  std::vector<uint8_t>* doorbell_page = nullptr;
  uint64_t gfx_doorbell_seen = 0, gfx1_doorbell_seen = 0, sdma_doorbell_seen = 0, kiq_doorbell_seen = 0, kiq_polled = 0;
  // The command processor and SDMA as the model saw them.
  uint32_t gfx_flushes = 0, gfx_packets = 0, clear_states = 0, context_registers = 0, sdma_writes = 0;
  uint64_t cp0_rptr = 0, cp1_rptr = 0, sdma_rptr = 0, kiq_rptr = 0;    // dwords consumed
  uint32_t clear_states1 = 0, set_resources = 0, maps = 0, unmaps = 0, kiq_writes = 0;
  // The gfx queues the KIQ mapped, from their MQDs.
  struct GfxQueue {
    bool mapped = false;
    uint64_t base = 0, rptr_addr = 0, wptr_addr = 0, mqd = 0;
    uint32_t cntl = 0, doorbell = 0;
  };
  GfxQueue queues[2];
  // The compute queue the KIQ mapped (MEC 1, pipe 0, queue 0), from its MQD; what it ran; its SET_SH_REG registers.
  GfxQueue compute;
  uint64_t compute_rptr = 0, compute_doorbell_seen = 0;
  uint32_t compute_hqd_wptr = 0, direct_loads = 0;
  uint32_t ibs = 0, fences = 0, dispatches = 0, threads_run = 0, acquires = 0;
  bool shader_breaks = false;   // the shader's stores never land
  bool kiq_hung = false;   // the KIQ stops for good at a compute MAP_QUEUES, as on the Framework Desktop (a driver error here)
  std::vector<uint32_t> compute_hqd = std::vector<uint32_t>(0x40, 0);   // the compute queue's HQD registers, from CP_MQD_BASE_ADDR on
  std::vector<uint32_t> sh = std::vector<uint32_t>(0x400, 0);
  std::vector<uint32_t> context = std::vector<uint32_t>(0x400, 0);   // SET_CONTEXT_REG's registers, from 0xa000
  int errors = 0;

  FakeGpu(std::vector<uint8_t>& m, uint64_t mc) : memory(m), window_mc(mc) {
    regs[kMp0 + AmdPsp13::kC2pmsg64] = 0x80000000u;   // trusted OS ready
    regs[kMp0 + AmdPsp13::kC2pmsg81] = 0x36584c;
    regs[kGc0 + 0x0f40] = 0x1;                        // CP busy until the RLC has booted
    regs[kMm1 + kSem17] = 1;                          // the invalidation semaphore is free
  }
  // The system aperture covers the video memory, context 0 is on, and the L1 TLBs are on.
  bool hub_ready() const {
    const uint64_t low = uint64_t{regs[kMm1 + kAmdMmhub33.aperture_low]} << 18, high = uint64_t{regs[kMm1 + kAmdMmhub33.aperture_high]} << 18;
    return (regs[kMm1 + kAmdMmhub33.context0_cntl] & 1) && (regs[kMm1 + kAmdMmhub33.l1_tlb_cntl] & 1) && low == kMcBase && high == ((kMcBase + (512ull << 20) - 1) & ~((1ull << 18) - 1));
  }
  bool gfxhub_ready() const {
    const uint64_t low = uint64_t{regs[kGc0 + kAmdGfxhub115.aperture_low]} << 18, high = uint64_t{regs[kGc0 + kAmdGfxhub115.aperture_high]} << 18;
    return (regs[kGc0 + kAmdGfxhub115.context0_cntl] & 1) && (regs[kGc0 + kAmdGfxhub115.l1_tlb_cntl] & 1) && low == kMcBase && high == ((kMcBase + (512ull << 20) - 1) & ~((1ull << 18) - 1));
  }
  // The gfx ring: CP_RB0 programmed, the ME and PFP running, the graphics hub on. Every packet from the last read pointer to the write pointer is
  // parsed: what the driver sends is NOP, the clear-state sequence and SET_UCONFIG_REG; anything else is an error.
  void run_cp(uint64_t wptr, uint32_t pipe) {
    const GfxQueue& q = queues[pipe];
    const uint32_t cntl = q.cntl;
    if (cp_dead || (regs[gc(Rings::kCpMeCntl)] & (1u << 26 | 1u << 28)) || !q.mapped) return;
    if (!gfxhub_ready() || !(cntl & (1u << 29))) { ++errors; return; }
    const uint64_t base = q.base;
    const uint32_t dwords = 2u << (cntl & 0x3F), mask = dwords - 1;
    if (((cntl >> 8) & 0x3F) != (cntl & 0x3F) - 2) ++errors;
    uint64_t& cp_rptr = pipe ? cp1_rptr : cp0_rptr;
    auto next = [&]() { return mem32(base + (cp_rptr++ & mask) * 4); };
    bool in_preamble = false;
    while (cp_rptr < wptr) {
      const uint32_t header = next();
      if ((header >> 30) != 3) { ++errors; return; }
      const uint32_t op = (header >> 8) & 0xFF, count = (header >> 16) & 0x3FFF;
      ++gfx_packets;
      if (op == 0x10 && count == 0x3FFF) continue;   // one-dword NOP
      std::vector<uint32_t> body(count + 1);
      for (uint32_t& d : body) d = next();
      switch (op) {
        case 0x4A:   // PREAMBLE_CNTL
          if (body[0] == 2u << 28) in_preamble = true;
          else if (body[0] == 3u << 28 && in_preamble) in_preamble = false;
          else ++errors;
          break;
        case 0x28:   // CONTEXT_CONTROL
          if (count != 1 || body[0] != 0x80000000u || body[1] != 0x80000000u) ++errors;
          break;
        case 0x69:   // SET_CONTEXT_REG
          if (!in_preamble || body[0] + count > context.size()) { ++errors; break; }
          for (uint32_t i = 0; i < count; ++i) context[body[0] + i] = body[1 + i];
          context_registers += count;
          break;
        case 0x12:   // CLEAR_STATE
          ++(pipe ? clear_states1 : clear_states);
          break;
        case 0x79:   // SET_UCONFIG_REG: registers from 0xc000
          for (uint32_t i = 0; i < count; ++i) regs[0xc000 + body[0] + i] = body[1 + i];
          break;
        default: ++errors; printf("  unexpected PM4 op %x\n", op);
      }
    }
    if (mem32(q.wptr_addr) != static_cast<uint32_t>(wptr)) ++errors;   // the memory copy agrees with what was handed over
    set_mem32(q.rptr_addr, static_cast<uint32_t>(cp_rptr));
  }
  // GRBM_GFX_CNTL's selection.
  uint32_t selected() const { return regs[gc(Rings::kGrbmGfxCntl)]; }
  static constexpr uint32_t kKiqSelection = Rings::kKiqPipe | Rings::kKiqMe << 2 | Rings::kKiqQueue << 8;
  static constexpr uint32_t kComputeSelection = Rings::kComputePipe | Rings::kComputeMe << 2 | Rings::kComputeQueue << 8;
  bool kiq_ready() const {
    return !mec_dead && !(regs[gc(Rings::kCpMecCntl)] & (1u << 30)) && (regs[gc(Rings::kCpHqdActive)] & 1) && (regs[gc(Rings::kRlcCpSchedulers)] & 0xFF) == 0xB8;
  }
  uint64_t reg64(Rings::Reg lo, Rings::Reg hi) const { return uint64_t{regs[gc(hi)]} << 32 | regs[gc(lo)]; }
  // The KIQ: its HQD registers as gfx_v11_0_kiq_init_register left them (only the KIQ's selection may write them), and the MQD they came from.
  // It takes SET_RESOURCES, WRITE_DATA to a register, MAP_QUEUES for gfx queues (read from their MQDs) and UNMAP_QUEUES.
  void run_kiq(uint64_t wptr) {
    if (!kiq_ready() || kiq_hung) return;
    const uint32_t control = regs[gc(Rings::kCpHqdPqControl)];
    if (!gfxhub_ready() || !(control & (1u << 31)) || !(control & (1u << 30))) { ++errors; return; }
    const uint64_t mqd = reg64(Rings::kCpMqdBaseAddr, Rings::kCpMqdBaseAddrHi);
    if (mem32(mqd) != 0xC0310800u || mem32(mqd + Rings::ComputeMqd::kActive * 4) != 1 || mem32(mqd + Rings::ComputeMqd::kPqControl * 4) != control) ++errors;
    const uint64_t base = reg64(Rings::kCpHqdPqBase, Rings::kCpHqdPqBaseHi) << 8;
    const uint32_t mask = (2u << (control & 0x3F)) - 1;
    auto next = [&]() { return mem32(base + (kiq_rptr++ & mask) * 4); };
    while (kiq_rptr < wptr) {
      const uint32_t header = next();
      if ((header >> 30) != 3) { ++errors; return; }
      const uint32_t op = (header >> 8) & 0xFF, count = (header >> 16) & 0x3FFF;
      if (op == 0x10 && count == 0x3FFF) continue;
      std::vector<uint32_t> body(count + 1);
      for (uint32_t& d : body) d = next();
      if (op == Rings::kOpSetResources && count == 6 && (body[0] >> 29) == 0 && body[1] == 0 && body[2] == 0) {   // (no compute queue for the KIQ)
        ++set_resources;
      } else if (op == Rings::kOpWriteData && count == 3 && body[0] == 1u << 16 && body[1] < regs.size()) {
        regs[body[1]] = body[3];
        ++kiq_writes;
      } else if (op == Rings::kOpMapQueues && count == 5) {
        map_queue(body);
        if (kiq_hung) return;
      } else if (op == Rings::kOpUnmapQueues && count == 4 && (body[0] & 3) == 0 && ((body[0] >> 26) & 7) == 4) {
        bool found = false;
        for (GfxQueue& q : queues) {
          if (q.mapped && q.doorbell == ((body[1] >> 2) & 0x3FFFFFF)) {
            q.mapped = false;
            found = true;
          }
        }
        if (!found) ++errors;
        ++unmaps;
      } else {
        ++errors;
        printf("  unexpected KIQ op %x (%u dwords)\n", op, count);
      }
    }
    set_mem32(reg64(Rings::kCpHqdPqRptrReportAddr, Rings::kCpHqdPqRptrReportAddrHi), static_cast<uint32_t>(kiq_rptr));
  }
  // The compute queue: SET_UCONFIG_REG (its ring test), ACQUIRE_MEM, INDIRECT_BUFFER and RELEASE_MEM; inside an IB, WRITE_DATA to memory,
  // SET_SH_REG and DISPATCH_DIRECT. A dispatch runs the shader's meaning only if the program in memory is the one the assembler made.
  void run_compute(uint64_t wptr) {
    if (!compute.mapped || mec_dead || (regs[gc(Rings::kCpMecCntl)] & (1u << 30))) return;
    if (!gfxhub_ready()) { ++errors; return; }
    const uint32_t mask = (2u << (compute.cntl & 0x3F)) - 1;
    auto next = [&]() { return mem32(compute.base + (compute_rptr++ & mask) * 4); };
    while (compute_rptr < wptr) {
      const uint32_t header = next();
      if ((header >> 30) != 3) { ++errors; return; }
      const uint32_t op = (header >> 8) & 0xFF, count = (header >> 16) & 0x3FFF;
      if (op == 0x10 && count == 0x3FFF) continue;
      std::vector<uint32_t> body(count + 1);
      for (uint32_t& d : body) d = next();
      if (op == 0x79) {
        for (uint32_t i = 0; i < count; ++i) regs[0xc000 + body[0] + i] = body[1 + i];
      } else if (op == Rings::kOpAcquireMem && count == 6 && body[1] == 0xFFFFFFFFu && body[6] == 0xC3B1u) {
        ++acquires;
      } else if (op == Rings::kOpIndirectBuffer && count == 2 && (body[2] & (1u << 23)) && (body[2] >> 24) == 0) {
        run_ib(body[0] | uint64_t{body[1]} << 32, body[2] & 0xFFFFF);
      } else if (op == Rings::kOpReleaseMem && count == 6 && (body[0] & 0xFF) == 0x14 && ((body[0] >> 8) & 0xF) == 5 && (body[0] & (1u << 21)) &&
                 (body[1] >> 29) == 1) {
        set_mem32(body[2] | uint64_t{body[3]} << 32, body[4]);
        ++fences;
      } else {
        ++errors;
        printf("  unexpected compute op %x (%u dwords)\n", op, count);
      }
    }
    if (mem32(compute.wptr_addr) != static_cast<uint32_t>(wptr)) ++errors;
    set_mem32(compute.rptr_addr, static_cast<uint32_t>(compute_rptr));
  }
  // What llvm-mc 19 printed for the test shader (-mcpu=gfx1151, wave32): kept here apart from the driver's own copy.
  static constexpr uint8_t kAssembled[] = {0xff, 0x00, 0x02, 0x36, 0xff, 0x03, 0x00, 0x00, 0x03, 0x86, 0x04, 0x84, 0x04, 0x02, 0x02, 0x4a,
                                           0x02, 0x00, 0x2c, 0xd7, 0x01, 0xff, 0x01, 0x00, 0xb1, 0x79, 0x37, 0x9e, 0x02, 0x04, 0x04, 0x3a,
                                           0x82, 0x02, 0x06, 0x30, 0x00, 0x00, 0x6a, 0xdc, 0x03, 0x02, 0x00, 0x00, 0x00, 0x00, 0xb0, 0xbf};
  uint32_t& shreg(Rings::Reg r) { return sh[gc(r) - Rings::kSetShRegStart]; }
  void run_ib(uint64_t at, uint32_t dwords) {
    ++ibs;
    for (uint32_t i = 0; i < dwords;) {
      const uint32_t header = mem32(at + i * 4);
      const uint32_t op = (header >> 8) & 0xFF, count = (header >> 16) & 0x3FFF;
      if ((header >> 30) != 3 || i + count + 2 > dwords) { ++errors; return; }
      std::vector<uint32_t> body(count + 1);
      for (uint32_t k = 0; k <= count; ++k) body[k] = mem32(at + (i + 1 + k) * 4);
      i += count + 2;
      if (op == Rings::kOpWriteData && count == 3 && body[0] == (5u << 8 | 1u << 20)) {
        set_mem32(body[1] | uint64_t{body[2]} << 32, body[3]);
      } else if (op == Rings::kOpSetShReg && count >= 1 && body[0] + count <= sh.size() + 1) {
        for (uint32_t k = 0; k + 1 <= count; ++k) sh[body[0] + k] = body[1 + k];
      } else if (op == Rings::kOpDispatchDirect && count == 3) {
        dispatch(body[0], body[1], body[2], body[3]);
      } else {
        ++errors;
        printf("  unexpected IB op %x\n", op);
      }
    }
  }
  void dispatch(uint32_t x, uint32_t y, uint32_t z, uint32_t initiator) {
    ++dispatches;
    const uint64_t program = (uint64_t{shreg(Rings::kComputePgmHi)} << 32 | shreg(Rings::kComputePgmLo)) << 8;
    const uint64_t out = uint64_t{sh[gc(Rings::kComputeUserData0) + 1 - Rings::kSetShRegStart]} << 32 | shreg(Rings::kComputeUserData0);
    const uint32_t seed = sh[gc(Rings::kComputeUserData0) + 2 - Rings::kSetShRegStart];
    bool same = true;
    for (uint32_t i = 0; i < sizeof(kAssembled); ++i) same &= (mem32(program + (i & ~3u)) >> ((i & 3) * 8) & 0xFF) == kAssembled[i];
    const uint32_t rsrc1 = shreg(Rings::kComputePgmRsrc1), rsrc2 = shreg(Rings::kComputePgmRsrc2);
    // 4 VGPRs fit granule 0 in wave32; 3 user SGPRs then the workgroup id in s3; wave32, the shader on; no scratch.
    if (!same || (rsrc1 & 0x3F) != 0 || ((rsrc2 >> 1) & 0x1F) != 3 || !(rsrc2 & (1u << 7)) || (rsrc2 & 1) || initiator != (1u | 1u << 2 | 1u << 15) ||
        shreg(Rings::kComputeNumThreadX) != 64 || shreg(Rings::kComputeNumThreadY) != 1 || shreg(Rings::kComputeNumThreadZ) != 1 || y != 1 || z != 1 ||
        shreg(Rings::kComputeTmpringSize) != 0 || (program & 0xFF)) {
      ++errors;
      return;
    }
    if (shader_breaks) return;
    for (uint32_t g = 0; g < x * 64; ++g) {
      set_mem32(out + g * 4, (g * 0x9E3779B1u) ^ seed);
      ++threads_run;
    }
  }
  void map_queue(const std::vector<uint32_t>& body) {
    const uint32_t queue = (body[0] >> 13) & 7, pipe = (body[0] >> 16) & 3, me = (body[0] >> 18) & 3, engine = (body[0] >> 26) & 7, n = body[0] >> 29;
    const uint32_t doorbell = (body[1] >> 2) & 0x3FFFFFF;
    const uint64_t mqd = body[2] | uint64_t{body[3]} << 32, wptr = body[4] | uint64_t{body[5]} << 32;
    auto m = [&](uint32_t field) { return mem32(mqd + field * 4); };
    if (me == 1) {
      kiq_hung = true;
      ++errors;
      return;
    }
    if (queue != 0 || pipe > 1 || me != 0 || engine != 4 || n != 1 || ((body[0] >> 4) & 3) != 0) { ++errors; return; }
    using G = Rings::GfxMqd;
    if ((m(G::kMqdBase) | uint64_t{m(G::kMqdBaseHi)} << 32) != mqd || m(G::kActive) != 1 || m(G::kDoorbellControl) != (doorbell << 2 | 1u << 30) ||
        (m(G::kWptrPollLo) | uint64_t{m(G::kWptrPollHi)} << 32) != wptr || !(m(G::kQuantum) & 1) || m(G::kMqdControl) != 0x100) {
      ++errors;
      return;
    }
    GfxQueue& q = queues[pipe];
    q = GfxQueue{true, (m(G::kBase) | uint64_t{m(G::kBaseHi)} << 32) << 8, m(G::kRptrAddr) | uint64_t{m(G::kRptrAddrHi)} << 32, wptr, mqd, m(G::kCntl), doorbell};
    ++maps;
  }
  // SDMA 0, queue 0: enabled, unhalted, reading through the graphics hub; the write pointer and the write-back are in bytes.
  void run_sdma(uint64_t wptr_bytes) {
    const uint32_t cntl = regs[gc(Rings::kSdmaRbCntl)];
    if (sdma_dead || !(cntl & 1) || (regs[gc(Rings::kSdmaF32Cntl)] & 1)) return;
    if (!gfxhub_ready() || !(cntl & (1u << 12)) || !(cntl & (1u << 23))) { ++errors; return; }
    const uint64_t base = (uint64_t{regs[gc(Rings::kSdmaRbBaseHi)]} << 40) | (uint64_t{regs[gc(Rings::kSdmaRbBase)]} << 8);
    const uint32_t dwords = 1u << ((cntl >> 1) & 0x1F), mask = dwords - 1;
    const uint64_t wptr = wptr_bytes >> 2;
    const uint64_t poll = uint64_t{regs[gc(Rings::kSdmaWptrPollAddrHi)]} << 32 | regs[gc(Rings::kSdmaWptrPollAddrLo)];
    if (mem32(poll) != static_cast<uint32_t>(wptr << 2)) ++errors;   // the polled copy agrees with the register
    auto next = [&]() { return mem32(base + (sdma_rptr++ & mask) * 4); };
    while (sdma_rptr < wptr) {
      const uint32_t header = next();
      const uint32_t op = header & 0xFF, sub = (header >> 8) & 0xFF;
      if (op == 0) continue;   // NOP
      if (op == 2 && sub == 0) {
        const uint64_t dst = next() | uint64_t{next()} << 32;
        const uint32_t n = (next() & 0xFFFFF) + 1;
        for (uint32_t i = 0; i < n; ++i) set_mem32(dst + i * 4, next());
        ++sdma_writes;
        continue;
      }
      ++errors;
      printf("  unexpected SDMA op %x/%x\n", op, sub);
      return;
    }
    const uint64_t rptr_addr = uint64_t{regs[gc(Rings::kSdmaRbRptrAddrHi)]} << 32 | regs[gc(Rings::kSdmaRbRptrAddrLo)];
    set_mem32(rptr_addr, static_cast<uint32_t>(sdma_rptr << 2));
    set_mem32(rptr_addr + 4, 0);
  }
  uint8_t* at(uint64_t mc, uint64_t bytes) {
    if (mc < window_mc || mc - window_mc + bytes > memory.size()) { ++errors; printf("  PSP read outside the carve-out: %llx\n", (unsigned long long)mc); return nullptr; }
    return memory.data() + (mc - window_mc);
  }
  uint32_t mem32(uint64_t mc) { uint8_t* p = at(mc, 4); uint32_t v = 0; if (p) memcpy(&v, p, 4); return v; }
  void set_mem32(uint64_t mc, uint32_t v) { if (uint8_t* p = at(mc, 4)) memcpy(p, &v, 4); }

  bool semaphore_taken = false;
  uint32_t read(uint32_t dword) override {
    if (dword == kMm1 + kSem17) {   // reading the semaphore takes it: 1 if it was free, 0 while someone holds it
      const bool got = !semaphore_taken;
      semaphore_taken = true;
      return got ? 1 : 0;
    }
    check_doorbells();
    const uint32_t pipe = selected() & 1;
    if (dword == gc(Rings::kCpGfxHqdActive)) return queues[pipe].mapped ? 1 : 0;
    if (selected() == kComputeSelection) {
      if (dword == gc(Rings::kCpHqdActive)) return compute.mapped ? 1 : 0;
      if (dword == gc(Rings::kCpHqdPqRptr)) return static_cast<uint32_t>(compute_rptr);
      if (dword == gc(Rings::kCpHqdPqWptrLo)) return compute_hqd_wptr;
      if (dword == gc(Rings::kCpHqdPqDoorbellControl)) return compute.doorbell << 2 | 1u << 30;
      if (dword >= gc(Rings::kCpMqdBaseAddr) && dword <= gc(Rings::kCpHqdPqWptrHi)) return compute_hqd[dword - gc(Rings::kCpMqdBaseAddr)];
    }
    if (dword == gc(Rings::kCpGfxHqdRptr)) return static_cast<uint32_t>(pipe ? cp1_rptr : cp0_rptr);
    return dword < regs.size() ? regs[dword] : 0xFFFFFFFFu;
  }
  // A doorbell is a write to the page; the model notices it on its next register access.
  // With write-pointer polling on, the MEC reads the KIQ's write pointer from its poll address.
  void check_doorbells() {
    if ((regs[gc(Rings::kCpPqWptrPollCntl)] & 0x80000000u) && !doorbell_only && kiq_ready()) {
      const uint64_t at = reg64(Rings::kCpHqdPqWptrPollAddr, Rings::kCpHqdPqWptrPollAddrHi);
      const uint64_t w = mem32(at) | uint64_t{mem32(at + 4)} << 32;
      if (w != kiq_polled) {
        kiq_polled = w;
        run_kiq(w);
      }
      if (compute.mapped) {   // (polling covers every MEC queue)
        const uint64_t cw = mem32(compute.wptr_addr) | uint64_t{mem32(compute.wptr_addr + 4)} << 32;
        if (cw > compute_rptr) run_compute(cw);
      }
    }
    if (!doorbell_page) return;
    uint64_t v;
    auto in = [&](Rings::Reg lower, Rings::Reg upper, uint32_t index) { return index * 4 >= regs[gc(lower)] && index * 4 <= regs[gc(upper)]; };
    const uint32_t kiq_control = regs[gc(Rings::kCpHqdPqDoorbellControl)], kiq_index = (kiq_control >> 2) & 0x3FFFFFF;
    memcpy(&v, doorbell_page->data() + kiq_index * 4, 8);
    if (v != kiq_doorbell_seen && (kiq_control & (1u << 30)) && (regs[gc(Rings::kCpPqStatus)] & 2) &&
        in(Rings::kCpMecDoorbellRangeLower, Rings::kCpMecDoorbellRangeUpper, kiq_index)) {
      kiq_doorbell_seen = v;
      run_kiq(v);
    }
    for (uint32_t pipe = 0; pipe < 2; ++pipe) {
      const GfxQueue& q = queues[pipe];
      if (!q.mapped || !in(Rings::kCpRbDoorbellRangeLower, Rings::kCpRbDoorbellRangeUpper, q.doorbell)) continue;
      memcpy(&v, doorbell_page->data() + q.doorbell * 4, 8);
      uint64_t& seen = pipe ? gfx1_doorbell_seen : gfx_doorbell_seen;
      if (v != seen) {
        seen = v;
        run_cp(v, pipe);
      }
    }
    if (compute.mapped && in(Rings::kCpMecDoorbellRangeLower, Rings::kCpMecDoorbellRangeUpper, compute.doorbell)) {
      memcpy(&v, doorbell_page->data() + compute.doorbell * 4, 8);
      if (v != compute_doorbell_seen) {
        compute_doorbell_seen = v;
        run_compute(v);
      }
    }
    memcpy(&v, doorbell_page->data() + Rings::kSdmaDoorbellIndex * 4, 8);
    if (v != sdma_doorbell_seen && (regs[gc(Rings::kSdmaDoorbell)] & (1u << 28)) && ((regs[gc(Rings::kSdmaDoorbellOffset)] >> 2) & 0x3FFFFFF) == Rings::kSdmaDoorbellIndex) {
      sdma_doorbell_seen = v;
      run_sdma(v);
    }
  }
  void write(uint32_t dword, uint32_t value) override {
    if (dword >= regs.size()) { ++errors; return; }
    check_doorbells();
    if (dword == kMm1 + kSem17) {   // writing 0 releases it
      if (value == 0) semaphore_taken = false;
      return;
    }
    if (dword == kMp1 + 0x0282) {   // an SMU message: EnableGfxImu (argument 1) after autoload powers graphics up, and the RLC boots
      const bool good = value == 0x16 && regs[kMp1 + 0x0292] == 1 && regs[kMp1 + 0x029a] == 0;
      regs[kMp1 + 0x029a] = smu_answer ? smu_answer : (good ? 1 : 0xFE);
      if (good && autoloaded && !never_boots) {
        regs[kGc1 + 0x4e7e] = 0x80000000u;
        regs[kGc0 + 0x0f40] = 0;
      }
      ++smu_messages;
      return;
    }
    // The MEC's HQD registers are the selected queue's. The KIQ's are kept in `regs`; the compute queue (loaded by MAP_QUEUES) only takes its
    // write pointer here.
    if (dword >= gc(Rings::kCpMqdBaseAddr) && dword <= gc(Rings::kCpHqdPqWptrHi) && selected() != kKiqSelection) {
      if (selected() != kComputeSelection) { ++errors; return; }
      compute_hqd[dword - gc(Rings::kCpMqdBaseAddr)] = value;
      auto q = [&](Rings::Reg r) { return compute_hqd[gc(r) - gc(Rings::kCpMqdBaseAddr)]; };
      if (dword == gc(Rings::kCpHqdActive) && value == 1) {   // loaded through the registers (gfx_v11_0_kiq_init_register)
        if (!(q(Rings::kCpHqdPqDoorbellControl) & (1u << 30)) || q(Rings::kCpHqdEopBaseAddr) == 0) ++errors;
        compute = GfxQueue{true, (uint64_t{q(Rings::kCpHqdPqBaseHi)} << 32 | q(Rings::kCpHqdPqBase)) << 8,
                           uint64_t{q(Rings::kCpHqdPqRptrReportAddrHi)} << 32 | q(Rings::kCpHqdPqRptrReportAddr),
                           uint64_t{q(Rings::kCpHqdPqWptrPollAddrHi)} << 32 | q(Rings::kCpHqdPqWptrPollAddr),
                           uint64_t{q(Rings::kCpMqdBaseAddrHi)} << 32 | q(Rings::kCpMqdBaseAddr), q(Rings::kCpHqdPqControl),
                           (q(Rings::kCpHqdPqDoorbellControl) >> 2) & 0x3FFFFFF};
        ++direct_loads;
      }
      if (dword == gc(Rings::kCpHqdDequeueRequest) && value == 1) compute.mapped = false;
      if (dword == gc(Rings::kCpHqdPqWptrLo)) {
        compute_hqd_wptr = value;
        if (!doorbell_only) run_compute(value);
      }
      return;
    }
    regs[dword] = value;
    if (dword == kGc0 + kGfxReq17) {   // a graphics hub flush: no semaphore on this hub
      regs[kGc0 + kGfxAck17] = value & 0xFFFF;
      ++gfx_flushes;
      if ((value & 0xFFFF) != 1 || !gfxhub_ready()) ++errors;
    }
    // The MEC's HQD registers are the selected queue's: only the KIQ's selection may touch them here.
    if (dword == gc(Rings::kCpHqdPqWptrLo) && !doorbell_only) run_kiq(value);
    if (dword == gc(Rings::kCpGfxHqdWptr) && !doorbell_only) {
      if ((selected() & ~1u) != 0) ++errors;   // (ME 0, queue 0)
      run_cp(value, selected() & 1);
    }
    if (dword == gc(Rings::kSdmaRbWptr) && !doorbell_only) run_sdma(uint64_t{regs[gc(Rings::kSdmaRbWptrHi)]} << 32 | regs[gc(Rings::kSdmaRbWptr)]);
    if (dword == kMm1 + kReq17) {   // a TLB flush: acknowledged for the VMIDs asked
      regs[kMm1 + kAck17] = value & 0xFFFF;
      ++flushes;
      if ((value & 0xFFFF) != 1 || !(regs[kMm1 + kAmdMmhub33.l1_tlb_cntl] & 1)) ++errors;
    }
    if (dword == kMp0 + AmdPsp13::kC2pmsg64) {
      if (value == 0x00020000u && !hub_ready()) {   // the PSP reads through the memory hub: without it, no answer
        return;
      }
      if (value == 0x00020000u) {   // INIT_GPCOM_RING (KM)
        ring_mc = uint64_t{regs[kMp0 + AmdPsp13::kC2pmsg70]} << 32 | regs[kMp0 + AmdPsp13::kC2pmsg69];
        ring_bytes = regs[kMp0 + AmdPsp13::kC2pmsg71];
        if (ring_bytes != 0x1000 || (ring_mc & 0xFFF)) ++errors;
        regs[kMp0 + AmdPsp13::kC2pmsg64] = 0x80000000u;
      } else if (value == 0x00030000u) {   // DESTROY_RINGS
        regs[kMp0 + AmdPsp13::kC2pmsg64] = 0x80000000u;
        ring_mc = 0;
      }
    } else if (dword == kMp0 + AmdPsp13::kC2pmsg67) {
      const uint32_t previous = frames * 16 % (0x1000 / 4);
      ++frames;
      if (value != (previous + 16) % (0x1000 / 4)) ++errors;
      if (!silent) command(ring_mc + uint64_t{previous} * 4);
    }
  }
  void command(uint64_t frame) {
    const uint64_t cmd = uint64_t{mem32(frame + 4)} << 32 | mem32(frame);
    const uint64_t fence = uint64_t{mem32(frame + 16)} << 32 | mem32(frame + 12);
    const uint32_t index = mem32(frame + 20);
    if ((cmd & 0xFFF) || mem32(cmd) != 0 || mem32(cmd + 4) != 0) ++errors;
    uint32_t status = 0;
    const uint32_t id = mem32(cmd + 8);
    const uint64_t a = uint64_t{mem32(cmd + 32)} << 32 | mem32(cmd + 28);
    const uint32_t size = mem32(cmd + 36);
    switch (id) {
      case 0x20:   // LOAD_TOC (from the 1 MiB-aligned firmware buffer)
        toc_loaded = size == 2304 && at(a, size) != nullptr && (a & 0xFFFFF) == 0;
        set_mem32(cmd + 864 + 16, 0x01400000);   // 20 MiB of TMR
        break;
      case 5:   // SETUP_TMR: naturally aligned, with its physical address
        tmr_mc = a, tmr_size = size;
        tmr_physical = uint64_t{mem32(cmd + 48)} << 32 | mem32(cmd + 44);
        tmr_set = toc_loaded && (a % 0x100000) == 0 && size == 0x01400000 && mem32(cmd + 40) == 2 && tmr_physical == a - kMcBase + kPhysical;
        if (!tmr_set) ++errors;
        break;
      case 6: {   // LOAD_IP_FW: only after the TMR, never into it
        const uint32_t type = mem32(cmd + 40);
        if (!tmr_set || (a >= tmr_mc && a < tmr_mc + tmr_size)) ++errors;
        uint8_t* p = at(a, size);
        loaded.push_back(type);
        loaded_bytes.emplace_back(p ? p : nullptr, p ? p + size : nullptr);
        if (type == refuse_type) status = 7;
        break;
      }
      case 0x21:   // AUTOLOAD_RLC
        autoloaded = true;
        break;
      default: ++errors; status = 0xFFFF;
    }
    set_mem32(cmd + 864, status);
    set_mem32(fence, index);
  }
};

static AmdIpDiscoveryInfo strix_halo_table() {
  AmdIpDiscoveryInfo d;
  d.valid = true;
  auto add = [&](uint16_t id, uint8_t ma, uint8_t mi, uint8_t rev, std::initializer_list<uint64_t> bases) {
    AmdIpBlock& b = d.blocks[d.block_count++];
    b.hw_id = id;
    b.version = AmdIpVersion{ma, mi, rev};
    b.instance.present = true;
    for (uint64_t base : bases) b.instance.base[b.instance.base_count++] = base;
  };
  add(kAmdHwIdGc, 11, 5, 1, {kGc0, kGc1});
  add(kAmdHwIdMp0, 14, 0, 1, {kMp0});
  add(kAmdHwIdMp1, 14, 0, 1, {kMp1});
  add(kAmdHwIdMmhub, 3, 3, 1, {0x1A00000 /* (segment 0, unused) */, kMm1});
  d.gc = AmdIpVersion{11, 5, 1};
  return d;
}

const AmdGfx11Device::VideoMemory kVram{kMcBase, kMcBase + (512ull << 20) - 1, kPhysical};

struct Rig {
  std::vector<uint8_t> memory = std::vector<uint8_t>(96u << 20, 0);
  uint64_t window_mc = kMcBase + (128u << 20);
  FakeGpu gpu{memory, window_mc};
  AmdCarveOut carve{MmioRegion(reinterpret_cast<uint64_t>(memory.data()), memory.size()), window_mc, kPhysical + (128u << 20)};
  AmdIpDiscoveryInfo table = strix_halo_table();
  FakeClock clock;
};

static void test_bring_up(const Files& f) {
  Rig rig;
  AmdGfx11Device device(rig.gpu, 0x20000, rig.table, rig.carve, &rig.clock);
  CHECK(AmdGfx11Device::supported(rig.table));
  const AmdGfx11Device::Report r = device.start(f.views(), view(f.toc), kVram);
  CHECK(r.step == AmdGfx11Device::Step::Done && r.error == AmdPspError::None);
  CHECK(r.tmr_bytes == 0x01400000 && r.images == 17 && rig.gpu.autoloaded && rig.gpu.errors == 0);
  CHECK(r.sos_version == 0x36584c && r.bootload_status == 0x80000000u && r.cp_stat == 0);
  CHECK(rig.gpu.smu_messages == 1 && r.smu_response == 1);
  CHECK(rig.gpu.flushes == 1 && (r.hub_after.l1_tlb_cntl & 1) && (r.hub_after.context0_cntl & 1) && r.hub_before.l1_tlb_cntl == 0);
  // GART context 0: the flat table (by system address, valid), over the top 512 MiB of the 48-bit space.
  const uint64_t pd = uint64_t{rig.gpu.regs[kMm1 + kAmdMmhub33.context0_base_hi]} << 32 | rig.gpu.regs[kMm1 + kAmdMmhub33.context0_base_lo];
  CHECK((pd & 1) && (pd & ~uint64_t{0xFFF}) >= kPhysical + (128u << 20) && (pd & 0xFFE) == 0);
  CHECK(rig.gpu.regs[kMm1 + kAmdMmhub33.context0_start_lo] == static_cast<uint32_t>(0xFFFF00000000ull >> 12) && rig.gpu.regs[kMm1 + kAmdMmhub33.context0_end_hi] == 0xF);
  CHECK(rig.gpu.loaded.size() == 17 && rig.gpu.loaded.back() == static_cast<uint32_t>(AmdPspFirmwareType::RlcG));
  // The graphics hub: on, with the memory hub's GART table, flushed once.
  CHECK(rig.gpu.gfx_flushes == 1 && (r.gfxhub_after.l1_tlb_cntl & 1) && r.gfxhub_before.l1_tlb_cntl == 0);
  CHECK(rig.gpu.regs[kGc0 + kAmdGfxhub115.context0_base_lo] == rig.gpu.regs[kMm1 + kAmdMmhub33.context0_base_lo]);
  CHECK(r.gc_base0 == kGc0 && r.gc_base1 == kGc1);
  // The clear state: in the RLC's buffer and through the gfx ring, every context register of the table with its default.
  const uint32_t csb_dwords = rig.gpu.regs[gc(Rings::kRlcCsibLength)];
  CHECK(csb_dwords == Rings::clear_state_dwords() && csb_dwords == 960 && (rig.gpu.regs[gc(Rings::kRlcSrmCntl)] & 3) == 3);
  const uint64_t csb = uint64_t{rig.gpu.regs[gc(Rings::kRlcCsibAddrHi)]} << 32 | rig.gpu.regs[gc(Rings::kRlcCsibAddrLo)];
  CHECK(rig.gpu.mem32(csb) == 0xC0004A00u && rig.gpu.mem32(csb + 4) == 2u << 28 && rig.gpu.mem32(csb + (csb_dwords - 2) * 4) == 0xC0001200u);
  CHECK(rig.gpu.clear_states == 1 && rig.gpu.context_registers == gfx11_clear_state::kRegisterCount + 1);
  bool defaults = true;
  for (const gfx11_clear_state::Extent& e : gfx11_clear_state::kExtents)
    for (uint32_t i = 0; i < e.count; ++i) defaults &= rig.gpu.context[e.first_register - 0xa000 + i] == e.values[i];
  CHECK(defaults && rig.gpu.context[0xd7] == 0);   // (PA_SC_TILE_STEERING_OVERRIDE)
  CHECK(rig.gpu.context[0x2a0 - 0] == gfx11_clear_state::kContext5[0]);
  // The ring tests: the scratch register through the CP, a dword through SDMA, and both read pointers written back (padded to the fetch size).
  CHECK(rig.gpu.regs[gc(Rings::kScratchReg0)] == Rings::kTestValue && r.gfx.value == Rings::kTestValue);
  CHECK(r.gfx.written_back == rig.gpu.cp0_rptr && r.gfx.written_back % 256 == 0 && r.gfx.written_back == 1280);
  CHECK(r.sdma.value == Rings::kTestValue && rig.gpu.sdma_writes == 1 && r.sdma.written_back == 16);
  // Ring 1 on pipe 1: CLEAR_STATE alone, as amdgpu sends it; the constants of gfx_v11_0_constants_init.
  CHECK(rig.gpu.clear_states1 == 1 && rig.gpu.cp1_rptr == 256 && r.gfx.hqd_active == 3);
  // The KIQ: MEC 1 pipe 3 queue 0, known to the RLC, its HQD from its MQD; SET_RESOURCES, then its ring test, then both gfx queues mapped from their
  // MQDs (doorbells 0x8B * 2 and 0x8C * 2) and a second ring test. Without a doorbell page the MEC polls the KIQ's write pointer, and the gfx
  // queues take theirs through their HQD registers.
  CHECK(r.kiq.value == Rings::kTestValue && r.kiq.kick == Rings::Status::Kick::Poll && r.kiq.hqd_active == 1 && r.gfx.kick == Rings::Status::Kick::Register);
  CHECK(rig.gpu.set_resources == 1 && rig.gpu.maps == 2 && rig.gpu.kiq_writes == 2 && rig.gpu.queues[0].doorbell == Rings::kGfxDoorbellIndex);
  CHECK(rig.gpu.queues[1].doorbell == Rings::kGfx1DoorbellIndex && rig.gpu.queues[0].cntl == (0x00A00000u | 13 | 11 << 8 | 1u << 29));
  CHECK((rig.gpu.regs[gc(Rings::kRlcCpSchedulers)] & 0xFF) == 0xB8 && rig.gpu.regs[gc(Rings::kCpHqdPqControl)] == (0x0030890Au | 1u << 28 | 1u << 30 | 1u << 31));
  CHECK(rig.gpu.regs[gc(Rings::kCpHqdPqDoorbellControl)] == 1u << 30 && rig.gpu.regs[gc(Rings::kCpHqdEopControl)] == 8 && (rig.gpu.regs[gc(Rings::kCpPqStatus)] & 2));
  CHECK(rig.gpu.regs[gc(Rings::kCpMecDoorbellRangeUpper)] == 0x450 && rig.gpu.regs[gc(Rings::kCpRbDoorbellRangeLower)] == 0x458 && rig.gpu.regs[gc(Rings::kCpRbDoorbellRangeUpper)] == 0x7F8);
  // SET_RESOURCES, the test, then the two MAP_QUEUES with the second test: each round padded to 256 dwords.
  CHECK(rig.gpu.kiq_rptr == 768 && r.kiq.written_back == 512);
  // The compute queue: loaded through its HQD registers from its MQD (doorbell 3 * 2), never through the KIQ; its ring test, the IB test and the dispatch, each IB between ACQUIRE_MEM and a fence;
  // the dispatch's 256 values are the shader's, checked by the driver against its own arithmetic.
  CHECK(r.compute_tested && r.compute.value == Rings::kTestValue && r.compute.kick == Rings::Status::Kick::Poll && r.compute.hqd_active == 1);
  CHECK(rig.gpu.direct_loads == 1 && (r.compute_load.q_active & 1) && r.compute_load.q_control == rig.gpu.compute.cntl && r.gfx_tested);
  CHECK(rig.gpu.compute.doorbell == Rings::kComputeDoorbellIndex && r.ib.value == Rings::kTestValue && r.ib.fence == 1 && r.dispatch.fence == 2);
  CHECK(rig.gpu.ibs == 2 && rig.gpu.acquires == 2 && rig.gpu.fences == 2 && rig.gpu.dispatches == 1 && rig.gpu.threads_run == 256);
  CHECK(r.dispatch.mismatches == 0 && r.dispatch.value == Rings::dispatch_value(0) && Rings::dispatch_value(0) == Rings::kDispatchSeed);
  CHECK((rig.gpu.regs[gc(Rings::kGrbmCntl)] & 0xFF) == 0xFF && (rig.gpu.regs[gc(Rings::kDbRingControl)] & 3) == 0 && (rig.gpu.regs[gc(Rings::kTcpCntl)] & 0x20000000u));
  CHECK(rig.gpu.regs[gc(Rings::kShMemConfigReg)] == 0xC00C && (rig.gpu.regs[gc(Rings::kGrbmGfxCntl)] & 0xFF) == 0);
  CHECK(rig.gpu.regs[gc(Rings::kCpMaxContext)] == 7 && rig.gpu.regs[gc(Rings::kCpDeviceId)] == 1);
  CHECK((rig.gpu.regs[gc(Rings::kSdmaRbCntl)] >> 1 & 0x1F) == 12 && (rig.gpu.regs[gc(Rings::kSdmaRbCntl)] & (1u << 11)) && !(rig.gpu.regs[gc(Rings::kSdmaRbCntl)] & (1u << 8)));
  CHECK((rig.gpu.regs[gc(Rings::kSdmaUtcl1Page)] & 0x0100F000u) == (0x01000000u | 2u << 12 | 3u << 14) && (rig.gpu.regs[gc(Rings::kSdmaIbCntl)] & 1));
  // The bytes the PSP read are the images', whole.
  AmdFirmwareImage images[kAmdGfx11MostImages];
  const char* problem = nullptr;
  const uint32_t n = amd_gfx11_images(f.views(), ArrayView<AmdFirmwareImage>(images), &problem);
  for (uint32_t i = 0; i < n && i < rig.gpu.loaded_bytes.size(); ++i)
    CHECK(rig.gpu.loaded_bytes[i].size() == images[i].bytes.size() && memcmp(rig.gpu.loaded_bytes[i].data(), images[i].bytes.data(), images[i].bytes.size()) == 0);
  CHECK(device.start(f.views(), view(f.toc), kVram).step == AmdGfx11Device::Step::Blocks);   // (already running)
  device.stop();
  CHECK(rig.gpu.ring_mc == 0 && !device.running());
  // Stopped: SDMA's queue off and the engine halted, the gfx queues unmapped through the KIQ, the ME, PFP and MEC halted.
  CHECK(!(rig.gpu.regs[gc(Rings::kSdmaRbCntl)] & 1) && (rig.gpu.regs[gc(Rings::kSdmaF32Cntl)] & 1) && (rig.gpu.regs[gc(Rings::kCpMeCntl)] & (1u << 26 | 1u << 28)) == (1u << 26 | 1u << 28));
  CHECK(rig.gpu.unmaps == 2 && !rig.gpu.queues[0].mapped && !rig.gpu.queues[1].mapped && !rig.gpu.compute.mapped && (rig.gpu.regs[gc(Rings::kCpMecCntl)] & 0x50000000u) == 0x50000000u);
  CHECK(rig.gpu.errors == 0);
}

static void test_failures(const Files& f) {
  {  // The PSP refuses one image: the report names it, nothing after it is loaded.
    Rig rig;
    rig.gpu.refuse_type = static_cast<uint32_t>(AmdPspFirmwareType::CpMec);
    AmdGfx11Device device(rig.gpu, 0x20000, rig.table, rig.carve, &rig.clock);
    const AmdGfx11Device::Report r = device.start(f.views(), view(f.toc), kVram);
    CHECK(r.step == AmdGfx11Device::Step::Firmware && r.error == AmdPspError::Status && r.psp_status == 7 && strcmp(r.image, "MEC") == 0 && r.images == 4);
    CHECK(!rig.gpu.autoloaded);
  }
  {  // The SMU refuses EnableGfxImu.
    Rig rig;
    rig.gpu.smu_answer = 0xFD;
    AmdGfx11Device device(rig.gpu, 0x20000, rig.table, rig.carve, &rig.clock);
    const AmdGfx11Device::Report r = device.start(f.views(), view(f.toc), kVram);
    CHECK(r.step == AmdGfx11Device::Step::Smu && r.error == AmdPspError::Status && r.smu_response == 0xFD && r.images == 17);
  }
  {  // No fence: a timeout, not a hang.
    Rig rig;
    rig.gpu.silent = true;
    AmdGfx11Device device(rig.gpu, 0x20000, rig.table, rig.carve, &rig.clock);
    const AmdGfx11Device::Report r = device.start(f.views(), view(f.toc), kVram);
    CHECK(r.step == AmdGfx11Device::Step::Toc && r.error == AmdPspError::Timeout);
  }
  {  // The command processor never fetches: the gfx ring test times out; SDMA is tried anyway and passes.
    Rig rig;
    rig.gpu.cp_dead = true;
    AmdGfx11Device device(rig.gpu, 0x20000, rig.table, rig.carve, &rig.clock);
    const AmdGfx11Device::Report r = device.start(f.views(), view(f.toc), kVram);
    CHECK(r.step == AmdGfx11Device::Step::GfxTest && r.error == AmdPspError::Timeout && r.ring_error == Rings::Error::Timeout);
    CHECK(r.gfx.value == Rings::kTestSeed && r.gfx.written_back == 0 && r.gfx.kick == Rings::Status::Kick::None);
    CHECK(r.sdma_tested && r.sdma.value == Rings::kTestValue && r.sdma.kick == Rings::Status::Kick::Register && r.kiq.kick == Rings::Status::Kick::Poll);
  }
  {  // The shader's stores never land: the fence still comes, and the dispatch test counts every value as wrong.
    Rig rig;
    rig.gpu.shader_breaks = true;
    AmdGfx11Device device(rig.gpu, 0x20000, rig.table, rig.carve, &rig.clock);
    const AmdGfx11Device::Report r = device.start(f.views(), view(f.toc), kVram);
    CHECK(r.step == AmdGfx11Device::Step::Dispatch && r.ring_error == Rings::Error::BadState && r.dispatch.fence == 2);
    CHECK(r.dispatch.mismatches == 256 && r.dispatch.first_mismatch == 0 && r.dispatch.value == 0xCDCDCDCDu && r.sdma_tested && r.sdma.value == Rings::kTestValue);
  }
  {  // The gfx CP never fetches: the compute queue, which needs only the KIQ, still runs its tests and the dispatch.
    Rig rig;
    rig.gpu.cp_dead = true;
    AmdGfx11Device device(rig.gpu, 0x20000, rig.table, rig.carve, &rig.clock);
    const AmdGfx11Device::Report r = device.start(f.views(), view(f.toc), kVram);
    CHECK(r.step == AmdGfx11Device::Step::GfxTest && r.dispatch_tested && r.dispatch.mismatches == 0 && rig.gpu.threads_run == 256);
  }
  {  // The MEC never fetches: the KIQ's test fails, no gfx queue is mapped, and SDMA is still tried.
    Rig rig;
    rig.gpu.mec_dead = true;
    AmdGfx11Device device(rig.gpu, 0x20000, rig.table, rig.carve, &rig.clock);
    const AmdGfx11Device::Report r = device.start(f.views(), view(f.toc), kVram);
    CHECK(r.step == AmdGfx11Device::Step::KiqTest && r.error == AmdPspError::Timeout && r.kiq.kick == Rings::Status::Kick::None);
    CHECK(r.kiq.value == Rings::kTestSeed && rig.gpu.maps == 0 && r.sdma_tested && r.sdma.value == Rings::kTestValue);
    device.stop();
    CHECK(rig.gpu.unmaps == 0 && (rig.gpu.regs[gc(Rings::kCpMecCntl)] & 0x50000000u) == 0x50000000u && rig.gpu.errors == 0);
  }
  {  // Engines that move only on a doorbell: both tests pass through it, and amdgpu's doorbell layout is used.
    Rig rig;
    std::vector<uint8_t> page(4096, 0);
    rig.gpu.doorbell_only = true;
    rig.gpu.doorbell_page = &page;
    AmdGfx11Device device(rig.gpu, 0x20000, rig.table, rig.carve, &rig.clock);
    device.set_doorbells(MmioRegion(reinterpret_cast<uint64_t>(page.data()), page.size()));
    const AmdGfx11Device::Report r = device.start(f.views(), view(f.toc), kVram);
    CHECK(r.step == AmdGfx11Device::Step::Done && r.doorbells && rig.gpu.errors == 0);
    CHECK(r.gfx.kick == Rings::Status::Kick::Doorbell && r.sdma.kick == Rings::Status::Kick::Doorbell && r.sdma.value == Rings::kTestValue);
    CHECK(r.kiq.kick == Rings::Status::Kick::Doorbell && rig.gpu.kiq_doorbell_seen == 768 && rig.gpu.maps == 2);
    CHECK(r.compute.kick == Rings::Status::Kick::Doorbell && r.dispatch.mismatches == 0 && rig.gpu.threads_run == 256 && rig.gpu.compute_doorbell_seen == 768);
    CHECK(rig.gpu.gfx_doorbell_seen == 1280 && rig.gpu.gfx1_doorbell_seen == 256 && rig.gpu.sdma_doorbell_seen == 64 && rig.gpu.clear_states1 == 1);
    device.stop();
    CHECK(rig.gpu.unmaps == 2 && !rig.gpu.compute.mapped && rig.gpu.errors == 0);
  }
  {  // Without a doorbell page, polling and the registers are all there is: a doorbell-only engine fails the KIQ's test and SDMA's.
    Rig rig;
    rig.gpu.doorbell_only = true;
    AmdGfx11Device device(rig.gpu, 0x20000, rig.table, rig.carve, &rig.clock);
    const AmdGfx11Device::Report r = device.start(f.views(), view(f.toc), kVram);
    CHECK(r.step == AmdGfx11Device::Step::KiqTest && r.sdma_tested && r.sdma.kick == Rings::Status::Kick::None && !r.doorbells && rig.gpu.maps == 0);
  }
  {  // SDMA never fetches.
    Rig rig;
    rig.gpu.sdma_dead = true;
    AmdGfx11Device device(rig.gpu, 0x20000, rig.table, rig.carve, &rig.clock);
    const AmdGfx11Device::Report r = device.start(f.views(), view(f.toc), kVram);
    CHECK(r.step == AmdGfx11Device::Step::SdmaTest && r.error == AmdPspError::Timeout && r.sdma.value == Rings::kTestSeed);
    CHECK(rig.gpu.regs[gc(Rings::kScratchReg0)] == Rings::kTestValue);
  }
  {  // Graphics' second base too low for SET_UCONFIG_REG to reach SCRATCH_REG0: refused before anything is written to the rings.
    Rig rig;
    for (uint32_t i = 0; i < rig.table.block_count; ++i)
      if (rig.table.blocks[i].hw_id == kAmdHwIdGc) rig.table.blocks[i].instance.base[1] = 0x2000;
    AmdGfx11Device device(rig.gpu, 0x20000, rig.table, rig.carve, &rig.clock);
    CHECK(device.start(f.views(), view(f.toc), kVram).step == AmdGfx11Device::Step::Blocks);
  }
  {  // The RLC never boots.
    Rig rig;
    rig.gpu.never_boots = true;
    AmdGfx11Device device(rig.gpu, 0x20000, rig.table, rig.carve, &rig.clock);
    const AmdGfx11Device::Report r = device.start(f.views(), view(f.toc), kVram);
    CHECK(r.step == AmdGfx11Device::Step::Bootload && r.error == AmdPspError::Timeout && r.cp_stat == 1);
  }
  {  // The trusted OS is not running.
    Rig rig;
    rig.gpu.regs[kMp0 + AmdPsp13::kC2pmsg81] = 0;
    AmdGfx11Device device(rig.gpu, 0x20000, rig.table, rig.carve, &rig.clock);
    CHECK(device.start(f.views(), view(f.toc), kVram).step == AmdGfx11Device::Step::Psp);
  }
  {  // Too little video memory for the trusted region.
    Rig rig;
    rig.memory.resize(8u << 20);
    AmdCarveOut small(MmioRegion(reinterpret_cast<uint64_t>(rig.memory.data()), rig.memory.size()), rig.window_mc, kPhysical);
    AmdGfx11Device device(rig.gpu, 0x20000, rig.table, small, &rig.clock);
    const AmdGfx11Device::Report r = device.start(f.views(), view(f.toc), kVram);
    CHECK(r.step == AmdGfx11Device::Step::Tmr && r.error == AmdPspError::NoMemory);
  }
  {  // Another generation is not driven.
    Rig rig;
    rig.table.blocks[0].version = AmdIpVersion{11, 0, 1};
    CHECK(!AmdGfx11Device::supported(rig.table));
  }
}

static void test_carve_out() {
  std::vector<uint8_t> m(16u << 20);
  AmdCarveOut c(MmioRegion(reinterpret_cast<uint64_t>(m.data()), m.size()), 0x8000100000ull, 0x2060100000ull);
  const AmdCarveOut::Block a = c.allocate(100, 4096);
  CHECK(a.valid() && a.bytes == 4096 && a.mc == 0x8000100000ull && a.physical == 0x2060100000ull);
  const AmdCarveOut::Block b = c.allocate(1u << 20, 4u << 20);   // aligned in the GPU's addresses
  CHECK(b.valid() && b.mc % (4u << 20) == 0 && b.physical - b.mc == 0x2060100000ull - 0x8000100000ull);
  CHECK(!c.allocate(64u << 20, 4096).valid() && !c.allocate(4096, 3000).valid());
}

int main() {
  const Files f;
  test_images(f);
  test_damage(f);
  test_carve_out();
  test_bring_up(f);
  test_failures(f);
  if (g_failed) { printf("AmdSoc21Test: %d failure(s)\n", g_failed); return 1; }
  printf("AmdSoc21Test passed\n");
  return 0;
}
