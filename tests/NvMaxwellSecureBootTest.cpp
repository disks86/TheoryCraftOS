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

// Secure boot of the Maxwell/Pascal unit against sections 8.1-8.8 of docs/Hardware/Nvidia/MaxwellPascal.md: the file set per chip, the WPR
// image (header list, lazy flags per falcon, LSB headers, the boot-loader descriptors pointing into the WPR) worked out by hand here from
// 8.2-8.5 and the Firmware companion, its placement (GM204 one 0x40000 granule; GP104 a shadow half below the WPR; GM20B / GP10B a blob
// checked against the carve-out), the HS load on the PMU (GM204, GM20B, GP10B) or SEC2 (GP104) with the WPR check, the RTOS start and the
// bootstrap commands (SEC2 BOOTSTRAP_FALCON, PMU INIT_WPR_REGION and BOOTSTRAP_FALCON / BOOTSTRAP_MULTIPLE_FALCONS), the GM204 restart by
// unload and load, the teardown (SEC2 UNLOAD then ucode_unload with mailbox 0x1d on GP104, mailbox 0 on GM204), and the failures: every
// missing file, truncated and bit-flipped files, memory running out at each allocation, an HS load that fails or protects another range, a
// carve-out too small, an RTOS that halts, a lost GPU.
//
// The falcons are the Falcon unit's model (tests/FakeNvFalcon.hpp, tests/FakeNvFalconRtos.hpp, read only). Assumptions of this model (the HS
// firmware is a callback written here from the document):
//   M1. The HS ACR finds its data through the boot-loader descriptor at DMEM 0 (v1/v2: u64 data_dma_base at 0x40; the original form on
//       Tegra: (0x3c << 8) | (0x48 << 40)); a marker byte at data + 0x2f0 tells the load image from the unload image.
//   M2. The load image protects the region of its flcn_acr_desc (v0: start/end at 0x210/0x214; v1: 0x220/0x224, shadow 0x238) and reports
//       it through 0x100cd4 (2: start >> 8, 3: (end - 0x20000) >> 8); it reads the WPR image (the test checks that it is in place) and
//       halts with mailbox 0. On Tegra the carve-out is fixed and the image's blob base/size (0x248 / 0x240) are recorded.
//   M3. The unload image halts with the chip's success value (GM204 0, GP104 0x1d).
//   M4. After a load on a falcon that also runs the RTOS (SEC2 on GP104, the Tegra PMU) the next CPU start runs the RTOS.
#include <memory>
#include <string>
#include <vector>
#include "FakeNvFalcon.hpp"
#include "FakeNvFalconRtos.hpp"
#include "FakeNvMaxwellCheck.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/Driver/FirmwareSource.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalconChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalconFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellSecureBoot.hpp"

using namespace hardware::nv_maxwell;
using namespace hardware::nv_falcon;
using drivertest::FakeNvFalcon;
using drivertest::FakeNvFalconRtos;
using drivertest::FakeNvGpu;
using hardware::driver::MemoryFirmwareSource;

namespace {

constexpr uint32_t kSec2Base = 0x087000, kSec2Reset = 22;
constexpr uint8_t kMarkLoad = 0x11, kMarkUnload = 0x22;
constexpr uint64_t kVramBase = 0x80000000ull;    // where the fake VRAM allocator starts
constexpr uint64_t kBlobBase = 0x90000000ull;    // Tegra: the blob's bus address

uint32_t le32(const uint8_t* b) { return uint32_t{b[0]} | (uint32_t{b[1]} << 8) | (uint32_t{b[2]} << 16) | (uint32_t{b[3]} << 24); }
uint32_t le32(const std::vector<uint8_t>& b, size_t at) { return le32(b.data() + at); }
uint64_t le64(const std::vector<uint8_t>& b, size_t at) { return le32(b, at) | (uint64_t{le32(b, at + 4)} << 32); }

struct File {
  std::vector<uint8_t> bytes;
  void put32(size_t at, uint32_t v) {
    if (bytes.size() < at + 4) bytes.resize(at + 4, 0);
    for (int i = 0; i < 4; ++i) bytes[at + i] = static_cast<uint8_t>(v >> (8 * i));
  }
  void fill(size_t at, size_t n, uint8_t seed) {
    if (bytes.size() < at + n) bytes.resize(at + n, 0);
    for (size_t i = 0; i < n; ++i) bytes[at + i] = static_cast<uint8_t>(seed + i);
  }
};

// An HS v1 image (nvfw_bin_hdr, nvfw_hs_header, nvfw_hs_load_header): image 0x800 at file 0x100, non-secure 0..0x100, app 0 at 0x100
// (0x200), data at 0x400 (0x300), signatures of 0x10 bytes (debug 0xd0.., production 0xa0..) patched at image 0x410; marker at data + 0x2f0.
File hs_image(uint8_t marker) {
  File f;
  const uint32_t words[] = {0x10de, 1, 0x900, 0x20, 0x100, 0x800, 0, 0, 0x80, 0x10, 0x90, 0x10, 0xa0, 0xa4, 0x40, 0x24,
                            0, 0x100, 0x400, 0x300, 2, 0x100, 0x700, 0x200, 0x100};
  for (size_t i = 0; i < sizeof(words) / sizeof(words[0]); ++i) f.put32(4 * i, words[i]);
  f.fill(0x80, 0x10, 0xd0);
  f.fill(0x90, 0x10, 0xa0);
  f.put32(0xa0, 0x410);
  f.put32(0xa4, 0);
  f.fill(0x100, 0x800, 0x01);
  f.bytes[0x100 + 0x400 + 0x2f0] = marker;
  return f;
}

// A boot loader file (nvfw_bin_hdr + nvfw_bl_desc): code 0xe0 bytes at data + 0, start tag 0xfd, 0x20 bytes of data after the code.
File bootloader(uint8_t seed) {
  File f;
  const uint32_t words[] = {0x10de, 1, 0x140, 0x18, 0x40, 0x100, 0xfd, 0, 0, 0xe0, 0xe0, 0x20};
  for (size_t i = 0; i < sizeof(words) / sizeof(words[0]); ++i) f.put32(4 * i, words[i]);
  f.fill(0x40, 0x100, seed);
  return f;
}

File signature(uint32_t falcon_id, bool v1) {
  File f;
  f.bytes.assign(v1 ? 192 : 76, 0);
  f.fill(0, 0x20, static_cast<uint8_t>(0x40 + falcon_id));
  f.put32(0x40, 1);
  f.put32(0x48, falcon_id);
  if (v1) f.put32(0x50, 0x21);
  return f;
}

// desc.bin (nvfw_ls_desc 0x28c / _v1 0x290): boot loader 0..0xe0 at IMEM 0xfd00, app 0x100..0x1100 (code 0..0x7f0, data 0x800..0xbf8),
// entry 0x40.
File ls_desc(bool v1) {
  File f;
  f.bytes.assign(v1 ? 0x290 : 0x28c, 0);
  const uint32_t head[] = {0, 0xe0, 0xfd00, 0xfd00, 0x100, 0x1000, 0, 0x40, 0, 0, 0x7f0, 0x800, 0x3f8};
  for (size_t i = 0; i < sizeof(head) / sizeof(head[0]); ++i) f.put32(0x50 + 4 * i, head[i]);
  return f;
}

File bytes_of(size_t n, uint8_t seed) {
  File f;
  f.fill(0, n, seed);
  return f;
}

// The linux-firmware set of one chip.
struct FirmwareSet {
  std::vector<std::pair<std::string, File>> files;
  std::vector<MemoryFirmwareSource::Image> images;
  std::unique_ptr<MemoryFirmwareSource> source;

