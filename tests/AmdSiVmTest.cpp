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

// Host test of the VM block and the MC address map (docs/Hardware/AMD/SouthernSeaIslands.md sections 7.1 step 2, 7.4, 7.5, 9.1, 9.2, 9.4,
// 9.5) against FakeAmdSiGpu: the entry format and fragment rule, the address-space sizes, the GART placement, the exact register writes of
// enabling the VM on GFX6 and GFX7 (with Kaveri's CHUB_CONTROL and the per-VMID SH_MEM registers), the bad configurations that write nothing,
// the TLB flush, the fault registers, the MC address map with every failure path, and the posting decisions. The expected values are written
// out from the document's numbers here, not taken from the driver's constants.
#include <stdio.h>
#include <string.h>
#include <vector>
#include "FakeAmdSiGpu.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiMcMap.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiVm.hpp"

using namespace hardware::amd_si;
using amdsitest::FakeAmdSiGpu;
using amdsitest::Gen;
using Write = drivertest::RegisterModel::Write;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

void test_pte() {
  // 9.2: address 39:12, VALID 0, SYSTEM 1, SNOOPED 2, EXECUTABLE 4 (dropped), READABLE 5, WRITEABLE 6, FRAGMENT 11:7.
  CHECK_EQ(make_pte(0xF234567000ull, kPteValid | kPteSystem | kPteReadable | kPteWriteable, 0), 0xF234567000ull | 0x63);
  CHECK_EQ(make_pte(0xFF1F234567FFFull, kPteValid | kPteExecutable, 4), 0xF234567000ull | 1 | (4u << 7));   // bits above 39 and 11:0 gone
  CHECK_EQ(make_pte(0x1000, kPteValid, 40), 0x1000 | 1 | (31u << 7));   // fragment capped at its 5 bits
  CHECK_EQ(pte_fragment(make_pte(0, kPteValid, 9)), 9);
  CHECK_EQ(pte_address(0x1F234567FFFull), 0xF234567000ull);
  // Fragments: aligned blocks inside the run, capped.
  CHECK_EQ(fragment_for(0, 0, 0x10000, 4), 4);              // 64 KiB at 0
  CHECK_EQ(fragment_for(0, 0, 0x200000, 9), 9);             // 2 MiB
  CHECK_EQ(fragment_for(0, 0, 0x200000, 4), 4);             // capped
  CHECK_EQ(fragment_for(0x10000, 0x8000, 0x10000, 4), 3);   // physical only 32 KiB aligned
  CHECK_EQ(fragment_for(0x10000, 0x10000, 0xF000, 4), 3);   // 15 pages: an 8-page block fits
  CHECK_EQ(fragment_for(0x1000, 0x1000, 0x10000, 4), 0);    // odd page
  CHECK_EQ(fragment_for(0, 0, 0x1000, 4), 0);               // one page
  CHECK_EQ(fragment_for(0x800, 0, 0x10000, 4), 0);          // not page aligned
}

