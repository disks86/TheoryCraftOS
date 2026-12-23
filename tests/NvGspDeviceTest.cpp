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

// The unit's library interface, NvGspDevice (GspRm.md 7 to 7.5, 14, 15.1), against the whole-GPU model of tests/FakeNvGspFirmware.hpp and
// firmware files built as linux-firmware ships them (tests/FakeNvGspFiles.hpp): a cold boot and an unload on every boot path (Turing with
// the generic bootloader, GA100 without FRTS, GA10x, AD10x with the scrubber, GH100 and GB20x through FSP) and both versions; the version
// fallback and the missing or malformed file reported by name; each step failing, with the GPU brought back down and every buffer given
// back, or the device left Failed (memory kept until it is destroyed) when the GPU could not be brought down; out of memory at every
// allocation; the events routed to the family unit; the calls refused in the wrong state.
#include <stdio.h>
#include <string.h>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "FakeNvGspFiles.hpp"
#include "FakeNvGspFirmware.hpp"
#include "FakeNvGspImages.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspDevice.hpp"
#include "RegisterModel.hpp"

using namespace hardware::nv_gsp;
using drivertest::DmaArena;
using drivertest::FakeNvGspGpu;
using drivertest::NvGspFiles;
using drivertest::NvGspImages;
using drivertest::RegisterModel;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

using Bytes = std::vector<uint8_t>;
using S = NvGspDeviceStatus;
using St = NvGspDeviceState;

struct Target {
  uint16_t chip_id;
  int family;
  const char* signature;   // the .fwsignature_ suffix
};
constexpr Target kTu104{0x164, 0, "tu10x"}, kGa100{0x170, 2, "ga100"}, kGa104{0x174, 3, "ga10x"}, kAd104{0x194, 4, "ad10x"},
    kGh100{0x180, 5, "gh100"}, kGb202{0x1b2, 7, "gb20x"};

// The files of one chip and version, by the names nv_gsp_firmware_name gives (checked against the document in NvGspFirmwareTest).
struct Files {
  std::vector<std::string> names;
  std::vector<Bytes> bytes;
  Bytes rm_image = NvGspFiles::fill(0x5000, 0x17);

  void add(const NvGspChip& chip, NvGspVersion version, NvGspImage image, Bytes file) {
    NvGspFirmwareName name;
    if (!nv_gsp_firmware_name(chip, version, image, &name)) return;
    names.emplace_back(name.text, name.length);
    bytes.push_back(std::move(file));
  }
  void version(const NvGspChip& chip, NvGspVersion version, int family) {
    add(chip, version, NvGspImage::Gsp, NvGspFiles::rm_file(version == NvGspVersion::R570 ? "570.144" : "535.113.01", rm_image));
    add(chip, version, NvGspImage::Bootloader, NvGspFiles::bootloader_file(NvGspFiles::fill(0x3000, 5)));
    if (family <= 4) {
      add(chip, version, NvGspImage::BooterLoad, NvGspFiles::hs_file(NvGspFiles::kTagBooterLoad));
      add(chip, version, NvGspImage::BooterUnload, NvGspFiles::hs_file(NvGspFiles::kTagBooterUnload));
      add(chip, version, NvGspImage::GenericBootloader570, NvGspFiles::generic_bootloader_file());
      if (version == NvGspVersion::R535) add(chip, version, NvGspImage::GenericBootloaderAcr, NvGspFiles::generic_bootloader_file());
      add(chip, version, NvGspImage::Scrubber, NvGspFiles::hs_file(NvGspFiles::kTagScrubber));
    } else {
      add(chip, version, NvGspImage::Fmc, NvGspFiles::fmc_file(family == 5 ? 1 : 2));
    }
  }
  void remove(const std::string& suffix) {
    for (size_t i = 0; i < names.size(); ++i) {
      if (names[i].size() >= suffix.size() && names[i].compare(names[i].size() - suffix.size(), suffix.size(), suffix) == 0) {
        names.erase(names.begin() + i);
        bytes.erase(bytes.begin() + i);
        return;
      }
    }
  }
  Bytes* find(const std::string& suffix) {
    for (size_t i = 0; i < names.size(); ++i) {
      if (names[i].size() >= suffix.size() && names[i].compare(names[i].size() - suffix.size(), suffix.size(), suffix) == 0) return &bytes[i];
    }
    return nullptr;
  }
};

class Source final : public hardware::driver::IFirmwareSource {
 public:
  explicit Source(const Files& files) : files_(files) {}
  bool read(StringView name, ByteBuffer& out) override {
    for (size_t i = 0; i < files_.names.size(); ++i) {
      if (!name.equals(StringView(files_.names[i].data(), files_.names[i].size()))) continue;
      out.clear();
      reads.push_back(files_.names[i]);
      return out.append(ConstByteView(files_.bytes[i].data(), files_.bytes[i].size()));
    }
    misses.push_back(std::string(name.data(), name.size()));
    return false;
  }
  std::vector<std::string> reads, misses;

