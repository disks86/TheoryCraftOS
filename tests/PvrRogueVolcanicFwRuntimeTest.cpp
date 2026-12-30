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

// The PowerVR Volcanic firmware objects and protocol (PvrRogueVolcanicFwInit, PvrRogueVolcanicFwRuntime, PvrRogueVolcanicFwProtocol) against the firmware
// model of tests/FakePvrRogueVolcanicFw.hpp, which reaches the objects through the page tables with the Volcanic entry layout: the init values of section
// 8 for a META core with two firmware threads, a RISC-V core with one (and page-table parity) and cores with ray-acceleration clusters; the RISC-V firmware
// address regions; the boot wait and the boot stage; the compatibility block; the 1024-slot kernel CCB of 112-byte commands (publication order, wrap, a full
// ring, return slots); every command builder byte by byte against the companion's offsets; the MMU flush without Rogue's TLB bits; the POW handshake and
// the SPU-mask change of section 15; the interrupt counts of section 14; the firmware CCB drain and decoding; a hard reset; memory running out at every
// allocation. With tests/KernelStubs.cpp and src/Kernel/Sync.cpp (no threads): every wait runs on the virtual clock.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakePvrRogueVolcanicFw.hpp"
#include "RegisterModel.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueVolcanicFwRuntime.hpp"

using namespace hardware;
using namespace hardware::pvr_rogue;
using pvrtest::FakePvrRogueVolcanicFw;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr Bvnc kMeta{35, 3, 408, 101};      // BXM-8-256: META MTP219, two firmware threads, one SPU, bindless texture state
constexpr Bvnc kParity{72, 2, 408, 4039};   // RISC-V, one thread, MH_PARITY, one SPU, POWER_ISLAND_VERSION 6
constexpr Bvnc kRays{38, 6, 2448, 402};     // META, three SPUs, RAY_TRACING_ARCH 3 with RT_RAC_PER_SPU, POWER_ISLAND_VERSION 2
constexpr Bvnc kRaysV4{71, 2, 2448, 1212};  // RISC-V, two SPUs, RAY_TRACING_ARCH 3 with RT_RAC_PER_SPU, POWER_ISLAND_VERSION 4

struct Bench {
  drivertest::DmaArena arena;
  drivertest::RegisterModel regs{"volcanic", 0x40000};
  drivertest::FakeDriverTime time;
  PvrRogueVolcanicInfo info;
  PvrRogueFirmwareHeap heap{arena};
  PvrRogueVolcanicFwInit objects{arena};
  FakePvrRogueVolcanicFw* firmware = nullptr;
  PvrRogueVolcanicFwRuntime runtime;
  VolcanicInitError init_error = VolcanicInitError::NotReady;
  bool ok = false;

  explicit Bench(const Bvnc& bvnc, uint32_t os = 0, VolcanicFwInitInputs extra = {}) : runtime(regs, time, objects, os) {
    if (!PvrRogueVolcanicInfo::lookup(bvnc, info)) return;
    const bool riscv = info.processor() == FirmwareProcessor::RiscV;
    firmware = new FakePvrRogueVolcanicFw(riscv, volcanic_firmware_threads(info), info.has(VFeature::MhParity), regs, arena);
    firmware->bindless = info.has(VFeature::BindlessImageAndTextureState);
    firmware->all_spu = volcanic_all_spu_mask(info);
    firmware->fw_bvnc = bvnc.packed();
    if (heap.initialize(info.processor(), 40, true, info.has(VFeature::MhParity)) != FwMemoryError::None) return;
    VolcanicFwInitInputs inputs = extra;
    inputs.info = &info;
    if (inputs.core_clock_hz == 0) inputs.core_clock_hz = 800'000'000;
    if (inputs.soc_clock_hz == 0) inputs.soc_clock_hz = 400'000'000;
    init_error = objects.create(heap, inputs);
    if (init_error != VolcanicInitError::None) return;
    firmware->set_catalogue(heap.catalogue_physical());
    ok = true;
  }
  ~Bench() {
    objects.destroy();
    heap.shutdown();
    delete firmware;
  }
  bool boot() {
    time.at(3000, [this] { (void)firmware->boot(); });
    return runtime.wait_for_boot() == FwStatus::Ok;
  }
  void report() {
    if (!firmware) return;
    for (const std::string& v : firmware->violations()) printf("  violation: %s\n", v.c_str());
  }
};

uint32_t u32(const VolcanicCommand& c, uint32_t payload) { return ByteReader(c.bytes().subview(8 + payload, 4)).le32(); }
uint64_t u64(const VolcanicCommand& c, uint32_t payload) { return ByteReader(c.bytes().subview(8 + payload, 8)).le64(); }
uint8_t u8(const VolcanicCommand& c, uint32_t payload) { return c.bytes()[8 + payload]; }