void test_space() {
  VmSpaceLayout l;
  CHECK(vm_space_layout(8, &l));    // the 8 GiB default: 12 bits, 512 directory entries, a table maps 16 MiB
  CHECK_EQ(l.pages, 8ull << 18);
  CHECK_EQ(l.block_size, 12);
  CHECK_EQ(l.directory_entries, 512);
  CHECK_EQ(l.table_entries, 4096);
  CHECK_EQ(uint64_t{l.table_entries} * 4096, 16ull << 20);
  CHECK(vm_space_layout(1, &l));
  CHECK_EQ(l.block_size, 9);
  CHECK_EQ(l.directory_entries, 512);
  CHECK(vm_space_layout(16, &l));   // b = 22: (22 + 3) / 2 = 12
  CHECK_EQ(l.block_size, 12);
  CHECK_EQ(l.directory_entries, 1024);
  CHECK(vm_space_layout(1024, &l));   // b = 28: 15
  CHECK_EQ(l.block_size, 15);
  CHECK_EQ(l.directory_entries, 8192);
  CHECK(!vm_space_layout(0, &l));
  CHECK(!vm_space_layout(3, &l));
  CHECK(!vm_space_layout(2048, &l));
  CHECK_EQ(default_gart_bytes(Chip::Hainan), 256ull << 20);
  CHECK_EQ(default_gart_bytes(Chip::Tahiti), 1ull << 30);
  CHECK_EQ(default_gart_bytes(Chip::Bonaire), 1ull << 30);
  // GART placement: the larger hole.
  uint64_t start = 0;
  CHECK(place_gart(FbRange{0, 0xFFFFFFFF}, 1ull << 30, &start));   // video memory at 0: above it
  CHECK_EQ(start, 0x100000000ull);
  CHECK(place_gart(FbRange{0xF400000000ull, 0xF4FFFFFFFFull}, 1ull << 30, &start));   // near the top: below it
  CHECK_EQ(start, 0xF400000000ull - (1ull << 30));
  CHECK(place_gart(FbRange{0, 0x7FFFFFF}, 1ull << 30, &start));   // 128 MiB: the end is on a 2 MiB edge already
  CHECK_EQ(start, 0x8000000);
  CHECK(!place_gart(FbRange{0x100000, 0xFFFFFFFFFFull - 0x100000}, 1ull << 30, &start));   // no room on either side
  CHECK(!place_gart(FbRange{0, 0xFFFFFFFF}, 0, &start));
  CHECK(!place_gart(FbRange{0, 1ull << 40}, 4096, &start));
}

void test_fault_decode() {
  // PROTECTIONS 3:0, client 19:12 (20:12 Hawaii), write 24, VMID 28:25.
  const uint32_t status = 0x5u | (0x1ABu << 12) | (1u << 24) | (7u << 25);
  VmFault f = decode_vm_fault(Chip::Tahiti, status, 0x12345, 0);
  CHECK_EQ(f.protections, 5);
  CHECK_EQ(f.client_id, 0xAB);
  CHECK(f.write);
  CHECK_EQ(f.vmid, 7);
  CHECK_EQ(f.address, 0x12345000ull);
  CHECK(f.client[0] == 0);
  f = decode_vm_fault(Chip::Hawaii, status, 1, 0x43423130);   // "CB10"
  CHECK_EQ(f.client_id, 0x1AB);
  CHECK(strcmp(f.client, "CB10") == 0);
  f = decode_vm_fault(Chip::Bonaire, status & ~(1u << 24), 1, 0x54430A00);
  CHECK_EQ(f.client_id, 0xAB);
  CHECK(!f.write);
  CHECK(strcmp(f.client, "TC??") == 0);
}

VmConfig config_8gib() {
  VmConfig c;
  c.gart_start = 0x100000000ull;
  c.gart_bytes = 1ull << 30;
  c.gart_table = 0x200000;
  c.dummy_page = 0x5000;
  (void)vm_space_layout(8, &c.space);
  return c;
}

// 7.5 with the document's constants, steps 1 to 8 and 10 (step 9 is GFX7's).
std::vector<Write> expected_enable(const VmConfig& c, bool gfx7, bool kaveri, uint32_t chub) {
  const uint32_t table = static_cast<uint32_t>(c.gart_table >> 12);
  std::vector<Write> w = {
      {0x2064, (0xAu << 7) | 1 | 2 | (3u << 3) | (1u << 6)},
      {0x1400, 1 | 2 | (1u << 9) | (1u << 10) | (7u << 15) | (1u << 19)},
      {0x1404, 3},
      {0x1408, (1u << 20) | 4 | (4u << 15)},
      {0x155C, static_cast<uint32_t>(c.gart_start >> 12)},
      {0x157C, static_cast<uint32_t>((c.gart_start + c.gart_bytes - 1) >> 12)},
      {0x153C, table},
      {0x1518, static_cast<uint32_t>(c.dummy_page >> 12)},
      {0x1430, 0},
      {0x1410, 1 | (1u << 4)},
      {0x15D4, 0}, {0x15D8, 0}, {0x15DC, 0},
      {0x1560, 0},
      {0x1580, static_cast<uint32_t>(c.space.pages - 1)},
  };
  for (uint32_t n = 1; n < 8; ++n) w.push_back({0x153C + 4 * n, table});
  for (uint32_t n = 8; n < 16; ++n) w.push_back({0x1438 + 4 * (n - 8), table});
  w.push_back({0x151C, static_cast<uint32_t>(c.dummy_page >> 12)});
  w.push_back({0x1434, 4});
  uint32_t faults = 0;
  for (const uint32_t bit : {3, 4, 6, 7, 9, 10, 12, 13, 15, 16, 18, 19}) faults |= 1u << bit;
  w.push_back({0x1414, 1 | (1u << 1) | ((c.space.block_size - 9) << 24) | faults});
  if (gfx7) {
    if (kaveri) w.push_back({0x1864, chub & ~1u});
    for (uint32_t vmid = 0; vmid < 16; ++vmid) {
      w.push_back({0xE44, vmid << 4});
      w.push_back({0x8C34, 0});
      w.push_back({0x8C2C, 1});
      w.push_back({0x8C30, 0});
      w.push_back({0x8C28, 0});
      w.push_back({0xD29C, 0});
      w.push_back({0xD2A0, 0});
      w.push_back({0xD29C + 0x800, 0});
      w.push_back({0xD2A0 + 0x800, 0});
      w.push_back({0xE44, 0});
    }
  }
  w.push_back({0x5480, 1});
  w.push_back({0x1478, 1});
  return w;
}