 private:
  const Files& files_;
};

struct Events final : INvGspDeviceEvents {
  std::vector<std::string> seen;
  void on_notification(const NvGspRoutedEvent& e) override { seen.push_back("notify " + std::to_string(e.handle)); }
  void on_channel_error(uint32_t channel, const NvGspRcTriggered& rc) override {
    seen.push_back("channel " + std::to_string(channel) + " " + std::to_string(rc.except_type));
  }
  void on_mmu_fault_queued() override { seen.push_back("mmu"); }
  void on_os_error(const NvGspOsErrorLog& log) override { seen.push_back("xid " + std::to_string(log.xid)); }
};

// One GPU, its files and a device over them.
struct Rig {
  Target target;
  NvGspVersion version;
  DmaArena arena;
  FakeNvGspGpu gpu;
  NvGspImages::Fwsec fwsec;
  Files files;
  Source source{files};
  NvGspDeviceConfig config;

  Rig(Target t, NvGspVersion v, uint64_t vram_mib = 8192, uint64_t arena_bytes = 64ull << 20)
      : target(t), version(v), arena(arena_bytes), gpu(t.chip_id, t.family, v == NvGspVersion::R570, vram_mib), fwsec(t.family <= 2 ? 2 : 3) {
    files.version(chip(), v, t.family);
    config.bar0 = &gpu.bar0;
    config.time = &gpu.time;
    config.allocator = &arena;
    config.firmware = &source;
    config.system.bar0 = 0xf0000000;
    config.system.bar1 = 0xe0000000;
    config.system.vendor_id = 0x10de;
    config.system.device_id = 0x2484;
    if (t.family <= 4) {
      config.fwsec_section = NvGspImages::view(fwsec.section);
      config.pcat_length = NvGspImages::Fwsec::kPcat;
      config.fwsec_table_pointer = NvGspImages::Fwsec::kPcat + NvGspImages::Fwsec::kTable;
    }
  }
  const NvGspChip& chip() const { return *nv_gsp_chip_by_id(target.chip_id); }
  bool leak_free() const { return arena.live_device_allocations() == 0 && arena.live_heap_allocations() == 0; }
  // A stopped device has given back every DMA buffer (GSP can reach none of its memory); containers keep their small heap storage until
  // the device is destroyed.
  bool dma_free() const { return arena.live_device_allocations() == 0; }
};

void report(const NvGspDeviceResult& r) {
  printf("  boot: %s (step %s, boot %s, fsp %u, init %u/%u rpc %u, rm 0x%x; teardown %s at %s, rpc %u)\n", nv_gsp_device_status_name(r.status),
         nv_gsp_booter_step_name(r.booter_step), nv_gsp_boot_status_name(r.boot.status), unsigned(r.fsp.status), unsigned(r.init.status),
         unsigned(r.init.failed), unsigned(r.init.rpc), r.rm.rm_status, nv_gsp_power_status_name(r.teardown.status), nv_gsp_power_step_name(r.teardown.step),
         unsigned(r.teardown.rpc));
}

void print_violations(const FakeNvGspGpu& gpu) {
  for (const std::string& v : gpu.violations) printf("  violation: %s\n", v.c_str());
}

// --- cold boot and unload on every path