void test_layouts_and_masks() {
  PvrRogueVolcanicInfo meta, parity, rays, rays4;
  CHECK(PvrRogueVolcanicInfo::lookup(kMeta, meta) && PvrRogueVolcanicInfo::lookup(kParity, parity));
  CHECK(PvrRogueVolcanicInfo::lookup(kRays, rays) && PvrRogueVolcanicInfo::lookup(kRaysV4, rays4));
  CHECK(volcanic_firmware_threads(meta) == 2 && volcanic_firmware_threads(rays) == 2);
  CHECK(volcanic_firmware_threads(parity) == 1 && volcanic_firmware_threads(rays4) == 1);
  const VolcanicFwLayout two = volcanic_fw_layout(meta), one = volcanic_fw_layout(parity);
  CHECK(two.threads == 2 && two.sysdata_bytes == 3904 && two.osdata_bytes == 1104 && two.tracebuf_bytes == 864);
  CHECK(two.osdata_interrupt_count.offset == 0x230 && two.osdata_kccb_executed.offset == 0x238 && two.osdata_power_sync.offset == 0x23C);
  CHECK(one.threads == 1 && one.sysdata_bytes == 3888 && one.osdata_bytes == 1096 && one.tracebuf_bytes == 440);
  CHECK(one.osdata_kccb_executed.offset == 0x234 && one.osdata_power_sync.offset == 0x238 && one.tracebuf_size_dwords.offset == 0x1B0);
  CHECK(one.sysdata_pow_state.offset == 0x8 && two.sysdata_pow_state.offset == 0x8);
  // Section 15: the SPU and RAC masks.
  CHECK(volcanic_all_spu_mask(meta) == 1 && volcanic_rac_count(meta) == 0 && volcanic_all_rac_mask(meta) == 0);
  CHECK(volcanic_all_spu_mask(rays) == 7 && volcanic_rac_count(rays) == 3 && volcanic_all_rac_mask(rays) == 7);
  CHECK(volcanic_all_spu_mask(rays4) == 3 && volcanic_rac_count(rays4) == 2 && volcanic_all_rac_mask(rays4) == 3);
  // Firmware addresses of a Volcanic RISC-V heap: regions 4 and 12; META as Rogue.
  FirmwareHeapLayout layout;
  CHECK(firmware_heap_layout(FirmwareProcessor::RiscV, &layout, true) && layout.volcanic && layout.size == 32ull << 20);
  CHECK(firmware_address(layout, 0x1234000, false) == 0x41234000u && firmware_address(layout, 0x1234000, true) == 0xC1234000u);
  CHECK(firmware_heap_layout(FirmwareProcessor::Meta, &layout, true));
  CHECK(firmware_address(layout, 0x1000, false) == (0x10001000u | 0xE0000000u) && firmware_address(layout, 0x1000, true) == 0x10001000u);
  CHECK(!firmware_heap_layout(FirmwareProcessor::Mips, &layout, true));
  CHECK(firmware_heap_layout(FirmwareProcessor::RiscV, &layout, false) && firmware_address(layout, 0x1000, false) == 0xD0001000u);
  // PT_PARITY: the parity of virtual ^ physical (bits typed by hand).
  CHECK(pte_parity(0x1000, 0x0) == (1ull << 63) && pte_parity(0x3000, 0x0) == 0 && pte_parity(0x1000, 0x1000) == 0);
  CHECK(pte_parity(0xE1C0000000ull, 0x80000000ull) == (1ull << 63));   // 0xE140000000: five bits set
}

