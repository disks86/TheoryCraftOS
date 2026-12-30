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

// Host test of a whole GFX9 device (P1: docs/Hardware/AMD/Vega.md 18 steps 1-11, 7.12, 15.6) on a Vega 20 made of models: the register
// BAR (FakeAmdGfx9Gpu) with the SMN pair, the hub invalidation engines and a PSP (FakeAmdGfx9Psp) on it, sparse VRAM behind BAR 0 and
// MM_INDEX with the posted VBIOS at offset 0, the command engines behind the doorbell BAR (FakeAmdGfx9Engines), a configuration space
// with a Resizable BAR capability, and the firmware files of 8.1 (FakeAmdGfx9Firmware). Nothing reaches host memory except through the
// GART table the device wrote into VRAM: the PSP and the engines translate every GPU address through its PTEs.
// Checked: start() runs every step to "running" (the bootloader stages with the system driver and sOS from the `_sos` file, the KM ring,
// SETUP_TMR, every LOAD_IP_FW with the image the PSP reads through the GART, the ASD and the TAs, every ring test, the RAS late init),
// bus mastering, the 7.12 stop (the TAs unloaded, the KM ring destroyed, the engines off), suspend and resume with and without power
// loss (VRAM and the sOS gone: the GART table rebuilt and the bootloader run again), the mode-1 reset (MODE1_RST, the configuration
// space restored, the POST through the kept VBIOS, VRAM lost, the bring-up again with the firmware loaded in reset), the RAS TA of a
// board whose VBIOS reports SRAM ECC, and the failures: a missing file (named, nothing written past the probe), a PSP that rejects
// its ring, a PSP that refuses a LOAD_IP_FW, a PSP whose bootloader hangs, a dead graphics ring, a reset refused by the PSP.
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <map>
#include <memory>
#include <vector>
#include "FakeAmdAtomImage.hpp"
#include "FakeAmdGfx9Engines.hpp"
#include "FakeAmdGfx9Firmware.hpp"
#include "FakeAmdGfx9Gpu.hpp"
#include "FakeAmdGfx9Hub.hpp"
#include "FakeAmdGfx9Psp.hpp"
#include "FakeAmdGfx9Smn.hpp"
#include "FakeAmdGfx9Vbios.hpp"
#include "FakeAmdGfx9Vram.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Device.hpp"

using namespace hardware;
using namespace hardware::amd_gfx9;
using amdgfx9test::FakeAmdGfx9Engines;
using amdgfx9test::FakeAmdGfx9Firmware;
using amdgfx9test::FakeAmdGfx9Gpu;
using amdgfx9test::FakeAmdGfx9HubEngine;
using amdgfx9test::FakeAmdGfx9Psp;
using amdgfx9test::gc_byte;
namespace core = hardware::amd_core;
namespace gcr = hardware::amd_gfx9::reg::gc;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kBarBase = 0xFE000000;
constexpr uint64_t kVramBarBase = 0xC0000000;
constexpr uint64_t kDoorbellBase = 0xFD000000;
constexpr uint64_t kApertureBytes = 256ull << 20;
constexpr uint64_t kVramBytes = 8192ull << 20;
constexpr uint16_t kRebar = 0x100;
constexpr uint16_t kRebarControl = kRebar + 8;
constexpr uint32_t kScratch = 0x5C9;                 // BIOS_SCRATCH_0 of the VBIOS below
constexpr uint32_t kScratch7 = kScratch + 7;
constexpr uint32_t kPosted = 1u << 9;                // BIOS_SCRATCH_7 bit 9 (AtomBios.md 5.1)
constexpr uint64_t kPteAddressMask = 0x0000FFFFFFFFF000ull;   // PTE bits 47:12 (9.4)

constexpr uint32_t kLoadTa = 1, kUnloadTa = 2, kLoadAsd = 4, kSetupTmr = 5, kLoadIpFw = 6;   // FirmwarePspSmu.md 6.4 / 8.9

// A type-0 configuration space: dwords 0 and 2 read-only, the status half of dword 1 write-one-to-clear, a Resizable BAR capability
// whose control sets BAR 0's size (bits 13:8, log2 MiB), the BAR addresses the platform assigned.
class ConfigSpace final : public IPciBus {
 public:
  explicit ConfigSpace(uint16_t device = 0x66AF, uint8_t revision = 0x02) : device_(device), revision_(revision) { power_on(); }
  void power_on() {
    for (uint32_t& d : dw) d = 0;
    dw[0] = (uint32_t{device_} << 16) | 0x1002;
    dw[1] = 0x00100000;                // status: capabilities list; nothing enabled
    dw[2] = 0x03000000u | revision_;   // display class
    dw[4] = static_cast<uint32_t>(kVramBarBase) | 0xC;
    dw[6] = static_cast<uint32_t>(kDoorbellBase);
    dw[9] = static_cast<uint32_t>(kBarBase);
    dw[11] = 0x0B361002;
    dw[kRebar / 4] = 0x00010015;       // Resizable BAR, the only extended capability
    dw[kRebar / 4 + 1] = 0x0000FFF0;
    dw[kRebarControl / 4] = (1u << 5) | (8u << 8);   // one resizable BAR (BAR 0) at 256 MiB
  }
  const char* name() const override { return "gfx9 config space"; }
  bool initialize() override { return true; }
  void shutdown() override {}
  uint32_t device_count() const override { return 1; }
  bool pci_device(uint32_t, PciDeviceInfo*) const override { return false; }
  uint32_t read32(PciAddress, uint16_t offset) const override {
    if (offset >= 4096 || (offset & 3)) return 0xFFFFFFFFu;
    return dw[offset / 4];
  }
  void write32(PciAddress, uint16_t offset, uint32_t value) const override {
    if (offset >= 4096 || (offset & 3)) return;
    ++writes;
    const uint32_t i = offset / 4;
    if (i == 0 || i == 2) return;
    if (i == 1) {
      dw[1] = (dw[1] & ~(value & 0xFFFF0000u)) & 0xFFFF0000u;
      dw[1] |= value & 0xFFFF;
      return;
    }
    if (offset == kRebarControl) {
      dw[i] = (dw[i] & ~0x3F00u) | (value & 0x3F00u);
      return;
    }
    dw[i] = value;
  }
  uint64_t memory_bar(PciAddress, uint8_t index) const override {
    return index == 5 ? kBarBase : index == 0 ? kVramBarBase : index == 2 ? kDoorbellBase : 0;
  }
  uint16_t find_capability(PciAddress, uint8_t) const override { return 0; }
  mutable uint32_t dw[1024] = {};
  mutable uint64_t writes = 0;

 private:
  uint16_t device_;
  uint8_t revision_;
};

class Spaces final : public driver::IRegisterSpaceSource {
 public:
  Spaces(driver::IRegisterSpace* registers, driver::IRegisterSpace* vram, driver::IRegisterSpace* doorbells)
      : registers_(registers), vram_(vram), doorbells_(doorbells) {}
  driver::IRegisterSpace* open(uint64_t physical, uint64_t bytes) override {
    if (physical == kVramBarBase) return bytes <= vram_->length() ? vram_ : nullptr;
    if (physical == kDoorbellBase) return bytes <= doorbells_->length() ? doorbells_ : nullptr;
    return physical == kBarBase && bytes <= amdgfx9test::kBarBytes ? registers_ : nullptr;
  }

 private:
  driver::IRegisterSpace* registers_;
  driver::IRegisterSpace* vram_;
  driver::IRegisterSpace* doorbells_;
};