void test_boot_and_unload(Target target, NvGspVersion version) {
  Rig rig(target, version);
  Events events;
  {
    NvGspDevice device(rig.config);
    device.set_event_handler(&events);
    CHECK(device.state() == St::Stopped && strcmp(device.status_text(), "not started") == 0);
    const NvGspDeviceResult r = device.boot();
    if (!r.ok()) report(r);
    CHECK(r.ok() && device.running() && strcmp(device.status_text(), "running") == 0);
    print_violations(rig.gpu);
    if (!r.ok()) return;
    CHECK(rig.gpu.violations.empty());
    CHECK(device.version() == version && &device.chip() == &rig.chip());
    // The order of 7.2 / 7.3: FWSEC-FRTS (not on GA100), the booter (or the COT), GSP-RM, INIT_DONE.
    std::vector<std::string> expected;
    if (target.family <= 4) {
      if (target.family != 2) expected.push_back("fwsec frts");
      expected.push_back("booter_load");
    }
    expected.push_back("rm started");
    expected.push_back("init done");
    CHECK(rig.gpu.events == expected);
    // The sequencer ran before INIT_DONE was taken.
    CHECK_EQ(rig.gpu.bar0.peek(FakeNvGspGpu::kSequencerScratch), FakeNvGspGpu::kSequencerValue);
    CHECK(device.router().sequencer_runs() == 1);
    // Post-init and the host's objects.
    CHECK(device.internal().client == FakeNvGspGpu::kInternalClient && device.internal().subdevice == FakeNvGspGpu::kInternalSubdevice);
    CHECK(device.info().gsp_vector_valid && device.info().gsp_vector == 0x81);
    CHECK(device.client().created());
    CHECK(rig.gpu.allocated_classes == std::vector<uint32_t>({0x0, 0x80, 0x2080}));
    CHECK_EQ(device.vram().usable_end, rig.gpu.non_wpr_heap_offset() - 16 * kMiB);
    CHECK_EQ(device.vram().rm_reserved, 16 * kMiB);
    CHECK(device.display_present() == rig.chip().has_display);
    // FMC chips: the FMC's offsets recorded in the WPR metadata and the layout (8.5.3).
    if (target.family >= 5) {
      CHECK_EQ(device.layout().non_wpr_heap_offset, rig.gpu.fmc_non_wpr_heap_offset());
      CHECK_EQ(device.layout().frts_offset, rig.gpu.fmc_frts_offset());
      uint64_t recorded = 0;
      memcpy(&recorded, device.wpr_meta().data() + r570::GspFwWprMeta::kNonWprHeapOffset, 8);
      CHECK_EQ(recorded, rig.gpu.fmc_non_wpr_heap_offset());
    } else if (target.family != 2) {
      CHECK_EQ(device.layout().frts_offset, rig.gpu.frts_offset());
    }
    // 7.5 step 5: the RM image file and the bootloader copy are gone; what unload and resume need is kept.
    CHECK(device.firmware().rm().image.empty() && device.firmware().bootloader().image.empty());
    CHECK(device.firmware().bootloader().app_version == NvGspFiles::kBootloaderAppVersion);
    if (target.family <= 4) CHECK(!device.firmware().booter_unload().image.empty());
    CHECK(device.log(NvGspLog::Rm).size() == kGspLogBytes);
    // The GSP-RM boot RPCs came first.
    const auto commands = rig.gpu.commands();
    CHECK(commands.size() >= 2 && commands[0].function == FakeNvGspGpu::kSetSystemInfo && commands[1].function == FakeNvGspGpu::kSetRegistry);
    // The interrupt routine and the thread half.
    CHECK(device.drain() == NvGspRpcStatus::Ok);
    // Booting again is refused.
    CHECK(device.boot().status == S::BadArgument);

    // 15.1.
    const NvGspPowerResult u = device.unload();
    if (!u.ok()) printf("  unload: %s at %s\n", nv_gsp_power_status_name(u.status), nv_gsp_power_step_name(u.step));
    CHECK(u.ok() && device.state() == St::Stopped && strcmp(device.status_text(), "unloaded") == 0);
    CHECK(rig.gpu.freed_objects.size() == 3 && rig.gpu.freed_objects.back() == kClientHandleBase + 1);
    CHECK(!rig.gpu.wpr2_up());
    if (target.family <= 4) {
      CHECK(rig.gpu.events.size() >= 3 && rig.gpu.events[rig.gpu.events.size() - 3] == "unloading guest driver");
      CHECK(rig.gpu.events[rig.gpu.events.size() - 2] == "fwsec sb" && rig.gpu.events.back() == "booter_unload");
    } else {
      CHECK(rig.gpu.events.back() == "unloading guest driver");
    }
    CHECK(rig.dma_free());
    print_violations(rig.gpu);
    CHECK(rig.gpu.violations.empty());
    // Not running: every call refused.
    CHECK(device.unload().status == NvGspPowerStatus::BadArgument);
    CHECK(device.drain() == NvGspRpcStatus::NotInVersion);
    CHECK(!device.service_interrupt().ours);
    // And it boots again on the same object.
    const NvGspDeviceResult again = device.boot();
    if (!again.ok()) report(again);
    CHECK(again.ok());
  }
  CHECK(rig.leak_free());
}

// --- the firmware files