void test_init_values(const Bvnc& bvnc) {
  Bench bench(bvnc);
  CHECK(bench.ok);
  if (!bench.ok) return;
  const PvrRogueVolcanicFwInit& o = bench.objects;
  const uint64_t config = bench.heap.layout().config_area;
  CHECK(config == 32ull * 1024 * 1024 - 192 * 1024);
  CHECK(o.connection().offset() == config && o.osinit().offset() == config + 64 * 1024 && o.sysinit().offset() == config + 128 * 1024);
  CHECK(o.osinit().size() == 128 && o.sysinit().size() == 544);
  CHECK(o.kccb().size() == 1024 * 112 && o.kccb_rtn().size() == 1024 * 4 && o.fwccb().size() == 32 * 112 && o.kccb_ctl().size() == 16);
  for (const PvrRogueFwObject* object : {&o.sysdata(), &o.osdata(), &o.kccb(), &o.fwccb(), &o.trace_ctl(), &o.gpu_util()}) {
    CHECK(object->offset() < config);
    if (bench.info.processor() == FirmwareProcessor::RiscV) CHECK((object->fw_address() >> 28) == 4);
    else CHECK((object->fw_address() & 0xE0000000u) == 0xE0000000u);
  }
  const uint32_t threads = volcanic_firmware_threads(bench.info);
  CHECK(o.layout().threads == threads && o.trace_buffer(0).valid() && o.trace_buffer(1).valid() == (threads == 2));

  // SYSINIT, section 8's table.
  CHECK(o.sysinit().read(vfwif::Sysinit::sFaultPhysAddr) == o.fault_page_physical());
  CHECK(o.sysinit().read(vfwif::Sysinit::sPDSExecBase) == 0xDA00000000ull && o.sysinit().read(vfwif::Sysinit::sUSCExecBase) == 0xE000000000ull);
  const bool bindless = bench.info.has(VFeature::BindlessImageAndTextureState);
  CHECK(o.sysinit().read(vfwif::Sysinit::sFBCDCStateTableBase) == (bindless ? 0xEC00000000ull : 0));
  CHECK(o.sysinit().read(vfwif::Sysinit::sTextureHeapBase) == (bindless ? 0xF000000000ull : 0));
  CHECK(o.sysinit().read(vfwif::Sysinit::sPDSIndirectHeapBase) == 0xED00000000ull);
  CHECK(o.sysinit().read(vfwif::Sysinit::bFirmwareStarted) == 0 && o.sysinit().read(vfwif::Sysinit::ui32MarkerVal) == 1);
  CHECK(o.sysinit().read(vfwif::Sysinit::eGPIOValidationMode) == 0);
  CHECK(o.sysinit().read(vfwif::Sysinit::ui32InitialCoreClockSpeed) == 800'000'000 && o.sysinit().read(vfwif::Sysinit::ui32InitialSOCClockSpeed) == 400'000'000);
  CHECK(o.sysinit().read(vfwif::Sysinit::sRuntimeCfg) == o.runtime_cfg().fw_address());
  CHECK(o.sysinit().read(vfwif::Sysinit::sTraceBufCtl) == o.trace_ctl().fw_address());
  CHECK(o.sysinit().read(vfwif::Sysinit::sFwSysData) == o.sysdata().fw_address());
  CHECK(o.sysinit().read(vfwif::Sysinit::sRegCfg) == o.reg_cfg().fw_address());
  CHECK(o.sysinit().read(vfwif::Sysinit::ui64ClkCtrl0) == 0);   // not written by the kernel driver
  for (uint32_t i = 0; i < 1024; ++i) CHECK(ByteReader(o.fault_page().subview(i * 4, 4)).le32() == 0xDEADBEE0u);

  // OSINIT.
  CHECK(o.osinit().read(vfwif::Osinit::psKernelCCBCtl) == o.kccb_ctl().fw_address());
  CHECK(o.osinit().read(vfwif::Osinit::psKernelCCB) == o.kccb().fw_address());
  CHECK(o.osinit().read(vfwif::Osinit::psKernelCCBRtnSlots) == o.kccb_rtn().fw_address());
  CHECK(o.osinit().read(vfwif::Osinit::psFirmwareCCBCtl) == o.fwccb_ctl().fw_address());
  CHECK(o.osinit().read(vfwif::Osinit::psFirmwareCCB) == o.fwccb().fw_address());
  CHECK(o.osinit().read(vfwif::Osinit::psWorkEstFirmwareCCB) == 0);
  CHECK(o.osinit().read(vfwif::Osinit::sRGXFWIfHWRInfoBufCtl) == o.hwr_info().fw_address());
  CHECK(o.osinit().read(vfwif::Osinit::sFwOsData) == o.osdata().fw_address());
  CHECK(o.osinit().read(vfwif::Osinit::sGpuUtilFWCtl) == o.gpu_util().fw_address());
  CHECK(o.osinit().read32(0x28) == 3 && o.osinit().read32(0x38) == 3);   // both compatibility-check BVNC blocks carry layout version 3
  CHECK(o.kccb_ctl().read32(8) == 1023 && o.fwccb_ctl().read32(8) == 31);

  // OSDATA, RUNTIME_CFG, trace buffer control.
  CHECK(o.osdata().read(o.layout().osdata_power_sync) == o.power_sync().fw_address());
  CHECK(o.runtime_cfg().read(vfwif::RuntimeCfg::ui32CoreClockSpeed) == 800'000'000);
  CHECK(o.runtime_cfg().read(vfwif::RuntimeCfg::ui32PowUnitsState) == volcanic_all_spu_mask(bench.info));
  CHECK(o.runtime_cfg().read(vfwif::RuntimeCfg::ui32RACUnitsState) == volcanic_all_rac_mask(bench.info));
  CHECK(o.runtime_cfg().read(vfwif::RuntimeCfg::bActivePMLatencyPersistant) == 1);
  CHECK(o.trace_ctl().read(o.layout().tracebuf_size_dwords) == 12000);
  for (uint32_t t = 0; t < threads; ++t) CHECK(o.trace_ctl().read32(o.layout().tracebuf_spaces.offset + t * 424 + 8) == o.trace_buffer(t).fw_address());

  // Every firmware page: PM/META protect, no bit 3, the parity on MH_PARITY cores (the model checks each page it touches).
  CHECK(bench.firmware->boot());
  CHECK(bench.firmware->violations().empty());
  bench.report();
}

void test_inputs_and_failures() {
  {
    // The available SPU mask leaves nothing: refused (section 15 step 1). A subset is what RUNTIME_CFG starts with.
    VolcanicFwInitInputs inputs;
    inputs.available_spu_mask = 0x8;
    Bench none(kRays, 0, inputs);
    CHECK(!none.ok && none.init_error == VolcanicInitError::SpuMask);
    inputs.available_spu_mask = 0x5;
    inputs.available_rac_mask = 0x2;
    Bench some(kRays, 0, inputs);
    CHECK(some.ok && some.objects.spu_state() == 5 && some.objects.runtime_cfg().read(vfwif::RuntimeCfg::ui32RACUnitsState) == 2);
  }
  {
    // A heap not initialised for Volcanic, no info.
    drivertest::DmaArena arena;
    PvrRogueFirmwareHeap heap{arena};
    PvrRogueVolcanicFwInit objects{arena};
    PvrRogueVolcanicInfo info;
    CHECK(PvrRogueVolcanicInfo::lookup(kMeta, info));
    VolcanicFwInitInputs inputs;
    inputs.info = &info;
    CHECK(objects.create(heap, inputs) == VolcanicInitError::NotReady);
    CHECK(heap.initialize(FirmwareProcessor::Meta, 40) == FwMemoryError::None);
    CHECK(objects.create(heap, inputs) == VolcanicInitError::NotReady);   // a Rogue heap
    heap.shutdown();
    CHECK(heap.initialize(FirmwareProcessor::Meta, 40, true) == FwMemoryError::None);
    inputs.info = nullptr;
    CHECK(objects.create(heap, inputs) == VolcanicInitError::NotReady);
    CHECK(heap.initialize(FirmwareProcessor::Mips, 40, true) == FwMemoryError::BadRange);
  }
  // Memory runs out at every allocation: nothing is left behind.
  for (uint32_t n = 0; n < 40; ++n) {
    drivertest::DmaArena arena;
    PvrRogueFirmwareHeap heap{arena};
    PvrRogueVolcanicInfo info;
    CHECK(PvrRogueVolcanicInfo::lookup(kMeta, info));
    CHECK(heap.initialize(FirmwareProcessor::Meta, 40, true) == FwMemoryError::None);
    {
      PvrRogueVolcanicFwInit objects{arena};
      VolcanicFwInitInputs inputs;
      inputs.info = &info;
      arena.fail_after(n);
      const VolcanicInitError error = objects.create(heap, inputs);
      arena.clear_failures();
      CHECK(error == VolcanicInitError::None || error == VolcanicInitError::OutOfMemory);
      if (error != VolcanicInitError::None) CHECK(!objects.created() && heap.object_count() == 0);
    }
    CHECK(heap.object_count() == 0);
    heap.shutdown();
  }
}