// The device's DMA memory (allocate_device / allocate_dma) from one arena mapped low in the address space: on the host a bus address
// is the virtual address (driver::dma_bus_address), and the GPU reaches system memory only inside its DMA mask (44 bits, Vega.md 9.1) and
// the IH dummy page only below 1 TiB (INTERRUPT_CNTL2 holds address >> 8, 7.1a). The arena lies below 2 GiB (the low application
// range of the sanitizer's layout). First fit over the free ranges; everything else comes from malloc.
class LowDmaAllocator final : public allocators::IAllocator {
 public:
  static constexpr uint64_t kBase = 0x40000000ull, kBytes = 256ull << 20;
  LowDmaAllocator() {
    void* p = mmap(reinterpret_cast<void*>(kBase), kBytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
    mapped_ = p == reinterpret_cast<void*>(kBase);
    if (!mapped_ && p != MAP_FAILED) munmap(p, kBytes);
    if (mapped_) free_[kBase] = kBytes;
  }
  ~LowDmaAllocator() {
    if (mapped_) munmap(reinterpret_cast<void*>(kBase), kBytes);
  }
  bool mapped() const { return mapped_; }
  void* allocate(uint64_t size) override { return inner_.allocate(size); }
  void* allocate_aligned(uint64_t size, uint64_t alignment) override { return inner_.allocate_aligned(size, alignment); }
  void* allocate_dma(uint64_t size, uint64_t alignment) override { return low(size, alignment); }
  void* allocate_device(uint64_t size, uint64_t alignment) override { return low(size, alignment); }
  void deallocate(void* p) override {
    const uint64_t at = reinterpret_cast<uint64_t>(p);
    const auto used = used_.find(at);
    if (used == used_.end()) {
      inner_.deallocate(p);
      return;
    }
    free_[used->first] = used->second;
    used_.erase(used);
    merge();
  }
  uint64_t live_dma() const { return used_.size(); }

 private:
  void* low(uint64_t size, uint64_t alignment) {
    if (size == 0 || alignment == 0 || (alignment & (alignment - 1)) != 0) return nullptr;
    for (auto it = free_.begin(); it != free_.end(); ++it) {
      const uint64_t start = (it->first + alignment - 1) & ~(alignment - 1);
      const uint64_t end = it->first + it->second;
      if (start >= end || end - start < size) continue;
      const uint64_t range = it->first, range_bytes = it->second;
      free_.erase(it);
      if (start > range) free_[range] = start - range;
      if (start + size < range + range_bytes) free_[start + size] = range + range_bytes - (start + size);
      used_[start] = size;
      return reinterpret_cast<void*>(start);
    }
    return nullptr;
  }
  void merge() {
    for (auto it = free_.begin(); it != free_.end();) {
      const auto next = std::next(it);
      if (next != free_.end() && it->first + it->second == next->first) {
        it->second += next->second;
        free_.erase(next);
        continue;
      }
      it = next;
    }
  }
  amdgfx9test::TestAllocator inner_;
  std::map<uint64_t, uint64_t> free_, used_;
  bool mapped_ = false;
};

uint64_t hub_word(Chip chip, HubId id, core::reg::Reg r) {
  const Bases b = bases(chip);
  const uint32_t* base = id == HubId::kGfx ? b.gc : b.mmhub;
  const uint32_t stride = (id == HubId::kMm1) ? 0x3000 : 0;
  return uint64_t{base[r.segment]} + r.offset + stride;
}

// ASIC_Init: REG[scratch7] |= POSTED (the POST check of AtomBios.md 7.6 reads it).
std::vector<uint8_t> asic_init_code() {
  using namespace amdatomtest;
  return {kOr + kDReg, attr(kSImm, 1, 0), lo(kScratch7), hi(kScratch7), 0x00, 0x02, kEot};
}

// One board: the chip, its PCI ID and revisions (1.1, 1.2), the VBIOS firmware capability, the memory size and the TAs of its `_ta`.
struct Board {
  Chip chip;
  uint16_t device;
  uint8_t strap_rev;
  uint8_t pci_revision;
  uint32_t capability = 0x00000002;
  uint32_t memsize_mib = 8192;
  std::vector<amdgfx9test::TaSpec> tas;
};
Board vega20(uint32_t capability = 0x00000002) { return Board{Chip::kVega20, 0x66AF, 2, 0x02, capability, 8192, {{4, 0x3000}, {5, 0x2000}, {3, 0x4000}}}; }
Board vega10() { return Board{Chip::kVega10, 0x687F, 1, 0x02, 0x00000002, 8192, {}}; }
// Raven 1 (strap revision below 8, 1.2) on an AM4 revision outside the Picasso rule; 2 GiB carve-out.
Board raven() { return Board{Chip::kRaven, 0x15DD, 0, 0xC4, 0x00000002, 2048, {{4, 0x3000}, {5, 0x2000}}}; }

Identity identity_of(const Board& board) {
  Identity id;
  (void)identify(0x1002, board.device, board.strap_rev, board.pci_revision, &id);
  return id;
}

// The SMU's version answer on the Raven family (GetSmuVersion >> 8 = 0x1E46: no kicker RLC, GFXOFF allowed for Raven 1, 8.1 / 15.5).
constexpr uint32_t kRavenSmuVersion = 0x1E46u << 8;

struct Rig {
  explicit Rig(const Board& board_in = vega20())
      : board(board_in),
        chip(board.chip),
        smn(gpu.bar),
        vram(uint64_t{board.memsize_mib} << 20, kApertureBytes),
        engines(gpu.bar, gc_byte(gcr::kCpMeCntl), gc_byte(gcr::kCpMecCntl)),
        config(board.device, board.pci_revision),
        spaces(&gpu.bar, &vram.aperture, &engines.doorbells),
        mmio(gpu.bar, time),
        fw_for_registers(mmio, chip, bases(chip), uint64_t{board.memsize_mib} << 20) {
    vram.logging = false;
    vram.attach_index(gpu.bar);
    identity = identity_of(board);
    // The probe's facts (1.2, 7.2 step 3): the NBIO strap and RCC_CONFIG_MEMSIZE; the memory controller goes down for a while after a
    // mode-1 reset (all ones), then answers again.
    const uint32_t nbio2 = bases(chip).nbio[2];
    memsize_dword = nbio2 + 0xC3;
    gpu.bar.poke(4ull * (nbio2 + strap0_index(chip)), (uint32_t{board.strap_rev} << 24) | board.device);
    gpu.bar.poke(4ull * memsize_dword, board.memsize_mib);
    gpu.bar.define(4ull * memsize_dword).on_read([this](uint64_t v) -> uint64_t {
      if (v != 0xFFFFFFFFu) return v;
      if (memory_down_reads > 0 && --memory_down_reads == 0) return this->board.memsize_mib;
      return v;
    });
    // The SMU mailbox of MP1 (C2PMSG_66 message, 82 argument, 90 response; FirmwarePspSmu.md 6.7): every message answered with 1,
    // GetSmuVersion (0x02) with the version in the argument register.
    const uint64_t mp1 = bases(chip).mp1;
    gpu.bar.poke(4 * (mp1 + 0x29A), 1);
    gpu.bar.define(4 * (mp1 + 0x282)).on_write([this, mp1](uint64_t v) {
      smu_messages.push_back({static_cast<uint32_t>(v), static_cast<uint32_t>(gpu.bar.peek(4 * (mp1 + 0x292)))});
      if (v == 0x02) gpu.bar.poke(4 * (mp1 + 0x292), kRavenSmuVersion);
      if (v == kRvMsgDeviceDriverReset && !smu_silent) mode2_effects();
      gpu.bar.poke(4 * (mp1 + 0x29A), smu_silent ? 0 : 1);
    });
    // The invalidation engines of every hub (9.6), and the HQD that leaves the active state on a dequeue request (10.6, 7.12).
    AmdGfx9Gmc gmc(mmio, chip, 0, bases(chip), false);
    for (uint32_t i = 0; i < gmc.hub_count(); ++i) {
      const HubId id = static_cast<HubId>(i);
      const hub::Layout* L = hub_layout(chip, id);
      if (!L) continue;
      hubs[i] = std::make_unique<FakeAmdGfx9HubEngine>(gpu.bar, hub_word(chip, id, L->inv_sem) + 17, hub_word(chip, id, L->inv_req) + 17,
                                                       hub_word(chip, id, L->inv_ack) + 17, hub_uses_semaphore(chip, id, false));
    }
    gpu.bar.define(gc_byte(gcr::kCpHqdDequeueRequest)).on_write([this](uint64_t v) {
      if (v & 3) gpu.bar.poke(gc_byte(gcr::kCpHqdActive), 0);
    });
    // The posted VBIOS at VRAM offset 0 (AtomBios.md 7.1.1) with its ASIC_Init.
    amdgfx9test::VbiosSpec spec;
    spec.apu = chip_info(chip).apu;
    spec.capability = board.capability;
    spec.scratch_base = kScratch;
    spec.asic_init = asic_init_code();
    vbios_image = amdgfx9test::build_vbios(spec);
    amdgfx9test::place_vbios(vram, vbios_image);
    // The PSP at the registers FirmwarePspSmu resolves for the chip's MP0 (1.3) through the unit's segment bases. On an APU the platform
    // firmware started the sOS (8.2): C2PMSG_81 already reads non-zero.
    CHECK(amd_fw::resolve_psp_registers(fw_for_registers, psp_version(chip), false, &psp_regs));
    psp = std::make_unique<FakeAmdGfx9Psp>(gpu.bar, psp_regs, [this](uint64_t gpu_address, uint64_t bytes) {
      return host(gpu_address, bytes);
    });
    psp->on_mode1 = [this] { mode1_effects(); };
    if (spec.apu) gpu.bar.poke(psp_regs[amd_fw::PspReg::C2p81], 0x00230017);
    engines.translate = [this](uint64_t gpu_address) { return reinterpret_cast<uint32_t*>(host(gpu_address, 4)); };
    engines.resolve = [this](uint32_t doorbell, FakeAmdGfx9Engines::RingView* out) { return resolve(doorbell, out); };
    // The firmware files of 8.1: the CP, RLC, SDMA and SMU images, the `_sos` and `_ta` containers and the ASD.
    files.install_all(identity, board.tas);
    files.put(identity, Firmware::kAsd, amdgfx9test::fw_plain(1, 32, 0x5000, 0xE1, 0x21000099));
    context.services.allocator = &allocator;
    context.services.time = &time;
    context.services.pci = &config;
    context.services.register_spaces = &spaces;
    context.services.firmware = &files;
    context.pci_device = PciDeviceInfo{{3, 0, 0}, 0x1002, board.device, 0x03, 0x00, 0x00};
  }