void test_versions() {
  {  // Only 535.113.01 installed: the fallback.
    Rig rig(kGa104, NvGspVersion::R535);
    NvGspDevice device(rig.config);
    const NvGspDeviceResult r = device.boot();
    CHECK(r.ok() && device.version() == NvGspVersion::R535);
    CHECK(!rig.source.misses.empty() && rig.source.misses[0] == "nvidia/ga104/gsp/gsp-570.144.bin");
  }
  {  // Nothing installed: the preferred version's first file is named.
    Rig rig(kGa104, NvGspVersion::R570);
    rig.files.names.clear();
    rig.files.bytes.clear();
    NvGspDevice device(rig.config);
    const NvGspDeviceResult r = device.boot();
    CHECK(r.status == S::NoFirmware && strcmp(r.firmware.text, "nvidia/ga104/gsp/gsp-570.144.bin") == 0);
    CHECK(strcmp(device.status_text(), "no firmware: nvidia/ga104/gsp/gsp-570.144.bin") == 0);
    CHECK(device.state() == St::Stopped && rig.leak_free());
    CHECK(rig.gpu.events.empty());
  }
  {  // GH100 has no 535.113.01, so asking for it finds nothing to load.
    Rig rig(kGh100, NvGspVersion::R570);
    rig.config.version = NvGspVersion::R535;
    NvGspDevice device(rig.config);
    CHECK(device.boot().status == S::NoFirmware);
  }
  {  // A forced version.
    Rig rig(kGa104, NvGspVersion::R535);
    rig.files.version(rig.chip(), NvGspVersion::R570, rig.target.family);
    rig.config.version = NvGspVersion::R535;
    NvGspDevice device(rig.config);
    const NvGspDeviceResult r = device.boot();
    if (!r.ok()) report(r);
    CHECK(r.ok() && device.version() == NvGspVersion::R535);
  }
  {  // booter_unload missing.
    Rig rig(kGa104, NvGspVersion::R570);
    rig.files.remove("booter_unload-570.144.bin");
    NvGspDevice device(rig.config);
    const NvGspDeviceResult r = device.boot();
    CHECK(r.status == S::NoFirmware && strcmp(r.firmware.text, "nvidia/ga104/gsp/booter_unload-570.144.bin") == 0);
  }
  {  // Turing: the generic bootloader from acr/bl.bin when the 570.144 file is absent; neither: named by acr/bl.bin.
    Rig rig(kTu104, NvGspVersion::R570);
    rig.files.remove("gen_bootloader-570.144.bin");
    rig.files.add(rig.chip(), NvGspVersion::R570, NvGspImage::GenericBootloaderAcr, NvGspFiles::generic_bootloader_file());
    NvGspDevice device(rig.config);
    CHECK(device.boot().ok() && device.firmware().generic_bootloader() != nullptr);
    CHECK(rig.source.misses.size() == 1 && rig.source.misses[0] == "nvidia/tu104/gsp/gen_bootloader-570.144.bin");
    Rig none(kTu104, NvGspVersion::R570);
    none.files.remove("gen_bootloader-570.144.bin");
    NvGspDevice other(none.config);
    const NvGspDeviceResult r = other.boot();
    CHECK(r.status == S::NoFirmware && strstr(r.firmware.text, "acr/bl.bin") != nullptr);
  }
  {  // GA100 has no acr/bl.bin: the missing 570.144 bootloader is named.
    Rig rig(kGa100, NvGspVersion::R570);
    rig.files.remove("gen_bootloader-570.144.bin");
    NvGspDevice device(rig.config);
    const NvGspDeviceResult r = device.boot();
    CHECK(r.status == S::NoFirmware && strcmp(r.firmware.text, "nvidia/ga100/gsp/gen_bootloader-570.144.bin") == 0);
  }
  {  // Malformed files: the RM image, the booter, the FMC.
    for (const char* which : {"gsp-570.144.bin", "booter_load-570.144.bin"}) {
      Rig rig(kGa104, NvGspVersion::R570);
      rig.files.find(which)->resize(40);
      NvGspDevice device(rig.config);
      const NvGspDeviceResult r = device.boot();
      CHECK(r.status == S::BadFirmware && r.firmware_error != NvGspFirmwareError::None && strstr(r.firmware.text, which) != nullptr);
      CHECK(strstr(device.status_text(), "malformed firmware: ") == device.status_text());
      CHECK(rig.leak_free() && rig.gpu.events.empty());
    }
    Rig rig(kGb202, NvGspVersion::R570);
    Bytes& fmc = *rig.files.find("fmc-570.144.bin");
    fmc[fmc.size() - 1] ^= 1;   // the CRC of the image
    NvGspDevice device(rig.config);
    CHECK(device.boot().status == S::BadFirmware);
  }
}

// --- failures before, during and after the firmware starts

