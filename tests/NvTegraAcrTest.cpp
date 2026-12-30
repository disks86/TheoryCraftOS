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

// Host test of the Tegra X1/X2 GPU's secure boot (NvTegraAcrBoot; docs/Hardware/Nvidia/Tegra.md 8.5, Falcon.md 8.1 to 8.8): the firmware
// files read and parsed, the WPR blob built for the carve-out the memory controller reports (0x100cd4 index 2 / 3), the HS ACR run on the PMU
// through the ACR instance block, the PMU's LS RTOS started and its ACR commands (INIT_WPR_REGION, BOOTSTRAP_FALCON on GM20B,
// BOOTSTRAP_MULTIPLE_FALCONS on GP10B). The PMU is FakeNvFalcon.hpp with the RTOS firmware of FakeNvFalconRtos.hpp; the HS ACR is played by
// the test (it checks the descriptor and the blob the host prepared, then halts with its result). Every truncation of the parsed files is
// tried; the failure paths (carve-out too small, ACR failure, other WPR bounds, RTOS errors and silence, no memory) leave the PMU disabled.
//
// Run: tests/run_host_tests.sh NvTegraAcrTest
#include <stdint.h>
#include <stdio.h>
#include <map>
#include <memory>
#include <atomic>
#include <string>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "FakeNvFalcon.hpp"
#include "FakeNvFalconRtos.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalconFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalconRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraAcr.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraUapi.hpp"

using namespace hardware::nv_tegra;
using namespace hardware::nv_falcon;
using drivertest::DmaArena;
using drivertest::FakeNvFalcon;
using drivertest::FakeNvFalconRtos;
using drivertest::FakeNvGpu;
namespace E = uapi_err;
using Chip = NvTegraGpuChip;
using Bytes = std::vector<uint8_t>;

static std::atomic<int> g_failed{0};
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kWprEnd = 0xffffffffu;   // the WPR header list ends with an invalid falcon ID (Falcon.md 8.2)

uint32_t le32(const uint8_t* p) { return uint32_t{p[0]} | (uint32_t{p[1]} << 8) | (uint32_t{p[2]} << 16) | (uint32_t{p[3]} << 24); }
uint32_t le32(const Bytes& b, size_t at) { return le32(b.data() + at); }
void put32(Bytes& b, size_t at, uint32_t v) {
  if (b.size() < at + 4) b.resize(at + 4, 0);
  for (uint32_t i = 0; i < 4; ++i) b[at + i] = static_cast<uint8_t>(v >> (8 * i));
}
ConstByteView view(const Bytes& b) { return ConstByteView(b.data(), b.size()); }

// --- The firmware files (Falcon.md 8.1 to 8.3), written here from the document.

// A bin header {magic, version, size, header offset, data offset, data size} with an NvfwBlDesc at 0x20: the bootloader code at data 0.
Bytes bootloader_file(uint32_t start_tag, uint32_t code_bytes, uint8_t seed) {
  Bytes f(0x40 + code_bytes, 0);
  put32(f, 0x00, kBinMagicIndirect);
  put32(f, 0x04, 1);
  put32(f, 0x08, static_cast<uint32_t>(f.size()));
  put32(f, 0x0c, 0x20);
  put32(f, 0x10, 0x40);
  put32(f, 0x14, code_bytes);
  put32(f, 0x20, start_tag);   // start_tag
  put32(f, 0x24, 0);           // dmem_load_off
  put32(f, 0x28, 0);           // code_off
  put32(f, 0x2c, code_bytes);  // code_size
  put32(f, 0x30, 0);           // data_off
  put32(f, 0x34, 0);           // data_size
  for (uint32_t i = 0; i < code_bytes; ++i) f[0x40 + i] = static_cast<uint8_t>(seed + i);
  return f;
}

