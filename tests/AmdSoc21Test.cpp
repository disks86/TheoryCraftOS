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
// whole bring-up runs against a model of the PSP's trusted OS and of the RLC, which checks each command buffer, ring frame, alignment and image.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/AMD/Soc21/AmdGfx11Device.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Soc21/AmdGfx11Firmware.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Soc21/AmdSoc21Probe.hpp"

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
constexpr uint32_t kSem17 = AmdMmhub33::kInvalidateEng0Sem + 17, kAck17 = AmdMmhub33::kInvalidateEng0Ack + 17, kReq17 = AmdMmhub33::kInvalidateEng0Req + 17;   // dword bases (Strix Halo's own come from its table)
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
  int errors = 0;

  FakeGpu(std::vector<uint8_t>& m, uint64_t mc) : memory(m), window_mc(mc) {
    regs[kMp0 + AmdPsp13::kC2pmsg64] = 0x80000000u;   // trusted OS ready
    regs[kMp0 + AmdPsp13::kC2pmsg81] = 0x36584c;
    regs[kGc0 + 0x0f40] = 0x1;                        // CP busy until the RLC has booted
    regs[kMm1 + kSem17] = 1;                          // the invalidation semaphore is free
  }
  // The system aperture covers the video memory, context 0 is on, and the L1 TLBs are on.
  bool hub_ready() const {
    const uint64_t low = uint64_t{regs[kMm1 + AmdMmhub33::kApertureLow]} << 18, high = uint64_t{regs[kMm1 + AmdMmhub33::kApertureHigh]} << 18;
    return (regs[kMm1 + AmdMmhub33::kContext0Cntl] & 1) && (regs[kMm1 + AmdMmhub33::kL1TlbCntl] & 1) && low == kMcBase && high == ((kMcBase + (512ull << 20) - 1) & ~((1ull << 18) - 1));
  }
  uint8_t* at(uint64_t mc, uint64_t bytes) {
    if (mc < window_mc || mc - window_mc + bytes > memory.size()) { ++errors; printf("  PSP read outside the carve-out: %llx\n", (unsigned long long)mc); return nullptr; }
    return memory.data() + (mc - window_mc);
  }
  uint32_t mem32(uint64_t mc) { uint8_t* p = at(mc, 4); uint32_t v = 0; if (p) memcpy(&v, p, 4); return v; }
  void set_mem32(uint64_t mc, uint32_t v) { if (uint8_t* p = at(mc, 4)) memcpy(p, &v, 4); }

  uint32_t read(uint32_t dword) override { return dword < regs.size() ? regs[dword] : 0xFFFFFFFFu; }
  void write(uint32_t dword, uint32_t value) override {
    if (dword >= regs.size()) { ++errors; return; }
    if (dword == kMm1 + kSem17) return;   // (releasing it leaves it free)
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
    regs[dword] = value;
    if (dword == kMm1 + kReq17) {   // a TLB flush: acknowledged for the VMIDs asked
      regs[kMm1 + kAck17] = value & 0xFFFF;
      ++flushes;
      if ((value & 0xFFFF) != 1 || !(regs[kMm1 + AmdMmhub33::kL1TlbCntl] & 1)) ++errors;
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
  const uint64_t pd = uint64_t{rig.gpu.regs[kMm1 + AmdMmhub33::kContext0BaseHi]} << 32 | rig.gpu.regs[kMm1 + AmdMmhub33::kContext0BaseLo];
  CHECK((pd & 1) && (pd & ~uint64_t{0xFFF}) >= kPhysical + (128u << 20) && (pd & 0xFFE) == 0);
  CHECK(rig.gpu.regs[kMm1 + AmdMmhub33::kContext0StartLo] == static_cast<uint32_t>(0xFFFF00000000ull >> 12) && rig.gpu.regs[kMm1 + AmdMmhub33::kContext0EndHi] == 0xF);
  CHECK(rig.gpu.loaded.size() == 17 && rig.gpu.loaded.back() == static_cast<uint32_t>(AmdPspFirmwareType::RlcG));
  // The bytes the PSP read are the images', whole.
  AmdFirmwareImage images[kAmdGfx11MostImages];
  const char* problem = nullptr;
  const uint32_t n = amd_gfx11_images(f.views(), ArrayView<AmdFirmwareImage>(images), &problem);
  for (uint32_t i = 0; i < n && i < rig.gpu.loaded_bytes.size(); ++i)
    CHECK(rig.gpu.loaded_bytes[i].size() == images[i].bytes.size() && memcmp(rig.gpu.loaded_bytes[i].data(), images[i].bytes.data(), images[i].bytes.size()) == 0);
  CHECK(device.start(f.views(), view(f.toc), kVram).step == AmdGfx11Device::Step::Blocks);   // (already running)
  device.stop();
  CHECK(rig.gpu.ring_mc == 0 && !device.running());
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