void test_failures() {
  {  // Not a GSP chip; a dead device; a bad configuration.
    Rig rig(kGa104, NvGspVersion::R570);
    rig.gpu.bar0.poke(0xa00, 0x0e0u << 20);
    NvGspDevice device(rig.config);
    CHECK(device.boot().status == S::NotGspChip);
    rig.gpu.bar0.poke(0xa00, 0xffffffff);
    CHECK(device.boot().status == S::NotGspChip && rig.leak_free());
    NvGspDeviceConfig bad = rig.config;
    bad.firmware = nullptr;
    NvGspDevice none(bad);
    CHECK(none.boot().status == S::BadArgument);
    bad = rig.config;
    bad.system.pci_device = 32;
    NvGspDevice slot(bad);
    CHECK(slot.boot().status == S::BadArgument);
    bad = rig.config;
    bad.registry_dwords = "=1";
    NvGspDevice registry(bad);
    rig.gpu.bar0.poke(0xa00, 0x174u << 20);
    const NvGspDeviceResult rr = registry.boot();
    if (rr.status != S::BadArgument) report(rr);
    CHECK(rr.status == S::BadArgument && rig.dma_free());
  }
  {  // The GPU's own boot never finished; WPR2 left set by an earlier driver.
    Rig rig(kGa104, NvGspVersion::R570);
    rig.gpu.bar0.poke(0x118234, 0x7);
    NvGspDevice device(rig.config);
    NvGspDeviceResult r = device.boot();
    CHECK(r.status == S::Prepare && r.prepare == NvGspPrepareStatus::Timeout && rig.leak_free());
    rig.gpu.bar0.poke(0x118234, 0xff);
    rig.gpu.bar0.poke(FakeNvGspGpu::kWpr2Hi, 0x10);
    r = device.boot();
    CHECK(r.status == S::Prepare && r.prepare == NvGspPrepareStatus::Wpr2Set && rig.leak_free() && rig.gpu.events.empty());
  }
  {  // No FWSEC in the VBIOS.
    Rig rig(kGa104, NvGspVersion::R570);
    rig.config.fwsec_section = ConstByteView();
    NvGspDevice device(rig.config);
    const NvGspDeviceResult r = device.boot();
    CHECK(r.status == S::NoFwsec && r.fwsec == NvGspFwsecStatus::NoTable && rig.leak_free());
  }
  {  // Too little VRAM for the layout.
    Rig rig(kGa104, NvGspVersion::R570, 64);
    NvGspDevice device(rig.config);
    const NvGspDeviceResult r = device.boot();
    CHECK(r.status == S::Layout && r.layout != NvGspLayoutError::None && rig.dma_free());
  }
  struct Booter {
    const char* name;
    void (*arm)(FakeNvGspGpu&);
    S status;
    NvGspBooterStep step;
    bool reaches_rm;
  };
  const Booter cases[] = {
      {"FRTS error", [](FakeNvGspGpu& g) { g.frts_error = 0x12; }, S::Boot, NvGspBooterStep::Frts, false},
      {"no WPR2", [](FakeNvGspGpu& g) { g.frts_no_wpr2 = true; }, S::Boot, NvGspBooterStep::Frts, false},
      {"booter error", [](FakeNvGspGpu& g) { g.booter_error = 0x55; }, S::Boot, NvGspBooterStep::BooterLoad, false},
      {"never active", [](FakeNvGspGpu& g) { g.never_active = true; }, S::Boot, NvGspBooterStep::StartRm, false},
      {"no INIT_DONE", [](FakeNvGspGpu& g) { g.no_init_done = true; }, S::PostInit, NvGspBooterStep::None, true},
      {"static info", [](FakeNvGspGpu& g) { g.static_info_status = 0x1f; }, S::PostInit, NvGspBooterStep::None, true},
      {"no usable VRAM", [](FakeNvGspGpu& g) { g.no_usable_region = true; }, S::BadReply, NvGspBooterStep::None, true},
      {"device object", [](FakeNvGspGpu& g) { g.alloc_status_class = 0x80; }, S::Objects, NvGspBooterStep::None, true},
  };
  for (const Booter& c : cases) {
    Rig rig(kGa104, NvGspVersion::R570);
    c.arm(rig.gpu);
    {
      NvGspDevice device(rig.config);
      const NvGspDeviceResult r = device.boot();
      if (r.status != c.status || r.booter_step != c.step || device.state() != St::Stopped) {
        printf("  teardown %s at %s; events:", nv_gsp_power_status_name(r.teardown.status), nv_gsp_power_step_name(r.teardown.step));
        for (const std::string& e : rig.gpu.events) printf(" [%s]", e.c_str());
        printf("\n");
        printf("  case %s:\n", c.name);
        report(r);
      }
      CHECK(r.status == c.status && r.booter_step == c.step);
      // Brought back down: WPR2 gone, the memory given back, the device usable again.
      CHECK(device.state() == St::Stopped && !r.needs_reset);
      CHECK(!rig.gpu.wpr2_up() && rig.dma_free());
      // FWSEC-SB always; booter_unload only when WPR2 was made (15.1 step 4 skips it otherwise).
      CHECK(rig.gpu.events.back() == (c.step == NvGspBooterStep::Frts ? "fwsec sb" : "booter_unload"));
      bool unloaded = false;
      for (const std::string& e : rig.gpu.events) unloaded |= e == "unloading guest driver";
      CHECK(unloaded == c.reaches_rm);
    }
    CHECK(rig.leak_free());
  }
  {  // The teardown cannot take WPR2 down: Failed, memory kept until the device goes.
    Rig rig(kGa104, NvGspVersion::R570);
    rig.gpu.booter_error = 0x55;
    rig.gpu.booter_unload_keeps_wpr2 = true;
    {
      NvGspDevice device(rig.config);
      const NvGspDeviceResult r = device.boot();
      CHECK(r.status == S::Boot && r.needs_reset && device.state() == St::Failed);
      CHECK(rig.arena.live_device_allocations() != 0);
      CHECK(device.boot().status == S::BadArgument);
      CHECK(device.unload().status == NvGspPowerStatus::BadArgument);
    }
    CHECK(rig.leak_free());
  }
  {  // FSP refuses the COT: nothing ran, nothing to undo.
    Rig rig(kGb202, NvGspVersion::R570);
    rig.gpu.fsp_error = 0x33;
    NvGspDevice device(rig.config);
    const NvGspDeviceResult r = device.boot();
    CHECK(r.status == S::Fsp && r.fsp.status == NvGspFspStatus::FspError && r.fsp.code == 0x33);
    CHECK(device.state() == St::Stopped && rig.dma_free());
  }
  {  // The FMC never releases the lockdown: it may still run, so the device is Failed.
    Rig rig(kGb202, NvGspVersion::R570);
    rig.gpu.fmc_never_released = true;
    {
      NvGspDevice device(rig.config);
      const NvGspDeviceResult r = device.boot();
      CHECK(r.status == S::Fsp && r.fsp.status == NvGspFspStatus::LockdownTimeout && r.needs_reset && device.state() == St::Failed);
      CHECK(strcmp(device.status_text(), nv_gsp_device_status_name(S::Fsp)) == 0);
    }
    CHECK(rig.leak_free());
  }
  {  // FMC chips after INIT_DONE: unloaded and halted, so Stopped; one that never halts is Failed.
    Rig rig(kGh100, NvGspVersion::R570);
    rig.gpu.static_info_status = 0x1f;
    NvGspDevice device(rig.config);
    const NvGspDeviceResult r = device.boot();
    if (r.status != S::PostInit || device.state() != St::Stopped) report(r);
    CHECK(r.status == S::PostInit && device.state() == St::Stopped && rig.dma_free());
    Rig stuck(kGh100, NvGspVersion::R570);
    stuck.gpu.static_info_status = 0x1f;
    stuck.gpu.fmc_never_halts = true;
    {
      NvGspDevice other(stuck.config);
      CHECK(other.boot().needs_reset && other.state() == St::Failed);
    }
    CHECK(stuck.leak_free());
  }
  {  // An unload that leaves WPR2 up: Failed.
    Rig rig(kGa104, NvGspVersion::R570);
    {
      NvGspDevice device(rig.config);
      CHECK(device.boot().ok());
      rig.gpu.booter_unload_keeps_wpr2 = true;
      CHECK(!device.unload().ok() && device.state() == St::Failed);
      CHECK(strcmp(device.status_text(), "unload failed: the GPU needs a reset") == 0);
    }
    CHECK(rig.leak_free());
  }
}

