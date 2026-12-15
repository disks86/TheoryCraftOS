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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/Nvkm/NvFb.hpp"

namespace hardware {
namespace nv {

namespace {

// ---- Registers (BAR0 offsets), checked against nouveau in Linux 7.2 (the functions named), per family. ----
//   Tesla     0x10020c  size: bits 31:8 the low bytes, bits 7:0 bits 39:32 (nv50_ram_ctor)
//   Tesla     0x100714  bits 2:0 memory type (0 DDR1, 1 DDR2/DDR3, 2 GDDR3, 3 GDDR4, 4 GDDR5) (nv50_ram_ctor)
//   Fermi..GP100 0x022438  number of FBPs (gf100_ram_ctor)
//   Fermi, Kepler 0x022554 disabled partitions (gf100_ram_probe_fbp); GM107..GP100: 0x021c14 (gm107_ram_probe_fbp). One bit per FBPA
//             where an FBP has several.
//   GF108, Kepler, GM107  0x02243c the number of FBPAs; / 0x022438 = FBPAs per FBP (gf108_ram_probe_fbp_amount). The other Fermis have one
//             FBPA per FBP (gf100_ram_probe_fbp_amount).
//   GM20x, GP100  0x022450 LTCs per FBP, 0x022458 FBPAs per FBP, 0x021d38 disabled FBPs, 0x021d70 + fbp * 4 that FBP's disabled LTCs
//             (gm200_ram_probe_fbp_amount)
//   Fermi..GM20x  0x11020c + fbpa * 0x1000   MiB in that FBPA (gf100_ram_probe_fbpa_amount); GP100: 0x90020c + fbpa * 0x4000
//             (gp100_ram_probe_fbpa)
//   GP10x, Volta, Turing  0x100ce0  the size the VBIOS set up: (bits 9:4) << (bits 3:0) MiB, less 1/16 with bit 30 (ECC)
//             (gp102_fb_vidmem_size)
//   GA10x     0x1183a4  usable VRAM in MiB (ga102_fb_vidmem_size). On Turing only used to lower the figure: nouveau does not read it there.
//   0x619f04 (Tesla..Pascal), 0x625f04 (Volta on)  display VGA workspace: bit 3 valid, bits 1:0 the aperture (1 VRAM), bits 31:8 the
//             address >> 8 (pramin_init; tu102_gsp_oneinit keeps everything above it, as done here)
constexpr uint32_t kNv50Size = 0x10020c, kNv50Type = 0x100714;
constexpr uint32_t kFbpCount = 0x022438, kFbpaCount = 0x02243c, kGf100Disabled = 0x022554, kGm107Disabled = 0x021c14;
constexpr uint32_t kGm200Ltcs = 0x022450, kGm200FbpasPerFbp = 0x022458, kGm200FbpDisabled = 0x021d38, kGm200LtcDisabled = 0x021d70;
constexpr uint32_t kFbpaSize = 0x11020c, kFbpaStride = 0x1000, kGp100FbpaSize = 0x90020c, kGp100FbpaStride = 0x4000;
constexpr uint32_t kGp102Size = 0x100ce0, kUsableFbMiB = 0x1183a4;
constexpr uint32_t kNv50VgaWorkspace = 0x619f04, kGv100VgaWorkspace = 0x625f04;
//   fb_init_mmu: 0x100c80 bit 0 = 64 KiB big pages (gf100_fb_init_page); GM20x and Pascal: bits 12:11 = 3, the size comes from each
//                instance block (gm200_fb_init_page with no size forced, nouveau's default); Volta on: not written
//                0x100c10 = sysmem flush page >> 8, below 2^40 on every family (gf100_fb_sysmem_flush_page_init)
//                0x100cc8 / 0x100ccc = the VRAM pages (>> 8) faulting writes / reads are sent to, 0x100cc4 bits 18:17 = their size in
//                64 KiB, at most 2 (gm200_fb_init, GM20x on); 0x100c14 bit 18 off (gp100_fb_init_remapper, Pascal); the four copied to
//                0x1fac80.. (gp100_fb_init_unkn: GP100, Volta, Turing, Ampere)
constexpr uint32_t kMmuCtrl = 0x100c80, kMmuFaultPageSize = 0x100cc4, kMmuFaultWrite = 0x100cc8, kMmuFaultRead = 0x100ccc;
constexpr uint32_t kSysmemFlush = 0x100c10, kRemapper = 0x100c14, kUnknownCopy = 0x0fa000;   // (0x100c80 -> 0x1fac80)

constexpr uint64_t kMiB = 1ull << 20;
constexpr uint64_t kMinVram = 8 * kMiB, kMaxVram = 256ull << 30;   // plausibility bounds: nothing NVIDIA made is outside them
constexpr uint32_t kMaxPartitions = 32;
constexpr uint64_t kVgaReserve = 256 * 1024;                     // nouveau: rsvd_head ("vga memory")
constexpr uint64_t kVbiosReserve = 1 * kMiB;                     // nouveau: rsvd_tail ("vbios etc")

// All ones (the GPU is gone) or the PRI hub's error words (0xbadXXXXX: nothing answers at that address).
bool bad_read(uint32_t v) { return v == 0xFFFFFFFFu || (v >> 20) == 0xBAD; }

// What gf100_ram_ctor adds up over the FBPs. The GPU interleaves addresses over every L2 slice (LTC), so only as much of each as the
// smallest has is one linear range from 0; what larger partitions have on top appears far above it (0x200000000 on, 0x1000000000 from
// GM107 on).
struct PartitionSum {
  uint64_t smallest_per_ltc = ~uint64_t{0};
  uint32_t ltcs = 0;
};

// Adds one FBPA's size (in MiB) to the probe and to its FBP's sum; false for a value no partition has.
bool add_partition(VramProbe& p, uint32_t mib, uint64_t* fbp_mib) {
  if (bad_read(mib) || mib > 64 * 1024) [[unlikely]] return false;
  if (mib == 0) return true;  // an FBPA with no memory behind it (floorswept but not fused off)
  const uint64_t bytes = uint64_t(mib) * kMiB;
  if (!p.info.partitions || bytes < p.info.partition_bytes) p.info.partition_bytes = bytes;
  ++p.info.partitions;
  p.info.bytes += bytes;
  *fbp_mib += mib;
  return true;
}

void add_fbp(PartitionSum& sum, uint64_t mib, uint32_t ltcs) {
  if (mib == 0 || ltcs == 0) return;
  const uint64_t per_ltc = mib / ltcs * kMiB;
  if (per_ltc < sum.smallest_per_ltc) sum.smallest_per_ltc = per_ltc;
  sum.ltcs += ltcs;
}

// Keeps what lies past the linear range out of the heap (nouveau puts it in a second heap at its own address; it is not used here).
void finish_sum(VramProbe& p, const PartitionSum& sum) {
  if (sum.ltcs == 0) return;
  const uint64_t linear = sum.smallest_per_ltc * sum.ltcs;
  p.info.uneven = linear < p.info.bytes;
  if (p.info.uneven) p.info.nonlinear_tail = p.info.bytes - linear;
}

FbError probe_nv50(INvRegisters& regs, VramProbe& p) {
  const uint32_t raw = regs.read32(kNv50Size);
  if (bad_read(raw)) [[unlikely]] return FbError::Garbage;
  p.info.bytes = (uint64_t(raw) & 0xFFFFFF00u) | (uint64_t(raw & 0xFF) << 32);
  p.info.partitions = 1;
  p.info.partition_bytes = p.info.bytes;
  switch (regs.read32(kNv50Type) & 7) {
    case 0: p.info.type = RamType::Ddr1; break;
    case 1: p.info.type = RamType::Ddr2; break;   // or DDR3: nouveau asks the BIOS
    case 2: p.info.type = RamType::Gddr3; break;
    case 3: p.info.type = RamType::Gddr4; break;
    case 4: p.info.type = RamType::Gddr5; break;
    default: break;
  }
  return FbError::None;
}

// gf100_ram_ctor with the probes of gf100_ram, gf108_ram, gk104_ram and gm107_ram.
FbError probe_gf100(INvRegisters& regs, const Chip& chip, VramProbe& p) {
  const uint32_t fbps = regs.read32(kFbpCount), disabled = regs.read32(chip.family == Family::Maxwell ? kGm107Disabled : kGf100Disabled);
  if (bad_read(fbps) || bad_read(disabled)) [[unlikely]] return FbError::Garbage;
  if (fbps == 0) [[unlikely]] return FbError::NoMemory;
  if (fbps > kMaxPartitions) [[unlikely]] return FbError::Garbage;
  uint32_t per_fbp = 1;
  if (chip.family >= Family::Kepler || chip.chipset == 0xc1) {
    const uint32_t fbpas = regs.read32(kFbpaCount);
    if (bad_read(fbpas) || fbpas > kMaxPartitions) [[unlikely]] return FbError::Garbage;
    per_fbp = fbpas / fbps;
  }
  PartitionSum sum;
  for (uint32_t fbp = 0; fbp < fbps; ++fbp) {
    uint64_t mib = 0;
    for (uint32_t fbpa = fbp * per_fbp; fbpa < (fbp + 1) * per_fbp; ++fbpa) {
      if (disabled & (1u << fbpa)) continue;
      if (!add_partition(p, regs.read32(kFbpaSize + fbpa * kFbpaStride), &mib)) [[unlikely]] return FbError::Garbage;
    }
    add_fbp(sum, mib, 1);
  }
  finish_sum(p, sum);
  return FbError::None;
}

// gf100_ram_ctor with gm200_ram's and gp100_ram's probes.
FbError probe_gm200(INvRegisters& regs, const Chip& chip, VramProbe& p) {
  const uint32_t fbps = regs.read32(kFbpCount), ltcs = regs.read32(kGm200Ltcs), fbpas = regs.read32(kGm200FbpasPerFbp);
  const uint32_t fbp_off = regs.read32(kGm200FbpDisabled), fbpa_off = regs.read32(kGm107Disabled);
  if (bad_read(fbps) || bad_read(ltcs) || bad_read(fbpas) || bad_read(fbp_off) || bad_read(fbpa_off)) [[unlikely]] return FbError::Garbage;
  if (fbps == 0 || fbpas == 0 || ltcs == 0) [[unlikely]] return FbError::NoMemory;
  if (fbps > kMaxPartitions || fbpas > 4 || ltcs > 8 || fbps * fbpas > kMaxPartitions) [[unlikely]] return FbError::Garbage;
  const bool gp100 = chip.family == Family::Pascal;
  const uint32_t base = gp100 ? kGp100FbpaSize : kFbpaSize, stride = gp100 ? kGp100FbpaStride : kFbpaStride;
  PartitionSum sum;
  for (uint32_t fbp = 0; fbp < fbps; ++fbp) {
    if (fbp_off & (1u << fbp)) continue;
    const uint32_t ltc_off = regs.read32(kGm200LtcDisabled + fbp * 4);
    if (bad_read(ltc_off)) [[unlikely]] return FbError::Garbage;
    uint64_t mib = 0;
    for (uint32_t fbpa = fbp * fbpas; fbpa < (fbp + 1) * fbpas; ++fbpa) {
      if (fbpa_off & (1u << fbpa)) continue;
      if (!add_partition(p, regs.read32(base + fbpa * stride), &mib)) [[unlikely]] return FbError::Garbage;
    }
    const uint32_t live = static_cast<uint32_t>(__builtin_popcount(~ltc_off & ((1u << ltcs) - 1)));
    if (mib && !live) [[unlikely]] return FbError::Garbage;   // memory behind no L2 slice
    add_fbp(sum, mib, live);
  }
  finish_sum(p, sum);
  return FbError::None;
}

// gp102_fb_vidmem_size.
FbError probe_gp102(INvRegisters& regs, VramProbe& p) {
  const uint32_t raw = regs.read32(kGp102Size);
  if (bad_read(raw)) [[unlikely]] return FbError::Garbage;
  uint64_t bytes = uint64_t{(raw >> 4) & 0x3F} << ((raw & 0xF) + 20);
  if (raw & 0x40000000) bytes = bytes / 16 * 15;
  p.info.bytes = bytes;
  return FbError::None;
}

RamType default_type(const Chip& chip) {
  switch (chip.family) {
    case Family::Fermi: case Family::Kepler: case Family::Maxwell: return RamType::Gddr5;
    case Family::Pascal: return chip.chipset == 0x130 ? RamType::Hbm2 : RamType::Gddr5;  // GP100 HBM2; GP102/104 may be GDDR5X
    case Family::Volta: return RamType::Hbm2;
    case Family::Turing: return chip.chipset == 0x167 ? RamType::Gddr5 : RamType::Gddr6;  // TU117 boards come with either
    case Family::Ampere: case Family::Ada: return RamType::Gddr6;
    case Family::Hopper: return RamType::Hbm2;
    default: return RamType::Unknown;
  }
}

}  // namespace

const char* ram_type_name(RamType type) {
  switch (type) {
    case RamType::Ddr1: return "DDR1";
    case RamType::Ddr2: return "DDR2";
    case RamType::Ddr3: return "DDR3";
    case RamType::Gddr3: return "GDDR3";
    case RamType::Gddr4: return "GDDR4";
    case RamType::Gddr5: return "GDDR5";
    case RamType::Gddr5x: return "GDDR5X";
    case RamType::Gddr6: return "GDDR6";
    case RamType::Gddr6x: return "GDDR6X";
    case RamType::Hbm2: return "HBM2";
    default: return "unknown";
  }
}

namespace {
// The memory type, and the regions at the bottom (VGA) and the top (VBIOS, display/VGA workspace) the firmware keeps.
void finish_probe(INvRegisters& regs, const Chip& chip, RamType bios_type, VramProbe& p) {
  if (p.info.type == RamType::Unknown || bios_type != RamType::Unknown) {
    p.info.type = bios_type != RamType::Unknown ? bios_type : default_type(chip);
    p.info.type_guessed = bios_type == RamType::Unknown;
  }

  p.info.reserved_head = kVgaReserve;
  p.info.reserved_tail = kVbiosReserve;
  p.info.reserved_tail += p.info.nonlinear_tail;
  // The display's VGA workspace (the firmware's copy of the VBIOS lives there): keep everything above it. A chip without a display answers
  // with an error word, which is no address.
  const uint32_t vga = regs.read32(chip.family >= Family::Volta ? kGv100VgaWorkspace : kNv50VgaWorkspace);
  if (!bad_read(vga) && (vga & 8) && (vga & 3) == 1) {
    const uint64_t base = uint64_t(vga & 0xFFFFFF00u) << 8;
    if (base >= p.info.bytes / 2 && base < p.info.bytes && p.info.bytes - base > p.info.reserved_tail)
      p.info.reserved_tail = (p.info.bytes - base + 0xFFFF) & ~uint64_t{0xFFFF};
  }
  p.error = FbError::None;
}
}  // namespace

VramProbe probe_vram_display(INvRegisters& regs, const Chip& chip, RamType bios_type) {
  VramProbe p = probe_vram(regs, chip, bios_type);
  if (p.error != FbError::NeedsGsp || chip.family != Family::Ampere || chip.chipset < 0x172) return p;
  // ga102_fb_vidmem_size: the size is what the firmware left usable (0x1183a4, MiB); the memory type from the VBIOS.
  if (p.info.bytes < kMinVram || p.info.bytes > kMaxVram) {
    p.error = p.info.bytes == 0 ? FbError::NoMemory : FbError::Garbage;
    p.info = VramInfo{};
    return p;
  }
  p.info.type = RamType::Unknown;
  finish_probe(regs, chip, bios_type, p);
  return p;
}

VramProbe probe_vram(INvRegisters& regs, const Chip& chip, RamType bios_type) {
  VramProbe p;
  FbError error = FbError::Unsupported;
  switch (chip.family) {
    case Family::Tesla: error = probe_nv50(regs, p); break;
    case Family::Fermi: case Family::Kepler: error = probe_gf100(regs, chip, p); break;
    case Family::Maxwell: error = chip.chipset >= 0x120 ? probe_gm200(regs, chip, p) : probe_gf100(regs, chip, p); break;
    case Family::Pascal: error = chip.chipset == 0x130 ? probe_gm200(regs, chip, p) : probe_gp102(regs, p); break;
    case Family::Volta: case Family::Turing: error = probe_gp102(regs, p); break;
    case Family::Ampere: case Family::Hopper: case Family::Ada: case Family::Blackwell: {
      const uint32_t mib = regs.read32(kUsableFbMiB);
      if (!bad_read(mib) && mib) p.info.bytes = uint64_t(mib) * kMiB;
      p.info.type = default_type(chip);
      p.info.type_guessed = true;
      p.error = FbError::NeedsGsp;
      return p;
    }
    default: break;
  }
  if (error != FbError::None) {
    p.info = VramInfo{};
    p.error = error;
    return p;
  }
  if (chip.family == Family::Turing) {
    // Not in nouveau for Turing: the firmware's figure of what is usable. Only ever makes the heap smaller.
    const uint32_t mib = regs.read32(kUsableFbMiB);
    if (!bad_read(mib) && mib && uint64_t(mib) * kMiB < p.info.bytes) p.info.bytes = uint64_t(mib) * kMiB;
  }
  if (p.info.bytes == 0) { p.info = VramInfo{}; p.error = FbError::NoMemory; return p; }
  if (p.info.bytes < kMinVram || p.info.bytes > kMaxVram || p.info.bytes % kMiB) { p.info = VramInfo{}; p.error = FbError::Garbage; return p; }
  finish_probe(regs, chip, bios_type, p);
  if (p.info.usable_bytes() == 0) [[unlikely]] { p.info = VramInfo{}; p.error = FbError::Garbage; }
  return p;
}

bool fb_init_mmu(INvRegisters& regs, const Chip& chip, uint32_t big_page_shift, const FbInitPages& pages) {
  if (chip.family < Family::Fermi || chip.family > Family::Ampere) [[unlikely]] return false;
  const bool gm200 = chip.chipset >= 0x120;
  if (chip.family <= Family::Maxwell && big_page_shift != 16 && big_page_shift != 17) [[unlikely]] return false;
  if (pages.sysmem_flush % 4096 || pages.sysmem_flush >> 40) [[unlikely]] return false;   // (gf100_fb_sysmem_flush_page_init: 40 bits)
  if (gm200) {
    const uint64_t align = pages.fault_bytes ? pages.fault_bytes : 4096;
    if ((align & (align - 1)) || align < 4096 || !pages.fault_read || !pages.fault_write || pages.fault_read % align || pages.fault_write % align ||
        pages.fault_read >> 40 || pages.fault_write >> 40) [[unlikely]]
      return false;
  }
  // nvkm_fb_init's order: the flush page, init, init_remapper, init_page, init_unkn.
  if (pages.sysmem_flush) regs.write32(kSysmemFlush, static_cast<uint32_t>(pages.sysmem_flush >> 8));
  if (gm200) {
    regs.write32(kMmuFaultWrite, static_cast<uint32_t>(pages.fault_write >> 8));
    regs.write32(kMmuFaultRead, static_cast<uint32_t>(pages.fault_read >> 8));
    const uint64_t units = pages.fault_bytes >> 16;
    regs.mask(kMmuFaultPageSize, 0x00060000, static_cast<uint32_t>(units < 2 ? units : 2) << 17);
  }
  if (chip.family == Family::Pascal) regs.mask(kRemapper, 0x00040000, 0);
  if (!gm200) regs.mask(kMmuCtrl, 0x00000001, big_page_shift == 16 ? 1 : 0);
  else if (chip.family <= Family::Pascal) regs.mask(kMmuCtrl, 0x00001800, 0x00001800);
  static constexpr uint32_t kCopied[] = {kMmuCtrl, kMmuFaultPageSize, kMmuFaultWrite, kMmuFaultRead};
  if (chip.chipset == 0x130 || chip.family >= Family::Volta)
    for (const uint32_t reg : kCopied) regs.write32(reg + kUnknownCopy, regs.read32(reg));
  return true;
}

// ---- NvFb ----

bool NvFb::init(const VramInfo& info) {
  NvLockGuard guard(lock_);
  info_ = info;
  bad_releases_ = 0;
  if (info.usable_bytes() < kMinAlignment) return false;
  return heap_.reset(info.usable_start(), info.usable_bytes());
}

Optional<uint64_t> NvFb::allocate(uint64_t bytes, uint64_t alignment) {
  if (bytes == 0 || bytes > ~uint64_t{0} - (kMinAlignment - 1)) return {};
  if (alignment < kMinAlignment) alignment = kMinAlignment;
  const uint64_t rounded = (bytes + kMinAlignment - 1) & ~(kMinAlignment - 1);
  NvLockGuard guard(lock_);
  return heap_.allocate(rounded, alignment);
}

bool NvFb::release(uint64_t address) {
  NvLockGuard guard(lock_);
  if (heap_.release(address)) return true;
  ++bad_releases_;
  return false;
}

bool NvFb::owns(uint64_t address, uint64_t bytes) {
  NvLockGuard guard(lock_);
  const auto r = heap_.allocation_containing(address);
  return r && bytes <= r->end() - address;
}

uint64_t NvFb::free_bytes() {
  NvLockGuard guard(lock_);
  return heap_.free_bytes();
}

uint32_t NvFb::allocation_count() {
  NvLockGuard guard(lock_);
  return heap_.allocation_count();
}

// ---- NvVramMemory ----

GpuMemory NvVramMemory::allocate(MemoryTarget target, uint64_t bytes, uint64_t alignment) {
  if (target != MemoryTarget::Vram) return system_ ? system_->allocate(target, bytes, alignment) : GpuMemory{};
  if (bytes == 0 || bytes > ~uint64_t{0} - 4095 || (alignment & (alignment - 1)) != 0) return {};
  // Objects that ask for page alignment are rounded to whole pages, so the whole object can be mapped into a VMM.
  const uint64_t granule = alignment >= 4096 ? 4096 : 256;
  const uint64_t rounded = (bytes + granule - 1) & ~(granule - 1);
  const Optional<uint64_t> at = fb_.allocate(rounded, alignment);
  if (!at) [[unlikely]] return {};
  if (!access_.fill32(*at, rounded, 0)) {
    (void)fb_.release(*at);
    return {};
  }
  GpuMemory m;
  m.gpu_address = *at;
  m.bytes = rounded;
  m.target = MemoryTarget::Vram;
  return m;
}

void NvVramMemory::release(GpuMemory& memory) {
  if (!memory.valid()) return;
  if (memory.target != MemoryTarget::Vram) {
    if (system_) system_->release(memory);
    memory = GpuMemory{};
    return;
  }
  (void)fb_.release(memory.gpu_address);  // a double release is counted by NvFb (bad_releases) and changes nothing
  memory = GpuMemory{};
}

void NvVramMemory::flush(const GpuMemory& memory) {
  if (memory.target != MemoryTarget::Vram) {
    if (system_) system_->flush(memory);
    return;
  }
  (void)access_.flush_writes();
}

bool NvVramMemory::read32(const GpuMemory& memory, uint64_t offset, uint32_t* value) {
  if (memory.target != MemoryTarget::Vram) return system_ ? system_->read32(memory, offset, value) : INvMemory::read32(memory, offset, value);
  if (offset % 4 || offset > memory.bytes || memory.bytes - offset < 4) return false;
  return access_.read32(memory.gpu_address + offset, value);
}

bool NvVramMemory::write32(const GpuMemory& memory, uint64_t offset, uint32_t value) {
  if (memory.target != MemoryTarget::Vram) return system_ ? system_->write32(memory, offset, value) : INvMemory::write32(memory, offset, value);
  if (offset % 4 || offset > memory.bytes || memory.bytes - offset < 4) return false;
  return access_.write32(memory.gpu_address + offset, value);
}

}  // namespace nv
}  // namespace hardware