void test_enable_gfx6() {
  FakeAmdSiGpu gpu(Gen::Gfx6);
  drivertest::FakeDriverTime time;
  AmdSiRegisterAccess access(gpu.bar, Generation::Gfx6, time);
  AmdSiVm vm(access, Chip::Tahiti);
  const VmConfig c = config_8gib();
  CHECK(vm.enable(c));
  CHECK(vm.enabled());
  CHECK(gpu.bar.wrote_exactly(expected_enable(c, false, false, 0)));
  CHECK_EQ(gpu.bar.read_count(0x147C), 1);   // the response is read once
  CHECK(gpu.bar.violations().empty());
}

void test_enable_gfx7() {
  for (const Chip chip : {Chip::Bonaire, Chip::Kaveri}) {
    FakeAmdSiGpu gpu(Gen::Gfx7);
    drivertest::FakeDriverTime time;
    AmdSiRegisterAccess access(gpu.bar, Generation::Gfx7, time);
    AmdSiVm vm(access, chip);
    gpu.bar.poke(0x1864, 0x13);   // BYPASS_VM set, other bits that must stay
    VmConfig c = config_8gib();
    (void)vm_space_layout(64, &c.space);
    CHECK(vm.enable(c));
    CHECK(gpu.bar.wrote_exactly(expected_enable(c, true, chip == Chip::Kaveri, 0x13)));
    CHECK_EQ(gpu.bar.peek(0x1864), chip == Chip::Kaveri ? 0x12 : 0x13);
    CHECK_EQ(gpu.bar.peek(0xE44), 0);   // SRBM_GFX_CNTL restored
  }
}

void test_bad_configs() {
  FakeAmdSiGpu gpu(Gen::Gfx6);
  drivertest::FakeDriverTime time;
  AmdSiRegisterAccess access(gpu.bar, Generation::Gfx6, time);
  AmdSiVm vm(access, Chip::Pitcairn);
  const VmConfig good = config_8gib();
  VmConfig c = good;
  c.gart_bytes = 0;
  CHECK(!vm.enable(c));
  c = good;
  c.gart_start += 0x800;
  CHECK(!vm.enable(c));
  c = good;
  c.gart_bytes = 0x1800;
  CHECK(!vm.enable(c));
  c = good;
  c.gart_start = 0xFFE0000000ull;   // ends beyond 40 bits
  CHECK(!vm.enable(c));
  c = good;
  c.gart_table = 0x200010;
  CHECK(!vm.enable(c));
  c = good;
  c.dummy_page = 1ull << 40;
  CHECK(!vm.enable(c));
  c = good;
  c.space.block_size = 8;
  CHECK(!vm.enable(c));
  c = good;
  c.space.pages = 0;
  CHECK(!vm.enable(c));
  CHECK_EQ(gpu.bar.write_count(), 0);
  CHECK(!vm.enabled());
}