  // GPU address to host bytes through the GART table in VRAM (9.1, 9.4): every page of [gpu, gpu + bytes) must have a valid system PTE
  // and the pages must be host-contiguous (one DMA block).
  uint8_t* host(uint64_t gpu_address, uint64_t bytes) {
    if (device == nullptr || bytes == 0) return nullptr;
    const DeviceFacts& f = device->facts();
    if (!f.memory_placed) return nullptr;
    const uint64_t start = f.layout.gart_start, size = f.layout.gart_bytes;
    if (gpu_address < start || gpu_address - start >= size || bytes > size - (gpu_address - start)) return nullptr;
    const uint64_t first = (gpu_address - start) >> 12, last = (gpu_address - start + bytes - 1) >> 12;
    uint64_t base = 0;
    for (uint64_t page = first; page <= last; ++page) {
      const uint64_t pte = vram.qword(f.gart_table_offset + 8 * page);
      if ((pte & core::pte::kValid) == 0 || (pte & core::pte::kSystem) == 0) return nullptr;
      const uint64_t address = pte & kPteAddressMask;
      if (page == first) {
        base = address;
      } else if (address != base + ((page - first) << 12)) {
        return nullptr;
      }
    }
    return reinterpret_cast<uint8_t*>(base + (gpu_address & 0xFFF));
  }

  // The ring behind a doorbell: the bring-up's ring of that slot, its words read through the GART at the ring's GPU address.
  bool resolve(uint32_t doorbell, FakeAmdGfx9Engines::RingView* out) {
    AmdGfx9BringUp* b = device ? device->bring_up_object() : nullptr;
    if (b == nullptr) return false;
    core::AmdCoreRing* rings[2 + kMaxKernelComputeRings + 2 * kMaxSdmaEngines] = {};
    uint32_t n = 0;
    rings[n++] = b->gfx_ring();
    rings[n++] = b->kiq_ring();
    for (uint32_t i = 0; i < kMaxKernelComputeRings; ++i) rings[n++] = b->compute_ring(i);
    for (uint32_t e = 0; e < kMaxSdmaEngines; ++e) {
      rings[n++] = b->sdma_ring(e, SdmaQueue::kGfx);
      rings[n++] = b->sdma_ring(e, SdmaQueue::kPage);
    }
    for (core::AmdCoreRing* r : rings) {
      if (r == nullptr || r->config().doorbell_slot != doorbell) continue;
      const uint64_t bytes = 4ull * r->words().size();
      uint8_t* words = host(r->gpu_address(), bytes);
      if (words == nullptr) return false;   // the ring is not where the GART says it is
      if (reinterpret_cast<uint32_t*>(words) != r->words().data()) ++ring_mismatches;
      out->words = reinterpret_cast<uint32_t*>(words);
      out->size_words = static_cast<uint32_t>(r->words().size());
      switch (r->type()) {
        case core::RingType::kGfx: out->kind = FakeAmdGfx9Engines::Kind::kGfx; break;
        case core::RingType::kKiq: out->kind = FakeAmdGfx9Engines::Kind::kKiq; break;
        case core::RingType::kSdma:
        case core::RingType::kSdmaPage: out->kind = FakeAmdGfx9Engines::Kind::kSdma; break;
        default: out->kind = FakeAmdGfx9Engines::Kind::kCompute; break;
      }
      out->write_rptr = [r](uint64_t value) { r->writeback().write64(r->rptr_slot(), value); };
      return true;
    }
    return false;
  }

  // A mode-1 reset: the configuration space back to power-on (BAR 0 at 256 MiB, nothing enabled, a status bit latched), the memory
  // controller down for a while, VRAM lost, the engines' state gone.
  void mode1_effects() {
    config.power_on();
    config.dw[1] |= 0x20000000u;
    gpu.bar.poke(4ull * memsize_dword, 0xFFFFFFFFu);
    memory_down_reads = 40;
    if (lose_vram_in_reset) vram.lose_contents();
    engines.reset_engines();
    gpu.bar.poke(4ull * kScratch7, 0);   // not posted
  }

  // Mode 2 (15.6, DeviceDriverReset): the engines lose their state, the carve-out and the PSP keep theirs; the ASIC wants a POST.
  void mode2_effects() {
    engines.reset_engines();
    gpu.bar.poke(4ull * kScratch7, 0);
  }