// An HS v1 image: image 0x800 at file 0x100 (non-secure 0..0x100, app 0 at 0x100 of 0x200, data at 0x400 of 0x300); debug and production
// signatures of 0x10 bytes patched at image 0x410.
Bytes hs_file() {
  Bytes f(0x900, 0);
  put32(f, 0x00, kBinMagicIndirect);
  put32(f, 0x04, 1);
  put32(f, 0x08, 0x900);
  put32(f, 0x0c, 0x20);
  put32(f, 0x10, 0x100);
  put32(f, 0x14, 0x800);
  put32(f, 0x20, 0x80), put32(f, 0x24, 0x10);   // debug signature
  put32(f, 0x28, 0x90), put32(f, 0x2c, 0x10);   // production signature
  put32(f, 0x30, 0xa0), put32(f, 0x34, 0xa4);   // patch location, patch signature index (file offsets of u32s)
  put32(f, 0x38, 0x40), put32(f, 0x3c, 0x24);   // the load header
  put32(f, 0x40, 0), put32(f, 0x44, 0x100), put32(f, 0x48, 0x400), put32(f, 0x4c, 0x300), put32(f, 0x50, 2);
  put32(f, 0x54, 0x100), put32(f, 0x58, 0x700), put32(f, 0x5c, 0x200), put32(f, 0x60, 0x100);
  for (uint32_t i = 0; i < 0x10; ++i) f[0x80 + i] = 0xd0, f[0x90 + i] = 0xa0;
  put32(f, 0xa0, 0x410), put32(f, 0xa4, 0);
  for (uint32_t i = 0x100; i < 0x900; ++i) f[i] = 0x01;
  return f;
}

// An LSF signature v0 (76 bytes): keys, then falcon ID at 0x48.
Bytes signature_file(uint32_t falcon_id, uint8_t seed) {
  Bytes s(76, 0);
  for (uint32_t i = 0; i < 0x20; ++i) s[i] = static_cast<uint8_t>(seed + i);
  s[0x40] = 1;
  s[0x48] = static_cast<uint8_t>(falcon_id);
  return s;
}

// The PMU descriptor v0 (NvfwLsDesc, 652 bytes): bootloader 0..0xe0 at IMEM 0xfd00, app at 0x100 (0x1000: resident code 0..0x7f0, data at
// 0x800 of 0x3f8).
Bytes pmu_desc() {
  Bytes d(652, 0);
  put32(d, 0x00, 652);
  put32(d, 0x04, 0x1100);
  put32(d, 0x50, 0), put32(d, 0x54, 0xe0), put32(d, 0x58, 0xfd00), put32(d, 0x5c, 0xfd00);
  put32(d, 0x60, 0x100), put32(d, 0x64, 0x1000), put32(d, 0x68, 0), put32(d, 0x6c, 0x40), put32(d, 0x70, 0);
  put32(d, 0x74, 0), put32(d, 0x78, 0x7f0), put32(d, 0x7c, 0x800), put32(d, 0x80, 0x3f8);
  return d;
}
Bytes pattern(size_t n, uint8_t seed) {
  Bytes b(n);
  for (size_t i = 0; i < n; ++i) b[i] = static_cast<uint8_t>(seed + i * 3);
  return b;
}