void test_runtime() {
  FakeAmdSiGpu gpu(Gen::Gfx7);
  drivertest::FakeDriverTime time;
  AmdSiRegisterAccess access(gpu.bar, Generation::Gfx7, time);
  AmdSiVm vm(access, Chip::Hawaii);
  // Page-table base registers.
  CHECK_EQ(AmdSiVm::page_table_base_register(0), 0x153C);
  CHECK_EQ(AmdSiVm::page_table_base_register(7), 0x1558);
  CHECK_EQ(AmdSiVm::page_table_base_register(8), 0x1438);
  CHECK_EQ(AmdSiVm::page_table_base_register(15), 0x1454);
  CHECK_EQ(AmdSiVm::page_table_base_register(16), 0);
  CHECK(vm.set_page_table(9, 0x12345000));
  CHECK_EQ(gpu.bar.peek(0x143C), 0x12345);
  CHECK(!vm.set_page_table(16, 0x1000));
  CHECK(!vm.set_page_table(3, 0x1234));
  CHECK(!vm.set_page_table(3, 1ull << 40));
  // TLB flush (9.4).
  const uint64_t before = gpu.bar.write_count();
  vm.flush_tlb(0x8006);
  CHECK(gpu.bar.wrote_exactly({{0x5480, 1}, {0x1478, 0x8006}}, before));
  // Faults (9.5): nothing latched, then one, then the acknowledgement (bit 0 of VM_CONTEXT1_CNTL2, other bits kept).
  VmFault fault;
  CHECK(!vm.read_fault(&fault));
  gpu.bar.poke(0x14DC, 0x3u | (0x10Au << 12) | (3u << 25));
  gpu.bar.poke(0x14FC, 0x777);
  gpu.bar.poke(0x14E4, 0x53444D41);   // "SDMA"
  gpu.bar.poke(0x1434, 4);
  CHECK(vm.read_fault(&fault));
  CHECK_EQ(fault.vmid, 3);
  CHECK_EQ(fault.client_id, 0x10A);
  CHECK_EQ(fault.protections, 3);
  CHECK_EQ(fault.address, 0x777000);
  CHECK(strcmp(fault.client, "SDMA") == 0);
  vm.acknowledge_fault();
  CHECK_EQ(gpu.bar.writes_to(0x1434).back(), 5);
  // Disable (7.5): contexts 0, L1 TLB enables cleared, L2 cache enable cleared, other bits kept.
  gpu.bar.poke(0x2064, 0x55B);
  gpu.bar.poke(0x1400, 0xB8603);
  const uint64_t at = gpu.bar.write_count();
  vm.disable();
  CHECK(gpu.bar.wrote_exactly({{0x1410, 0}, {0x1414, 0}, {0x2064, 0x558}, {0x1400, 0xB8602}}, at));
  CHECK(!vm.enabled());
}

// --- 7.4 --------------------------------------------------------------------------------------------------------------------------------

struct FakeDisplay final : IAmdSiDisplayStop {
  explicit FakeDisplay(FakeAmdSiGpu& gpu) : gpu_(gpu) {}
  bool stop() override {
    stop_at = gpu_.bar.write_count();
    ++stops;
    return stop_ok;
  }
  void resume() override {
    resume_at = gpu_.bar.write_count();
    ++resumes;
  }
  void disable_vga_renderer() override {
    vga_at = gpu_.bar.write_count();
    ++vga_off;
  }
  void mask_interrupts() override { ++masks; }
  FakeAmdSiGpu& gpu_;
  bool stop_ok = true;
  uint64_t stop_at = 0, resume_at = 0, vga_at = 0;
  int stops = 0, resumes = 0, vga_off = 0, masks = 0;
};

std::vector<Write> expected_hdp() {
  std::vector<Write> w;
  for (uint32_t i = 0; i < 32; ++i)
    for (const uint32_t r : {0x2C14u, 0x2C18u, 0x2C1Cu, 0x2C20u, 0x2C24u}) w.push_back({r + 0x18 * i, 0});
  w.push_back({0x54A0, 0});
  return w;
}