  FirmwareSet(const char* chip, bool sec2, bool tegra_pmu, bool gpccs, bool unload_bl, bool has_unload) {
    const std::string base = std::string("nvidia/") + chip + "/";
    const bool v1 = sec2;
    add(base + "acr/bl.bin", bootloader(0x30));
    add(base + "acr/ucode_load.bin", hs_image(kMarkLoad));
    if (has_unload) add(base + "acr/ucode_unload.bin", hs_image(kMarkUnload));
    if (unload_bl) add(base + "acr/unload_bl.bin", bootloader(0x60));
    add(base + "gr/fecs_bl.bin", bootloader(0x70));
    add(base + "gr/fecs_inst.bin", bytes_of(0x7f0, 0x01));
    add(base + "gr/fecs_data.bin", bytes_of(0x3f8, 0x81));
    add(base + "gr/fecs_sig.bin", signature(kLsfFecs, v1));
    if (gpccs) {
      add(base + "gr/gpccs_bl.bin", bootloader(0x90));
      add(base + "gr/gpccs_inst.bin", bytes_of(0x7f0, 0x11));
      add(base + "gr/gpccs_data.bin", bytes_of(0x3f8, 0x91));
      add(base + "gr/gpccs_sig.bin", signature(kLsfGpccs, v1));
    }
    if (sec2) {
      add(base + "sec2/desc-1.bin", ls_desc(true));
      add(base + "sec2/image-1.bin", bytes_of(0x1100, 0x21));
      add(base + "sec2/sig-1.bin", signature(kLsfSec2, true));
    }
    if (tegra_pmu) {
      add(base + "pmu/desc.bin", ls_desc(false));
      add(base + "pmu/image.bin", bytes_of(0x1100, 0x31));
      add(base + "pmu/sig.bin", signature(kLsfPmu, false));
    }
    rebuild();
  }
  void add(const std::string& name, File f) { files.emplace_back(name, std::move(f)); }
  void rebuild() {
    images.clear();
    for (auto& [name, f] : files) images.push_back({StringView(name.c_str(), name.size()), ConstByteView(f.bytes.data(), f.bytes.size())});
    source = std::make_unique<MemoryFirmwareSource>(ArrayView<const MemoryFirmwareSource::Image>(images.data(), images.size()));
  }
  File* find(const std::string& suffix) {
    for (auto& [name, f] : files)
      if (name.size() >= suffix.size() && name.compare(name.size() - suffix.size(), suffix.size(), suffix) == 0) return &f;
    return nullptr;
  }
};

// The device's memory: VRAM (or the Tegra blob) as a byte vector, HS copies in DMA memory whose bus address is the "virtual" address.
struct FakeAcrMemory final : INvMaxwellAcrMemory {
  explicit FakeAcrMemory(drivertest::DmaArena& arena) : arena_(arena) {}
  NvMaxwellStatus allocate_wpr(uint64_t bytes, uint64_t alignment, bool video_memory, uint64_t* address) override {
    if (fail_wpr || !wpr.empty()) return NvMaxwellStatus::OutOfMemory;
    vram = video_memory;
    const uint64_t start = video_memory ? kVramBase : kBlobBase;
    base = alignment ? (start + alignment - 1) / alignment * alignment : start;
    wpr.assign(bytes, 0xcd);
    asked_alignment = alignment;
    *address = base;
    return NvMaxwellStatus::Ok;
  }
  NvMaxwellStatus write_wpr(uint64_t offset, ConstByteView bytes) override {
    if (offset > wpr.size() || bytes.size() > wpr.size() - offset) return NvMaxwellStatus::BadArgument;
    for (uint64_t i = 0; i < bytes.size(); ++i) wpr[offset + i] = bytes[i];
    ++writes;
    return NvMaxwellStatus::Ok;
  }
  NvMaxwellStatus allocate_hs(uint64_t bytes, ByteView* cpu, uint64_t* address) override {
    if (fail_hs_at >= 0 && static_cast<int>(hs.size()) == fail_hs_at) return NvMaxwellStatus::OutOfMemory;
    auto buffer = std::make_unique<hardware::driver::DmaBuffer>();
    if (!buffer->allocate(arena_, bytes, 4096, hardware::driver::DmaZone::Below4G)) return NvMaxwellStatus::OutOfMemory;
    *cpu = buffer->view();
    *address = buffer->bus();
    hs.push_back(std::move(buffer));
    return NvMaxwellStatus::Ok;
  }
  NvMaxwellStatus acr_instance(NvFalconInstanceTarget* target, uint64_t* address) override {
    *target = NvFalconInstanceTarget::Vram;
    *address = instance;
    return NvMaxwellStatus::Ok;
  }
  void release() override {
    wpr.clear();
    hs.clear();
    ++releases;
  }