// --- out of memory at every allocation

// Fails exactly the n-th allocation from now (of any kind) and none after it, so that what the device does to recover also runs; counts
// them all.
class OneFailure final : public allocators::IAllocator {
 public:
  explicit OneFailure(allocators::IAllocator& inner) : inner_(inner) {}
  void fail_at(int64_t n) { fail_at_ = n; }
  uint64_t count() const { return count_; }
  void* allocate(uint64_t size) override { return take() ? inner_.allocate(size) : nullptr; }
  void* allocate_aligned(uint64_t size, uint64_t alignment) override { return take() ? inner_.allocate_aligned(size, alignment) : nullptr; }
  void* allocate_dma(uint64_t size, uint64_t alignment) override { return take() ? inner_.allocate_dma(size, alignment) : nullptr; }
  void* allocate_device(uint64_t size, uint64_t alignment) override { return take() ? inner_.allocate_device(size, alignment) : nullptr; }
  void deallocate(void* pointer) override { inner_.deallocate(pointer); }

 private:
  bool take() { return static_cast<int64_t>(count_++) != fail_at_; }
  allocators::IAllocator& inner_;
  uint64_t count_ = 0;
  int64_t fail_at_ = -1;
};

void test_out_of_memory(Target target, NvGspVersion version) {
  // How many allocations a whole boot makes.
  uint64_t total = 0;
  {
    Rig rig(target, version);
    OneFailure counting(rig.arena);
    rig.config.allocator = &counting;
    NvGspDevice device(rig.config);
    CHECK(device.boot().ok());
    total = counting.count();
    CHECK(device.unload().ok());
  }
  for (uint64_t n = 0; n < total; ++n) {
    Rig rig(target, version);
    OneFailure failing(rig.arena);
    failing.fail_at(static_cast<int64_t>(n));
    rig.config.allocator = &failing;
    {
      NvGspDevice device(rig.config);
      const NvGspDeviceResult r = device.boot();
      // The failed allocation is reported as such, or as what it broke: a firmware file whose buffer could not grow (the source cannot
      // tell that apart from an absent file), an RPC whose message or reply could not be stored, a step of the boot that needed memory.
      const bool expected = r.ok() || r.status == S::OutOfMemory || r.status == S::NoFirmware || r.status == S::PostInit || r.status == S::Objects ||
                            r.status == S::Rpc || r.status == S::Boot || r.status == S::Fsp;
      if (!expected) report(r);
      CHECK(expected);
      // One failure is never fatal to the GPU: it is brought back down (or the allocation was not needed).
      if (!r.ok() && (device.state() != St::Stopped || !rig.dma_free())) {
        printf("  allocation %llu: state %u\n", (unsigned long long)n, unsigned(device.state()));
        report(r);
      }
      if (!r.ok()) CHECK(device.state() == St::Stopped && rig.dma_free());
      if (r.ok()) CHECK(device.unload().ok());
    }
    CHECK(rig.leak_free());
  }
  printf("  out of memory: %llu allocations walked\n", (unsigned long long)total);
}