void test_mc_map() {
  const FbRange vram{0xF400000000ull, 0xF4FFFFFFFFull};   // 4 GiB at 0xF4_0000_0000
  const uint64_t scratch = 0xF400100000ull;
  {
    FakeAmdSiGpu gpu(Gen::Gfx6);
    drivertest::FakeDriverTime time;
    AmdSiRegisterAccess access(gpu.bar, Generation::Gfx6, time);
    FakeDisplay display(gpu);
    gpu.bar.poke(0x20AC, 0x30);   // other blackout-register bits stay
    CHECK(program_mc_address_map(access, chip_info(Chip::Tahiti), vram, scratch, &display) == McMapStatus::Ok);
    std::vector<Write> w = expected_hdp();
    w.push_back({0x20AC, 0x31});
    w.push_back({0x5490, 0});
    w.push_back({0x328, 1u << 4});
    w.push_back({0x2034, static_cast<uint32_t>(vram.start >> 12)});
    w.push_back({0x2038, static_cast<uint32_t>(vram.end >> 12)});
    w.push_back({0x203C, static_cast<uint32_t>(scratch >> 12)});
    w.push_back({0x2024, (0xF4FFu << 16) | 0xF400u});
    w.push_back({0x2C04, static_cast<uint32_t>(vram.start >> 8)});
    w.push_back({0x2C08, (2u << 7) | (1u << 30)});
    w.push_back({0x2C0C, 0x3FFFFFFF});
    w.push_back({0x2030, 0});
    w.push_back({0x2028, 0x0FFFFFFF});
    w.push_back({0x202C, 0x0FFFFFFF});
    w.push_back({0x20AC, 0x30});
    w.push_back({0x5490, 3});
    CHECK(gpu.bar.wrote_exactly(w));
    CHECK_EQ(display.stops, 1);
    CHECK_EQ(display.stop_at, 161);          // after the HDP steps, before the blackout
    CHECK_EQ(display.resume_at, w.size());   // after BIF_FB_EN
    CHECK_EQ(display.vga_off, 1);
    CHECK_EQ(display.vga_at, w.size());
    CHECK_EQ(gpu.bar.read_count(0xE50), 2);   // MC idle waited twice
  }
  {  // Hainan: no display engine, no VGA lock-out, no display stop needed.
    FakeAmdSiGpu gpu(Gen::Gfx6);
    drivertest::FakeDriverTime time;
    AmdSiRegisterAccess access(gpu.bar, Generation::Gfx6, time);
    CHECK(program_mc_address_map(access, chip_info(Chip::Hainan), FbRange{0, 0x7FFFFFFF}, 0x1000, nullptr) == McMapStatus::Ok);
    CHECK(gpu.bar.writes_to(0x328).empty());
    CHECK_EQ(gpu.bar.peek(0x2024), 0x7Fu << 16);
  }
  {  // A display chip without the display stop: nothing written.
    FakeAmdSiGpu gpu(Gen::Gfx7);
    drivertest::FakeDriverTime time;
    AmdSiRegisterAccess access(gpu.bar, Generation::Gfx7, time);
    CHECK(program_mc_address_map(access, chip_info(Chip::Bonaire), vram, scratch, nullptr) == McMapStatus::NoDisplayStop);
    CHECK_EQ(gpu.bar.write_count(), 0);
    FakeDisplay display(gpu);
    // Bad ranges: not 16 MiB granules, beyond 40 bits, scratch outside or unaligned.
    CHECK(program_mc_address_map(access, chip_info(Chip::Bonaire), FbRange{0x800000, 0x1FFFFFF}, 0x1000000, &display) == McMapStatus::BadRange);
    CHECK(program_mc_address_map(access, chip_info(Chip::Bonaire), FbRange{0, 0xFFFFFE}, 0x0, &display) == McMapStatus::BadRange);
    CHECK(program_mc_address_map(access, chip_info(Chip::Bonaire), FbRange{0, 1ull << 40}, 0x0, &display) == McMapStatus::BadRange);
    CHECK(program_mc_address_map(access, chip_info(Chip::Bonaire), vram, 0x1000, &display) == McMapStatus::BadRange);
    CHECK(program_mc_address_map(access, chip_info(Chip::Bonaire), vram, scratch + 8, &display) == McMapStatus::BadRange);
    CHECK_EQ(gpu.bar.write_count(), 0);
    CHECK_EQ(display.stops, 0);
    // The display refuses: the HDP steps are done, the MC is left alone.
    display.stop_ok = false;
    CHECK(program_mc_address_map(access, chip_info(Chip::Bonaire), vram, scratch, &display) == McMapStatus::DisplayStopFailed);
    CHECK(gpu.bar.wrote_exactly(expected_hdp()));
    CHECK_EQ(display.resumes, 0);
  }
  {  // MC never idle before the map: blackout left again, display resumed, no address written.
    FakeAmdSiGpu gpu(Gen::Gfx6);
    drivertest::FakeDriverTime time;
    AmdSiRegisterAccess access(gpu.bar, Generation::Gfx6, time);
    FakeDisplay display(gpu);
    gpu.bar.poke(0xE50, 1u << 9);   // MCB busy
    CHECK(program_mc_address_map(access, chip_info(Chip::CapeVerde), vram, scratch, &display) == McMapStatus::McBusy);
    CHECK(time.total_delay_us() >= kRegisterTimeoutPolls);
    CHECK(gpu.bar.writes_to(0x2024).empty());
    CHECK_EQ(gpu.bar.peek(0x20AC) & 7, 0);
    CHECK_EQ(gpu.bar.peek(0x5490), 3);
    CHECK_EQ(display.resumes, 1);
    CHECK_EQ(display.vga_off, 0);
  }
  {  // MC busy after the map (it starts working once MC_VM_FB_LOCATION changes): undone the same way, the map stays written.
    FakeAmdSiGpu gpu(Gen::Gfx6);
    drivertest::FakeDriverTime time;
    AmdSiRegisterAccess access(gpu.bar, Generation::Gfx6, time);
    FakeDisplay display(gpu);
    gpu.bar.define(0x2024).on_write([&gpu](uint64_t) { gpu.bar.poke(0xE50, 1u << 12); });
    CHECK(program_mc_address_map(access, chip_info(Chip::Oland), vram, scratch, &display) == McMapStatus::McBusy);
    CHECK_EQ(gpu.bar.peek(0x2024), (0xF4FFu << 16) | 0xF400u);
    CHECK_EQ(gpu.bar.peek(0x5490), 3);
    CHECK_EQ(display.resumes, 1);
    CHECK_EQ(display.vga_off, 0);
  }
  CHECK(strcmp(mc_map_status_name(McMapStatus::McBusy), "memory controller busy") == 0);
}