class Files final : public hardware::driver::IFirmwareSource {
 public:
  explicit Files(Chip chip) {
    const std::string d = chip == Chip::Gm20b ? "nvidia/gm20b/" : "nvidia/gp10b/";
    map[d + "acr/bl.bin"] = bootloader_file(0xfd, 0x100, 0x5a);
    map[d + "acr/ucode_load.bin"] = hs_file();
    map[d + "pmu/desc.bin"] = pmu_desc();
    map[d + "pmu/image.bin"] = pattern(0x1100, 0x30);
    map[d + "pmu/sig.bin"] = signature_file(kLsfPmu, 0x10);
    map[d + "gr/fecs_bl.bin"] = bootloader_file(0x7e, 0xe0, 0x40);
    map[d + "gr/fecs_inst.bin"] = pattern(0x1800, 0x41);
    map[d + "gr/fecs_data.bin"] = pattern(0x400, 0x42);
    map[d + "gr/fecs_sig.bin"] = signature_file(kLsfFecs, 0x20);
    if (chip == Chip::Gp10b) {
      map[d + "gr/gpccs_bl.bin"] = bootloader_file(0x3e, 0xe0, 0x50);
      map[d + "gr/gpccs_inst.bin"] = pattern(0x800, 0x51);
      map[d + "gr/gpccs_data.bin"] = pattern(0x200, 0x52);
      map[d + "gr/gpccs_sig.bin"] = signature_file(kLsfGpccs, 0x30);
    }
    dir = d;
  }
  bool read(StringView name, ByteBuffer& out) override {
    const auto found = map.find(std::string(name.data(), name.size()));
    if (found == map.end()) return false;
    out.clear();
    return out.append(view(found->second));
  }
  Bytes& at(const char* name) { return map[dir + name]; }
  std::map<std::string, Bytes> map;
  std::string dir;
};

// The lender of the ACR's memory: device memory below 4 GiB, identity-mapped (GPU address = bus address).
class Memory final : public INvTegraAcrMemory {
 public:
  explicit Memory(DmaArena& arena) : arena_(arena) { (void)instance_.allocate(arena, 4096, 4096, hardware::driver::DmaZone::Below4G); }
  int allocate(uint64_t bytes, uint64_t align, NvTegraAcrBuffer* out) override {
    if (fail) return E::kEnomem;
    auto buffer = std::make_unique<hardware::driver::DmaBuffer>();
    if (!buffer->allocate(arena_, bytes, align, hardware::driver::DmaZone::Below4G)) return E::kEnomem;
    out->cpu = buffer->view();
    out->gpu_address = buffer->bus();
    out->handle = next_++;
    buffers_[out->handle] = std::move(buffer);
    ++allocations;
    return 0;
  }
  void free(const NvTegraAcrBuffer& buffer) override {
    if (buffers_.erase(buffer.handle) == 0) ++bad_frees;
  }
  uint64_t instance_address() const override { return instance_.bus(); }
  size_t live() const { return buffers_.size(); }
  bool fail = false;
  uint32_t allocations = 0, bad_frees = 0;

 private:
  DmaArena& arena_;
  hardware::driver::DmaBuffer instance_;
  std::map<uint64_t, std::unique_ptr<hardware::driver::DmaBuffer>> buffers_;
  uint64_t next_ = 1;
};

uint32_t chipset_of(Chip chip) { return chip == Chip::Gm20b ? 0x12b : 0x13b; }