// --- events

void test_events(NvGspVersion version) {
  Rig rig(kGa104, version);
  Events events;
  NvGspDevice device(rig.config);
  device.set_event_handler(&events);
  CHECK(device.boot().ok());
  CHECK(device.channels().add(0xcafe0001, 0x1, 7));
  // RC_TRIGGERED for the registered channel and for an unknown one.
  Bytes rc(version == NvGspVersion::R570 ? 0x30 : 0x14, 0);
  rc[0] = 0x1;
  rc[4] = 7;
  rc[version == NvGspVersion::R570 ? 0x10 : 0x8] = 31;
  CHECK(rig.gpu.event(nv_gsp_event_number(version, Event::RcTriggered), rc));
  rc[4] = 9;
  CHECK(rig.gpu.event(nv_gsp_event_number(version, Event::RcTriggered), rc));
  // POST_EVENT for an object that is not the host's: counted, not handed on.
  Bytes post(0x1d, 0);
  post[0] = 0x01;
  post[3] = 0xc2;
  CHECK(rig.gpu.event(nv_gsp_event_number(version, Event::PostEvent), post));
  CHECK(rig.gpu.event(nv_gsp_event_number(version, Event::MmuFaultQueued), {}));
  Bytes log(version == NvGspVersion::R570 ? 0x110 : 0x10c, 0);
  log[0] = 79;
  CHECK(rig.gpu.event(nv_gsp_event_number(version, Event::OsErrorLog), log));
  CHECK(device.drain() == NvGspRpcStatus::Ok);
  CHECK(events.seen == std::vector<std::string>({"channel " + std::to_string(0xcafe0001u) + " 31", "mmu", "xid 79"}));
  CHECK(device.channels().dead(0xcafe0001));
  CHECK_EQ(device.unrouted_notifications(), 1);
  // The interrupt routine: SWGEN0 pending and routed to the host.
  rig.gpu.bar0.poke(FakeNvGspGpu::kGsp + 0x008, 0x40);
  rig.gpu.bar0.poke(FakeNvGspGpu::kGsp2 + 0x528, 0xff);
  rig.gpu.bar0.poke(FakeNvGspGpu::kGsp2 + 0x52c, 0x40);
  const NvGspIrqResult irq = device.service_interrupt();
  CHECK(irq.ours && irq.drain);
  CHECK(device.unload().ok());
  CHECK(device.channels().count() == 0);
}

// --- suspend and resume through the device (15.2, 15.3)

struct Preserved final : INvGspPreservedMemory {
  std::vector<std::string> calls;
  bool list_preserved_regions(List<NvGspVramRegion>& out) override {
    calls.push_back("list");
    return out.push_back(NvGspVramRegion{0x100000, 0x10000});
  }
  bool save_objects() override {
    calls.push_back("save");
    return true;
  }
  bool restore_objects() override {
    calls.push_back("restore");
    return true;
  }
};