  drivertest::DmaArena& arena_;
  std::vector<uint8_t> wpr;
  uint64_t base = 0, asked_alignment = 0, instance = 0x7000;
  bool vram = false, fail_wpr = false;
  int fail_hs_at = -1;
  uint32_t writes = 0, releases = 0;
  std::vector<std::unique_ptr<hardware::driver::DmaBuffer>> hs;
};

FakeNvFalcon::Options falcon_options(const NvFalconConfig& config) {
  FakeNvFalcon::Options o;
  o.base = config.base;
  o.falcon2 = config.falcon2;
  o.pmc_mask = config.pmc_enable;
  o.engine_reset = config.engine_reset;
  o.fbif = config.fbif;
  o.pmu_bind = config.pmu_bind;
  o.icd_state = config.bind_state == NvFalconBindState::Icd;
  o.imem_bytes = 0x8000;
  o.dmem_bytes = 0x4000;
  o.emem_bytes = config.emem ? 0x2000 : 0;
  o.debug_register = config.debug_register;
  return o;
}

// One GPU with the falcons its ACR uses, the WPR registers and the HS firmware of M1-M4.
struct Rig {
  uint16_t chipset;
  NvMaxwellChip c;
  NvFalconChip fchip;
  FakeNvGpu gpu;
  FakeAcrMemory memory{gpu.arena};
  NvMaxwellFifoInfo engines;
  std::unique_ptr<FakeNvFalcon> pmu, sec2;
  std::unique_ptr<FakeNvFalconRtos> rtos;
  std::function<void(FakeNvFalcon&)> rtos_start;
  bool rtos_next = false;
  bool tegra = false, v1 = false, original = false;
  uint64_t wpr_start = 0, wpr_end = 0, shadow = 0, skew = 0;
  uint64_t carveout_start = 0x40000000ull, carveout_end = 0x40100000ull;
  uint32_t blob_size_seen = 0;
  uint64_t blob_base_seen = 0;
  uint32_t loads = 0, unloads = 0, load_mailbox = 0, unload_mailbox = 0;
  bool image_in_place = false;
  std::vector<std::vector<uint8_t>> bootstraps;   // the bootstrap commands the RTOS received
  uint32_t bootstrap_error = 0;

  explicit Rig(uint16_t chipset_) : chipset(chipset_), c(nvmaxtest::chip(chipset_)), gpu(nvmaxtest::boot0(chipset_)) {
    (void)nv_falcon_chip(chipset, &fchip);
    tegra = c.tegra;
    v1 = c.acr == NvMaxwellAcr::Gp102 || c.acr == NvMaxwellAcr::Gp108;
    original = tegra;
    unload_mailbox = v1 ? 0x1d : 0;
    NvFalconConfig pmu_config;
    (void)nv_falcon_config(fchip, NvFalconEngine::Pmu, NvFalconEngineSpec{}, &pmu_config);
    pmu = std::make_unique<FakeNvFalcon>(gpu, falcon_options(pmu_config));
    engines.engines[0].kind = NvMaxwellEngineKind::Gr;
    engines.engine_count = 1;
    if (v1) {
      NvFalconEngineSpec spec;
      spec.ptop_base = kSec2Base;
      spec.enable_mask = 1u << kSec2Reset;
      NvFalconConfig sec2_config;
      (void)nv_falcon_config(fchip, NvFalconEngine::Sec2, spec, &sec2_config);
      sec2 = std::make_unique<FakeNvFalcon>(gpu, falcon_options(sec2_config));
      NvMaxwellEngine& e = engines.engines[1];
      e.kind = NvMaxwellEngineKind::Sec2;
      e.engine_id = 3;
      e.falcon_base = kSec2Base;
      e.has_reset = true;
      e.reset = kSec2Reset;
      engines.engine_count = 2;
    }
    // The memory controller's WPR query (5.5, 8.5).
    gpu.bar.define(0x100cd4).on_write([this](uint64_t v) {
      const uint64_t start = tegra ? carveout_start : wpr_start;
      const uint64_t end = tegra ? carveout_end : wpr_end;
      if (v == 2) gpu.bar.poke(0x100cd4, static_cast<uint32_t>(start >> 8) | 2);
      if (v == 3) gpu.bar.poke(0x100cd4, static_cast<uint32_t>((end - 0x20000) >> 8) | 3);
    });
    FakeNvFalcon& hs_falcon = v1 ? *sec2 : *pmu;
    if (v1 || tegra) {
      FakeNvFalconRtos::Options f;
      f.kind = v1 ? FakeNvFalconRtos::Kind::Sec2 : FakeNvFalconRtos::Kind::Pmu;
      f.base = v1 ? kSec2Base : 0x10a000;
      // (Falcon.Registers.md, worked out here)
      if (v1) {
        f.command_head = 0xa00, f.command_tail = 0xa04, f.command_stride = 8, f.message_head = 0xa30, f.message_tail = 0xa34, f.message_stride = 8;
      } else {
        f.command_head = 0x4a0, f.command_tail = 0x4b0, f.command_stride = 4, f.message_head = 0x4c8, f.message_tail = 0x4cc;
      }
      f.command = {0x1000, 0x100, 0};
      f.command_low = {0x1100, 0x80, 1};
      f.message = {0x1800, 0x100, 0};
      rtos = std::make_unique<FakeNvFalconRtos>(gpu, hs_falcon, f);
      rtos_start = hs_falcon.on_start;
      rtos->on_command = [this](const std::vector<uint8_t>& cmd) { return answer(cmd); };
    }
    hs_falcon.on_start = [this](FakeNvFalcon& f) {
      if (rtos_next) {
        rtos_next = false;
        rtos_start(f);
        return;
      }
      run_hs(f);
    };
    if (v1) pmu->on_start = [this](FakeNvFalcon& f) { run_hs(f); };   // the unload runs on the PMU
    if (v1) {
      // 8.7 step 2: the GP102..GP108 PMU reports its bind status at 0x0dc bits 14:12. The Falcon unit's model keeps the PMU's status
      // only behind ICD (0x200 = 0x30e, then 0x20c), as on GM200; this rig shows that status at 0x0dc too.
      gpu.bar.define(0x10a0dc).on_read([this](uint64_t) -> uint64_t {
        gpu.bar.write(0x10a200, 4, 0x30e);
        return gpu.bar.read(0x10a20c, 4) & 0x7000;
      });
    }
  }