struct Rig {
  explicit Rig(Chip c) : chip(c), gpu(chipset_of(c) << 20), files(c), memory(gpu.arena) {
    NvFalconChip fc;
    (void)nv_falcon_chip(chipset_of(c), &fc);
    (void)nv_falcon_config(fc, NvFalconEngine::Pmu, {}, &config);
    FakeNvFalcon::Options o;
    o.base = config.base;
    o.pmc_mask = config.pmc_enable;
    o.engine_reset = config.engine_reset;
    o.pmu_bind = config.pmu_bind;
    o.fbif = config.fbif;
    o.imem_bytes = 0x10000;
    o.dmem_bytes = 0x4000;
    model = std::make_unique<FakeNvFalcon>(gpu, o);
    FakeNvFalconRtos::Options f;
    f.kind = FakeNvFalconRtos::Kind::Pmu;
    f.base = config.base;
    // The PMU queue registers (Falcon.Registers.md): command heads 0x4a0 + 4 i, tails 0x4b0 + 4 i, message head 0x4c8, tail 0x4cc.
    f.command_head = 0x4a0, f.command_tail = 0x4b0, f.command_stride = 4, f.message_head = 0x4c8, f.message_tail = 0x4cc;
    f.command = {0x1000, 0x100, 0};
    f.command_low = {0x1100, 0x80, 1};
    f.message = {0x1800, 0x100, 0};
    fw = std::make_unique<FakeNvFalconRtos>(gpu, *model, f);
    // The first start of a boot is the HS ACR (played here); later starts are the LS RTOS.
    rtos_start = model->on_start;
    model->on_start = [this](FakeNvFalcon& m) {
      if (hs_next) {
        hs_next = false;
        ++hs_runs;
        hs(m);
        return;
      }
      rtos_start(m);
    };
    fw->on_command = [this](const Bytes& cmd) {
      commands.push_back(cmd);
      Bytes r(12, 0);
      r[0] = 0x0a;   // the ACR unit
      r[4] = cmd[4];
      if (cmd[4] == 0x00) FakeNvFalconRtos::put32(r, 8, wpr_error);
      if (cmd[4] == 0x01 || cmd[4] == 0x03) FakeNvFalconRtos::put32(r, 8, FakeNvFalconRtos::get32(cmd, 0x0c));
      return r;
    };
    // The memory controller's carve-out query: index 2 start, index 3 end (both >> 8, the end 128 KiB below the real end, low bits the index).
    gpu.bar.define(reg::kWprQuery).on_write([this](uint64_t v) {
      if (v == 2) gpu.bar.poke(reg::kWprQuery, static_cast<uint32_t>(wpr_start >> 8) | 0x2);
      if (v == 3) gpu.bar.poke(reg::kWprQuery, static_cast<uint32_t>((wpr_end - 0x20000) >> 8) | 0x3);
    });
    pmu = std::make_unique<NvFalcon>(gpu.bar, gpu.time, config);
    acr = std::make_unique<NvTegraAcrBoot>(gpu.arena, *pmu, c);
  }

  // The HS ACR: its data (the ACR descriptor at +0x200 of the image's data) names the blob; the blob's WPR headers list the managed falcons.
  void hs(FakeNvFalcon& m) {
    const Bytes d = m.dmem(0, 0x40);
    const uint8_t* data = hardware::driver::dma_pointer(uint64_t{le32(d, 0x3c)} << 8);   // the original BL descriptor: data base >> 8
    seen_blob_size = le32(data + 0x240);
    seen_blob = (uint64_t{le32(data + 0x24c)} << 32) | le32(data + 0x248);
    const uint8_t* blob = hardware::driver::dma_pointer(seen_blob);
    seen_ids.clear();
    for (uint32_t i = 0; i < 4; ++i) {
      const uint32_t id = le32(blob + 20 * i);
      seen_ids.push_back(id);
      if (id == kWprEnd) break;
    }
    wpr_start += wpr_skew;
    m.halt(hs_result);
  }

  Chip chip;
  FakeNvGpu gpu;
  Files files;
  Memory memory;
  NvFalconConfig config;
  std::unique_ptr<FakeNvFalcon> model;
  std::unique_ptr<FakeNvFalconRtos> fw;
  std::function<void(FakeNvFalcon&)> rtos_start;
  std::unique_ptr<NvFalcon> pmu;
  std::unique_ptr<NvTegraAcrBoot> acr;
  std::vector<Bytes> commands;
  uint64_t wpr_start = 0x80000000ull, wpr_end = 0x80100000ull, wpr_skew = 0;
  uint32_t wpr_error = 0, hs_result = 0, hs_runs = 0;
  bool hs_next = true;
  uint32_t seen_blob_size = 0;
  uint64_t seen_blob = 0;
  std::vector<uint32_t> seen_ids;
};