void test_boot_and_compatibility() {
  {
    Bench bench(kMeta);
    CHECK(bench.ok);
    CHECK(bench.runtime.send(volcanic_health_check_command(), nullptr) == FwStatus::NotRunning);
    CHECK(bench.boot() && bench.runtime.running() && bench.runtime.boot_stage() == 13);
    VolcanicDriverBuild build;
    CHECK(bench.runtime.check_compatibility(build, kMeta) == VolcanicCompat::Ok);
    CHECK(bench.runtime.check_compatibility(build, Bvnc{35, 2, 408, 101}) == VolcanicCompat::Bvnc);
    VolcanicDriverBuild other = build;
    other.ddk_minor = 2;
    CHECK(bench.runtime.check_compatibility(other, kMeta) == VolcanicCompat::DdkVersion);
    other = build;
    other.options |= vopt::kBufferSync;
    CHECK(bench.runtime.check_compatibility(other, kMeta) == VolcanicCompat::BuildOptions);
    other = build;
    other.options |= vopt::kDebug;   // may differ
    CHECK(bench.runtime.check_compatibility(other, kMeta) == VolcanicCompat::Ok);
    other = build;
    other.ddk_build = 7;
    CHECK(bench.runtime.check_compatibility(other, kMeta) == VolcanicCompat::Ok);   // a warning only
    other.strict_build = true;
    CHECK(bench.runtime.check_compatibility(other, kMeta) == VolcanicCompat::DdkBuild);
    // The compatibility block's layout version.
    bench.objects.osinit().write32(0x38, 2);
    CHECK(bench.runtime.check_compatibility(build, kMeta) == VolcanicCompat::LayoutVersion);
    bench.report();
  }
  {
    // The firmware never starts: 5 s, and the boot stage it reached is kept for the report.
    Bench bench(kParity);
    CHECK(bench.ok);
    bench.firmware->boot_stage = 3;   // FW_BOOT_TLB_DONE
    CHECK(bench.runtime.wait_for_boot() == FwStatus::TimedOut);
    CHECK(bench.time.total_delay_us() >= 5'000'000 && !bench.runtime.running() && bench.runtime.boot_stage() == 3);
    CHECK(bench.runtime.flush_mmu(kMmuCachePt) == FwStatus::Ok && bench.firmware->kicks() == 0);
    VolcanicDriverBuild build;
    CHECK(bench.runtime.check_compatibility(build, kParity) == VolcanicCompat::NotUpdated);
  }
}

void test_kccb() {
  Bench bench(kParity);
  CHECK(bench.ok && bench.boot());
  const size_t before = bench.regs.writes().size();
  uint32_t word = 0;
  CHECK(bench.runtime.send_and_wait(volcanic_health_check_command(), kCommandTimeoutUs, &word) == FwStatus::Ok && word == vkccb::kRtnExecuted);
  CHECK(bench.regs.writes().size() == before + 1 && bench.regs.writes().back().offset == 0x0B00 && bench.regs.writes().back().value == 0);
  CHECK(bench.firmware->commands.size() == 1 && bench.firmware->commands[0].type == 0x2ABC006Fu && bench.firmware->commands[0].bytes.size() == 112);
  CHECK(bench.runtime.kccb_commands_executed() == 1 && bench.runtime.kccb_empty());
  // Around the 1024-slot ring twice.
  for (uint32_t i = 0; i < 2100; ++i) CHECK(bench.runtime.send_and_wait(volcanic_health_check_command(), kCommandTimeoutUs) == FwStatus::Ok);
  CHECK(bench.runtime.kccb_commands_executed() == 2101);
  // A full ring: 1023 fit, the next is refused after at least 1 s and 10 tries.
  bench.firmware->stalled = true;
  for (uint32_t i = 0; i < 1023; ++i) CHECK(bench.runtime.send(volcanic_health_check_command(), nullptr) == FwStatus::Ok);
  const uint64_t t0 = bench.time.now_us();
  CHECK(bench.runtime.send(volcanic_health_check_command(), nullptr) == FwStatus::Busy && bench.time.now_us() - t0 >= 1'000'000);
  CHECK(bench.runtime.wait(7, 1'000'000, &word) == FwStatus::TimedOut && (word & 1) == 0);
  CHECK(bench.runtime.wait(1024, 10) == FwStatus::BadSlot);
  bench.firmware->stalled = false;
  bench.firmware->process_kccb();
  CHECK(bench.runtime.kccb_empty() && bench.runtime.kccb_commands_executed() == 2101 + 1023);
  // CLEANUP answered busy.
  bench.firmware->cleanup_busy = 1;
  CHECK(bench.runtime.send_and_wait(volcanic_cleanup_command(VolcanicCleanupType::HwrtDataAndFreelist, 0x40012000u), kCommandTimeoutUs, &word) ==
        FwStatus::Ok);
  CHECK(word == (vkccb::kRtnExecuted | vkccb::kRtnCleanupBusy));
  CHECK(bench.firmware->commands.back().u32(0) == 2 && bench.firmware->commands.back().u32(4) == 0x40012000u);
  bench.runtime.stopped();
  CHECK(bench.runtime.send(volcanic_health_check_command(), nullptr) == FwStatus::NotRunning);
  CHECK(bench.firmware->violations().empty());
  bench.report();
}