  // M1-M3.
  void run_hs(FakeNvFalcon& f) {
    const std::vector<uint8_t> d = f.dmem(0, 84);
    const uint64_t address = original ? (uint64_t{le32(d, 0x3c)} << 8) | (uint64_t{le32(d, 0x48)} << 40) : le64(d, 0x40);
    const uint8_t* data = reinterpret_cast<const uint8_t*>(address);
    if (data[0x2f0] == kMarkUnload) {
      ++unloads;
      f.halt(unload_mailbox);
      return;
    }
    ++loads;
    if (tegra) {
      blob_size_seen = le32(data + 0x240);
      blob_base_seen = le32(data + 0x248) | (uint64_t{le32(data + 0x24c)} << 32);
    } else {
      const uint32_t at = v1 ? 0x220 : 0x210;
      wpr_start = (uint64_t{le32(data + at)} << 8) + skew;
      wpr_end = uint64_t{le32(data + at + 4)} << 8;
      shadow = v1 ? uint64_t{le32(data + 0x238)} << 8 : 0;
    }
    image_in_place = !memory.wpr.empty() && le32(memory.wpr, 0) != 0xcdcdcdcdu;
    rtos_next = rtos != nullptr && load_mailbox == 0;
    f.halt(load_mailbox);
  }

  // The RTOS's ACR unit.
  std::vector<uint8_t> answer(const std::vector<uint8_t>& cmd) {
    if (v1 && cmd[0] == 0x06) {   // UNLOAD
      sec2->halt(0);
      return {0x06, 8, 0, 0, 0, 0, 0, 0};
    }
    if (v1 && cmd[0] == 0x08 && cmd[4] == 0) {
      bootstraps.push_back(cmd);
      std::vector<uint8_t> r(16, 0);
      r[0] = 0x08;
      r[8] = static_cast<uint8_t>(bootstrap_error);
      for (int i = 0; i < 4; ++i) r[12 + i] = cmd[12 + i];
      return r;
    }
    if (!v1 && cmd[0] == 0x0a) {
      std::vector<uint8_t> r(12, 0);
      r[0] = 0x0a;
      r[4] = cmd[4];
      if (cmd[4] == 0x00) {   // INIT_WPR_REGION: region 1, offset 0
        r[8] = le32(cmd, 8) == 1 && le32(cmd, 12) == 0 ? 0 : 1;
      } else if (cmd[4] == 0x01) {
        bootstraps.push_back(cmd);
        for (int i = 0; i < 4; ++i) r[8 + i] = cmd[12 + i];
      } else if (cmd[4] == 0x03) {
        bootstraps.push_back(cmd);
        for (int i = 0; i < 4; ++i) r[8 + i] = cmd[12 + i];
      }
      return r;
    }
    return {};
  }

