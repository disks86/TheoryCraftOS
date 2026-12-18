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
#include <functional>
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
  std::function<void()> tick;   // the hardware moving on while the driver waits (a doorbell is seen even when the driver polls only memory)
  uint64_t now_us() const override {
    if (tick) tick();
    return now += 50;
  }
  const char* name() const override { return "test clock"; }
  bool initialize() override { return true; }
  void shutdown() override {}
};

constexpr uint64_t kMp1 = 0x16800, kMp0 = 0x16000, kGc0 = 0x1260, kGc1 = 0xA000, kMm1 = 0x1A000, kOsssys0 = 0x10A0;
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
  // The MES: its two pipes (started where gc_11_5_1_mes_2.bin and _mes1.bin say), the KIQ on pipe 1 when the RLC names it, the scheduler queue
  // on pipe 0 mapped by that KIQ, and the API frames the scheduler takes. Faults: the pipes never run; the scheduler never answers.
  static constexpr uint64_t kMesStart = 0xFFFFFFFFF0005000ull;
  bool mes_dead = false, mes_api_dead = false;
  uint32_t mes_version = 0x2080;   // CP_MES_GP3_LO on both pipes: API version 2, firmware 0x80
  uint32_t mes_pc[2] = {}, mes_pc_hi[2] = {};
  GfxQueue sched;
  uint64_t sched_rptr = 0, sched_doorbell_seen = 0;
  std::vector<uint32_t> sched_hqd = std::vector<uint32_t>(0x40, 0);
  // Processes' queues (user queues): the MES gives each process (by PASID) one of VMIDs 8 to 15 with its page table; the graphics hub walks the
  // 4-level tables and keeps what it found in a TLB per VMID until INVALIDATE_TLBS (or a new owner of the VMID) drops it; a store it cannot map
  // is recorded in the fault registers and dropped. Each user queue runs from its doorbell, through its VMID.
  enum class Access { Read, Write, Execute };
  struct UserQ {
    uint32_t pasid = 0, vmid = 0, doorbell = 0, cntl = 0;
    uint64_t base = 0, rptr_va = 0, wptr_va = 0, wptr_mc = 0, eop_va = 0, mqd = 0, gang = 0, rptr = 0, doorbell_seen = 0;
    bool stuck = false;   // a fault halted its wave: it never goes on (on the real GPU without a trap handler)
    bool reset = false;   // the MES reset it (then it can be removed)
  };
  std::vector<UserQ> user_queues;
  uint64_t vmid_root[16] = {};
  uint32_t vmid_pasid[16] = {};
  std::vector<std::pair<uint64_t, uint64_t>> tlb[16];   // (page, PTE) per VMID
  uint32_t cur_vmid = 0;
  bool halted_now = false;
  uint64_t cur_eop = 0;
  uint32_t user_resets = 0, removes_of_halted = 0;
  uint32_t user_adds = 0, user_removes = 0, tlb_flushes = 0, mm_vmid_flushes = 0, faults = 0, walks = 0;
  uint32_t draws = 0, draw_errors = 0, gfx_acquires = 0, instances = 0;
  bool draw_hung = false, hang_draws = false, stats_started = false;
  uint32_t pipeline_stats[14] = {};   // hang_draws: every draw hangs the pipe (no fence)
  uint32_t draw_color = 0xFF0000FFu;   // what the fake's pixel shader writes (changed to show the test checks the pixels)
  bool skip_flush_effect = false;   // a VMID flush is acknowledged but drops nothing (to show the test needs it)
  // The HQD registers are banked per queue. `regs` holds the bank of the queue the RLC names as the KIQ; the other KIQ candidate's (the MEC's
  // or the MES's pipe 1) are kept here and swapped in when RLC_CP_SCHEDULERS changes.
  static constexpr uint32_t kMesKiqSelection = Rings::kMesKiqPipe | Rings::kMesMe << 2;
  std::vector<uint32_t> other_kiq_hqd = std::vector<uint32_t>(0x40, 0);
  uint32_t sched_maps = 0, hw_resources = 0, hw_resources1 = 0, mes_queries = 0, mes_adds = 0, mes_removes = 0, mes_set_resources = 0;
  std::vector<uint32_t> sh = std::vector<uint32_t>(0x400, 0);
  std::vector<uint32_t> context = std::vector<uint32_t>(0x400, 0);   // SET_CONTEXT_REG's registers, from 0xa000
  std::vector<uint32_t> cleared_context;                              // `context` at the gfx ring's CLEAR_STATE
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
        case 0x69:   // SET_CONTEXT_REG (the clear state in the preamble, then a draw's state)
          if (body[0] + count > context.size()) { ++errors; break; }
          for (uint32_t i = 0; i < count; ++i) context[body[0] + i] = body[1 + i];
          if (in_preamble) context_registers += count;
          break;
        case 0x76:   // SET_SH_REG
          if (body[0] + count > sh.size()) { ++errors; break; }
          for (uint32_t i = 0; i < count; ++i) sh[body[0] + i] = body[1 + i];
          break;
        case 0x58:   // ACQUIRE_MEM
          if (count != 6 || body[1] != 0xFFFFFFFFu || body[6] != 0xC3B1u) ++errors;
          ++gfx_acquires;
          break;
        case 0x46:   // EVENT_WRITE: the pipeline statistics (started, then sampled before and after the draw)
          if (count == 0 && body[0] == 25) {
            stats_started = true;
          } else if (count == 2 && body[0] == (30u | 2u << 8) && stats_started) {
            const uint64_t at = body[1] | uint64_t{body[2]} << 32;
            for (uint32_t i = 0; i < 14; ++i) { set_mem32(at + i * 8, pipeline_stats[i]); set_mem32(at + i * 8 + 4, 0); }
          } else {
            ++errors;
          }
          break;
        case 0x2F:   // NUM_INSTANCES
          instances = body[0];
          break;
        case 0x2D:   // DRAW_INDEX_AUTO
          if (count != 1 || body[1] != 2 || instances != 1) { ++errors; break; }
          draw(body[0]);
          break;
        case 0x49:   // RELEASE_MEM: the fence once the draw is done (a hung draw never gets there)
          if (count != 6 || (body[0] & 0xFF) != 0x14 || !(body[0] & (1u << 21)) || (body[1] >> 29) != 1) { ++errors; break; }
          if (!draw_hung) set_mem32(body[2] | uint64_t{body[3]} << 32, body[4]);
          break;
        case 0x12:   // CLEAR_STATE
          ++(pipe ? clear_states1 : clear_states);
          if (pipe == 0) cleared_context = context;   // what the clear state left (the draw's state comes after)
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
  // The draw (DRAW_INDEX_AUTO on the gfx ring): the state graphics 11.5 needs for a passthrough NGG vertex shader and a pixel shader into a
  // linear RGBA8 target, each checked; then the triangle rasterised as the hardware would from the viewport and the shaders. The shaders are
  // recognised, not run: a vertex shader that exports a primitive and position 0 is taken to give the test's triangle, a pixel shader that
  // exports four 32-bit components to MRT 0, opaque red.
  uint32_t ureg(uint32_t address) const { return regs[0xc000 + (address - 0x30000) / 4]; }
  uint32_t creg(uint32_t address) const { return context[(address - 0x28000) / 4]; }
  uint32_t sreg(uint32_t address) const { return sh[(address - 0xB000) / 4]; }
  bool shader_has(uint64_t mc, uint32_t word) {
    for (uint32_t i = 0; i < 64; ++i) {
      const uint32_t w = mem32(mc + i * 4);
      if (w == word) return true;
      if (w == 0xbfb00000u) return false;   // s_endpgm
    }
    return false;
  }
  void draw(uint32_t vertices) {
    ++draws;
    if (hang_draws) { draw_hung = true; return; }
    auto need = [&](bool ok, const char* what) {
      if (!ok) { ++errors; ++draw_errors; printf("  draw: %s\n", what); }
      return ok;
    };
    bool ok = need(vertices == 3 && ureg(0x30908) == 4, "a triangle list of three vertices");
    ok &= need(creg(0x28B54) == 0x06412010u, "VGT_SHADER_STAGES_EN: real ES, primitive generator, wave32, passthrough without messages");
    ok &= need(ureg(0x3096C) == 0x1F810080u, "GE_CNTL");
    ok &= need(ureg(0x30998) == 2, "VGT_GS_OUT_PRIM_TYPE triangles");
    ok &= need(creg(0x286C4) == 0x80 && creg(0x2870C) == 4, "no parameter exports, position 0 with four components");
    ok &= need(ureg(0x31118) != 0 && (ureg(0x3111C) & 0xFF) == 7 && (ureg(0x3111C) >> 16 & 1), "the attribute ring: 512 KiB an engine, big pages");
    // The hardware hangs a pixel shader with no input enabled (si_shader_ps: "otherwise we hang the GPU").
    if (!need((creg(0x286CC) & 0x7F) != 0 && (creg(0x286D0) & 0x7F) != 0, "a pixel shader input enabled")) { draw_hung = true; return; }
    ok &= need(creg(0x286D8) == 1u << 15, "SPI_PS_IN_CONTROL: wave32, no interpolants");
    ok &= need((creg(0x28714) & 0xF) == 9 && creg(0x28754) == 0, "MRT 0 exported as 32-bit ABGR, not converted");
    ok &= need(creg(0x28C70) == (10u | 1u << 15 | 1u << 17), "CB_COLOR0_INFO: 8_8_8_8 unorm");
    ok &= need(creg(0x28EE0) == 1u << 24, "CB_COLOR0_ATTRIB3: linear 2D");
    ok &= need(creg(0x28040) == 0 && creg(0x28044) == 0 && creg(0x28800) == 0, "no depth or stencil");
    ok &= need((creg(0x28238) & 0xF) == 0xF && (creg(0x2823C) & 0xF) == 0xF && (creg(0x28808) >> 4 & 7) == 1, "colour writes on");
    ok &= need((creg(0x28818) & 0x43F) == 0x43F, "PA_CL_VTE_CNTL: the viewport transform on");
    ok &= need((sreg(0xB228) & 0x3F) == 1 && (sreg(0xB22C) & 0x3E) == 2u << 1, "the vertex shader's resources (16 VGPRs, two user SGPRs)");
    ok &= need((sreg(0xB02C) & 0x3E) == 2u << 1, "the pixel shader's two user SGPRs");
    const uint64_t vs = uint64_t{sreg(0xB320)} << 8 | uint64_t{sreg(0xB324)} << 40;
    const uint64_t ps = uint64_t{sreg(0xB020)} << 8 | uint64_t{sreg(0xB024)} << 40;
    ok &= need(shader_has(vs, 0xf8000941u) && shader_has(vs, 0xf80008cfu), "an NGG vertex shader exporting a primitive and position 0");
    // (the hardware starts an NGG wave without EXEC set: a shader that does not set it draws nothing, as the first run on the machine did)
    ok &= need(shader_has(vs, 0xbefe00c1u), "the vertex shader sets EXEC to every lane");
    const bool red = need(shader_has(ps, 0xf800080fu) && shader_has(ps, 0x7e0002f2u), "a pixel shader exporting MRT 0");
    if (!ok || !red) return;
    // What the shaders store: each vertex lane its inputs at the VS's user SGPRs, the pixel shader its flag at its own.
    const uint64_t lanes = sreg(0xB230) | uint64_t{sreg(0xB234)} << 32, flag = sreg(0xB030) | uint64_t{sreg(0xB034)} << 32;
    for (uint32_t lane = 0; lane < 3; ++lane) {
      const uint32_t in[4] = {lane, lane == 0 ? (0u | 1u << 10 | 2u << 20) : 0u, 3u << 12 | 1u << 22, 3u | 1u << 8};
      for (uint32_t i = 0; i < 4; ++i) set_mem32(lanes + lane * 16 + i * 4, in[i]);
    }
    uint32_t pixels = 0;
    const uint64_t target = uint64_t{creg(0x28C60)} << 8 | uint64_t{creg(0x28E40)} << 40;
    const uint32_t attrib2 = creg(0x28EC0), height = (attrib2 & 0x3FFF) + 1, pitch = (attrib2 >> 14 & 0x3FFF) + 1;
    if (!need(pitch % 64 == 0, "a linear RGBA8 pitch of whole 64 pixels")) return;
    const uint32_t br = creg(0x28208), sx = br & 0x7FFF, sy = br >> 16 & 0x7FFF;
    auto f = [&](uint32_t a) { float v; uint32_t w = creg(a); memcpy(&v, &w, 4); return v; };
    const float xs = f(0x2843C), xo = f(0x28440), ys = f(0x28444), yo = f(0x28448);
    const float ndc[3][2] = {{-0.5f, -0.5f}, {0.5f, -0.5f}, {0.0f, 0.5f}};
    float v[3][2];
    for (int i = 0; i < 3; ++i) { v[i][0] = ndc[i][0] * xs + xo; v[i][1] = ndc[i][1] * ys + yo; }
    for (uint32_t y = 0; y < height && y < sy; ++y) {
      for (uint32_t x = 0; x < pitch && x < sx; ++x) {
        const float px = x + 0.5f, py = y + 0.5f;
        float e[3];
        for (int i = 0; i < 3; ++i) {
          const float* a = v[i];
          const float* b = v[(i + 1) % 3];
          e[i] = (b[0] - a[0]) * (py - a[1]) - (b[1] - a[1]) * (px - a[0]);
        }
        const bool in = (e[0] >= 0 && e[1] >= 0 && e[2] >= 0) || (e[0] <= 0 && e[1] <= 0 && e[2] <= 0);   // no culling: either winding
        if (in) set_mem32(target + (uint64_t{y} * pitch + x) * 4, draw_color);
        pixels += in;
      }
    }
    set_mem32(flag, 0x1234);
    pipeline_stats[0] += pixels;   // PS invocations, then clipper primitives and invocations, VS and GS invocations, GS primitives, IA
    pipeline_stats[1] += 1;
    pipeline_stats[2] += 1;
    pipeline_stats[6] += 1;
    pipeline_stats[7] += 3;
  }
  // GRBM_GFX_CNTL's selection.
  uint32_t selected() const { return regs[gc(Rings::kGrbmGfxCntl)]; }
  static constexpr uint32_t kKiqSelection = Rings::kKiqPipe | Rings::kKiqMe << 2 | Rings::kKiqQueue << 8;
  static constexpr uint32_t kSchedSelection = Rings::kMesSchedPipe | Rings::kMesMe << 2;
  // The KIQ is the queue RLC_CP_SCHEDULERS names (0xB8: MEC 1 pipe 3; 0xE8: the MES's pipe 1), as a GRBM_GFX_CNTL selection.
  uint32_t kiq_byte() const { return regs[gc(Rings::kRlcCpSchedulers)] & 0xFF; }
  uint32_t kiq_selection() const { const uint32_t b = kiq_byte(); return ((b >> 3) & 3) | ((b >> 5) & 3) << 2 | (b & 7) << 8; }
  bool mes_kiq() const { return kiq_byte() == 0xE8; }
  bool mes_running() const {
    const uint32_t cntl = regs[gc(Rings::kCpMesCntl)];
    const uint64_t pc = kMesStart >> 2;
    bool started = true;
    for (uint32_t pipe = 0; pipe < 2; ++pipe) started &= mes_pc[pipe] == static_cast<uint32_t>(pc) && mes_pc_hi[pipe] == static_cast<uint32_t>(pc >> 32);
    return !mes_dead && started && (cntl & (Rings::kMesPipe0Active | Rings::kMesPipe1Active)) == (Rings::kMesPipe0Active | Rings::kMesPipe1Active) &&
           !(cntl & (Rings::kMesHalt | Rings::kMesPipe0Reset | Rings::kMesPipe1Reset));
  }
  static constexpr uint32_t kComputeSelection = Rings::kComputePipe | Rings::kComputeMe << 2 | Rings::kComputeQueue << 8;
  bool kiq_ready() const {
    if (!(regs[gc(Rings::kCpHqdActive)] & 1)) return false;
    if (kiq_byte() == 0xE8) return mes_running();
    return kiq_byte() == 0xB8 && !mec_dead && !(regs[gc(Rings::kCpMecCntl)] & (1u << 30));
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
    // The MES's KIQ: mes_v11_0_mqd_init's control (NO_UPDATE_RPTR, RPTR_BLOCK_SIZE 0) and doorbell.
    if (mes_kiq() && (!(control & (1u << 27)) || ((control >> 8) & 0x3F) != 0 ||
                      ((regs[gc(Rings::kCpHqdPqDoorbellControl)] >> 2) & 0x3FFFFFF) != Rings::kMesKiqDoorbellIndex)) ++errors;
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
      const uint32_t mask = mes_kiq() ? 0xFFFFFFFFu : 0;   // (the MES's KIQ: every queue, amdgpu_gfx_mes_enable_kcq; the MEC's: none)
      if (op == Rings::kOpSetResources && count == 6 && (body[0] >> 29) == 0 && ((body[0] >> 16) & 0xFF) == 0xA && body[1] == mask && body[2] == mask) {
        ++set_resources;
        if (mes_kiq() && hw_resources == 0) ++errors;   // (after the scheduler has its resources)
      } else if (op == Rings::kOpWriteData && count == 3 && body[0] == 1u << 16 && body[1] < regs.size()) {
        regs[body[1]] = body[3];
        ++kiq_writes;
      } else if (op == Rings::kOpInvalidateTlbs && mes_running()) {
        // The MES's KIQ never finished one on the Framework Desktop (amdgpu does not send it there): the KIQ stops.
        ++errors;
        printf("  INVALIDATE_TLBS on the MES's KIQ\n");
        return;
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
    run_queue(compute.base, compute.cntl, compute_rptr, wptr);
    if (mem32(compute.wptr_addr) != static_cast<uint32_t>(wptr)) ++errors;
    set_mem32(compute.rptr_addr, static_cast<uint32_t>(compute_rptr));
  }
  // A compute queue's packets, read and written through the current VMID (0: the GPU's own addresses): SET_UCONFIG_REG (privileged: kernel
  // queues only), WRITE_DATA to memory, ACQUIRE_MEM, INDIRECT_BUFFER and RELEASE_MEM.
  void run_queue(uint64_t base, uint32_t cntl, uint64_t& rptr, uint64_t wptr) {
    const uint32_t mask = (2u << (cntl & 0x3F)) - 1;
    // (The CP fetches its ring as instructions: through a process's tables that needs EXECUTABLE, as on the real hub.)
    auto next = [&]() { return gmem32(base + (rptr++ & mask) * 4, Access::Execute); };
    while (rptr < wptr) {
      const uint32_t header = next();
      if ((header >> 30) != 3) { ++errors; return; }
      const uint32_t op = (header >> 8) & 0xFF, count = (header >> 16) & 0x3FFF;
      if (op == 0x10 && count == 0x3FFF) continue;
      std::vector<uint32_t> body(count + 1);
      for (uint32_t& d : body) d = next();
      if (halted_now) return;
      if (op == 0x79) {
        if (cur_vmid != 0) { ++errors; printf("  privileged register write from a user queue\n"); continue; }
        for (uint32_t i = 0; i < count; ++i) regs[0xc000 + body[0] + i] = body[1 + i];
      } else if (op == Rings::kOpWriteData && count == 3 && body[0] == (5u << 8 | 1u << 20)) {
        set_gmem32(body[1] | uint64_t{body[2]} << 32, body[3]);
      } else if (op == Rings::kOpAcquireMem && count == 6 && body[1] == 0xFFFFFFFFu && body[6] == 0xC3B1u) {
        ++acquires;
      } else if (op == Rings::kOpIndirectBuffer && count == 2 && (body[2] & (1u << 23)) && (body[2] >> 24) == 0) {
        run_ib(body[0] | uint64_t{body[1]} << 32, body[2] & 0xFFFFF);
      } else if (op == Rings::kOpReleaseMem && count == 6 && (body[0] & 0xFF) == 0x14 && ((body[0] >> 8) & 0xF) == 5 && (body[0] & (1u << 21)) &&
                 (body[1] >> 29) == 1) {
        // The fence goes through the queue's EOP buffer, which the CP reaches as it does its ring (it needs EXECUTABLE, as on the real hub).
        uint64_t eop_mc;
        if (cur_eop != 0 && !translate(cur_eop, Access::Execute, &eop_mc)) continue;
        set_gmem32(body[2] | uint64_t{body[3]} << 32, body[4]);
        ++fences;
      } else {
        ++errors;
        printf("  unexpected compute op %x (%u dwords)\n", op, count);
      }
      if (halted_now) return;
    }
  }
  // What llvm-mc 19 printed for the test shader (-mcpu=gfx1151, wave32): kept here apart from the driver's own copy.
  static constexpr uint8_t kAssembled[] = {0xff, 0x00, 0x02, 0x36, 0xff, 0x03, 0x00, 0x00, 0x03, 0x86, 0x04, 0x84, 0x04, 0x02, 0x02, 0x4a,
                                           0x02, 0x00, 0x2c, 0xd7, 0x01, 0xff, 0x01, 0x00, 0xb1, 0x79, 0x37, 0x9e, 0x02, 0x04, 0x04, 0x3a,
                                           0x82, 0x02, 0x06, 0x30, 0x00, 0x00, 0x6a, 0xdc, 0x03, 0x02, 0x00, 0x00, 0x00, 0x00, 0xb0, 0xbf};
  uint32_t& shreg(Rings::Reg r) { return sh[gc(r) - Rings::kSetShRegStart]; }
  void run_ib(uint64_t at, uint32_t dwords) {
    ++ibs;
    for (uint32_t i = 0; i < dwords;) {
      const uint32_t header = gmem32(at + i * 4, Access::Execute);
      const uint32_t op = (header >> 8) & 0xFF, count = (header >> 16) & 0x3FFF;
      if ((header >> 30) != 3 || i + count + 2 > dwords) { ++errors; return; }
      std::vector<uint32_t> body(count + 1);
      for (uint32_t k = 0; k <= count; ++k) body[k] = gmem32(at + (i + 1 + k) * 4, Access::Execute);
      i += count + 2;
      if (op == Rings::kOpWriteData && count == 3 && body[0] == (5u << 8 | 1u << 20)) {
        set_gmem32(body[1] | uint64_t{body[2]} << 32, body[3]);
      } else if (op == Rings::kOpSetShReg && count >= 1 && body[0] + count <= sh.size() + 1) {
        for (uint32_t k = 0; k + 1 <= count; ++k) sh[body[0] + k] = body[1 + k];
      } else if (op == Rings::kOpDispatchDirect && count == 3) {
        dispatch(body[0], body[1], body[2], body[3]);
      } else {
        ++errors;
        printf("  unexpected IB op %x\n", op);
      }
      if (halted_now) return;
    }
  }
  void dispatch(uint32_t x, uint32_t y, uint32_t z, uint32_t initiator) {
    ++dispatches;
    const uint64_t program = (uint64_t{shreg(Rings::kComputePgmHi)} << 32 | shreg(Rings::kComputePgmLo)) << 8;
    const uint64_t out = uint64_t{sh[gc(Rings::kComputeUserData0) + 1 - Rings::kSetShRegStart]} << 32 | shreg(Rings::kComputeUserData0);
    const uint32_t seed = sh[gc(Rings::kComputeUserData0) + 2 - Rings::kSetShRegStart];
    bool same = true;
    for (uint32_t i = 0; i < sizeof(kAssembled); ++i) same &= (gmem32(program + (i & ~3u), Access::Execute) >> ((i & 3) * 8) & 0xFF) == kAssembled[i];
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
      set_gmem32(out + g * 4, (g * 0x9E3779B1u) ^ seed);
      ++threads_run;
    }
  }
  // The MES scheduler: 64-dword API frames (mes_v11_api_def.h). Each one done writes its MES_API_STATUS fence.
  void run_mes(uint64_t wptr) {
    if (!sched.mapped || !mes_running() || mes_api_dead) return;
    if (!gfxhub_ready()) { ++errors; return; }
    const uint32_t mask = (2u << (sched.cntl & 0x3F)) - 1;
    auto next = [&]() { return mem32(sched.base + (sched_rptr++ & mask) * 4); };
    while (sched_rptr < wptr) {
      const uint32_t header = next();
      if (header == 0) continue;   // (the ring's padding)
      if ((header & 0xF) != 1 || ((header >> 12) & 0xFF) != 64) { ++errors; return; }
      uint32_t f[64] = {header};
      for (uint32_t i = 1; i < 64; ++i) f[i] = next();
      const uint32_t op = (header >> 4) & 0xFF;
      uint32_t status = 0;
      bool good = true;
      if (op == Rings::kMesOpSetHwResources) {
        using H = Rings::MesHwResources;
        status = H::kApiStatus;
        bool masks = true;
        for (uint32_t i = 0; i < 4; ++i) masks &= f[H::kComputeHqdMask + i] == 0xC;
        for (uint32_t i = 4; i < 8; ++i) masks &= f[H::kComputeHqdMask + i] == 0;
        good = masks && f[H::kVmidMaskMmhub] == 0xFF00 && f[H::kVmidMaskGfxhub] == 0xFF00 && f[H::kGdsSize] == 0x1000 && f[H::kGfxHqdMask] == 2 &&
               f[H::kGfxHqdMask + 1] == 2 && f[H::kSdmaHqdMask] == 0xFC && f[H::kSdmaHqdMask + 1] == 0 && f[H::kSchedContext] != 0 &&
               f[H::kQueryStatusFence] != 0 && f[H::kGcBase] == kGc0 && f[H::kGcBase + 1] == kGc1 && f[H::kMmhubBase + 1] == kMm1 &&
               f[H::kOsssysBase] == kOsssys0 && f[H::kFlags] == 0x447 && f[H::kOversubscriptionTimer] == 0;
        hw_resources += good;
      } else if (op == Rings::kMesOpSetHwResources1) {
        using H = Rings::MesHwResources1;
        status = H::kApiStatus;
        good = (mes_version & 0xFFF) >= 0x52 && hw_resources && f[H::kFlags] == 1 && f[H::kCleanerShaderFence] != 0;
        hw_resources1 += good;
      } else if (op == Rings::kMesOpQueryStatus) {
        status = Rings::kMesQueryApiStatus;
        ++mes_queries;
      } else if (op == Rings::kMesOpAddQueue) {
        using A = Rings::MesAddQueue;
        status = A::kApiStatus;
        if (f[A::kFlags] == 0) good = hw_resources && mes_add_user(f);   // (a process's queue)
        else good = hw_resources && f[A::kFlags] == A::kMapLegacyKq && f[A::kQueueId] == 0 &&
               mes_map(f[A::kQueueType], f[A::kPipeId], f[A::kDoorbellOffset], f[A::kMqdAddr] | uint64_t{f[A::kMqdAddr + 1]} << 32,
                       f[A::kWptrAddr] | uint64_t{f[A::kWptrAddr + 1]} << 32);
        mes_adds += good && f[A::kFlags] != 0;
      } else if (op == Rings::kMesOpReset) {
        using X = Rings::MesReset;
        status = X::kApiStatus;
        good = false;
        for (UserQ& u : user_queues) {
          if (u.doorbell != f[X::kDoorbellOffset] || f[X::kFlags] != X::kResetQueueOnly || f[X::kQueueType] != 1) continue;
          u.reset = true;
          good = true;
        }
        user_resets += good;
      } else if (op == Rings::kMesOpRemoveQueue) {
        using R = Rings::MesRemoveQueue;
        status = R::kApiStatus;
        if (f[R::kFlags] == 0) {   // (a process's queue)
          // A queue whose wave halted cannot be preempted: the MES never answers (as on the Framework Desktop) unless it was reset first.
          bool halted = false;
          for (const UserQ& u : user_queues) halted |= u.doorbell == f[R::kDoorbellOffset] && u.stuck && !u.reset;
          if (halted) {
            ++removes_of_halted;
            continue;
          }
          good = mes_remove_user(f);
          if (!good) {
            ++errors;
            printf("  MES refused REMOVE_QUEUE for a user queue\n");
            continue;
          }
          const uint64_t at = f[status] | uint64_t{f[status + 1]} << 32;
          set_mem32(at, f[status + 2]);
          set_mem32(at + 4, f[status + 3]);
          continue;
        }
        const bool compute_queue = f[R::kQueueType] == 1;
        const uint32_t after_reset = compute_queue && (mes_version & 0xFFF) >= 0x60 ? 1u << 4 : 0;
        GfxQueue* q = compute_queue ? &compute : f[R::kPipeId] < 2 ? &queues[f[R::kPipeId]] : nullptr;
        good = f[R::kFlags] == (R::kUnmapLegacyQueue | after_reset) && q && q->mapped && q->doorbell == f[R::kDoorbellOffset];
        if (good) q->mapped = false;
        mes_removes += good;
      } else {
        good = false;
      }
      if (!good) {
        ++errors;
        printf("  MES refused API frame %u\n", op);
        continue;
      }
      const uint64_t at = f[status] | uint64_t{f[status + 1]} << 32;
      set_mem32(at, f[status + 2]);
      set_mem32(at + 4, f[status + 3]);
    }
    if (mem32(sched.wptr_addr) != static_cast<uint32_t>(wptr)) ++errors;
  }
  // ADD_QUEUE with map_legacy_kq: a gfx queue as MAP_QUEUES would map it; the compute queue from gfx_v11_0_compute_mqd_init's MQD (not active).
  bool mes_map(uint32_t type, uint32_t pipe, uint32_t doorbell, uint64_t mqd, uint64_t wptr) {
    if (type == 0 && pipe < 2) {
      const uint32_t before = maps;
      map_queue({0u << 13 | pipe << 16 | 0u << 18 | 4u << 26 | 1u << 29, doorbell << 2, static_cast<uint32_t>(mqd), static_cast<uint32_t>(mqd >> 32),
                 static_cast<uint32_t>(wptr), static_cast<uint32_t>(wptr >> 32)});
      return maps == before + 1;
    }
    if (type != 1 || pipe != 0) return false;
    using C = Rings::ComputeMqd;
    auto m = [&](uint32_t field) { return mem32(mqd + field * 4); };
    const uint32_t control = m(C::kPqControl);
    if (m(C::kHeader) != 0xC0310800u || (m(C::kMqdBaseLo) | uint64_t{m(C::kMqdBaseHi)} << 32) != mqd || m(C::kActive) != 0 ||
        m(C::kDoorbellControl) != (doorbell << 2 | 1u << 30) || (m(C::kWptrPollLo) | uint64_t{m(C::kWptrPollHi)} << 32) != wptr ||
        !(control & (1u << 31)) || !(control & (1u << 30)) || m(C::kEopBaseLo) == 0 || m(C::kStaticThreadMgmtSe0) != 0xFFFFFFFFu)
      return false;
    compute = GfxQueue{true, (m(C::kPqBaseLo) | uint64_t{m(C::kPqBaseHi)} << 32) << 8, m(C::kRptrReportLo) | uint64_t{m(C::kRptrReportHi)} << 32, wptr, mqd,
                       control, doorbell};
    return true;
  }
  void map_queue(const std::vector<uint32_t>& body) {
    const uint32_t queue = (body[0] >> 13) & 7, pipe = (body[0] >> 16) & 3, me = (body[0] >> 18) & 3, engine = (body[0] >> 26) & 7, n = body[0] >> 29;
    const uint32_t doorbell = (body[1] >> 2) & 0x3FFFFFF;
    const uint64_t mqd = body[2] | uint64_t{body[3]} << 32, wptr = body[4] | uint64_t{body[5]} << 32;
    auto m = [&](uint32_t field) { return mem32(mqd + field * 4); };
    if (me == 2 && engine == 5) {   // the MES's scheduler queue, from mes_v11_0_mqd_init's MQD
      using C = Rings::ComputeMqd;
      const uint32_t control = m(C::kPqControl);
      if (!mes_kiq() || queue != 0 || pipe != 0 || n != 1 || doorbell != Rings::kMesSchedDoorbellIndex || m(C::kHeader) != 0xC0310800u ||
          (m(C::kMqdBaseLo) | uint64_t{m(C::kMqdBaseHi)} << 32) != mqd || m(C::kActive) != 1 || m(C::kDoorbellControl) != (doorbell << 2 | 1u << 30) ||
          (m(C::kWptrPollLo) | uint64_t{m(C::kWptrPollHi)} << 32) != (wptr & ~uint64_t{7}) || !(control & (1u << 27)) || m(C::kEopBaseLo) == 0) {
        ++errors;
        return;
      }
      sched = GfxQueue{true, (m(C::kPqBaseLo) | uint64_t{m(C::kPqBaseHi)} << 32) << 8, m(C::kRptrReportLo) | uint64_t{m(C::kRptrReportHi)} << 32, wptr, mqd,
                       control, doorbell};
      ++sched_maps;
      return;
    }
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
  // A system address in the carve-out, at its GPU address (the window is at the same offset in both).
  static uint64_t phys_to_mc(uint64_t physical) { return physical - kPhysical + kMcBase; }
  // The current VMID's translation of `va` (VMID 0: the GPU's own addresses), or nothing after recording a fault.
  bool translate(uint64_t va, Access access, uint64_t* mc) {
    if (cur_vmid == 0) {
      *mc = va;
      return true;
    }
    const uint64_t page = va >> 12;
    uint64_t pte = 0;
    bool cached = false;
    for (const auto& e : tlb[cur_vmid]) {
      if (e.first == page) {
        pte = e.second;
        cached = true;
      }
    }
    if (!cached) {
      ++walks;
      uint64_t table = vmid_root[cur_vmid];
      if (!(table & 1) || va >= (1ull << 47)) return fault(va, access, 0);
      for (uint32_t level = 0; level < 4; ++level) {
        const uint32_t i = static_cast<uint32_t>(va >> (39 - 9 * level)) & 511;
        const uint64_t at_mc = phys_to_mc(table & 0x0000FFFFFFFFF000ull) + i * 8;
        const uint64_t e = mem32(at_mc) | uint64_t{mem32(at_mc + 4)} << 32;
        if (!(e & 1)) return fault(va, access, 0);
        if (level < 3 && (e & ~0x0000FFFFFFFFF001ull) != 0) ++errors;   // (a PDE: VALID and the address only, no system bit, no PTE bit)
        table = e;
      }
      pte = table;
      if ((pte & 2) || ((pte >> 48) & 7) > 3) ++errors;   // (video memory, never SYSTEM; MTYPE NC to UC)
      tlb[cur_vmid].push_back({page, pte});
    }
    const bool allowed = access == Access::Read ? (pte & (1u << 5)) : access == Access::Write ? (pte & (1u << 6)) : (pte & (1u << 4)) && (pte & (1u << 5));
    if (!allowed) return fault(va, access, access == Access::Read ? 2u : access == Access::Write ? 4u : 8u);
    *mc = phys_to_mc(pte & 0x0000FFFFFFFFF000ull) + (va & 0xFFF);
    return true;
  }
  // PERMISSION_FAULTS (bits 4-7): 2 read, 4 write, 8 execute; none means the page was not mapped (MAPPING_ERROR).
  bool fault(uint64_t va, Access access, uint32_t permission) {
    const bool mapped_but_denied = permission != 0;
    halted_now |= cur_vmid != 0;
    ++faults;
    uint32_t& status = regs[gc(Rings::kGcvmFaultStatus)];
    if (status == 0) {
      status = cur_vmid << 20 | (mapped_but_denied ? permission << 4 : 1u << 8) | (access == Access::Write ? 1u << 18 : 0);   // (VMID, RW, PERMISSION_FAULTS or MAPPING_ERROR)
      regs[gc(Rings::kGcvmFaultAddrLo)] = static_cast<uint32_t>(va >> 12);
      regs[gc(Rings::kGcvmFaultAddrHi)] = static_cast<uint32_t>(va >> 44) & 0xF;
    } else {
      status |= 1;   // MORE_FAULTS
    }
    return false;
  }
  uint32_t gmem32(uint64_t va, Access access) {
    uint64_t mc;
    return translate(va, access, &mc) ? mem32(mc) : 0;
  }
  void set_gmem32(uint64_t va, uint32_t v) {
    uint64_t mc;
    if (translate(va, Access::Write, &mc)) set_mem32(mc, v);
  }
  // ADD_QUEUE for a process's queue (mes_v11_0_add_hw_queue), checked against what amdgpu's user queues send, and the MQD it names
  // (gfx_v11_0_compute_mqd_init for a user queue).
  bool mes_add_user(const uint32_t* f) {
    using A = Rings::MesAddQueue;
    using C = Rings::ComputeMqd;
    auto q64 = [&](uint32_t d) { return f[d] | uint64_t{f[d + 1]} << 32; };
    const uint64_t mqd = q64(A::kMqdAddr), wptr = q64(A::kWptrAddr), root = q64(A::kPageTableBase);
    auto m = [&](uint32_t field) { return mem32(mqd + field * 4); };
    const uint32_t control = m(C::kPqControl), doorbell = f[A::kDoorbellOffset], pasid = f[A::kProcessId];
    const uint64_t wptr_va = m(C::kWptrPollLo) | uint64_t{m(C::kWptrPollHi)} << 32;
    const bool api2 = ((mes_version >> 12) & 0xFFF) >= 2;
    const bool frame = pasid != 0 && pasid <= 0xFFFF && (root & 1) && q64(A::kProcessVaStart) == 0 && q64(A::kProcessVaEnd) == (1ull << 36) - 2 &&
                       q64(A::kProcessQuantum) == 100000 && q64(A::kGangQuantum) == 10000 && q64(A::kProcessContext) != 0 &&
                       q64(A::kGangContext) != 0 && f[A::kInprocessGangPriority] == 1 && f[A::kGangGlobalPriority] <= 4 &&
                       f[A::kQueueType] == 1 && f[A::kVmContextCntl] == regs[gc(Rings::kGcvmContext1Cntl)] && f[A::kVmContextCntl] != 0 &&
                       f[A::kGdsSize] == (2u << (control & 0x3F)) && f[A::kPipeId] == 0 && f[A::kQueueId] == 0 && f[A::kFlags] == 0;
    const bool queue = m(C::kHeader) == 0xC0310800u && (m(C::kMqdBaseLo) | uint64_t{m(C::kMqdBaseHi)} << 32) == mqd && m(C::kActive) == 0 &&
                       !(control & (1u << 30)) && !(control & (1u << 31)) && (control & (1u << 28)) &&
                       m(C::kDoorbellControl) == (doorbell << 2 | 1u << 30) && m(C::kEopBaseLo) != 0 &&
                       (api2 ? (wptr != wptr_va && mem32(wptr) == gmem_at(root, wptr_va)) : wptr == wptr_va);
    if (!frame || !queue) return false;
    for (const UserQ& u : user_queues)
      if (u.doorbell == doorbell) return false;
    // The process's VMID: the one it has, or the lowest free one the MES may hand out.
    uint32_t vmid = 0;
    for (uint32_t v = 8; v < 16; ++v)
      if (vmid_pasid[v] == pasid) vmid = v;
    for (uint32_t v = 8; v < 16 && vmid == 0; ++v) {
      if (vmid_pasid[v] == 0) {
        vmid = v;
        vmid_pasid[v] = pasid;
        vmid_root[v] = root;
        tlb[v].clear();   // (the MES flushes a VMID it hands out)
        regs[gc(Rings::kGcvmContext0Base) + v * 2] = static_cast<uint32_t>(root);
        regs[gc(Rings::kGcvmContext0Base) + v * 2 + 1] = static_cast<uint32_t>(root >> 32);
      }
    }
    if (vmid == 0 || vmid_root[vmid] != root) return false;
    UserQ u;
    u.pasid = pasid;
    u.vmid = vmid;
    u.doorbell = doorbell;
    u.cntl = control;
    u.base = (m(C::kPqBaseLo) | uint64_t{m(C::kPqBaseHi)} << 32) << 8;
    u.rptr_va = m(C::kRptrReportLo) | uint64_t{m(C::kRptrReportHi)} << 32;
    u.wptr_va = wptr_va;
    u.eop_va = (m(C::kEopBaseLo) | uint64_t{m(C::kEopBaseHi)} << 32) << 8;
    u.wptr_mc = api2 ? wptr : 0;   // (before API 2 the MES reads it through the process's space)
    u.mqd = mqd;
    u.gang = q64(A::kGangContext);
    user_queues.push_back(u);
    ++user_adds;
    return true;
  }
  // What a process's page table says is at `va`, read without the TLB (the MES checks the write pointer it was given against the MQD's).
  uint32_t gmem_at(uint64_t root, uint64_t va) {
    uint64_t table = root;
    for (uint32_t level = 0; level < 4; ++level) {
      if (!(table & 1)) return 0xFFFFFFFFu;
      const uint64_t at_mc = phys_to_mc(table & 0x0000FFFFFFFFF000ull) + (static_cast<uint32_t>(va >> (39 - 9 * level)) & 511) * 8;
      table = mem32(at_mc) | uint64_t{mem32(at_mc + 4)} << 32;
    }
    return (table & 1) ? mem32(phys_to_mc(table & 0x0000FFFFFFFFF000ull) + (va & 0xFFF)) : 0xFFFFFFFFu;
  }
  bool mes_remove_user(const uint32_t* f) {
    using R = Rings::MesRemoveQueue;
    const uint64_t gang = f[R::kGangContext] | uint64_t{f[R::kGangContext + 1]} << 32;
    for (size_t i = 0; i < user_queues.size(); ++i) {
      const UserQ& u = user_queues[i];
      if (u.doorbell != f[R::kDoorbellOffset] || u.gang != gang || f[R::kQueueType] != 1 || f[R::kFlags] != 0) continue;
      const uint32_t vmid = u.vmid;
      user_queues.erase(user_queues.begin() + static_cast<long>(i));
      bool used = false;
      for (const UserQ& other : user_queues) used |= other.vmid == vmid;
      if (!used) {
        vmid_pasid[vmid] = 0;
        vmid_root[vmid] = 0;
        tlb[vmid].clear();
        regs[gc(Rings::kGcvmContext0Base) + vmid * 2] = 0;
        regs[gc(Rings::kGcvmContext0Base) + vmid * 2 + 1] = 0;
      }
      ++user_removes;
      return true;
    }
    return false;
  }
  void run_user(UserQ& u, uint64_t wptr) {
    if (!mes_running() || mec_dead) return;
    if (u.stuck) return;
    cur_vmid = u.vmid;
    cur_eop = u.eop_va;
    run_queue(u.base, u.cntl, u.rptr, wptr);
    cur_eop = 0;
    if (halted_now) {
      halted_now = false;
      u.stuck = true;
      cur_vmid = 0;
      return;
    }
    if (gmem32(u.wptr_va, Access::Read) != static_cast<uint32_t>(wptr) || (u.wptr_mc && mem32(u.wptr_mc) != static_cast<uint32_t>(wptr))) ++errors;
    set_gmem32(u.rptr_va, static_cast<uint32_t>(u.rptr));
    cur_vmid = 0;
  }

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
    if (((selected() >> 2) & 3) == 3) {   // the MES's banked registers
      if (dword == gc(Rings::kCpMesGp3Lo)) return mes_version;
      if (dword == gc(Rings::kCpMesInstrPntr)) return mes_running() ? 0x100 + (selected() & 3) : 0;
    }
    if ((selected() == kKiqSelection || selected() == kMesKiqSelection) && selected() != kiq_selection() &&
        dword >= gc(Rings::kCpMqdBaseAddr) && dword <= gc(Rings::kCpHqdPqWptrHi))
      return other_kiq_hqd[dword - gc(Rings::kCpMqdBaseAddr)];
    if (selected() == kSchedSelection && selected() != kiq_selection()) {
      if (dword == gc(Rings::kCpHqdActive)) return sched.mapped ? 1 : 0;
      if (dword == gc(Rings::kCpHqdPqRptr)) return static_cast<uint32_t>(sched_rptr);
      if (dword >= gc(Rings::kCpMqdBaseAddr) && dword <= gc(Rings::kCpHqdPqWptrHi)) return sched_hqd[dword - gc(Rings::kCpMqdBaseAddr)];
    }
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
    // (CP_PQ_STATUS's DOORBELL_ENABLE is the MEC's: gfx_v11_0_kiq_init_register sets it; amdgpu never does with the MES's KIQ.)
    if (v != kiq_doorbell_seen && (kiq_control & (1u << 30)) && (mes_kiq() || (regs[gc(Rings::kCpPqStatus)] & 2)) &&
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
    if (sched.mapped && in(Rings::kCpMecDoorbellRangeLower, Rings::kCpMecDoorbellRangeUpper, sched.doorbell)) {
      memcpy(&v, doorbell_page->data() + sched.doorbell * 4, 8);
      if (v != sched_doorbell_seen) {
        sched_doorbell_seen = v;
        run_mes(v);
      }
    }
    for (size_t i = 0; i < user_queues.size(); ++i) {
      UserQ& u = user_queues[i];
      if (!in(Rings::kCpMecDoorbellRangeLower, Rings::kCpMecDoorbellRangeUpper, u.doorbell)) continue;
      memcpy(&v, doorbell_page->data() + u.doorbell * 4, 8);
      if (v != u.doorbell_seen) {
        u.doorbell_seen = v;
        run_user(u, v);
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
    if (dword == gc(Rings::kCpMesPrgrmCntrStart) || dword == gc(Rings::kCpMesPrgrmCntrStartHi)) {   // banked by MES pipe
      if (((selected() >> 2) & 3) != 3 || (selected() & 3) > 1) { ++errors; return; }
      (dword == gc(Rings::kCpMesPrgrmCntrStart) ? mes_pc : mes_pc_hi)[selected() & 1] = value;
      return;
    }
    if (dword == gc(Rings::kRlcCpSchedulers) && (value & 0xFF) != kiq_byte() && ((value & 0xFF) == 0xB8 || (value & 0xFF) == 0xE8)) {
      for (uint32_t i = 0; i < other_kiq_hqd.size(); ++i) std::swap(other_kiq_hqd[i], regs[gc(Rings::kCpMqdBaseAddr) + i]);
    }
    if ((selected() == kKiqSelection || selected() == kMesKiqSelection) && selected() != kiq_selection() &&
        dword >= gc(Rings::kCpMqdBaseAddr) && dword <= gc(Rings::kCpHqdPqWptrHi)) {
      other_kiq_hqd[dword - gc(Rings::kCpMqdBaseAddr)] = value;
      if (dword == gc(Rings::kCpHqdDequeueRequest) && value == 1) other_kiq_hqd[gc(Rings::kCpHqdActive) - gc(Rings::kCpMqdBaseAddr)] = 0;
      return;
    }
    if (dword >= gc(Rings::kCpMqdBaseAddr) && dword <= gc(Rings::kCpHqdPqWptrHi) && selected() != kiq_selection() && selected() == kSchedSelection) {
      sched_hqd[dword - gc(Rings::kCpMqdBaseAddr)] = value;   // (mes_v11_0_kiq_dequeue, and the register way to hand over the write pointer)
      if (dword == gc(Rings::kCpHqdDequeueRequest) && value == 1) sched.mapped = false;
      if (dword == gc(Rings::kCpHqdPqWptrLo) && !doorbell_only) run_mes(value);
      return;
    }
    if (dword >= gc(Rings::kCpMqdBaseAddr) && dword <= gc(Rings::kCpHqdPqWptrHi) && selected() != kiq_selection()) {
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
    if (dword == gc(Rings::kGcvmFaultCntl) && (value & 1)) {   // CLEAR_PROTECTION_FAULT_STATUS_ADDR
      regs[gc(Rings::kGcvmFaultStatus)] = 0;
      regs[gc(Rings::kGcvmFaultAddrLo)] = 0;
      regs[gc(Rings::kGcvmFaultAddrHi)] = 0;
    }
    if (dword == gc(Rings::kCpHqdActive) && value == 1) {   // the KIQ loaded: it starts from its HQD's read pointer
      kiq_rptr = regs[gc(Rings::kCpHqdPqRptr)];
      kiq_polled = 0;
      kiq_doorbell_seen = 0;
    }
    if (dword == kGc0 + kGfxReq17) {   // a graphics hub flush: no semaphore on this hub
      regs[kGc0 + kGfxAck17] = value & 0xFFFF;
      const uint32_t vmids = value & 0xFFFF, type = (value >> 16) & 7;
      if (vmids == 1) {   // the GART's, when the hub is enabled
        ++gfx_flushes;
        if (type != 1 || !gfxhub_ready()) ++errors;
      } else {            // a process's VMID: heavyweight, the L2 PTEs and PDEs and the L1 too, for one VMID the MES handed out
        const bool one = (vmids & (vmids - 1)) == 0 && vmids >= (1u << 8);
        if (!one || type != 2 || (value & 0xF80000) != 0xF80000) ++errors;
        for (uint32_t v = 8; v < 16; ++v)
          if ((vmids & (1u << v)) && !skip_flush_effect) tlb[v].clear();
        ++tlb_flushes;
      }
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
      if ((value & 0xFFFF) == 1) {
        ++flushes;
        if (!(regs[kMm1 + kAmdMmhub33.l1_tlb_cntl] & 1)) ++errors;
      } else {   // a process's VMID (gmc_v11_0_flush_gpu_tlb_pasid's all_hub): one VMID of 8 to 15, heavyweight
        ++mm_vmid_flushes;
        if ((value & 0xFF) != 0 || ((value >> 16) & 7) != 2) ++errors;
      }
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
  add(kAmdHwIdOsssys, 6, 1, 0, {kOsssys0});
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
  Rig() { clock.tick = [this] { gpu.check_doorbells(); }; }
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
    for (uint32_t i = 0; i < e.count; ++i) defaults &= rig.gpu.cleared_context[e.first_register - 0xa000 + i] == e.values[i];
  CHECK(defaults && rig.gpu.cleared_context[0xd7] == 0);   // (PA_SC_TILE_STEERING_OVERRIDE)
  CHECK(rig.gpu.cleared_context[0x2a0 - 0] == gfx11_clear_state::kContext5[0]);
  // The ring tests: the scratch register through the CP, a dword through SDMA, and both read pointers written back (padded to the fetch size).
  CHECK(rig.gpu.regs[gc(Rings::kScratchReg0)] == Rings::kTestValue && r.gfx.value == Rings::kTestValue);
  // (Then the draw test's packets on the same ring: 512 dwords once padded.)
  CHECK(r.gfx.written_back % 256 == 0 && r.gfx.written_back == 1280 && rig.gpu.cp0_rptr == 1280 + 512 && r.draw.packets_dwords == 512);
  CHECK(r.sdma.value == Rings::kTestValue && rig.gpu.sdma_writes == 1 && r.sdma.written_back == 16);
  // Ring 1 on pipe 1: CLEAR_STATE alone, as amdgpu sends it; the constants of gfx_v11_0_constants_init.
  CHECK(rig.gpu.clear_states1 == 1 && rig.gpu.cp1_rptr == 256 && r.gfx.hqd_active == 3);
  // The MES, as amdgpu runs graphics 11: both pipes started where the firmware headers say, the KIQ on its pipe 1 (known to the RLC as 0xE8),
  // loaded from mes_v11_0_mqd_init's MQD; the scheduler queue mapped through it (ME 2, engine 5, doorbell 0xB * 2); SET_HW_RESOURCES,
  // SET_HW_RESOURCES_1 (firmware 0x80) and QUERY_SCHEDULER_STATUS, each followed by the status query whose fence says it is done; then
  // SET_RESOURCES on the KIQ for every queue. Without a doorbell page the scheduler takes its write pointer through its HQD register.
  CHECK(amd_gfx11_mes_start(view(f.mes)) == FakeGpu::kMesStart && amd_gfx11_mes_start(view(f.mes1)) == FakeGpu::kMesStart);
  CHECK(r.mes_tried && r.mes_used && r.mes.step == Rings::MesStep::Done && r.mes.sched_version == 0x2080 && r.mes.kiq_version == 0x2080);
  CHECK(r.mes.kick == Rings::Status::Kick::Register && r.mes.api_status == 1 && r.mes.sched_active == 1 && r.mes.sched_ip == 0x100 && r.mes.kiq_ip == 0x101);
  CHECK(rig.gpu.sched_maps == 1 && rig.gpu.sched.doorbell == Rings::kMesSchedDoorbellIndex && rig.gpu.hw_resources == 1 && rig.gpu.hw_resources1 == 1);
  CHECK(rig.gpu.mes_adds == 3 && rig.gpu.mes_queries == 7 && r.mes.fence == 3 && rig.gpu.direct_loads == 0);
  CHECK((rig.gpu.regs[gc(Rings::kRlcCpSchedulers)] & 0xFF) == 0xE8 && rig.gpu.regs[gc(Rings::kCpHqdPqControl)] == (0x0030800Au | 1u << 27 | 1u << 28 | 1u << 30 | 1u << 31));
  CHECK(rig.gpu.regs[gc(Rings::kCpHqdPqDoorbellControl)] == (Rings::kMesKiqDoorbellIndex << 2 | 1u << 30) && r.kiq.value == Rings::kTestValue);
  CHECK(r.kiq.kick == Rings::Status::Kick::Poll && r.kiq.hqd_active == 1 && r.gfx.kick == Rings::Status::Kick::Register);
  // The KIQ's rounds: its test, the scheduler's MAP_QUEUES, SET_RESOURCES (every queue); the gfx queues mapped by the MES from their MQDs.
  CHECK(rig.gpu.kiq_rptr == 768 && rig.gpu.set_resources == 1 && rig.gpu.kiq_writes == 3 && rig.gpu.maps == 2);
  CHECK(rig.gpu.queues[0].doorbell == Rings::kGfxDoorbellIndex && rig.gpu.queues[1].doorbell == Rings::kGfx1DoorbellIndex);
  CHECK(rig.gpu.regs[gc(Rings::kCpMecDoorbellRangeUpper)] == 0x450 && rig.gpu.regs[gc(Rings::kCpRbDoorbellRangeLower)] == 0x458 && rig.gpu.regs[gc(Rings::kCpRbDoorbellRangeUpper)] == 0x7F8);
  // The compute queue: mapped by the MES from its MQD (doorbell 3 * 2); its ring test, the IB test and the dispatch, each IB between ACQUIRE_MEM
  // and a fence; the dispatch's 256 values are the shader's, checked by the driver against its own arithmetic.
  CHECK(r.compute_tested && r.compute.value == Rings::kTestValue && r.compute.kick == Rings::Status::Kick::Poll && r.compute.hqd_active == 1);
  CHECK((r.compute_load.q_active & 1) && r.gfx_tested);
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
  // Stopped: SDMA's queue off and the engine halted, the kernel queues removed by the MES (REMOVE_QUEUE), the scheduler queue dequeued and the
  // MES halted, then the ME, PFP and MEC halted.
  CHECK(!(rig.gpu.regs[gc(Rings::kSdmaRbCntl)] & 1) && (rig.gpu.regs[gc(Rings::kSdmaF32Cntl)] & 1) && (rig.gpu.regs[gc(Rings::kCpMeCntl)] & (1u << 26 | 1u << 28)) == (1u << 26 | 1u << 28));
  CHECK(rig.gpu.mes_removes == 3 && rig.gpu.unmaps == 0 && !rig.gpu.queues[0].mapped && !rig.gpu.queues[1].mapped && !rig.gpu.compute.mapped && !rig.gpu.sched.mapped);
  CHECK((rig.gpu.regs[gc(Rings::kCpMesCntl)] & Rings::kMesHalt) && !rig.gpu.mes_running() && (rig.gpu.regs[gc(Rings::kCpMecCntl)] & 0x50000000u) == 0x50000000u);
  CHECK(rig.gpu.errors == 0);
}

// The MES never runs: everything is stopped and the MEC's KIQ brought up instead (the path that ran on the Framework Desktop before the MES).
static void test_mec_fallback(const Files& f) {
  Rig rig;
  rig.gpu.mes_dead = true;
  AmdGfx11Device device(rig.gpu, 0x20000, rig.table, rig.carve, &rig.clock);
  const AmdGfx11Device::Report r = device.start(f.views(), view(f.toc), kVram);
  // Everything else passed, so the MES's failure is what is reported.
  CHECK(r.step == AmdGfx11Device::Step::Mes && r.ring_error == Rings::Error::Timeout && r.mes_tried && !r.mes_used);
  CHECK(r.mes.step == Rings::MesStep::KiqTest && r.mes_kiq.kick == Rings::Status::Kick::None && r.mes_kiq.value == Rings::kTestSeed);
  CHECK(r.dispatch_tested && r.dispatch.mismatches == 0 && rig.gpu.threads_run == 256 && r.gfx.value == Rings::kTestValue && r.sdma.value == Rings::kTestValue);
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
  CHECK(rig.gpu.direct_loads == 1 && rig.gpu.sched_maps == 0 && rig.gpu.hw_resources == 0);
  device.stop();
  CHECK(rig.gpu.unmaps == 2 && !rig.gpu.queues[0].mapped && !rig.gpu.queues[1].mapped && !rig.gpu.compute.mapped);
  CHECK((rig.gpu.regs[gc(Rings::kCpMesCntl)] & Rings::kMesHalt) && rig.gpu.errors == 0);
  {  // The scheduler queue is mapped but never answers its API frames: it is dequeued, the MES halted, and the MEC's KIQ used.
    Rig rig2;
    rig2.gpu.mes_api_dead = true;
    AmdGfx11Device device2(rig2.gpu, 0x20000, rig2.table, rig2.carve, &rig2.clock);
    const AmdGfx11Device::Report r2 = device2.start(f.views(), view(f.toc), kVram);
    CHECK(r2.step == AmdGfx11Device::Step::Mes && r2.mes.step == Rings::MesStep::HwResources && r2.mes.api_status == 0 && !r2.mes_used);
    CHECK(rig2.gpu.sched_maps == 1 && !rig2.gpu.sched.mapped && rig2.gpu.maps == 2 && rig2.gpu.direct_loads == 1 && rig2.gpu.threads_run == 256);
    CHECK((rig2.gpu.regs[gc(Rings::kRlcCpSchedulers)] & 0xFF) == 0xB8 && rig2.gpu.errors == 0);
  }
  {  // Firmware older than 0x47 cannot map kernel queues: not tried past reading its version.
    Rig rig2;
    rig2.gpu.mes_version = 0x46;
    AmdGfx11Device device2(rig2.gpu, 0x20000, rig2.table, rig2.carve, &rig2.clock);
    const AmdGfx11Device::Report r2 = device2.start(f.views(), view(f.toc), kVram);
    CHECK(r2.step == AmdGfx11Device::Step::Mes && r2.mes.step == Rings::MesStep::NoFirmware && r2.mes.sched_version == 0x46 && !r2.mes_used);
    CHECK(rig2.gpu.sched_maps == 0 && rig2.gpu.maps == 2 && rig2.gpu.threads_run == 256 && rig2.gpu.errors == 0);
  }
  {  // Firmware 0x50: no SET_HW_RESOURCES_1 (0x52), and REMOVE_QUEUE without remove_queue_after_reset (0x60).
    Rig rig2;
    rig2.gpu.mes_version = 0x50;
    AmdGfx11Device device2(rig2.gpu, 0x20000, rig2.table, rig2.carve, &rig2.clock);
    const AmdGfx11Device::Report r2 = device2.start(f.views(), view(f.toc), kVram);
    CHECK(r2.step == AmdGfx11Device::Step::Done && r2.mes_used && rig2.gpu.hw_resources == 1 && rig2.gpu.hw_resources1 == 0 && rig2.gpu.threads_run == 256);
    device2.stop();
    CHECK(rig2.gpu.mes_removes == 3 && rig2.gpu.errors == 0);
  }
}

// A process's GPU address space alone: the tables it builds, what it refuses, and the pages it gives back.
static void test_gpu_vm() {
  Rig rig;
  AmdCarvePagePool pool;
  CHECK(pool.init(rig.carve, 8) && !pool.init(rig.carve, 8) && pool.free_pages() == 8);
  const AmdCarveOut::Block data = rig.carve.allocate(4 * 4096, 4096);
  AmdGpuVm vm;
  CHECK(vm.create(pool) == AmdGpuVm::Error::None && vm.tables() == 1 && pool.free_pages() == 7 && (vm.root_pde() & 1));
  CHECK(vm.create(pool) == AmdGpuVm::Error::BadState);
  using A = AmdGpuVm::Access;
  // Two pages at an address that needs a table at every level; the entries as gmc_v11_0 makes them.
  const uint64_t va = 0x00007F1234500000ull;
  CHECK(vm.map(va, data, 4096, 2 * 4096, A{true, true, false, AmdGpuVm::Mtype::Uncached}) == AmdGpuVm::Error::None && vm.tables() == 4);
  const uint64_t pte = vm.pte(va + 4096);
  CHECK(pte == ((data.physical + 2 * 4096) | 1 | 1u << 5 | 1u << 6 | 3ull << 48) && vm.pte(va + 2 * 4096) == 0 && vm.pte(va - 4096) == 0);
  // The root's entry points at the next table by its system address, VALID and nothing else.
  const AmdCarveOut::Block root = pool.page_at(vm.root_pde() & ~0xFFFull);
  const uint64_t pde = rig.carve.read32(root, (va >> 39 & 511) * 8) | uint64_t{rig.carve.read32(root, (va >> 39 & 511) * 8 + 4)} << 32;
  CHECK(root.valid() && (pde & 1) && (pde & 0xFFF) == 1 && pool.page_at(pde & ~0xFFFull).valid());
  // Refused: a page mapped already (nothing changes), unaligned, past the low half, past the block.
  CHECK(vm.map(va + 4096, data, 0, 2 * 4096, A{}) == AmdGpuVm::Error::Overlap && vm.pte(va + 2 * 4096) == 0);
  CHECK(vm.map(va + 8, data, 0, 4096, A{}) == AmdGpuVm::Error::BadAddress && vm.map(1ull << 47, data, 0, 4096, A{}) == AmdGpuVm::Error::BadAddress);
  CHECK(vm.map((1ull << 47) - 4096, data, 0, 2 * 4096, A{}) == AmdGpuVm::Error::BadAddress && vm.map(0, data, 3 * 4096, 2 * 4096, A{}) == AmdGpuVm::Error::BadAddress);
  CHECK(vm.map(0, data, 0, 0, A{}) == AmdGpuVm::Error::BadAddress);
  // Executable and read-only; then out of tables: the root has room but 4 more tables do not fit 4 free pages minus one.
  CHECK(vm.map(0x1000, data, 0, 4096, A{true, false, true, AmdGpuVm::Mtype::NonCoherent}) == AmdGpuVm::Error::None && vm.tables() == 7);
  CHECK(vm.pte(0x1000) == (data.physical | 1 | 1u << 4 | 1u << 5) && pool.free_pages() == 1);
  CHECK(vm.map(0x0000400000000000ull, data, 0, 4096, A{}) == AmdGpuVm::Error::NoMemory && vm.pte(0x0000400000000000ull) == 0);
  // Unmapped: the page only; NotMapped if part of the range was not mapped.
  CHECK(vm.unmap(va, 4096) == AmdGpuVm::Error::None && vm.pte(va) == 0 && vm.pte(va + 4096) != 0);
  CHECK(vm.unmap(va, 2 * 4096) == AmdGpuVm::Error::NotMapped && vm.pte(va + 4096) == 0);
  // Every table back to the pool, and a page given back twice refused.
  vm.destroy();
  CHECK(!vm.valid() && pool.free_pages() == 8 && !pool.give_back(root) && !pool.give_back(data.sub(0, 4096)));
  // The pool hands out each page once, zeroed.
  AmdCarveOut::Block pages[8];
  for (AmdCarveOut::Block& p : pages) {
    p = pool.take();
    rig.carve.write32(p, 0, 0x55);
  }
  CHECK(!pool.take().valid() && pool.free_pages() == 0 && pages[0].physical != pages[7].physical);
  CHECK(pool.give_back(pages[3]) && pool.take().physical == pages[3].physical && rig.carve.read32(pages[3], 0) == 0);
}

// A triangle through the NGG pipeline on the gfx ring (AmdGfx11Rings::test_draw), after every other test.
static void test_draw(const Files& f) {
  auto run = [&](auto setup, auto check) {
    Rig rig;
    setup(rig.gpu);
    AmdGfx11Device device(rig.gpu, 0x20000, rig.table, rig.carve, &rig.clock);
    const AmdGfx11Device::Report r = device.start(f.views(), view(f.toc), kVram);
    check(r, rig.gpu);
    device.stop();
  };
  run([](FakeGpu&) {}, [](const AmdGfx11Device::Report& r, FakeGpu& gpu) {
    const auto& d = r.draw;
    CHECK(r.step == AmdGfx11Device::Step::Done && r.draw_tried && d.step == Rings::DrawStep::Done && gpu.errors == 0 && gpu.draw_errors == 0);
    // A triangle 32 pixels wide and 32 high in the 64 by 64 target: about 512 pixels, the centre among them.
    CHECK(gpu.draws == 1 && gpu.gfx_acquires == 1 && d.drawn > 480 && d.drawn < 544 && d.inside > 400 && d.wrong == 0 && d.center == 0xFF0000FFu);
    CHECK(d.fence == 0x5EED0001u && d.packets_dwords == 512);
    // What the shaders stored and the statistics are reported.
    CHECK(d.ps_flag == 0x1234 && d.vs_lanes[1][0] == 1 && d.vs_lanes[2][0] == 2 && d.vs_lanes[0][3] == (3u | 1u << 8));
    CHECK(d.stats[0] == d.drawn && d.stats[1] == 1 && d.stats[2] == 1 && d.stats[6] == 1 && d.stats[7] == 3);
  });
  // The pixels come out in another colour: every inside pixel is wrong, and the report says where the first was.
  run([](FakeGpu& gpu) { gpu.draw_color = 0xFF00FF00u; }, [](const AmdGfx11Device::Report& r, FakeGpu&) {
    const auto& d = r.draw;
    CHECK(r.step == AmdGfx11Device::Step::Draw && d.step == Rings::DrawStep::Pixels && d.wrong == d.inside && d.inside > 400 && d.first_wrong_value == 0xFF00FF00u);
    CHECK(r.dispatch.mismatches == 0 && r.sdma.value == Rings::kTestValue);   // the earlier tests stand
  });
  // The draw hangs the pipe: the fence never comes, after every other test has run.
  run([](FakeGpu& gpu) { gpu.hang_draws = true; }, [](const AmdGfx11Device::Report& r, FakeGpu&) {
    const auto& d = r.draw;
    CHECK(r.step == AmdGfx11Device::Step::Draw && d.step == Rings::DrawStep::Fence && d.fence == 0 && d.drawn == 0);
    CHECK(r.dispatch.mismatches == 0 && r.sdma.value == Rings::kTestValue);
  });
}

// Queues of processes through the MES (with a doorbell page: a user queue moves only on its doorbell).
static void test_user_queues(const Files& f) {
  auto run = [&](auto setup, auto check) {
    Rig rig;
    std::vector<uint8_t> page(4096, 0);
    rig.gpu.doorbell_page = &page;
    setup(rig.gpu);
    AmdGfx11Device device(rig.gpu, 0x20000, rig.table, rig.carve, &rig.clock);
    device.set_doorbells(MmioRegion(reinterpret_cast<uint64_t>(page.data()), page.size()));
    const AmdGfx11Device::Report r = device.start(f.views(), view(f.toc), kVram);
    check(r, rig.gpu);
    device.stop();
    CHECK(rig.gpu.user_queues.empty() && rig.gpu.errors == 0);
  };
  run([](FakeGpu&) {}, [](const AmdGfx11Device::Report& r, FakeGpu& gpu) {
    const auto& u = r.user;
    CHECK(r.step == AmdGfx11Device::Step::Done && r.user_tried && u.step == Rings::UserStep::Done && gpu.errors == 0);
    // Two processes in VMIDs the MES handed out, each queue's ring test through its own address space.
    CHECK(gpu.user_adds == 2 && gpu.user_removes == 2 && u.ring_value[0] == (Rings::kTestValue ^ u.pasid[0]) && u.ring_value[1] == (Rings::kTestValue ^ u.pasid[1]));
    CHECK(u.pasid[0] != u.pasid[1] && u.doorbell[0] == 0x40 && u.doorbell[1] == 0x42 && u.tables[0] >= 10 && u.tables[1] == u.tables[0]);
    // The same addresses, each process's own page; the swapped page written and the old one left; the fault on the right address and VMID.
    CHECK(u.mismatches[0] == 0 && u.mismatches[1] == 0 && u.value[0] != u.value[1] && u.tlb_mismatches == 0 && u.old_page_changed == 0);
    CHECK(gpu.tlb_flushes == 1 && gpu.mm_vmid_flushes == 1 && u.flushed_vmids == 1u << 8 && u.fault_vmid == 8 && (u.fault_status & (1u << 8)) && (u.fault_status & (1u << 18)) && u.fault_addr_lo == static_cast<uint32_t>(0x0000200000700000ull >> 12));
    // The faulting queue stops before its fence; once it is removed the other process dispatches as before.
    CHECK(u.fault_addr_hi == 2 && !u.fault_fenced && u.fault_fence == 2 && u.fence[0] == 1 && u.fence[1] == 1 && u.after_mismatches == 0);
    CHECK(u.reset && gpu.user_resets == 1 && gpu.removes_of_halted == 0);
    // Every VMID free again.
    bool free = true;
    for (uint32_t v = 8; v < 16; ++v) free &= gpu.vmid_pasid[v] == 0;
    CHECK(free);
  });
  // A TLB flush that does nothing: the dispatch after the swap still writes the old page, and the test says so.
  run([](FakeGpu& gpu) { gpu.skip_flush_effect = true; }, [](const AmdGfx11Device::Report& r, FakeGpu&) {
    CHECK(r.step == AmdGfx11Device::Step::UserQueue && r.user.step == Rings::UserStep::TlbFlush && r.user.old_page_changed == 256 && r.user.tlb_mismatches == 256);
    CHECK(r.dispatch.mismatches == 0 && r.sdma.value == Rings::kTestValue);
  });
  // MES firmware with API version 1: the write pointer is given by its address in the process (the fake checks which one it got).
  run([](FakeGpu& gpu) { gpu.mes_version = 0x1080; }, [](const AmdGfx11Device::Report& r, FakeGpu&) {
    CHECK(r.step == AmdGfx11Device::Step::Done && r.user.step == Rings::UserStep::Done);
  });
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
  {  // The MEC never fetches, with the MES running: the gfx queues pass, the compute queue on the MEC does not.
    Rig rig;
    rig.gpu.mec_dead = true;
    AmdGfx11Device device(rig.gpu, 0x20000, rig.table, rig.carve, &rig.clock);
    const AmdGfx11Device::Report r = device.start(f.views(), view(f.toc), kVram);
    CHECK(r.step == AmdGfx11Device::Step::ComputeTest && r.mes_used && r.gfx.value == Rings::kTestValue && r.compute.kick == Rings::Status::Kick::None);
    CHECK(rig.gpu.threads_run == 0 && r.sdma.value == Rings::kTestValue);
  }
  {  // Neither the MES nor the MEC runs: the KIQ's test fails both ways, no gfx queue is mapped, and SDMA is still tried.
    Rig rig;
    rig.gpu.mec_dead = true;
    rig.gpu.mes_dead = true;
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
    // The KIQ's three rounds (the user-queue test's TLB flush is through the hubs' registers).
    CHECK(r.kiq.kick == Rings::Status::Kick::Doorbell && rig.gpu.kiq_doorbell_seen == 768 && rig.gpu.maps == 2 && r.mes_used);
    // The scheduler through its doorbell: three API frames, three ADD_QUEUEs for the kernel's queues, then two ADD_QUEUEs, a RESET and two REMOVE_QUEUEs
    // for the user-queue test's, each with its status query (128 dwords a frame pair).
    CHECK(r.mes.kick == Rings::Status::Kick::Doorbell && rig.gpu.sched_doorbell_seen == 1408 && rig.gpu.mes_adds == 3);
    CHECK(r.compute.kick == Rings::Status::Kick::Doorbell && r.dispatch.mismatches == 0 && rig.gpu.compute_doorbell_seen == 768);
    CHECK(r.user_tried && r.user.step == Rings::UserStep::Done && rig.gpu.user_adds == 2 && rig.gpu.user_removes == 2);
    CHECK(rig.gpu.gfx_doorbell_seen == 1792 && rig.gpu.gfx1_doorbell_seen == 256 && rig.gpu.sdma_doorbell_seen == 64 && rig.gpu.clear_states1 == 1);
    device.stop();
    CHECK(rig.gpu.mes_removes == 3 && rig.gpu.unmaps == 0 && !rig.gpu.compute.mapped && rig.gpu.errors == 0);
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
  test_mec_fallback(f);
  test_gpu_vm();
  test_user_queues(f);
  test_draw(f);
  test_failures(f);
  if (g_failed) { printf("AmdSoc21Test: %d failure(s)\n", g_failed); return 1; }
  printf("AmdSoc21Test passed\n");
  return 0;
}