void test_guest_kick_bank() {
  // A driver for OS 2 kicks MTS_SCHEDULE + 0x20000 (section 8).
  Bench bench(kMeta, 2);
  CHECK(bench.ok && bench.boot());
  uint32_t slot = 0;
  CHECK(bench.runtime.send(volcanic_health_check_command(), &slot) == FwStatus::Ok);
  CHECK(bench.regs.writes().back().offset == 0x0B00 + 0x20000 && bench.regs.writes().back().value == 0);
  CHECK(bench.firmware->kicks() == 0);   // the model listens on OS 0's register
}

void test_command_bytes() {
  // Offsets typed from PowerVrRogue.VolcanicFirmwareInterface.md (payload offsets; the command header is 8 bytes).
  VolcanicCommand c = volcanic_mmu_cache_command(0x1 | 0x2 | 0x18 | 0x4000000, 0x40001000u, 7);
  CHECK(c.type() == 0x2ABC0066u && u32(c, 0) == (0x3u | 0x4000000u) && u32(c, 4) == 0x40001000u && u32(c, 8) == 7);
  c = volcanic_cleanup_command(VolcanicCleanupType::ZsBuffer, 0x40020000u);
  CHECK(c.type() == 0x2ABC0069u && u32(c, 0) == 4 && u32(c, 4) == 0x40020000u);
  VolcanicKick kick;
  kick.context_fw_address = 0x40030000u;
  kick.write_offset = 0x120;
  kick.wrap_mask = 0xFFFF;
  kick.cleanup_count = 2;
  kick.cleanup_fw_addresses[0] = 0x40040000u;
  kick.cleanup_fw_addresses[1] = 0x40050000u;
  Optional<VolcanicCommand> k = volcanic_kick_command(kick);
  CHECK(k.has_value() && k.value().type() == 0x2ABC0065u && u32(k.value(), 0) == 0x40030000u && u32(k.value(), 4) == 0x120);
  CHECK(u32(k.value(), 8) == 0xFFFF && u32(k.value(), 12) == 2 && u32(k.value(), 16) == 0x40040000u && u32(k.value(), 20) == 0x40050000u);
  CHECK(u32(k.value(), 24) == 0);
  VolcanicKick frag = kick;
  frag.context_fw_address = 0x40060000u;
  frag.cleanup_count = 0;
  k = volcanic_combined_kick_command(kick, frag);
  CHECK(k.has_value() && k.value().type() == 0x2ABC0071u && u32(k.value(), 0) == 0x40030000u && u32(k.value(), 0x1C) == 0x40060000u);
  CHECK(u32(k.value(), 0x1C + 12) == 0);
  kick.cleanup_count = 4;
  CHECK(!volcanic_kick_command(kick).has_value() && !volcanic_combined_kick_command(frag, kick).has_value());
  c = volcanic_force_update_command(0x40070000u, 0x80);
  CHECK(c.type() == 0x2ABC0070u && u32(c, 0) == 0x40070000u && u32(c, 4) == 0x80);
  c = volcanic_notify_write_offset_command(0x40080000u);
  CHECK(c.type() == 0x2ABC006Eu && u32(c, 0) == 0x40080000u);
  c = volcanic_cancel_work_command(0x40090000u, 10, 20);
  CHECK(c.type() == 0x2ABC0074u && u32(c, 0) == 0x40090000u && u32(c, 4) == 10 && u32(c, 8) == 20);
  c = volcanic_disable_zs_store_command(0x400A0000u, 33, true, false);
  CHECK(c.type() == 0x2ABC0073u && u32(c, 0) == 0x400A0000u && u32(c, 4) == 33 && u8(c, 8) == 1 && u8(c, 9) == 0);
  c = volcanic_power_off_command(true);
  CHECK(c.type() == 0x2ABC00C8u && u32(c, 0) == 1 && u8(c, 4) == 1);
  c = volcanic_force_idle_command(VolcanicForceIdle::HostTimeout);
  CHECK(u32(c, 0) == 2 && u32(c, 4) == 3);
  c = volcanic_pow_units_command(0x5, 0x3);
  CHECK(u32(c, 0) == 3 && u32(c, 4) == 5 && u32(c, 8) == 3);
  c = volcanic_apm_latency_command();
  CHECK(u32(c, 0) == 4 && u32(c, 4) == 0);
  c = volcanic_zs_buffer_update(false, 0x400B0000u, true);
  CHECK(c.type() == 0x2ABC006Bu && u32(c, 0) == 0x400B0000u && u8(c, 4) == 1);
  CHECK(volcanic_zs_buffer_update(true, 1, false).type() == 0x2ABC006Au);
  c = volcanic_freelist_grow_update(0x400C0000u, 16, 48, 40);
  CHECK(c.type() == 0x2ABC006Cu && u32(c, 0) == 0x400C0000u && u32(c, 4) == 16 && u32(c, 8) == 48 && u32(c, 12) == 40);
  const uint64_t ids[] = {5, 0x123456789ull};
  Optional<VolcanicCommand> r = volcanic_freelists_reconstruction_update(ArrayView<const uint64_t>(ids));
  CHECK(r.has_value() && r.value().type() == 0x2ABC006Du && u32(r.value(), 0) == 2 && u64(r.value(), 8) == 5 && u64(r.value(), 16) == 0x123456789ull);
  uint64_t many[13] = {};
  CHECK(kVolcanicMaxReconstructedFreelists == 12 && !volcanic_freelists_reconstruction_update(ArrayView<const uint64_t>(many)).has_value());
  c = volcanic_slc_flush_context(0x400D0000u, true);
  CHECK(c.type() == 0x2ABC0068u && u32(c, 0) == 0x400D0000u && u8(c, 4) == 1 && u8(c, 5) == 1 && u64(c, 8) == 0);
  c = volcanic_slc_flush_range(0x8000001000ull, 0x2000, false);
  CHECK(u32(c, 0) == 0 && u8(c, 4) == 0 && u8(c, 5) == 0 && u64(c, 8) == 0x8000001000ull && u64(c, 16) == 0x2000);
  c = volcanic_reg_config_command(VolcanicRegConfigCommand::Add, 2, 0xE320, 0xFF, 0x12);
  CHECK(c.type() == 0x2ABC00C9u && u32(c, 0) == 101 && u32(c, 4) == 2 && u64(c, 8) == 0xE320 && u64(c, 16) == 0xFF && u64(c, 24) == 0x12);
  CHECK(kVolcanicRegConfigMaxRecords == 512);
  c = volcanic_core_clock_change_command(650'000'000);
  CHECK(c.type() == 0x2ABC00CAu && u32(c, 0) == 650'000'000);
  CHECK(volcanic_log_type_command().type() == 0x2ABC00CBu);
  c = volcanic_os_state_command(0, false);
  CHECK(c.type() == 0x2ABC0072u && u32(c, 0) == 0 && u32(c, 4) == 2);
  // Every command is 112 bytes and the bytes past its payload stay 0.
  CHECK(VolcanicCommand::kBytes == 112 && c.bytes().size() == 112);
  for (uint32_t i = 16; i < 112; ++i) CHECK(c.bytes()[i] == 0);
}