  bool clean() const {
    bool ok = true;
    for (const FakeNvFalcon* f : {pmu.get(), sec2.get()}) {
      if (!f) continue;
      for (const auto& v : f->violations()) {
        printf("  violation: %s\n", v.c_str());
        ok = false;
      }
    }
    return ok;
  }
};

// --- GM204: the HS load boots FECS and GPCCS itself; a restart is unload + load.

void test_gm204() {
  Rig rig(0x124);
  FirmwareSet fw("gm204", false, false, true, false, true);
  NvMaxwellSecureBoot acr(rig.gpu.arena);
  CHECK(nvmaxwell_acr_falcons(rig.c) == ((1u << kLsfFecs) | (1u << kLsfGpccs)));
  CHECK(nvmaxwell_acr_rtos(rig.c) == NvMaxwellRtos::None);
  CHECK(acr.prepare(rig.c, rig.gpu.bar, rig.gpu.time, rig.engines, fw.source.get(), rig.memory) == NvMaxwellStatus::Ok);
  CHECK(acr.state() == NvMaxwellAcrState::Prepared);
  // 8.4 by hand: 11 headers of 20 bytes -> 0x100; FECS LSB 0x100, image 0x1000 (0xd00), descriptor 0x1d00; GPCCS LSB 0x1e00, image 0x2000,
  // descriptor 0x2d00; 0x2e00 bytes. 8.5: one 0x40000 granule at 0x40000 alignment.
  CHECK_EQ(acr.report().blob_bytes, 0x2e00u);
  CHECK_EQ(rig.memory.wpr.size(), 0x40000u);
  CHECK_EQ(rig.memory.asked_alignment, 0x40000u);
  CHECK(rig.memory.vram);
  CHECK_EQ(acr.report().wpr_start, kVramBase);
  CHECK_EQ(acr.report().wpr_end, kVramBase + 0x40000);
  CHECK_EQ(rig.memory.hs.size(), 2u);   // load and unload images
  CHECK_EQ(rig.memory.writes, 0u);      // nothing written before load()
  CHECK(rig.gpu.bar.writes().empty());  // nothing on the GPU touched (the PMU is probed only on Tegra)

  CHECK(acr.load() == NvMaxwellStatus::Ok);
  CHECK(acr.state() == NvMaxwellAcrState::Loaded);
  CHECK(rig.image_in_place);
  CHECK_EQ(rig.loads, 1u);
  CHECK_EQ(rig.wpr_start, kVramBase);
  CHECK_EQ(rig.wpr_end, kVramBase + 0x40000);
  const std::vector<uint8_t>& w = rig.memory.wpr;
  // Headers: FECS, GPCCS, terminator; owner PMU (0), never lazy (no RTOS), status COPY.
  CHECK(le32(w, 0x00) == kLsfFecs && le32(w, 0x04) == 0x100 && le32(w, 0x08) == 0 && le32(w, 0x0c) == 0 && le32(w, 0x10) == 1);
  CHECK(le32(w, 0x14) == kLsfGpccs && le32(w, 0x18) == 0x1e00 && le32(w, 0x20) == 0 && le32(w, 0x24) == 1);
  CHECK_EQ(le32(w, 0x28), 0xffffffffu);
  // FECS LSB tail (lsb_header): ucode_off 0x1000, ucode_size 0x900, data_size 0x400, bl 0x100 at 0xfd00, descriptor at 0x1d00, app code
  // 0x100 + 0x800, app data 0x900 + 0x400, flags 0; GPCCS FORCE_PRIV_LOAD.
  CHECK(le32(w, 0x14c) == 0x1000 && le32(w, 0x150) == 0x900 && le32(w, 0x154) == 0x400 && le32(w, 0x158) == 0x100);
  CHECK(le32(w, 0x15c) == 0xfd00 && le32(w, 0x160) == 0x1d00 && le32(w, 0x168) == 0x100 && le32(w, 0x16c) == 0x800);
  CHECK(le32(w, 0x170) == 0x900 && le32(w, 0x174) == 0x400 && le32(w, 0x178) == 0);
  CHECK_EQ(le32(w, 0x1e00 + 0x78), 8u);
  CHECK_EQ(le32(w, 0x48 + 0x100), kLsfFecs);   // the signature copy
  // The image: boot loader code, then inst, then data, each 256-aligned.
  CHECK(w[0x1000] == 0x70 && w[0x1100] == 0x01 && w[0x1900] == 0x81);
  // flcn_bl_dmem_desc_v1 of FECS, pointing into the WPR (8.4 table): ctx_dma 0, code at WPR + 0x1100, non-secure code 0 / 0x800, entry 0,
  // data at WPR + 0x1900, 0x400 bytes.
  CHECK_EQ(le32(w, 0x1d00 + 0x20), 0u);
  CHECK_EQ(le64(w, 0x1d00 + 0x24), kVramBase + 0x1100);
  CHECK(le32(w, 0x1d00 + 0x2c) == 0 && le32(w, 0x1d00 + 0x30) == 0x800 && le32(w, 0x1d00 + 0x3c) == 0);
  CHECK_EQ(le64(w, 0x1d00 + 0x40), kVramBase + 0x1900);
  CHECK_EQ(le32(w, 0x1d00 + 0x48), 0x400u);
  CHECK_EQ(le64(w, 0x2d00 + 0x24), kVramBase + 0x2100);
  // The ACR instance block was bound (8.7 step 2, PMU form).
  CHECK((rig.pmu->bound_instance() & 0x0fffffff) == (0x7000 >> 12));

  // 7.10 step 1: the first boot finds FECS/GPCCS loaded; a second one is the restart of section 16: unload, then load.
  CHECK(acr.boot_gr() == NvMaxwellStatus::Ok && acr.report().gr_booted);
  CHECK(rig.loads == 1 && rig.unloads == 0);
  CHECK(acr.boot_gr() == NvMaxwellStatus::Ok);
  CHECK(rig.loads == 2 && rig.unloads == 1);
  CHECK_EQ(acr.report().loads, 2u);
  CHECK_EQ(rig.memory.writes, 2u);   // the image went into place again

  // 8.6 step 6: ucode_unload on the PMU, mailbox 0.
  CHECK(acr.unload() == NvMaxwellStatus::Ok);
  CHECK(rig.unloads == 2 && acr.report().protection_removed && !acr.report().gr_booted);
  CHECK(acr.state() == NvMaxwellAcrState::Prepared);
  CHECK(acr.boot_gr() == NvMaxwellStatus::BadArgument);   // not loaded
  // Resume: load again from the kept files.
  CHECK(acr.load() == NvMaxwellStatus::Ok && rig.loads == 3);
  CHECK(acr.unload() == NvMaxwellStatus::Ok);
  CHECK(rig.clean());
  acr.release();
  CHECK(acr.state() == NvMaxwellAcrState::Idle && rig.memory.hs.empty() && rig.memory.wpr.empty());
}

// --- GP104: SEC2 runs the HS load and the RTOS; FECS/GPCCS are lazy and booted by command; teardown through UNLOAD and unload_bl.

void test_gp104() {
  Rig rig(0x134);
  FirmwareSet fw("gp104", true, false, true, true, true);
  NvMaxwellSecureBoot acr(rig.gpu.arena);
  CHECK(nvmaxwell_acr_rtos(rig.c) == NvMaxwellRtos::Sec2);
  CHECK(acr.prepare(rig.c, rig.gpu.bar, rig.gpu.time, rig.engines, fw.source.get(), rig.memory) == NvMaxwellStatus::Ok);
  CHECK_EQ(acr.report().sec2_variant, 0u);   // the `-1` images
  // 8.4 by hand: headers 11 x 24 -> 0x200, + 0x100 sub-WPR; SEC2 LSB 0x300, image 0x1000 (0x1100), descriptor 0x2100; FECS LSB 0x2200,
  // image 0x3000, descriptor 0x3d00; GPCCS LSB 0x3e00, image 0x4000, descriptor 0x4d00; 0x4e00 bytes. 8.5: two granules, WPR in the upper.
  CHECK_EQ(acr.report().blob_bytes, 0x4e00u);
  CHECK_EQ(rig.memory.wpr.size(), 0x80000u);
  CHECK_EQ(acr.report().shadow_start, kVramBase);
  CHECK_EQ(acr.report().wpr_start, kVramBase + 0x40000);
  CHECK_EQ(acr.report().wpr_end, kVramBase + 0x80000);
  CHECK(acr.load() == NvMaxwellStatus::Ok);
  CHECK(rig.wpr_start == kVramBase + 0x40000 && rig.wpr_end == kVramBase + 0x80000 && rig.shadow == kVramBase);
  const std::vector<uint8_t>& w = rig.memory.wpr;
  // Headers (wpr_header_v1): SEC2 not lazy, FECS and GPCCS lazy (8.4 step 3); owner SEC2 (7); bin_version 0x21.
  CHECK(le32(w, 0x00) == kLsfSec2 && le32(w, 0x04) == 0x300 && le32(w, 0x08) == 7 && le32(w, 0x0c) == 0 && le32(w, 0x10) == 0x21);
  CHECK(le32(w, 0x18) == kLsfFecs && le32(w, 0x1c) == 0x2200 && le32(w, 0x24) == 1 && le32(w, 0x2c) == 1);
  CHECK(le32(w, 0x30) == kLsfGpccs && le32(w, 0x34) == 0x3e00 && le32(w, 0x3c) == 1);
  CHECK_EQ(le32(w, 0x48), 0xffffffffu);
  // SEC2 `-1` image: flcn_bl_dmem_desc_v2 with ctx_dma 6, code at WPR + image + app_start, data at + 0x800, argc 1, argv EMEM.
  CHECK_EQ(le32(w, 0x2100 + 0x20), 6u);
  CHECK_EQ(le64(w, 0x2100 + 0x24), kVramBase + 0x40000 + 0x1100);
  CHECK_EQ(le64(w, 0x2100 + 0x40), kVramBase + 0x40000 + 0x1900);
  CHECK(le32(w, 0x2100 + 0x4c) == 1 && le32(w, 0x2100 + 0x50) == 0x01000000);
  // FECS on GP104: flcn_bl_dmem_desc_v1 into the WPR (not the shadow).
  CHECK_EQ(le64(w, 0x3d00 + 0x24), kVramBase + 0x40000 + 0x3100);
  // The RTOS is up (init message processed by the load).
  CHECK(rig.sec2->starts() == 2);

  CHECK(acr.boot_gr() == NvMaxwellStatus::Ok);
  CHECK_EQ(rig.bootstraps.size(), 2u);
  if (rig.bootstraps.size() == 2) {
    CHECK(rig.bootstraps[0][0] == 0x08 && le32(rig.bootstraps[0], 8) == 0 && le32(rig.bootstraps[0], 12) == kLsfFecs);
    CHECK(le32(rig.bootstraps[1], 12) == kLsfGpccs);
  }
  // A second boot (after a GR reset) is two more commands, no new HS load.
  CHECK(acr.boot_gr() == NvMaxwellStatus::Ok && rig.loads == 1 && rig.bootstraps.size() == 4);
  // The RTOS refuses a falcon: FirmwareError.
  rig.bootstrap_error = 3;
  CHECK(acr.boot_gr() == NvMaxwellStatus::FirmwareError);
  rig.bootstrap_error = 0;

  // Teardown: UNLOAD to SEC2 (it halts), then unload_bl + ucode_unload on the PMU expecting 0x1d.
  const NvMaxwellStatus unloaded = acr.unload();
  CHECK(unloaded == NvMaxwellStatus::Ok);
  if (unloaded != NvMaxwellStatus::Ok) printf("  unload: %s / falcon %s unloads %u pmu starts %u sec2 halted %d\n", nvmaxwell_status_name(unloaded), nv_falcon_status_name(acr.report().falcon), rig.unloads, rig.pmu->starts(), int(rig.gpu.bar.peek(kSec2Base + 0x100) & 0x10));
  CHECK(rig.unloads == 1 && acr.report().protection_removed);
  CHECK(rig.pmu->starts() == 1 && rig.sec2->in_reset());
  // The PMU unload reports something else than 0x1d: FirmwareError, but the state still allows a new load.
  CHECK(acr.load() == NvMaxwellStatus::Ok && rig.loads == 2);
  rig.unload_mailbox = 0;
  CHECK(acr.unload() == NvMaxwellStatus::FirmwareError);
  CHECK(acr.state() == NvMaxwellAcrState::Prepared && !acr.report().protection_removed);
  CHECK(rig.clean());
  acr.release();
}

// --- GM20B and GP10B: the PMU runs the HS load and then the RTOS; the blob is checked against the carve-out.

void test_tegra(uint16_t chipset) {
  Rig rig(chipset);
  const bool gp10b = chipset == 0x13b;
  FirmwareSet fw(gp10b ? "gp10b" : "gm20b", false, true, gp10b, false, false);
  NvMaxwellSecureBoot acr(rig.gpu.arena);
  CHECK(nvmaxwell_acr_rtos(rig.c) == NvMaxwellRtos::Pmu);
  CHECK(acr.prepare(rig.c, rig.gpu.bar, rig.gpu.time, rig.engines, fw.source.get(), rig.memory) == NvMaxwellStatus::Ok);
  CHECK(!rig.memory.vram);
  CHECK_EQ(rig.memory.base, kBlobBase);
  CHECK_EQ(acr.report().wpr_start, rig.carveout_start);
  CHECK(acr.load() == NvMaxwellStatus::Ok);
  CHECK_EQ(rig.blob_base_seen, kBlobBase);
  CHECK_EQ(rig.blob_size_seen, acr.report().blob_bytes);
  const std::vector<uint8_t>& w = rig.memory.wpr;
  // V0 headers: PMU (not lazy), FECS (lazy: the PMU RTOS boots it), GPCCS on GP10B (lazy).
  CHECK(le32(w, 0x00) == kLsfPmu && le32(w, 0x0c) == 0 && le32(w, 0x14) == kLsfFecs && le32(w, 0x20) == 1);
  CHECK_EQ(le32(w, gp10b ? 0x28 : 0x28), gp10b ? kLsfGpccs : 0xffffffffu);
  // The PMU's LSB flags DMACTL_REQ_CTX; loader_config with argv = DMEM size - 44.
  // PMU LSB at 0x100, image 0x1000 (0x1100), loader_config at 0x2100.
  CHECK_EQ(le32(w, 0x100 + 0x78), 4u);
  CHECK(le32(w, 0x2100 + 0x20) == 1 && le32(w, 0x2100 + 0x24) == 0x4000u - 44);
  // FECS: the original descriptor, DMA bases >> 8 into the carve-out. FECS LSB 0x2200, image 0x3000, descriptor 0x3d00.
  CHECK_EQ(le32(w, 0x3d00 + 0x24), static_cast<uint32_t>((rig.carveout_start + 0x3100) >> 8));
  // The RTOS: INIT_WPR_REGION was accepted during the load; then the bootstrap.
  CHECK(acr.boot_gr() == NvMaxwellStatus::Ok);
  CHECK_EQ(rig.bootstraps.size(), 1u);
  if (!rig.bootstraps.empty()) {
    if (gp10b) {
      CHECK(rig.bootstraps[0][4] == 0x03 && le32(rig.bootstraps[0], 8) == 0 && le32(rig.bootstraps[0], 12) == ((1u << kLsfFecs) | (1u << kLsfGpccs)));
      CHECK(le32(rig.bootstraps[0], 16) == 0 && le32(rig.bootstraps[0], 20) == 0 && le32(rig.bootstraps[0], 24) == 0);
    } else {
      CHECK(rig.bootstraps[0][4] == 0x01 && le32(rig.bootstraps[0], 8) == 0 && le32(rig.bootstraps[0], 12) == kLsfFecs);
    }
  }
  // No unload image on Tegra: the carve-out stays protected.
  CHECK(acr.unload() == NvMaxwellStatus::Ok && !acr.report().protection_removed);
  CHECK(rig.clean());
  acr.release();

  // A blob larger than the carve-out: refused before anything is allocated.
  // (The query adds 0x20000 to the end, so a carve-out smaller than any blob reads with its end below its start.)
  const uint32_t releases = rig.memory.releases;
  rig.carveout_start = 0x40100000ull;
  rig.carveout_end = 0x40020000ull;
  CHECK(acr.prepare(rig.c, rig.gpu.bar, rig.gpu.time, rig.engines, fw.source.get(), rig.memory) == NvMaxwellStatus::OutOfMemory);
  CHECK(rig.memory.wpr.empty() && rig.memory.releases == releases + 1 && acr.state() == NvMaxwellAcrState::Idle);
}

// --- Failures

void test_missing_files() {
  // Every file of the GP104 set, one at a time: NoFirmware, the name reported, nothing left allocated.
  FirmwareSet full("gp104", true, false, true, true, true);
  for (size_t skip = 0; skip < full.files.size(); ++skip) {
    Rig rig(0x134);
    FirmwareSet fw("gp104", true, false, true, true, true);
    const std::string name = fw.files[skip].first;
    fw.files.erase(fw.files.begin() + static_cast<long>(skip));
    fw.rebuild();
    NvMaxwellSecureBoot acr(rig.gpu.arena);
    const NvMaxwellStatus s = acr.prepare(rig.c, rig.gpu.bar, rig.gpu.time, rig.engines, fw.source.get(), rig.memory);
    // A missing `-1` SEC2 file falls back to the plain name, which is absent too.
    CHECK(s == NvMaxwellStatus::NoFirmware);
    const std::string plain = name.find("-1.bin") != std::string::npos ? name.substr(0, name.size() - 6) + ".bin" : name;
    CHECK(std::string(acr.missing().data(), acr.missing().size()) == plain);
    CHECK(acr.state() == NvMaxwellAcrState::Idle && rig.memory.hs.empty() && rig.memory.wpr.empty());
    CHECK(rig.gpu.bar.writes().empty());
  }
  // No firmware source at all.
  Rig rig(0x134);
  NvMaxwellSecureBoot acr(rig.gpu.arena);
  CHECK(acr.prepare(rig.c, rig.gpu.bar, rig.gpu.time, rig.engines, nullptr, rig.memory) == NvMaxwellStatus::NoFirmware);
  // A mixed SEC2 set: desc-1.bin beside a plain image.bin and sig.bin.
  FirmwareSet mixed("gp104", true, false, true, true, true);
  mixed.files[mixed.files.size() - 2].first = "nvidia/gp104/sec2/image.bin";
  mixed.files[mixed.files.size() - 1].first = "nvidia/gp104/sec2/sig.bin";
  mixed.rebuild();
  CHECK(acr.prepare(rig.c, rig.gpu.bar, rig.gpu.time, rig.engines, mixed.source.get(), rig.memory) == NvMaxwellStatus::BadFirmware);
  // The plain set alone: variant 1, the original SEC2 loader_config_v1.
  FirmwareSet plain("gp104", true, false, true, true, true);
  for (size_t i = plain.files.size() - 3; i < plain.files.size(); ++i) {
    std::string& n = plain.files[i].first;
    n = n.substr(0, n.size() - 6) + ".bin";
  }
  plain.rebuild();
  CHECK(acr.prepare(rig.c, rig.gpu.bar, rig.gpu.time, rig.engines, plain.source.get(), rig.memory) == NvMaxwellStatus::Ok);
  CHECK_EQ(acr.report().sec2_variant, 1u);
  acr.release();
}

void test_broken_files() {
  // Every truncated prefix (every byte up to 0x100, then every 0x40) and every bit flip in the first 0x60 bytes of each parsed file:
  // prepare never crashes, and a refusal leaves nothing allocated.
  FirmwareSet base("gm204", false, false, true, false, true);
  for (size_t file = 0; file < base.files.size(); ++file) {
    const std::vector<uint8_t> original = base.files[file].second.bytes;
    std::vector<std::vector<uint8_t>> variants;
    for (size_t n = 0; n < original.size(); n += n < 0x100 ? 1 : 0x40) variants.emplace_back(original.begin(), original.begin() + static_cast<long>(n));
    for (size_t b = 0; b < std::min<size_t>(original.size(), 0x60) * 8; ++b) {
      std::vector<uint8_t> v = original;
      v[b / 8] ^= static_cast<uint8_t>(1u << (b % 8));
      variants.push_back(std::move(v));
    }
    for (const auto& v : variants) {
      Rig rig(0x124);
      FirmwareSet fw("gm204", false, false, true, false, true);
      fw.files[file].second.bytes = v;
      fw.rebuild();
      NvMaxwellSecureBoot acr(rig.gpu.arena);
      const NvMaxwellStatus s = acr.prepare(rig.c, rig.gpu.bar, rig.gpu.time, rig.engines, fw.source.get(), rig.memory);
      if (s != NvMaxwellStatus::Ok) {
        CHECK(rig.memory.hs.empty() && rig.memory.wpr.empty() && acr.state() == NvMaxwellAcrState::Idle);
      } else {
        acr.release();
      }
    }
  }
  // Specific refusals: a signature of the wrong version (v1 on GM204) or for another falcon.
  {
    Rig rig(0x124);
    FirmwareSet fw("gm204", false, false, true, false, true);
    fw.find("fecs_sig.bin")->bytes = signature(kLsfFecs, true).bytes;
    fw.rebuild();
    NvMaxwellSecureBoot acr(rig.gpu.arena);
    CHECK(acr.prepare(rig.c, rig.gpu.bar, rig.gpu.time, rig.engines, fw.source.get(), rig.memory) == NvMaxwellStatus::BadFirmware);
    fw.find("fecs_sig.bin")->bytes = signature(kLsfGpccs, false).bytes;
    fw.rebuild();
    CHECK(acr.prepare(rig.c, rig.gpu.bar, rig.gpu.time, rig.engines, fw.source.get(), rig.memory) == NvMaxwellStatus::BadFirmware);
    fw.find("ucode_load.bin")->bytes.resize(0x40);
    fw.rebuild();
    CHECK(acr.prepare(rig.c, rig.gpu.bar, rig.gpu.time, rig.engines, fw.source.get(), rig.memory) == NvMaxwellStatus::BadFirmware);
  }
}

void test_memory_failures() {
  Rig rig(0x134);
  FirmwareSet fw("gp104", true, false, true, true, true);
  NvMaxwellSecureBoot acr(rig.gpu.arena);
  rig.memory.fail_wpr = true;
  CHECK(acr.prepare(rig.c, rig.gpu.bar, rig.gpu.time, rig.engines, fw.source.get(), rig.memory) == NvMaxwellStatus::OutOfMemory);
  CHECK(acr.state() == NvMaxwellAcrState::Idle && rig.memory.releases == 1);
  rig.memory.fail_wpr = false;
  for (int at = 0; at < 2; ++at) {
    rig.memory.fail_hs_at = at;
    CHECK(acr.prepare(rig.c, rig.gpu.bar, rig.gpu.time, rig.engines, fw.source.get(), rig.memory) == NvMaxwellStatus::OutOfMemory);
    CHECK(rig.memory.hs.empty() && rig.memory.wpr.empty());
  }
  rig.memory.fail_hs_at = -1;
  // The allocator itself at every allocation index (file buffers, image buffers): OutOfMemory or NoFirmware (a read that could not be
  // held), never a crash or a leak.
  const uint64_t heap = rig.gpu.arena.live_heap_allocations();
  for (uint32_t n = 0; n < 200; ++n) {
    rig.gpu.arena.fail_after(n);
    const NvMaxwellStatus s = acr.prepare(rig.c, rig.gpu.bar, rig.gpu.time, rig.engines, fw.source.get(), rig.memory);
    rig.gpu.arena.fail_after(UINT32_MAX);
    if (s == NvMaxwellStatus::Ok) {
      acr.release();
      break;
    }
    CHECK(s == NvMaxwellStatus::OutOfMemory || s == NvMaxwellStatus::NoFirmware);
    CHECK(acr.state() == NvMaxwellAcrState::Idle);
  }
  (void)heap;
}

void test_load_failures() {
  {
    // The HS load reports a failure: Failed; unload still runs; a second load works.
    Rig rig(0x124);
    FirmwareSet fw("gm204", false, false, true, false, true);
    NvMaxwellSecureBoot acr(rig.gpu.arena);
    CHECK(acr.load() == NvMaxwellStatus::BadArgument);   // not prepared
    CHECK(acr.prepare(rig.c, rig.gpu.bar, rig.gpu.time, rig.engines, fw.source.get(), rig.memory) == NvMaxwellStatus::Ok);
    CHECK(acr.prepare(rig.c, rig.gpu.bar, rig.gpu.time, rig.engines, fw.source.get(), rig.memory) == NvMaxwellStatus::InUse);
    rig.load_mailbox = 0x5;
    CHECK(acr.load() == NvMaxwellStatus::FirmwareError);
    CHECK(acr.state() == NvMaxwellAcrState::Failed && acr.report().falcon == NvFalconStatus::FirmwareError);
    rig.load_mailbox = 0;
    // The memory controller protects another range (8.5 check).
    rig.skew = 0x20000;
    CHECK(acr.load() == NvMaxwellStatus::FirmwareError);
    rig.skew = 0;
    CHECK(acr.load() == NvMaxwellStatus::Ok);
    // The PMU never halts: Timeout.
    CHECK(acr.unload() == NvMaxwellStatus::Ok);
    rig.pmu->on_start = nullptr;
    CHECK(acr.load() == NvMaxwellStatus::Timeout);
    // A lost GPU.
    rig.gpu.bar.set_dead(true);
    CHECK(acr.load() == NvMaxwellStatus::DeviceLost);
    acr.release();
  }
  {
    // Unsupported and missing pieces.
    Rig gm107(0x117);
    FirmwareSet fw("gm107", false, false, true, false, true);
    NvMaxwellSecureBoot acr(gm107.gpu.arena);
    CHECK(nvmaxwell_acr_falcons(gm107.c) == 0);
    CHECK(acr.prepare(gm107.c, gm107.gpu.bar, gm107.gpu.time, gm107.engines, fw.source.get(), gm107.memory) == NvMaxwellStatus::Unsupported);
    Rig gp104(0x134);
    FirmwareSet fw2("gp104", true, false, true, true, true);
    NvMaxwellFifoInfo no_sec2;
    no_sec2.engine_count = 0;
    CHECK(acr.prepare(gp104.c, gp104.gpu.bar, gp104.gpu.time, no_sec2, fw2.source.get(), gp104.memory) == NvMaxwellStatus::BadArgument);
  }
  {
    // The SEC2 RTOS halts after the load: service() reports it, the state turns Failed.
    Rig rig(0x134);
    FirmwareSet fw("gp104", true, false, true, true, true);
    NvMaxwellSecureBoot acr(rig.gpu.arena);
    CHECK(acr.service() == NvMaxwellStatus::Ok);   // nothing to do without an RTOS
    CHECK(acr.prepare(rig.c, rig.gpu.bar, rig.gpu.time, rig.engines, fw.source.get(), rig.memory) == NvMaxwellStatus::Ok);
    CHECK(acr.load() == NvMaxwellStatus::Ok);
    rig.gpu.bar.write32(kSec2Base + 0x01c, 0xffffffffu & 0x0000ffff);   // IRQDEST: every cause to the host
    rig.sec2->halt(0x42);
    CHECK(acr.service() == NvMaxwellStatus::FirmwareError);
    CHECK(acr.state() == NvMaxwellAcrState::Failed && !acr.report().gr_booted);
    CHECK(acr.boot_gr() == NvMaxwellStatus::BadArgument);
    // The RTOS never posts its init message: the load times out.
    CHECK(acr.unload() == NvMaxwellStatus::Ok);
    rig.rtos->auto_init = false;
    CHECK(acr.load() == NvMaxwellStatus::Timeout);
    acr.release();
  }
}

}  // namespace

int main() {
  test_gm204();
  test_gp104();
  test_tegra(0x12b);
  test_tegra(0x13b);
  test_missing_files();
  test_broken_files();
  test_memory_failures();
  test_load_failures();
  return nvmaxtest::report("NvMaxwellSecureBootTest");
}