void test_initialize() {
  Rig rig(Chip::Gm20b);
  CHECK(rig.acr->load_firmware(rig.files) == E::kEperm && rig.acr->boot() == E::kEperm && rig.acr->bootstrap_gr() == E::kEperm);
  CHECK(!rig.acr->initialize(nullptr));
  {
    NvTegraAcrBoot gk20a(rig.gpu.arena, *rig.pmu, Chip::Gk20a);   // no ACR on GK20A
    CHECK(!gk20a.initialize(&rig.memory));
  }
  {
    NvFalconChip fc;
    (void)nv_falcon_chip(0x12b, &fc);
    NvFalconConfig fecs;
    (void)nv_falcon_config(fc, NvFalconEngine::Fecs, {}, &fecs);
    NvFalcon not_pmu(rig.gpu.bar, rig.gpu.time, fecs);
    NvTegraAcrBoot wrong(rig.gpu.arena, not_pmu, Chip::Gm20b);
    CHECK(!wrong.initialize(&rig.memory));
  }
  CHECK(rig.acr->initialize(&rig.memory) && !rig.acr->initialize(&rig.memory));
  CHECK(rig.acr->managed_falcons() == ((1u << kLsfPmu) | (1u << kLsfFecs)));
  Rig gp(Chip::Gp10b);
  CHECK(gp.acr->initialize(&gp.memory) && gp.acr->managed_falcons() == ((1u << kLsfPmu) | (1u << kLsfFecs) | (1u << kLsfGpccs)));
}