void test_mmu_flush() {
  Bench bench(kMeta);
  CHECK(bench.ok && bench.boot());
  PvrRogueFwObject object;
  CHECK(bench.heap.allocate(8192, false, object) == FwMemoryError::None);
  bench.objects.mmu_sync().write32(0, 0xFFFFFFFF);
  const uint32_t flags = bench.heap.take_flush_flags();
  CHECK((flags & kMmuCacheTlb) != 0);   // the heap reports Rogue's flags ...
  CHECK(bench.runtime.flush_mmu(flags) == FwStatus::Ok);
  CHECK(bench.firmware->mmu_flushes.size() == 1 && (bench.firmware->mmu_flushes[0] & 0x18) == 0);   // ... the Volcanic MMUCACHE drops the TLB bits
  CHECK((bench.firmware->mmu_flushes[0] & 1) && (bench.firmware->mmu_flushes[0] & 0x4000000));
  CHECK(bench.objects.mmu_sync().read32(0) == 0);
  CHECK(bench.firmware->commands.back().u32(4) == bench.objects.mmu_sync().fw_address());
  CHECK(bench.runtime.flush_mmu(0) == FwStatus::Ok && bench.runtime.flush_mmu(kMmuCacheTlb | kMmuCacheInterrupt) == FwStatus::Ok);
  CHECK(bench.firmware->mmu_flushes.size() == 1);   // nothing a Volcanic MMU would flush
  bench.firmware->stalled = true;
  const uint64_t t0 = bench.time.now_us();
  CHECK(bench.runtime.flush_mmu(kMmuCachePt | kMmuCacheInterrupt) == FwStatus::TimedOut && bench.time.now_us() - t0 >= 1'000'000);
  object.release();
  CHECK(bench.firmware->violations().empty());
  bench.report();
}

void test_power() {
  {
    Bench bench(kRaysV4);
    CHECK(bench.ok && bench.boot());
    CHECK(bench.runtime.pow_state() == VolcanicPowState::Idle);
    // Not idle: the SPU state may not change.
    CHECK(bench.runtime.change_spu_mask(1) == PvrRogueVolcanicFwRuntime::SpuChange::NotIdle);
    CHECK(bench.objects.spu_state() == 3);
    CHECK(bench.runtime.request_forced_idle(VolcanicForceIdle::ForceIdle) == FwStatus::Ok);
    CHECK(bench.runtime.pow_state() == VolcanicPowState::ForcedIdle && bench.objects.power_sync().read32(0) == 1);
    CHECK(bench.runtime.change_spu_mask(0) == PvrRogueVolcanicFwRuntime::SpuChange::BadMask);
    CHECK(bench.runtime.change_spu_mask(4) == PvrRogueVolcanicFwRuntime::SpuChange::BadMask);
    CHECK(bench.runtime.change_spu_mask(2, 1) == PvrRogueVolcanicFwRuntime::SpuChange::BadMask);   // not available
    CHECK(bench.runtime.change_spu_mask(2) == PvrRogueVolcanicFwRuntime::SpuChange::Done);
    // POWER_ISLAND_VERSION 4: every RAC goes with the request; RUNTIME_CFG holds the new state first (the model checks).
    CHECK(bench.firmware->unit_changes.size() == 1 && bench.firmware->unit_changes[0].first == 2 && bench.firmware->unit_changes[0].second == 3);
    CHECK(bench.objects.runtime_cfg().read(vfwif::RuntimeCfg::ui32PowUnitsState) == 2);
    CHECK(bench.runtime.request_forced_idle(VolcanicForceIdle::CancelForcedIdle) == FwStatus::Ok && bench.runtime.pow_state() == VolcanicPowState::Idle);
    CHECK(bench.runtime.change_active_pm_latency(50, false) == FwStatus::Ok);
    CHECK(bench.objects.runtime_cfg().read(vfwif::RuntimeCfg::ui32ActivePMLatencyms) == 50);
    CHECK(bench.objects.runtime_cfg().read(vfwif::RuntimeCfg::bActivePMLatencyPersistant) == 0);
    CHECK(bench.firmware->commands.back().u32(0) == 4);
    CHECK(bench.runtime.request_power_off(true) == FwStatus::Ok && bench.runtime.pow_state() == VolcanicPowState::Off);
    CHECK(bench.firmware->commands.back().u32(0) == 1 && bench.firmware->commands.back().u8(4) == 1);
    // OFF: the state is stored for the next start, nothing sent.
    const size_t sent = bench.firmware->commands.size();
    CHECK(bench.runtime.change_spu_mask(1) == PvrRogueVolcanicFwRuntime::SpuChange::Stored);
    CHECK(bench.firmware->commands.size() == sent && bench.objects.spu_state() == 1);
    // The power-sync word never comes: 1 s, then a timeout.
    bench.firmware->skip_power_sync = true;
    const uint64_t t0 = bench.time.now_us();
    CHECK(bench.runtime.request_forced_idle(VolcanicForceIdle::ForceIdle) == FwStatus::TimedOut && bench.time.now_us() - t0 >= 1'000'000);
    CHECK(bench.firmware->violations().empty());
    bench.report();
  }
  {
    // POWER_ISLAND_VERSION 2 (below 3): RAC units 0 in the request.
    Bench bench(kRays);
    CHECK(bench.ok && bench.boot());
    CHECK(bench.runtime.request_forced_idle(VolcanicForceIdle::ForceIdle) == FwStatus::Ok);
    CHECK(bench.runtime.change_spu_mask(5) == PvrRogueVolcanicFwRuntime::SpuChange::Done);
    CHECK(bench.firmware->unit_changes.size() == 1 && bench.firmware->unit_changes[0].first == 5 && bench.firmware->unit_changes[0].second == 0);
    CHECK(bench.firmware->violations().empty());
  }
}