  // A power loss over a suspend: VRAM, the sOS and the engines' state are gone.
  void power_loss() {
    vram.lose_contents();
    gpu.bar.poke(psp_regs[amd_fw::PspReg::C2p81], 0);
    engines.reset_engines();
  }

  uint64_t nbio_byte(uint32_t index) const { return 4ull * (bases(chip).nbio[2] + index); }
  uint64_t ih_cntl_byte() const { return 4ull * (bases(chip).osssys + ih_ring_registers(ih_variant(chip), 0).cntl); }
  bool engines_off() {
    return (gpu.bar.peek(nbio_byte(nbio_reg::kDoorbellAperEn)) & 1) == 0 && (gpu.bar.peek(ih_cntl_byte()) & ih_reg::kRbEnable) == 0;
  }
  // The LOAD_IP_FW images as the PSP reads them through the GART: their first byte (the file tag) for each.
  std::vector<uint8_t> loaded_tags() {
    std::vector<uint8_t> tags;
    for (const FakeAmdGfx9Psp::Command& c : psp->commands()) {
      if (c.id != kLoadIpFw) continue;
      const uint8_t* b = c.body.data();
      const uint64_t address = uint64_t{le32(b)} | (uint64_t{le32(b + 4)} << 32);
      const uint32_t size = le32(b + 8);
      const uint8_t* image = host(address, size);
      if (image == nullptr) {
        ++unreadable_images;
        continue;
      }
      tags.push_back(image[0]);
    }
    return tags;
  }
  static uint32_t le32(const uint8_t* p) { return uint32_t{p[0]} | (uint32_t{p[1]} << 8) | (uint32_t{p[2]} << 16) | (uint32_t{p[3]} << 24); }