void test_firmware() {
  {
    Rig rig(Chip::Gm20b);
    CHECK(rig.acr->initialize(&rig.memory));
    CHECK(rig.acr->load_firmware(rig.files) == 0);
    CHECK(rig.acr->file(NvTegraAcrFile::FecsInst).size() == 0x1800 && rig.acr->file(NvTegraAcrFile::GpccsInst).empty());
    CHECK(rig.acr->file(NvTegraAcrFile::Count).empty());
    // A missing file is named.
    rig.files.map.erase(rig.files.dir + "pmu/sig.bin");
    CHECK(rig.acr->load_firmware(rig.files) == E::kEnoent && rig.acr->missing() == NvTegraAcrFile::PmuSig);
    CHECK(rig.acr->file(NvTegraAcrFile::AcrLoad).empty() && rig.acr->boot() == E::kEperm);
  }
  // Every truncation of each parsed file: loaded or refused with -EINVAL, never more.
  const char* parsed[] = {"acr/bl.bin", "acr/ucode_load.bin", "pmu/desc.bin", "pmu/sig.bin", "gr/fecs_bl.bin", "gr/fecs_sig.bin", "gr/gpccs_bl.bin"};
  for (const char* name : parsed) {
    Rig rig(Chip::Gp10b);
    CHECK(rig.acr->initialize(&rig.memory));
    const Bytes original = rig.files.at(name);
    uint32_t refused = 0;
    for (size_t n = 1; n < original.size(); n += (original.size() > 0x200 ? 7 : 1)) {
      rig.files.at(name) = Bytes(original.begin(), original.begin() + static_cast<long>(n));
      const int r = rig.acr->load_firmware(rig.files);
      CHECK(r == 0 || r == E::kEinval);
      refused += r != 0;
    }
    CHECK(refused > 0);
    rig.files.at(name) = original;
    CHECK(rig.acr->load_firmware(rig.files) == 0);
  }
  // Every single-bit flip in the headers and descriptors of each parsed file (its first 256 bytes): loaded or refused with -EINVAL, never a
  // read outside the file (ASan) and never another error.
  for (const char* name : parsed) {
    Rig rig(Chip::Gp10b);
    CHECK(rig.acr->initialize(&rig.memory));
    const Bytes original = rig.files.at(name);
    const size_t bits = (original.size() < 0x100 ? original.size() : 0x100) * 8;
    for (size_t bit = 0; bit < bits; ++bit) {   // (a signature file has no field to check: its flips all load)
      Bytes flipped = original;
      flipped[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
      rig.files.at(name) = flipped;
      const int r = rig.acr->load_firmware(rig.files);
      CHECK(r == 0 || r == E::kEinval);
    }
    rig.files.at(name) = original;
    CHECK(rig.acr->load_firmware(rig.files) == 0);
  }
  {
    // The PMU image smaller than its descriptor says.
    Rig rig(Chip::Gm20b);
    CHECK(rig.acr->initialize(&rig.memory));
    rig.files.at("pmu/image.bin").resize(0x800);
    CHECK(rig.acr->load_firmware(rig.files) == E::kEinval && rig.acr->missing() == NvTegraAcrFile::PmuDesc);
  }
  {
    // A bit flip in the bootloader's start tag that makes it more than 16 bits.
    Rig rig(Chip::Gm20b);
    CHECK(rig.acr->initialize(&rig.memory));
    rig.files.at("gr/fecs_bl.bin")[0x22] = 0x01;
    CHECK(rig.acr->load_firmware(rig.files) == E::kEinval && rig.acr->missing() == NvTegraAcrFile::FecsBootloader);
  }
}

bool clean(const Rig& rig) {
  bool ok = true;
  for (const auto& v : rig.model->violations()) {
    printf("  violation: %s\n", v.c_str());
    ok = false;
  }
  return ok;
}

void test_boot_gm20b() {
  Rig rig(Chip::Gm20b);
  CHECK(rig.acr->initialize(&rig.memory) && rig.acr->load_firmware(rig.files) == 0);
  CHECK(rig.acr->boot() == 0 && rig.acr->booted());
  // The HS ACR was given the blob, which lists the PMU and FECS and ends.
  CHECK(rig.hs_runs == 1 && rig.seen_blob_size == rig.acr->blob_bytes() && rig.seen_blob != 0);
  CHECK(rig.seen_ids == (std::vector<uint32_t>{kLsfPmu, kLsfFecs, kWprEnd}));
  CHECK(rig.acr->wpr().start == 0x80000000ull && rig.acr->wpr().end == 0x80100000ull);
  // The ACR instance block was bound for the bootloader's DMA.
  CHECK(!rig.gpu.bar.writes_to(rig.config.pmu_bind ? rig.config.base + reg::kPmuNewInstblk : rig.config.base + reg::kNxtctx).empty());
  // The RTOS: nv_pmu_args with secure_mode at the top of DMEM, then INIT_WPR_REGION {region 1} and BOOTSTRAP_FALCON FECS (reset).
  CHECK(rig.commands.size() == 2 && rig.commands[0][4] == 0x00 && FakeNvFalconRtos::get32(rig.commands[0], 8) == 1);
  CHECK(rig.commands[1][4] == 0x01 && FakeNvFalconRtos::get32(rig.commands[1], 0x0c) == kLsfFecs && FakeNvFalconRtos::get32(rig.commands[1], 8) == 0);
  CHECK(rig.memory.live() == 2 && rig.memory.bad_frees == 0);
  // After a GR reset: BOOTSTRAP again, the PMU stays up.
  CHECK(rig.acr->bootstrap_gr() == 0 && rig.commands.size() == 3 && rig.commands[2][4] == 0x01);
  CHECK(rig.acr->pmu_interrupt() == 0);
  // Boot again (resume): the memory is reused.
  rig.hs_next = true;
  const uint32_t allocations = rig.memory.allocations;
  CHECK(rig.acr->boot() == 0 && rig.memory.allocations == allocations && rig.hs_runs == 2);
  CHECK(clean(rig));
  rig.acr->shutdown();
  CHECK(!rig.acr->booted() && rig.memory.live() == 0 && rig.acr->bootstrap_gr() == E::kEperm);
}

void test_boot_gp10b() {
  Rig rig(Chip::Gp10b);
  CHECK(rig.acr->initialize(&rig.memory) && rig.acr->load_firmware(rig.files) == 0 && rig.acr->boot() == 0);
  CHECK(rig.seen_ids == (std::vector<uint32_t>{kLsfPmu, kLsfFecs, kLsfGpccs, kWprEnd}));
  // BOOTSTRAP_MULTIPLE_FALCONS: FECS and GPCCS, reset, no VA mask, WPR base 0.
  CHECK(rig.commands.size() == 2 && rig.commands[1][4] == 0x03 && FakeNvFalconRtos::get32(rig.commands[1], 0x0c) == 0xc);
  CHECK(rig.acr->file(NvTegraAcrFile::GpccsSig).size() == 76);
  CHECK(clean(rig));
}

void test_boot_failures() {
  {
    // A carve-out smaller than the blob: nothing runs.
    Rig rig(Chip::Gm20b);
    rig.wpr_end = rig.wpr_start + 0x1000;
    CHECK(rig.acr->initialize(&rig.memory) && rig.acr->load_firmware(rig.files) == 0);
    CHECK(rig.acr->boot() == E::kErange && rig.hs_runs == 0 && !rig.acr->booted() && rig.commands.empty());
  }
  {
    // The HS ACR fails: the PMU is disabled again.
    Rig rig(Chip::Gm20b);
    rig.hs_result = 0xbad;
    CHECK(rig.acr->initialize(&rig.memory) && rig.acr->load_firmware(rig.files) == 0);
    CHECK(rig.acr->boot() == E::kEio && !rig.acr->booted() && rig.commands.empty());
    // A second try after the cause is gone works with the same memory.
    rig.hs_result = 0;
    rig.hs_next = true;
    CHECK(rig.acr->boot() == 0 && rig.memory.live() == 2);
  }
  {
    // The memory controller protects other bounds after the ACR ran.
    Rig rig(Chip::Gm20b);
    rig.wpr_skew = 0x20000;
    CHECK(rig.acr->initialize(&rig.memory) && rig.acr->load_firmware(rig.files) == 0);
    CHECK(rig.acr->boot() == E::kEio && rig.commands.empty());
  }
  {
    // The RTOS refuses the WPR region; the RTOS never posts its init message.
    Rig rig(Chip::Gm20b);
    rig.wpr_error = 1;
    CHECK(rig.acr->initialize(&rig.memory) && rig.acr->load_firmware(rig.files) == 0);
    CHECK(rig.acr->boot() == E::kEio && !rig.acr->booted() && rig.commands.size() == 1);
    rig.wpr_error = 0;
    rig.hs_next = true;
    rig.fw->auto_init = false;
    CHECK(rig.acr->boot() == E::kEtimedout && !rig.acr->booted());
  }
  {
    // No memory for the blob or the HS copy.
    Rig rig(Chip::Gp10b);
    rig.memory.fail = true;
    CHECK(rig.acr->initialize(&rig.memory) && rig.acr->load_firmware(rig.files) == 0);
    CHECK(rig.acr->boot() == E::kEnomem && rig.hs_runs == 0 && rig.memory.live() == 0);
  }
}

// BOOTSTRAP from one thread while another services the PMU's interrupt (real threads): every command is answered, none is lost.
void test_threads() {
  Rig rig(Chip::Gm20b);
  CHECK(rig.acr->initialize(&rig.memory) && rig.acr->load_firmware(rig.files) == 0 && rig.acr->boot() == 0);
  constexpr uint32_t kRounds = 60;
  std::atomic<bool> done{false};
  std::thread sender([&] {
    for (uint32_t r = 0; r < kRounds; ++r) CHECK(rig.acr->bootstrap_gr() == 0);
    done = true;
  });
  std::thread interrupt([&] {
    while (!done) {
      const int r = rig.acr->pmu_interrupt();
      CHECK(r == 0);
    }
  });
  sender.join();
  interrupt.join();
  CHECK(rig.commands.size() == 2 + kRounds && rig.acr->booted());
  CHECK(clean(rig));
}

}  // namespace

int main() {
  test_initialize();
  test_firmware();
  test_boot_gm20b();
  test_boot_gp10b();
  test_boot_failures();
  test_threads();
  if (g_failed) {
    printf("NvTegraAcrTest: %d check(s) failed\n", g_failed.load());
    return 1;
  }
  printf("NvTegraAcrTest: all passed\n");
  return 0;
}