struct Recorder : IVolcanicFwccbHandler {
  std::vector<VolcanicFwccbEvent> events;
  void on_fwccb(const VolcanicCommand& command) override { events.push_back(decode_volcanic_fwccb(command)); }
};

std::vector<uint8_t> words(std::initializer_list<uint32_t> values) {
  std::vector<uint8_t> out;
  for (uint32_t v : values)
    for (int i = 0; i < 4; ++i) out.push_back(static_cast<uint8_t>(v >> (8 * i)));
  return out;
}

void test_interrupts_and_fwccb() {
  Bench bench(kMeta);
  CHECK(bench.ok && bench.boot());
  // Nothing pending: not ours, nothing deferred.
  VolcanicInterruptSample s = bench.runtime.on_interrupt();
  CHECK(!s.ours && !s.deferred);
  // A firmware CCB command on thread 1: the interrupt is acknowledged and the count change asks for the deferred work.
  CHECK(bench.firmware->push_fwccb(0x2ABC0067u, words({0x11223344u, 0x55667788u}), 1));
  s = bench.runtime.on_interrupt();
  CHECK(s.ours && s.deferred && bench.firmware->irq_clears == 1);
  // Another interrupt counted: work again. A second look with no new count: nothing pending, no work.
  bench.firmware->raise_interrupt(1);
  CHECK(bench.runtime.on_interrupt().deferred);
  s = bench.runtime.on_interrupt();
  CHECK(!s.ours && !s.deferred && bench.firmware->irq_clears == 2);
  // An unpowered GPU is not read.
  bench.firmware->raise_interrupt(0);
  const size_t reads = bench.regs.writes().size();
  CHECK(!bench.runtime.on_interrupt(false).ours && bench.regs.writes().size() == reads);
  (void)bench.runtime.on_interrupt();

  // The thread half: every command in order, decoded.
  CHECK(bench.firmware->push_fwccb(0x2ABC0065u, words({42})));
  CHECK(bench.firmware->push_fwccb(0x2ABC0068u, words({2, 9, 0x100, 0, 0x200, 0})));
  CHECK(bench.firmware->push_fwccb(0x2ABC0069u, words({7, 24, 1, 99, 1, 0, 0xABC000, 0, 0x1111, 0, 0x2222, 0})));
  CHECK(bench.firmware->push_fwccb(0x2ABC006Cu, words({650'000'000})));
  CHECK(bench.firmware->push_fwccb(0x2ABC0070u, words({0x1000, 0xE1})));
  CHECK(bench.firmware->push_fwccb(0x2ABC006Bu, words({3, 1234, 0xFFFFFFFFu})));
  CHECK(bench.firmware->push_fwccb(0x2ABC006Du));
  CHECK(bench.firmware->push_fwccb(0x12345678u));   // no magic: dropped
  Recorder recorder;
  CHECK(bench.runtime.drain_fwccb(recorder) == 8 && bench.runtime.dropped() == 1);
  CHECK(recorder.events.size() == 8);
  CHECK(recorder.events[0].kind == VolcanicFwccbKind::FreelistGrow && recorder.events[0].freelist_id == 0x5566778811223344ull);
  CHECK(recorder.events[1].kind == VolcanicFwccbKind::ZsBufferBacking && recorder.events[1].zs_buffer_id == 42);
  CHECK(recorder.events[2].kind == VolcanicFwccbKind::FreelistsReconstruction && recorder.events[2].freelist_count == 2 &&
        recorder.events[2].hwr_counter == 9 && recorder.events[2].freelist_ids[0] == 0x100 && recorder.events[2].freelist_ids[1] == 0x200);
  const VolcanicFwccbEvent& reset = recorder.events[3];
  CHECK(reset.kind == VolcanicFwccbKind::ContextResetNotification && reset.context_id == 7 && reset.reset_reason == 24 && reset.data_master == 1);
  CHECK(reset.reset_job_ref == 99 && reset.reset_flags == 1 && reset.pc_address == 0xABC000 && reset.mmu_status[0] == 0x1111 && reset.mmu_status[1] == 0x2222);
  CHECK(recorder.events[4].kind == VolcanicFwccbKind::CoreClkRateChange && recorder.events[4].core_clock_hz == 650'000'000);
  CHECK(recorder.events[5].kind == VolcanicFwccbKind::ContextFwPfNotification && recorder.events[5].fault_address == 0xE100001000ull);
  CHECK(recorder.events[6].kind == VolcanicFwccbKind::UpdateStats && recorder.events[6].stats_element == 3 && recorder.events[6].stats_pid == 1234 &&
        recorder.events[6].stats_adjustment == -1);
  CHECK(recorder.events[7].kind == VolcanicFwccbKind::RequestGpuRestart);
  CHECK(bench.runtime.drain_fwccb(recorder) == 0);
  // A reconstruction count past the array is cut to it; an unknown type decodes as Unknown.
  VolcanicCommand big(static_cast<uint32_t>(vfwif::RGXFWIF_FWCCB_CMD_FREELISTS_RECONSTRUCTION));
  big.set32(vfwif::FwccbCmdFreelistsReconstructionData::ui32FreelistsCount, 500);
  CHECK(decode_volcanic_fwccb(big).freelist_count == 12);
  CHECK(decode_volcanic_fwccb(VolcanicCommand(0x2ABC0099u)).kind == VolcanicFwccbKind::Unknown);
  // A full ring of 31, drained in one call.
  for (uint32_t i = 0; i < 31; ++i) CHECK(bench.firmware->push_fwccb(0x2ABC006Au));
  CHECK(!bench.firmware->push_fwccb(0x2ABC006Au));
  recorder.events.clear();
  CHECK(bench.runtime.drain_fwccb(recorder) == 31 && recorder.events[0].kind == VolcanicFwccbKind::DebugDump);
  CHECK(bench.firmware->violations().empty());
  bench.report();
}