void test_suspend_resume(Target target, NvGspVersion version) {
  // The S/R buffer holds the whole WPR2 region (some 100 MiB with the heap minimum): a larger arena.
  Rig rig(target, version, 8192, 384ull << 20);
  Preserved preserved;
  // GB20x: PCI configuration space with the vendor ID and the BAR firewall lifted (15.3 step 2).
  RegisterModel pci("pci", 4096);
  pci.poke(0, 0x10de);
  if (target.family == 7) {
    NvGspDeviceConfig missing = rig.config;
    NvGspDevice without(missing);
    CHECK(without.boot().ok() && without.suspend(preserved).ok());
    CHECK(without.resume(preserved).status == NvGspPowerStatus::BadArgument && without.state() == St::Suspended);
    rig.gpu.events.clear();
    preserved.calls.clear();
  }
  rig.config.pci_config = &pci;
  {
    NvGspDevice device(rig.config);
    CHECK(device.resume(preserved).status == NvGspPowerStatus::BadArgument);
    CHECK(device.suspend(preserved).status == NvGspPowerStatus::BadArgument);
    CHECK(device.boot().ok());
    rig.gpu.events.clear();
    const NvGspPowerResult s = device.suspend(preserved);
    if (!s.ok()) printf("  suspend: %s at %s (rpc %u)\n", nv_gsp_power_status_name(s.status), nv_gsp_power_step_name(s.step), unsigned(s.rpc));
    CHECK(s.ok() && device.state() == St::Suspended && strcmp(device.status_text(), "suspended") == 0);
    CHECK(!rig.gpu.rm_running() && !rig.gpu.wpr2_up());
    CHECK(preserved.calls == std::vector<std::string>({version == NvGspVersion::R570 ? "save" : "list"}));
    // While suspended: no RPCs, no interrupt work, no unload, no second suspend.
    CHECK(device.drain() == NvGspRpcStatus::NotInVersion && !device.service_interrupt().ours);
    CHECK(device.unload().status == NvGspPowerStatus::BadArgument && device.suspend(preserved).status == NvGspPowerStatus::BadArgument);
    const NvGspPowerResult r = device.resume(preserved);
    if (!r.ok()) printf("  resume: %s at %s (rpc %u)\n", nv_gsp_power_status_name(r.status), nv_gsp_power_step_name(r.step), unsigned(r.rpc));
    CHECK(r.ok() && device.running() && strcmp(device.status_text(), "running") == 0);
    CHECK(rig.gpu.rm_running());
    std::vector<std::string> expected = {"unloading guest driver"};
    if (target.family <= 4) {
      expected.push_back("fwsec sb");
      expected.push_back("booter_unload");
      expected.push_back("booter_load");
    }
    expected.push_back("rm resumed");
    expected.push_back("init done");
    CHECK(rig.gpu.events == expected);
    if (version == NvGspVersion::R570) CHECK(preserved.calls.back() == "restore");
    // The device works on: the client answers, and the unload brings everything back.
    CHECK(device.drain() == NvGspRpcStatus::Ok);
    const NvGspPowerResult u = device.unload();
    CHECK(u.ok() && device.state() == St::Stopped && rig.dma_free());
    print_violations(rig.gpu);
    CHECK(rig.gpu.violations.empty());
  }
  CHECK(rig.leak_free());
}

void test_resume_failure() {
  Rig rig(kGa104, NvGspVersion::R570, 8192, 384ull << 20);
  Preserved preserved;
  {
    NvGspDevice device(rig.config);
    CHECK(device.boot().ok());
    CHECK(device.suspend(preserved).ok());
    rig.gpu.booter_error = 0x66;
    const NvGspPowerResult r = device.resume(preserved);
    CHECK(!r.ok() && device.state() == St::Failed && strcmp(device.status_text(), "resume failed: the GPU needs a reset") == 0);
    CHECK(device.resume(preserved).status == NvGspPowerStatus::BadArgument && device.boot().status == S::BadArgument);
  }
  CHECK(rig.leak_free());
}

void test_names() {
  for (uint32_t s = 0; s <= static_cast<uint32_t>(S::Objects); ++s) CHECK(strcmp(nv_gsp_device_status_name(static_cast<S>(s)), "unknown") != 0);
}

}  // namespace

int main() {
  setvbuf(stdout, nullptr, _IONBF, 0);
  test_boot_and_unload(kGa104, NvGspVersion::R570);
  test_boot_and_unload(kGa104, NvGspVersion::R535);
  test_boot_and_unload(kAd104, NvGspVersion::R570);
  test_boot_and_unload(kTu104, NvGspVersion::R570);
  test_boot_and_unload(kTu104, NvGspVersion::R535);
  test_boot_and_unload(kGa100, NvGspVersion::R570);
  test_boot_and_unload(kGh100, NvGspVersion::R570);
  test_boot_and_unload(kGb202, NvGspVersion::R570);
  test_versions();
  test_failures();
  test_out_of_memory(kGa104, NvGspVersion::R570);
  test_out_of_memory(kGb202, NvGspVersion::R570);
  test_events(NvGspVersion::R535);
  test_events(NvGspVersion::R570);
  test_suspend_resume(kGa104, NvGspVersion::R570);
  test_suspend_resume(kGa104, NvGspVersion::R535);
  test_suspend_resume(kTu104, NvGspVersion::R570);
  test_suspend_resume(kGb202, NvGspVersion::R570);
  test_resume_failure();
  test_names();
  if (g_failed) {
    printf("NvGspDeviceTest: %d failed\n", g_failed);
    return 1;
  }
  printf("NvGspDeviceTest: all passed\n");
  return 0;
}