void test_post_action() {
  PostFacts f;
  f.config_memsize = 0x800;
  CHECK(post_action(chip_info(Chip::Tahiti), f) == PostAction::None);
  f.config_memsize = 0;
  CHECK(post_action(chip_info(Chip::Tahiti), f) == PostAction::Post);
  f.any_crtc_enabled = true;
  CHECK(post_action(chip_info(Chip::Tahiti), f) == PostAction::None);
  // GFX7 discrete with the SMC running: reset first. Not on GFX6, not on an APU.
  f.smc_running = true;
  CHECK(post_action(chip_info(Chip::Hawaii), f) == PostAction::ResetAndPost);
  CHECK(post_action(chip_info(Chip::Tahiti), f) == PostAction::None);
  CHECK(post_action(chip_info(Chip::Kaveri), f) == PostAction::None);
  // Apple with MC_VM_FB_LOCATION 0.
  f.smc_running = false;
  f.apple = true;
  CHECK(post_action(chip_info(Chip::Pitcairn), f) == PostAction::ResetAndPost);
  f.mc_vm_fb_location = 0x00FF00F4;
  CHECK(post_action(chip_info(Chip::Pitcairn), f) == PostAction::None);
  CHECK(card_posted(false, 1));
  CHECK(!card_posted(false, 0));
}

}  // namespace

int main() {
  test_pte();
  test_space();
  test_fault_decode();
  test_enable_gfx6();
  test_enable_gfx7();
  test_bad_configs();
  test_runtime();
  test_mc_map();
  test_post_action();
  if (g_failed) {
    printf("AmdSiVmTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdSiVmTest: all passed\n");
  return 0;
}