void test_safety_events() {
  // 72.2.408.4039: WATCHDOG_TIMER with PIPEDM 2 (bit 18) and ECC (FAULT_FW bit 14).
  Bench bench(kParity);
  CHECK(bench.ok && bench.boot());
  const uint32_t mask = volcanic_safety_event_mask(bench.info);
  CHECK(mask == ((1u << 18) | (1u << 14)));
  bench.firmware->raise_safety(1u << 18);
  VolcanicInterruptSample s = bench.runtime.on_interrupt();
  CHECK(s.ours && s.deferred && s.safety_events == (1u << 18) && bench.runtime.pending_safety_events() == (1u << 18));
  CHECK(bench.runtime.handle_safety_events() == VolcanicResetReason::FwWatchdog);
  CHECK(bench.runtime.last_reset_reason() == VolcanicResetReason::FwWatchdog && bench.runtime.pending_safety_events() == 0);
  CHECK(bench.runtime.handle_safety_events() == VolcanicResetReason::None);
  // The firmware is OFF: the watchdog is not a fault.
  CHECK(bench.runtime.request_power_off(false) == FwStatus::Ok);
  bench.firmware->raise_safety(1u << 18);
  (void)bench.runtime.on_interrupt();
  CHECK(bench.runtime.handle_safety_events() == VolcanicResetReason::None);
}

void test_hard_reset() {
  Bench bench(kParity);
  CHECK(bench.ok && bench.boot());
  for (uint32_t i = 0; i < 5; ++i) CHECK(bench.runtime.send_and_wait(volcanic_health_check_command(), kCommandTimeoutUs) == FwStatus::Ok);
  bench.objects.set_log_type(static_cast<uint32_t>(vfwif::RGXFWIF_LOG_TYPE_TRACE | vfwif::RGXFWIF_LOG_TYPE_GROUP_POW));
  ByteWriter(bench.objects.trace_buffer(0).view().first(4)).le32(0xCAFEF00Du);
  bench.objects.trace_buffer(0).clean();
  bench.runtime.stopped();
  bench.objects.reinitialize();
  // Every object written again (offsets 0, started 0, the SPU state kept); the trace buffers keep what the firmware wrote.
  CHECK(bench.objects.kccb_ctl().read32(0) == 0 && bench.objects.kccb_ctl().read32(4) == 0 && bench.objects.kccb_ctl().read32(8) == 1023);
  CHECK(bench.objects.sysinit().read(vfwif::Sysinit::bFirmwareStarted) == 0 && bench.objects.sysinit().read(vfwif::Sysinit::ui32MarkerVal) == 1);
  CHECK(bench.objects.trace_ctl().read(bench.objects.layout().tracebuf_log_type) == 0x201);
  CHECK(ByteReader(bench.objects.trace_buffer(0).view().first(4)).le32() == 0xCAFEF00Du);
  CHECK(bench.runtime.kccb_commands_executed() == 0);
  CHECK(bench.boot());
  CHECK(bench.runtime.send_and_wait(volcanic_health_check_command(), kCommandTimeoutUs) == FwStatus::Ok);
  CHECK(bench.firmware->violations().empty());
  bench.report();
}

}  // namespace

int main() {
  test_layouts_and_masks();
  for (const Bvnc& bvnc : {kMeta, kParity, kRays, kRaysV4}) test_init_values(bvnc);
  test_inputs_and_failures();
  test_boot_and_compatibility();
  test_kccb();
  test_guest_kick_bank();
  test_command_bytes();
  test_mmu_flush();
  test_power();
  test_interrupts_and_fwccb();
  test_safety_events();
  test_hard_reset();
  if (g_failed) {
    printf("PvrRogueVolcanicFwRuntimeTest: %d failed\n", g_failed);
    return 1;
  }
  printf("PvrRogueVolcanicFwRuntimeTest: all passed\n");
  return 0;
}