  struct SmuMessage {
    uint32_t message, argument;
  };
  Board board;
  Chip chip;
  Identity identity;
  std::vector<SmuMessage> smu_messages;
  bool smu_silent = false;
  FakeAmdGfx9Gpu gpu;
  amdgfx9test::FakeAmdGfx9Smn smn;
  amdgfx9test::FakeAmdGfx9Vram vram;
  FakeAmdGfx9Engines engines;
  ConfigSpace config;
  Spaces spaces;
  drivertest::FakeDriverTime time;
  LowDmaAllocator allocator;
  core::AmdCoreMmio mmio;
  AmdGfx9FwDevice fw_for_registers;   // only to resolve the PSP registers as AmdFwPsp does
  amd_fw::PspRegisters psp_regs;
  std::unique_ptr<FakeAmdGfx9Psp> psp;
  std::unique_ptr<FakeAmdGfx9HubEngine> hubs[3];
  FakeAmdGfx9Firmware files;
  std::vector<uint8_t> vbios_image;
  driver::DriverBindContext context;
  AmdGfx9Device* device = nullptr;
  uint32_t memsize_dword = 0;
  uint32_t memory_down_reads = 0;
  bool lose_vram_in_reset = true;
  uint32_t ring_mismatches = 0;
  uint32_t unreadable_images = 0;
};

// The tags of the 14 Vega 20 images (Vega.md 8.2; the plan of AmdGfx9PspLoadTest): SDMA0/1, CE, PFP, ME, MEC1 and its jump table, MEC2
// and its jump table, the three RLC restore lists, RLC_G and the SMU.
// The Raven family (8.2: "the same engine images", no SMU, one SDMA engine) loads 12.
bool expected_images(std::vector<uint8_t> tags, bool apu = false) {
  std::vector<uint8_t> want = {0x71, 0x72, 0x31, 0x11, 0x21, 0x41, 0x41, 0x51, 0x51, 0xA0, 0xA1, 0xA2, 0x61, 0x81};
  if (apu) want = {0x71, 0x31, 0x11, 0x21, 0x41, 0x41, 0x51, 0x51, 0xA0, 0xA1, 0xA2, 0x61};
  if (tags.size() != want.size()) return false;
  for (uint8_t w : want) {
    bool found = false;
    for (uint8_t& t : tags) {
      if (t == w) {
        t = 0;
        found = true;
        break;
      }
    }
    if (!found) return false;
  }
  return true;
}

long index_of(const std::vector<uint32_t>& ids, uint32_t id, size_t from = 0) {
  for (size_t i = from; i < ids.size(); ++i) {
    if (ids[i] == id) return static_cast<long>(i);
  }
  return -1;
}

void check_running(Rig& rig, AmdGfx9Device& device) {
  if (strcmp(device.status(), "running") != 0) {
    printf("status: %s (stage %s detail %u, blocker %s, microcode %s)\n", device.status(), bring_up_stage_name(device.facts().bring_up.failed),
           device.facts().bring_up.detail, device.facts().engine_blocker ? device.facts().engine_blocker : "-",
           microcode_error_name(device.facts().microcode));
  }
  CHECK(strcmp(device.status(), "running") == 0);
  CHECK(device.facts().engines_running);
  CHECK(device.engines() != nullptr);
  const BringUpReport& r = device.facts().bring_up;
  CHECK(r.failed == BringUpStage::kNone);
  CHECK(r.kiq_test == core::RingTestResult::kPassed);
  CHECK(r.gfx_test == core::RingTestResult::kPassed);
  CHECK_EQ(r.compute_rings_ready, 8);
  for (uint32_t e = 0; e < doorbell_indices(rig.chip).sdma_count; ++e) CHECK(r.sdma_test[e][0] == core::RingTestResult::kPassed);
  CHECK_EQ(rig.engines.violations(), 0);
  CHECK_EQ(rig.engines.stalls(), 0);
  CHECK_EQ(rig.psp->faults(), 0);
  CHECK_EQ(rig.ring_mismatches, 0);
  CHECK(rig.psp->ring_alive());
}

void test_start_and_stop() {
  Rig rig;
  AmdGfx9Device device(rig.context);
  rig.device = &device;
  CHECK(device.start());
  CHECK(device.facts().engines_tried);
  CHECK(device.facts().engine_blocker == nullptr);
  CHECK(device.facts().microcode == MicrocodeError::kNone);
  check_running(rig, device);
  // 18 step 2: bus mastering and memory decoding on (status bits not written back).
  CHECK_EQ(rig.config.dw[1] & 0x6, 0x6);
  // FirmwarePspSmu.md 7.2 step 3: the system driver, then the sOS, each from the private buffer (C2PMSG_36 << 20) as the `_sos` file
  // holds them.
  const std::vector<FakeAmdGfx9Psp::Stage> stages = rig.psp->stages();
  CHECK_EQ(stages.size(), 2);
  if (stages.size() == 2) {
    CHECK_EQ(stages[0].command, 0x10000);
    CHECK_EQ(stages[1].command, 0x20000);
    CHECK_EQ(stages[0].address & 0xFFFFF, 0);
    CHECK(stages[0].image.size() == 64 && stages[1].image.size() == 64);
    bool sys = true, sos = true;
    for (uint32_t i = 0; i < 64 && i < stages[0].image.size() && i < stages[1].image.size(); ++i) {
      sys &= stages[0].image[i] == static_cast<uint8_t>(i ^ 0xC1);
      sos &= stages[1].image[i] == static_cast<uint8_t>(i ^ 0xC2);
    }
    CHECK(sys && sos);
  }
  CHECK_EQ(rig.psp->ring_creates(), 1);
  // 7.2 steps 9-14: SETUP_TMR, the 14 images in microcode-ID order, the ASD, then the HDCP and DTM TAs (the loader's) and the RAS TA is
  // not loaded (this board reports no ECC: RAS off, D57).
  const std::vector<uint32_t> ids = rig.psp->ids();
  const long tmr = index_of(ids, kSetupTmr);
  const long first_fw = index_of(ids, kLoadIpFw);
  const long asd = index_of(ids, kLoadAsd);
  CHECK(tmr >= 0 && first_fw > tmr && asd > first_fw);
  CHECK_EQ(rig.psp->count(kLoadIpFw), 14);
  CHECK(index_of(ids, kLoadIpFw, static_cast<size_t>(asd > 0 ? asd : 0)) < 0);   // no image after the ASD
  CHECK_EQ(rig.psp->count(kLoadTa), 2);
  CHECK(!device.facts().ras.enabled);
  CHECK(expected_images(rig.loaded_tags()));
  CHECK_EQ(rig.unreadable_images, 0);
  AmdGfx9DeviceEngines* platform = device.engine_platform();
  CHECK(platform != nullptr);
  if (platform) {
    CHECK(platform->psp_loaded());
    CHECK(platform->psp_report().failed_step == amd_fw::PspLoadStep::None);
    CHECK_EQ(platform->psp_report().sos_version, 0x00230017);
    CHECK(platform->ta_result(amd_fw::TaImage::Hdcp) == TaStart::kStarted);
    CHECK(platform->ta_result(amd_fw::TaImage::Dtm) == TaStart::kStarted);
    CHECK(!platform->ras_ta_result().tried);
  }
  // The SMU image the PSP read through the GART is the whole SMC payload (Vega.md 8.2: the payload of its common header).
  bool smc_whole = false;
  for (const FakeAmdGfx9Psp::Command& c : rig.psp->commands()) {
    if (c.id != kLoadIpFw) continue;
    const uint64_t address = uint64_t{Rig::le32(c.body.data())} | (uint64_t{Rig::le32(c.body.data() + 4)} << 32);
    const uint32_t size = Rig::le32(c.body.data() + 8);
    const uint8_t* image = rig.host(address, size);
    if (image == nullptr || size != 0x30000 || image[0] != 0x81) continue;
    smc_whole = true;
    for (uint32_t i = 0; i < size; ++i) smc_whole &= image[i] == static_cast<uint8_t>(i ^ 0x81);
  }
  CHECK(smc_whole);
  // 18 step 11 on a GFX RAS chip at cold boot: the GDS clear on compute ring 0 and the counter reset.
  CHECK(device.facts().bring_up.ras_gds_cleared);
  CHECK(device.facts().bring_up.ras_counters_reset);
  CHECK_EQ(rig.engines.dma_packets().size(), 1);
  // The 15.7 temperature still answers.
  CHECK_EQ(device.temperature_millicelsius(), 0);

  // 7.12 at unload: the TAs unloaded, the KM ring destroyed, every engine off.
  rig.psp->clear();
  device.stop();
  CHECK(strcmp(device.status(), "stopped") == 0);
  CHECK_EQ(rig.psp->count(kUnloadTa), 3);   // HDCP, DTM and the ASD
  CHECK(!rig.psp->ring_alive());
  CHECK(rig.psp->ring_destroys() >= 1);
  CHECK(rig.engines_off());
  CHECK(device.engines() == nullptr && device.bring_up_object() == nullptr);
  CHECK_EQ(rig.engines.violations(), 0);
}

void test_suspend_resume() {
  Rig rig;
  AmdGfx9Device device(rig.context);
  rig.device = &device;
  CHECK(device.start());
  check_running(rig, device);
  // A suspend that keeps power: the sOS keeps running, so the resume skips the bootloader stages and loads every image again.
  CHECK(device.suspend());
  CHECK(!rig.psp->ring_alive());
  CHECK(rig.engines_off());
  rig.psp->clear();
  rig.engines.reset_engines();
  CHECK(device.resume());
  check_running(rig, device);
  CHECK_EQ(rig.psp->stages().size(), 0);
  CHECK_EQ(rig.psp->count(kLoadIpFw), 14);
  CHECK(expected_images(rig.loaded_tags()));
  CHECK(!device.facts().bring_up.ras_gds_cleared);   // not a cold boot (D56)
  // A suspend with a power loss: VRAM (the GART table) and the sOS are gone; the GART table is rebuilt, the bootloader runs again.
  CHECK(device.suspend());
  rig.power_loss();
  rig.psp->clear();
  CHECK(device.resume());
  check_running(rig, device);
  CHECK_EQ(rig.psp->stages().size(), 2);
  CHECK(expected_images(rig.loaded_tags()));
  CHECK_EQ(rig.unreadable_images, 0);
  device.stop();
  CHECK(rig.engines_off());
}

void test_mode1_reset() {
  Rig rig;
  AmdGfx9Device device(rig.context);
  rig.device = &device;
  CHECK(device.start());
  check_running(rig, device);
  const uint32_t rebar_before = rig.config.dw[kRebarControl / 4];
  const uint32_t command_before = rig.config.dw[1] & 0xFFFF;
  rig.psp->clear();
  ResetReport report;
  CHECK(device.reset_asic(ResetRequest(), &report) == ResetStatus::kOk);
  CHECK(report.status == ResetStatus::kOk);
  CHECK(report.method == ResetMethod::kMode1);   // 15.6: Vega 20 without a started SMU's BACO (D52)
  CHECK(report.fini_clean);
  CHECK_EQ(rig.psp->mode1_resets(), 1);
  // AmdgpuCore.md 15.3: the configuration space as before (the Resizable BAR size first, the command bits), the status bit untouched.
  CHECK_EQ(rig.config.dw[kRebarControl / 4], rebar_before);
  CHECK_EQ(rig.config.dw[1] & 0xFFFF, command_before);
  CHECK((rig.config.dw[1] & 0x20000000u) != 0);
  // The POST through the kept VBIOS (the copy in VRAM is gone with the reset).
  CHECK(report.post.posted);
  CHECK((rig.gpu.bar.peek(4ull * kScratch7) & kPosted) != 0);
  CHECK(report.vram_lost);
  CHECK_EQ(device.vram_lost_count(), 1);
  // The bring-up again with the firmware loaded in reset: the sOS died with the reset, so the bootloader runs again; no reservation.
  CHECK(report.bring_up.failed == BringUpStage::kNone);
  check_running(rig, device);
  CHECK_EQ(rig.psp->stages().size(), 2);
  CHECK_EQ(rig.psp->count(kLoadIpFw), 14);
  CHECK(expected_images(rig.loaded_tags()));
  CHECK_EQ(rig.unreadable_images, 0);
  CHECK(!report.bring_up.ras_gds_cleared);   // a reset is not a cold boot
  // A reset the PSP does not acknowledge (its ring status never ready): the engines stay stopped and status() says why.
  rig.gpu.bar.define(rig.psp_regs[amd_fw::PspReg::C2p64]).on_write([](uint64_t) {});
  rig.gpu.bar.poke(rig.psp_regs[amd_fw::PspReg::C2p64], 0);
  CHECK(device.reset_asic(ResetRequest(), &report) == ResetStatus::kResetFailed);
  CHECK(!device.facts().engines_running);
  CHECK(strncmp(device.status(), "reset failed", 12) == 0);
  CHECK(rig.engines_off());
  CHECK(device.reset_asic(ResetRequest(), &report) == ResetStatus::kNotRunning);
  device.stop();
}

void test_ras_ta() {
  // A board whose VBIOS reports SRAM ECC (firmware capability bit 9): RAS on, the RAS TA started after the loader with its init flags.
  Rig rig(vega20(0x00000202));
  AmdGfx9Device device(rig.context);
  rig.device = &device;
  CHECK(device.start());
  check_running(rig, device);
  CHECK(device.facts().ras.enabled && device.facts().ras.sram);
  CHECK_EQ(rig.psp->count(kLoadTa), 3);   // HDCP, DTM, then RAS
  const std::vector<FakeAmdGfx9Psp::Command> commands = rig.psp->commands();
  const FakeAmdGfx9Psp::Command* ras = nullptr;
  for (const FakeAmdGfx9Psp::Command& c : commands) {
    if (c.id == kLoadTa) ras = &c;
  }
  CHECK(ras != nullptr);
  if (ras) {
    // The LOAD_TA body: the image (through the private buffer) of the RAS TA's length, the 16 KiB shared buffer.
    CHECK_EQ(Rig::le32(ras->body.data() + 8), 0x4000);
    CHECK_EQ(Rig::le32(ras->body.data() + 20), 0x4000);
  }
  AmdGfx9DeviceEngines* platform = device.engine_platform();
  CHECK(platform && platform->ras_ta_result().tried && platform->ras_ta_result().running);
  CHECK(platform && platform->ras_ta() != nullptr);
  CHECK(platform && !platform->psp_report().prepared_mp1_for_unload);   // a cold boot: the PMFW is not running yet
  // A mode-1 reset with RAS: the PSP reloads the SMU image only after PrepareMp1ForUnload went to the PMFW that still runs (MP1
  // C2PMSG_66 / 82 / 90, vega20_ppsmc 0x40, FirmwarePspSmu.md 7.2 step 10); the RAS TA is terminated before the reset and started again.
  rig.smu_messages.clear();
  rig.psp->clear();
  ResetReport report;
  CHECK(device.reset_asic(ResetRequest(), &report) == ResetStatus::kOk);
  check_running(rig, device);
  CHECK(rig.smu_messages.size() == 1 && rig.smu_messages[0].message == 0x40);
  CHECK(platform && platform->psp_report().prepared_mp1_for_unload && !platform->psp_report().prepare_mp1_failed);
  CHECK(platform && platform->ras_ta_result().running);
  CHECK(rig.psp->count(kUnloadTa) >= 1);
  CHECK_EQ(rig.psp->count(kLoadTa), 3);
  rig.psp->clear();
  device.stop();
  CHECK_EQ(rig.psp->count(kUnloadTa), 4);   // RAS first, then HDCP, DTM, the ASD
  CHECK(rig.engines_off());
}

void test_failures() {
  {
    // A needed file that is not installed: named, the bring-up stops at the microcode, everything it enabled is off again.
    Rig rig;
    rig.files.remove(rig.identity, Firmware::kSmc);
    AmdGfx9Device device(rig.context);
    rig.device = &device;
    CHECK(device.start());
    CHECK(!device.facts().engines_running);
    CHECK(device.facts().microcode == MicrocodeError::kMissingFile);
    CHECK(strcmp(device.status(), "identified, engines stopped at firmware file missing") == 0);
    CHECK(device.engine_platform() && device.engine_platform()->missing_file() == Firmware::kSmc);
    CHECK_EQ(rig.psp->stages().size(), 0);
    CHECK(rig.engines_off());
    ResetReport report;
    CHECK(device.reset_asic(ResetRequest(), &report) == ResetStatus::kNotRunning);
    device.stop();
  }
  {
    // A PSP that rejects the KM ring: the load stops at the ring, nothing is left on.
    Rig rig;
    rig.psp->ring_status = 0x0001;
    AmdGfx9Device device(rig.context);
    rig.device = &device;
    CHECK(device.start());
    CHECK(!device.facts().engines_running);
    CHECK(device.facts().microcode == MicrocodeError::kPspLoad);
    CHECK(device.engine_platform() && device.engine_platform()->psp_report().failed_step == amd_fw::PspLoadStep::Ring);
    CHECK(strcmp(device.status(), "identified, engines stopped at PSP load failed") == 0);
    CHECK_EQ(rig.psp->count(kLoadIpFw), 0);
    CHECK(rig.engines_off());
    device.stop();
  }
  {
    // A PSP that answers a non-zero status to every LOAD_IP_FW: a warning (FirmwarePspSmu.md 6.4), recorded per image; the device runs.
    Rig rig;
    rig.psp->fail_command = kLoadIpFw;
    rig.psp->fail_status = 0xFFFF0007u;
    AmdGfx9Device device(rig.context);
    rig.device = &device;
    CHECK(device.start());
    check_running(rig, device);
    AmdGfx9DeviceEngines* platform = device.engine_platform();
    CHECK(platform != nullptr);
    if (platform) {
      const amd_fw::PspLoadReport& report = platform->psp_report();
      uint32_t image_warnings = 0;
      for (uint32_t i = 0; i < report.warning_count; ++i) {
        image_warnings += report.warnings[i].command == amd_fw::PspCommand::LoadIpFw && report.warnings[i].status == 0xFFFF0007u;
      }
      CHECK_EQ(image_warnings, 14);
    }
    device.stop();
  }
  {
    // A PSP that runs the commands but never writes a fence: the load times out, the KM ring is destroyed again, the engines are off.
    Rig rig;
    rig.psp->drop_fences = true;
    AmdGfx9Device device(rig.context);
    rig.device = &device;
    CHECK(device.start());
    CHECK(!device.facts().engines_running);
    CHECK(device.facts().microcode == MicrocodeError::kPspLoad);
    CHECK_EQ(rig.psp->count(kLoadIpFw), 0);
    CHECK(!rig.psp->ring_alive());
    CHECK(rig.engines_off());
    device.stop();
  }
  {
    // A bootloader that never reports ready after the system driver.
    Rig rig;
    rig.psp->bootloader_hangs = true;
    AmdGfx9Device device(rig.context);
    rig.device = &device;
    CHECK(device.start());
    CHECK(!device.facts().engines_running);
    CHECK(device.engine_platform() && device.engine_platform()->psp_report().failed_step == amd_fw::PspLoadStep::Bootloader);
    CHECK_EQ(rig.psp->stages().size(), 1);
    CHECK_EQ(rig.psp->ring_creates(), 0);
    CHECK(rig.engines_off());
    device.stop();
  }
  {
    // A graphics ring whose engine does not run: the ring test fails, the bring-up stops at the CP and unwinds (the PSP's TAs and ring
    // included), the device stays identified.
    Rig rig;
    rig.engines.set_dead(doorbell_dword(doorbell_indices(Chip::kVega20).gfx_ring0), true);
    AmdGfx9Device device(rig.context);
    rig.device = &device;
    CHECK(device.start());
    CHECK(!device.facts().engines_running);
    CHECK(device.facts().bring_up.gfx_test != core::RingTestResult::kPassed);
    CHECK(strncmp(device.status(), "identified, engines stopped at ", 31) == 0);
    CHECK(!rig.psp->ring_alive());
    CHECK(rig.engines_off());
    device.stop();
  }
}


// Vega 10 (MP0 9.0.0, the PSP 3.1 variant): no `_ta` file, no GFX RAS; start, a mode-1 reset and the stop.
void test_vega10() {
  Rig rig(vega10());
  AmdGfx9Device device(rig.context);
  rig.device = &device;
  CHECK(device.start());
  check_running(rig, device);
  CHECK(device.facts().identity.chip == Chip::kVega10);
  CHECK_EQ(rig.psp->stages().size(), 2);
  CHECK_EQ(rig.psp->count(kLoadIpFw), 14);
  CHECK(expected_images(rig.loaded_tags()));
  CHECK_EQ(rig.psp->count(kLoadAsd), 1);
  CHECK_EQ(rig.psp->count(kLoadTa), 0);
  CHECK(!device.facts().bring_up.ras_gds_cleared && !device.facts().bring_up.ras_counters_reset);
  CHECK(rig.smu_messages.empty());   // the discrete SMU is the PSP's to load (and not started here, G-SMUVRAM)
  rig.psp->clear();
  ResetReport report;
  CHECK(device.reset_asic(ResetRequest(), &report) == ResetStatus::kOk);
  CHECK(report.method == ResetMethod::kMode1 && report.vram_lost);
  check_running(rig, device);
  CHECK_EQ(rig.psp->mode1_resets(), 1);
  CHECK(expected_images(rig.loaded_tags()));
  device.stop();
  CHECK(rig.engines_off());
}

// Raven-family start (MP0 10.0.0): the sOS and the SMU run from the platform firmware (7.4, 8.2). The MMHUB power gating of 7.2 step 5.3,
// GetSmuVersion when the files are read (8.1), the SDMA power-up of 13.1.2, GFXOFF allowed last (15.5, J6); the 12 images without a
// bootloader stage; the CP table in VRAM below 1 TiB (8.4).
long smu_index(const Rig& rig, uint32_t message) {
  for (size_t i = 0; i < rig.smu_messages.size(); ++i) {
    if (rig.smu_messages[i].message == message) return static_cast<long>(i);
  }
  return -1;
}

void check_apu_start(Rig& rig, AmdGfx9Device& device, Chip chip) {
  CHECK(device.start());
  check_running(rig, device);
  CHECK(device.facts().identity.chip == chip);
  CHECK_EQ(rig.psp->stages().size(), 0);
  CHECK_EQ(rig.psp->count(kLoadIpFw), 12);
  CHECK(expected_images(rig.loaded_tags(), true));
  CHECK_EQ(rig.psp->count(kLoadTa), 2);
  const long mmhub = smu_index(rig, kRvMsgPowerGateMmHub), version = smu_index(rig, kRvMsgGetSmuVersion),
             sdma = smu_index(rig, kRvMsgPowerUpSdma), gfxoff = smu_index(rig, kRvMsgEnableGfxOff);
  // 7.2 step 5.3: the MMHUB is power-gated on Raven and Raven 2, not on Picasso (Vega.md 7.2, the quirk table).
  if (chip == Chip::kPicasso) {
    CHECK(mmhub == -1 && version == 0);
  } else {
    CHECK(mmhub == 0 && version > mmhub);
  }
  CHECK(sdma > version);
  CHECK(gfxoff > sdma && static_cast<size_t>(gfxoff) == rig.smu_messages.size() - 1);
  CHECK(device.facts().bring_up.gfxoff_enabled && device.facts().bring_up.power_gated);
  // 8.4 / 7.7 step 6: RLC_JUMP_TABLE_RESTORE points into VRAM (the GART is at the top of the MC space), and the copy there is the
  // table the bring-up built: CE, PFP, ME, MEC, MEC2 jump tables.
  AmdGfx9DeviceEngines* platform = device.engine_platform();
  AmdGfx9BringUp* bring_up = device.bring_up_object();
  CHECK(platform && platform->cp_table_offset().has_value());
  if (platform && bring_up && platform->cp_table_offset().has_value()) {
    const uint64_t offset = *platform->cp_table_offset();
    const uint64_t mc = device.facts().layout.vram_start + offset;
    CHECK((mc >> 40) == 0);
    CHECK_EQ(rig.gpu.bar.peek(gc_byte(gcr::kRlcJumpTableRestore)), static_cast<uint32_t>(mc >> 8));
    const BringUpBuffer& table = bring_up->cp_table_buffer();
    uint32_t differ = 0;
    for (uint32_t i = 0; i < 64 && i < table.words.size(); ++i) differ += rig.vram.word(offset + 4ull * i) != table.words[i];
    CHECK_EQ(differ, 0);
    CHECK(table.words.size() > 0 && table.words[0] != 0);
  }
}

// Raven 1 (0x15DD): started, then a reset request that 15.6 drops on this part (nothing touched, the engines keep running), the stop
// with GFXOFF disallowed first and the SDMA powered down.
void test_raven() {
  Rig rig(raven());
  AmdGfx9Device device(rig.context);
  rig.device = &device;
  check_apu_start(rig, device, Chip::kRaven);
  // 18 step 9 without a `_vcn` file: the video engine is tried, reports the missing image and stays off; nothing else is affected (D60).
  CHECK(device.facts().video_tried);
  CHECK(device.facts().video.step == VideoStep::kNoFirmware);
  CHECK(!device.facts().video_running && device.video() == nullptr);
  rig.smu_messages.clear();
  rig.psp->clear();
  const uint64_t writes = rig.gpu.bar.write_count();
  ResetReport report;
  CHECK(device.reset_asic(ResetRequest(), &report) == ResetStatus::kDropped);
  CHECK_EQ(rig.gpu.bar.write_count(), writes);
  CHECK(rig.smu_messages.empty());
  check_running(rig, device);
  device.stop();
  CHECK(rig.engines_off());
  CHECK(smu_index(rig, kRvMsgDisableGfxOff) == 0);
  CHECK(smu_index(rig, kRvMsgPowerDownSdma) > 0);
}

// Raven 1 with a `_vcn` file (8.1, 13.2): the PSP loads it as the 13th image (UcodeId Vcn), and the video start runs after the bring-up.
// This board has no VCN behind the BAR (the tiles never report on), so the start fails at the tile power-up, the SMU is told to power
// VCN down again, the video buffers go back, and the device keeps running (D60).
void test_raven_video_fails_alone() {
  Rig rig(raven());
  rig.files.put(rig.identity, Firmware::kVcn, amdgfx9test::fw_plain(1, 32, 0x20000, 0x91, 0x01100000));
  // The PSP answers each LOAD_IP_FW with where it placed the image (the response's firmware address, +8/+12): here the image's own
  // address, which the VCN 1.0 start programs as its window 0 (VideoCodecs.md 9.2).
  rig.psp->respond = [](const FakeAmdGfx9Psp::Command& c, uint8_t* response) {
    if (c.id != kLoadIpFw || c.body.size() < 8) return;
    for (uint32_t i = 0; i < 8; ++i) response[8 + i] = c.body[i];
  };
  AmdGfx9Device device(rig.context);
  rig.device = &device;
  CHECK(device.start());
  check_running(rig, device);
  CHECK_EQ(rig.psp->count(kLoadIpFw), 13);
  CHECK(device.facts().video_tried);
  if (device.facts().video.step != VideoStep::kVcnStart) printf("video step: %s\n", video_step_name(device.facts().video.step));
  CHECK(device.facts().video.step == VideoStep::kVcnStart);
  CHECK(!device.facts().video_running && device.video() == nullptr);
  CHECK(smu_index(rig, kRvMsgPowerUpVcn) >= 0);
  CHECK(smu_index(rig, kRvMsgPowerDownVcn) > smu_index(rig, kRvMsgPowerUpVcn));
  CHECK(strcmp(device.status(), "running") == 0);
  // A suspend and resume tries it again, with the same result, and the engines come back.
  CHECK(device.suspend());
  rig.smu_messages.clear();
  rig.psp->clear();
  rig.engines.reset_engines();
  CHECK(device.resume());
  check_running(rig, device);
  CHECK(device.facts().video.step == VideoStep::kVcnStart);
  CHECK(smu_index(rig, kRvMsgPowerUpVcn) >= 0);
  device.stop();
  CHECK(rig.engines_off());
}

// Vega 20 with a `_uvd` file (8.1, 13.2): the PSP loads it as UVD and again as UVD1 (16 images), and the UVD 7 start of both instances
// runs after the bring-up with window 0 of each at the address the PSP answered. This board has no UVD behind the BAR (the VCPU never
// reports running), so the start fails at the boot of instance 0 after both instances' windows were set (VideoCodecs.Sequences.md 3),
// both are stopped, and the device keeps running (D60). No SMU message is sent for UVD (15.2).
void test_vega20_uvd_fails_alone() {
  Rig rig;
  rig.files.put(rig.identity, Firmware::kUvd, amdgfx9test::fw_plain(1, 32, 0x3F000, 0xA7, 0x01500001));
  rig.psp->respond = [](const FakeAmdGfx9Psp::Command& c, uint8_t* response) {
    if (c.id != kLoadIpFw || c.body.size() < 8) return;
    for (uint32_t i = 0; i < 8; ++i) response[8 + i] = c.body[i];
  };
  AmdGfx9Device device(rig.context);
  rig.device = &device;
  CHECK(device.start());
  check_running(rig, device);
  CHECK_EQ(rig.psp->count(kLoadIpFw), 16);
  // The two UVD loads read the same image (one placement): the last two LOAD_IP_FW name one address.
  std::vector<uint64_t> addresses;
  for (const FakeAmdGfx9Psp::Command& c : rig.psp->commands()) {
    if (c.id != kLoadIpFw || c.body.size() < 8) continue;
    addresses.push_back(uint64_t{Rig::le32(c.body.data())} | (uint64_t{Rig::le32(c.body.data() + 4)} << 32));
  }
  CHECK_EQ(addresses.size(), 16);
  if (addresses.size() == 16) {
    CHECK_EQ(addresses[14], addresses[15]);
    const uint8_t* image = rig.host(addresses[15], 0x3F000);
    CHECK(image != nullptr && image[0] == 0xA7);
    // Window 0 of each instance (UVD_LMI_VCPU_CACHE_64BIT_BAR_LOW at segment 1 + 0x45F) is the PSP's answer.
    const std::vector<uint64_t> bar0 = rig.gpu.bar.writes_to(4ull * (0x7E00 + 0x45F));
    const std::vector<uint64_t> bar1 = rig.gpu.bar.writes_to(4ull * (0x9000 + 0x45F));
    CHECK(!bar0.empty() && bar0.front() == static_cast<uint32_t>(addresses[14]));
    CHECK(!bar1.empty() && bar1.front() == static_cast<uint32_t>(addresses[15]));
  }
  CHECK(device.facts().video_tried);
  if (device.facts().video.step != VideoStep::kUvdStart) printf("video step: %s\n", video_step_name(device.facts().video.step));
  CHECK(device.facts().video.step == VideoStep::kUvdStart);
  CHECK(device.facts().video.engine == amd_video::EngineStatus::BootTimeout);
  CHECK_EQ(device.facts().video.instance, 0);
  CHECK(!device.facts().video_running && device.video() == nullptr);
  CHECK(strcmp(device.status(), "running") == 0);
  // Both instances left stopped: the VCPU clocks off (UVD_VCPU_CNTL at segment 1 + 0x598).
  CHECK_EQ(rig.gpu.bar.peek(4ull * (0x7E00 + 0x598)), 0);
  CHECK_EQ(rig.gpu.bar.peek(4ull * (0x9000 + 0x598)), 0);
  // A suspend and resume loads both again and tries again.
  CHECK(device.suspend());
  rig.psp->clear();
  rig.engines.reset_engines();
  CHECK(device.resume());
  check_running(rig, device);
  CHECK_EQ(rig.psp->count(kLoadIpFw), 16);
  CHECK(device.facts().video.step == VideoStep::kUvdStart);
  device.stop();
  CHECK(rig.engines_off());
}

// A bad `_vcn` file (a header that points past its end) is not fatal (D59): the other 12 images load and the video reports it.
void test_raven_bad_vcn_file() {
  Rig rig(raven());
  amdgfx9test::FwFile bad = amdgfx9test::fw_plain(1, 32, 0x2000, 0x91, 0x01100000);
  bad.put32(20, 0x100000);   // ucode bytes past the end
  rig.files.put(rig.identity, Firmware::kVcn, bad);
  AmdGfx9Device device(rig.context);
  rig.device = &device;
  CHECK(device.start());
  check_running(rig, device);
  CHECK_EQ(rig.psp->count(kLoadIpFw), 12);
  CHECK(device.facts().video.step == VideoStep::kBadFirmware);
  CHECK(smu_index(rig, kRvMsgPowerUpVcn) < 0);
  CHECK(device.suspend());
  rig.psp->clear();
  rig.engines.reset_engines();
  CHECK(device.resume());
  check_running(rig, device);
  device.stop();
}

// Picasso (0x15D8, strap revision below 8, not an AM4 board): the same start, and mode 2 through DeviceDriverReset (15.6) with the
// carve-out kept (no VRAM loss), the POST, GFXOFF left before the fini and allowed again at the end of the bring-up.
void test_picasso() {
  Board board = raven();
  board.chip = Chip::kPicasso;
  board.device = 0x15D8;
  Rig rig(board);
  AmdGfx9Device device(rig.context);
  rig.device = &device;
  check_apu_start(rig, device, Chip::kPicasso);
  rig.smu_messages.clear();
  rig.psp->clear();
  ResetReport report;
  CHECK(device.reset_asic(ResetRequest(), &report) == ResetStatus::kOk);
  CHECK(report.method == ResetMethod::kMode2);
  CHECK(!report.vram_lost);
  CHECK_EQ(device.vram_lost_count(), 0);
  CHECK(report.post.posted);
  check_running(rig, device);
  const long reset = smu_index(rig, kRvMsgDeviceDriverReset);
  CHECK(reset >= 0 && rig.smu_messages[reset].argument == 2);
  const long disallow = smu_index(rig, kRvMsgDisableGfxOff);
  CHECK(disallow >= 0 && disallow < reset);
  CHECK(smu_index(rig, kRvMsgEnableGfxOff) > reset);
  CHECK_EQ(rig.psp->mode1_resets(), 0);
  CHECK(expected_images(rig.loaded_tags(), true));
  device.stop();
  CHECK(rig.engines_off());
}

}  // namespace

int main() {
  {
    LowDmaAllocator probe;
    if (!probe.mapped()) {
      printf("AmdGfx9DeviceStartTest: FAILED: the low DMA arena could not be mapped\n");
      return 1;
    }
  }
  test_start_and_stop();
  test_suspend_resume();
  test_mode1_reset();
  test_ras_ta();
  test_vega10();
  test_raven();
  test_raven_video_fails_alone();
  test_vega20_uvd_fails_alone();
  test_raven_bad_vcn_file();
  test_picasso();
  test_failures();
  if (g_failed) {
    printf("AmdGfx9DeviceStartTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdGfx9DeviceStartTest: all passed\n");
  return 0;
}
