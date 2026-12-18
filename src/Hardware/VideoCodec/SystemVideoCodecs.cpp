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

#include "Hardware/VideoCodec/SystemVideoCodecs.hpp"
#include "FileSystem/FirmwareFiles.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Hardware/VideoCodec/AMD/AmdUvd6VideoEngine.hpp"
#include "Hardware/VideoCodec/AMD/AmdVcnVideoEngine.hpp"
#include "Hardware/VideoCodec/Intel/IntelMediaVideoEngine.hpp"
#include "Hardware/VideoCodec/NVIDIA/NvidiaVideoEngine.hpp"

namespace hardware {

namespace {
template <class T, class... Args>
void try_add(List<UniquePointer<IVideoCodecDevice>>& list, allocators::IAllocator& allocator, Args... args) {
  UniquePointer<T> device = UniquePointer<T>::make(allocator, allocator, args...);
  if (!device) return;
  if (!device->initialize()) {
    device->shutdown();
    return;
  }
  list.push_back(UniquePointer<IVideoCodecDevice>(util::move(device)));
}
}  // namespace

// The register window of an Intel GPU, if it is safe to touch: a generation whose media registers are known, memory decoding switched on (the
// firmware did that for its display), and a register BAR the firmware assigned. Empty otherwise.
MmioRegion SystemVideoCodecs::intel_registers(const PciDeviceInfo& d) const {
  constexpr uint16_t kPciCommand = 0x04;
  constexpr uint32_t kMemorySpace = 1u << 1;
  MmioRegion region;
  if (!mmio_ || !IntelMediaEngineHw::supported(intel_gpu_identify(d.device_id).architecture)) return region;
  if (!(pci_.read32(d.address, kPciCommand) & kMemorySpace)) return region;
  const uint64_t base = pci_.memory_bar(d.address, 0);
  if (base == 0 || !mmio_->map_registers(base, IntelMediaEngineHw::register_window(intel_gpu_identify(d.device_id).architecture), &region)) return MmioRegion();
  return region;
}

// The first page of an NVIDIA GPU's register BAR, where the chip ID registers are, if it is safe to touch: a mapper, memory decoding switched on (the
// firmware did that for its display) and a register BAR the firmware assigned. Empty otherwise.
MmioRegion SystemVideoCodecs::nvidia_registers(const PciDeviceInfo& d) const {
  constexpr uint16_t kPciCommand = 0x04;
  constexpr uint32_t kMemorySpace = 1u << 1;
  MmioRegion region;
  if (!mmio_ || !(pci_.read32(d.address, kPciCommand) & kMemorySpace)) return region;
  const uint64_t base = pci_.memory_bar(d.address, 0);
  if (base == 0 || !mmio_->map_registers(base, NvidiaMediaEngineHw::kRegisterWindow, &region)) return MmioRegion();
  return region;
}

// Where the IP discovery table of an AMD GPU can be looked for, if it can be reached (the last 64 KiB of a card's video memory; an APU's whole memory BAR, up to a limit): a generation that has one, a mapper and a
// sizer, memory decoding switched on, and a memory BAR that covers the whole of video memory (a smaller window - no resizable BAR - cannot show its end,
// and then the probe finds no table). Empty otherwise.
MmioRegion SystemVideoCodecs::amd_discovery_window(const PciDeviceInfo& d, uint64_t* bar_size) const {
  constexpr uint16_t kPciCommand = 0x04;
  constexpr uint32_t kMemorySpace = 1u << 1;
  MmioRegion region;
  if (!mmio_ || !bar_sizer_ || !AmdMediaEngineHw::supported(amd_gpu_identify(d.device_id).architecture)) return region;
  if (!(pci_.read32(d.address, kPciCommand) & kMemorySpace)) return region;
  const uint64_t base = pci_.memory_bar(d.address, 0);
  uint64_t size = 0;
  if (base == 0 || !bar_sizer_->bar_size(d.address, 0, &size) || size < AmdMediaEngineHw::kDiscoveryWindow || size > UINT64_MAX - base) return region;
  *bar_size = size;
  if (!amd_gpu_identify(d.device_id).discrete) {
    // A Radeon APU: its video memory is a carve-out of system RAM whose end is not the end of the BAR, so the scan gets the BAR itself (up to the limit).
    const uint64_t mapped = size < AmdMediaEngineHw::kApertureScanLimit ? size : AmdMediaEngineHw::kApertureScanLimit;
    if (!mmio_->map_registers(base, mapped, &region)) return MmioRegion();
    return region;
  }
  if (!mmio_->map_registers(base + (size - AmdMediaEngineHw::kDiscoveryWindow), AmdMediaEngineHw::kDiscoveryWindow, &region)) return MmioRegion();
  return region;
}

// The register BAR (BAR 5) of a Radeon card, first page: where MM_INDEX and MM_DATA are. Empty if there is no mapper, decoding is off, or no BAR 5.
MmioRegion SystemVideoCodecs::amd_registers(const PciDeviceInfo& d, uint64_t length) const {
  constexpr uint16_t kPciCommand = 0x04;
  constexpr uint32_t kMemorySpace = 1u << 1;
  MmioRegion region;
  if (!mmio_ || !(pci_.read32(d.address, kPciCommand) & kMemorySpace)) return region;
  const uint64_t base = pci_.memory_bar(d.address, 5);
  if (base == 0 || !mmio_->map_registers(base, length, &region)) return MmioRegion();
  return region;
}

// The Vega M: the register BAR (BAR 5) and the memory BAR (BAR 0) for the engine; it reads the card's memory controller itself.
void SystemVideoCodecs::add_amd_uvd6(const PciDeviceInfo& d) {
  constexpr uint16_t kPciCommand = 0x04;
  constexpr uint32_t kMemorySpace = 1u << 1;
  UniquePointer<AmdUvd6VideoEngine> device = UniquePointer<AmdUvd6VideoEngine>::make(allocator_, allocator_, d.device_id);
  if (!device) return;
  device->set_pci_address(d.address);
  device->enable_encode(amd_vce3_);
  uint64_t aperture = 0;
  const uint64_t base = pci_.memory_bar(d.address, 0);
  if (mmio_ && bar_sizer_ && (pci_.read32(d.address, kPciCommand) & kMemorySpace) && base != 0 && bar_sizer_->bar_size(d.address, 0, &aperture)) {
    device->set_aperture(base, aperture);
    device->set_registers(amd_registers(d, kAmdGmc8RegisterBytes));
  }
  if (!device->initialize()) {
    device->shutdown();
    return;
  }
  devices_.push_back(UniquePointer<IVideoCodecDevice>(util::move(device)));
}

void SystemVideoCodecs::add_amd(const PciDeviceInfo& d) {
  if (amd_uvd6_ && amd_uvd6_firmware_name(d.device_id)) {
    add_amd_uvd6(d);
    return;
  }
  uint64_t bar_size = 0;
  const MmioRegion window = amd_discovery_window(d, &bar_size);
  UniquePointer<AmdVcnVideoEngine> device = UniquePointer<AmdVcnVideoEngine>::make(allocator_, allocator_, d.device_id, window);
  if (!device) return;
  device->set_pci_address(d.address);
  device->set_pci_revision(static_cast<uint8_t>(pci_.read32(d.address, 0x08) & 0xFF));   // config space offset 8: revision ID
  if (device->gpu().discrete && AmdMediaEngineHw::supported(device->gpu().architecture)) {
    device->set_memory_bar(bar_size);
    device->set_registers(amd_registers(d, AmdMmIndexVramReader::kRegisterWindow));
  }
  // The VCN 1.0 APUs (Raven family): their whole register BAR, from which the engine reads the registers of the memory controller to find where it may go.
  if (amd_vcn1_firmware_name(d.device_id, 0)) device->set_registers(amd_registers(d, kAmdRavenRegisterBytes));
  if (!device->initialize()) {
    device->shutdown();
    return;
  }
  if (!amd_vcn_) {
    amd_vcn_ = device.get();
    amd_vcn_device_ = d;
  }
  devices_.push_back(UniquePointer<IVideoCodecDevice>(util::move(device)));
}

AmdSoc21State SystemVideoCodecs::probe_amd_soc21() const {
  if (!amd_vcn_ || !bar_sizer_ || !amd_vcn_->engine_status().discovery.valid) return AmdSoc21State();
  const AmdIpDiscoveryInfo& discovery = amd_vcn_->engine_status().discovery;
  if (discovery.gc.major != 11) return AmdSoc21State();   // (SOC21 only: the register numbers are graphics 11's)
  uint64_t size = 0;
  if (!bar_sizer_->bar_size(amd_vcn_device_.address, 5, &size) || size == 0) return AmdSoc21State();
  const MmioRegion bar = amd_registers(amd_vcn_device_, size);
  if (!bar.valid()) return AmdSoc21State();
  MmioVcnRegisters registers(bar);
  return amd_soc21_probe(discovery, registers, size / 4);
}

namespace {
// Reads a firmware file whole (the graphics 11 files are all under 1 MiB).
bool read_whole_firmware(filesystem::IFileSystem& files, allocators::IAllocator& allocator, const char* name, ByteBuffer* out) {
  constexpr uint64_t kMostBytes = 4u << 20;
  UniquePointer<filesystem::IFile> file;
  if (filesystem::open_firmware(files, allocator, StringView(name), &file) != filesystem::Status::Ok || !file) [[unlikely]] return false;
  const uint64_t size = file->size();
  if (size == 0 || size > kMostBytes || !out->put_zeros(size)) [[unlikely]] return false;
  uint64_t got = 0;
  return file->read(0, out->writable_view(), &got) == filesystem::Status::Ok && got == size;
}
}  // namespace

// The images' heap: the largest part of the carve-out below the window that the firmware's framebuffer does not touch (kept 2 MiB away from
// it), mapped write-back. The top of the carve-out is left alone (the window's own rule: the firmware's tables live there). Then a check that
// the CPU caches it (the memory-type registers could still make it uncached, and every image drawn by the CPU would crawl): the first
// kImageProbeBytes written and read back must take under kImageProbeLimitUs.
void SystemVideoCodecs::start_amd_images(AmdGfx11Rings& rings, uint64_t mc, uint64_t physical, uint64_t fb_offset, uint64_t fb_bytes, const IClock* clock,
                                         AmdGfx11Start* out) {
  constexpr uint64_t kAlign = 2u << 20, kLeast = 32u << 20, kImageProbeLimitUs = 4000;
  uint64_t best_start = 0, best_end = 0;
  auto consider = [&](uint64_t start, uint64_t end) {
    start = (start + kAlign - 1) & ~(kAlign - 1);
    end &= ~(kAlign - 1);
    if (end > start && end - start > best_end - best_start) best_start = start, best_end = end;
  };
  const uint64_t below = out->window_offset;
  if (fb_offset != UINT64_MAX && fb_bytes && fb_offset < below) {
    const uint64_t fb_end = fb_offset + fb_bytes;
    consider(0, fb_offset > kAlign ? fb_offset - kAlign : 0);
    consider(fb_end + kAlign, below);
  } else {
    consider(0, below);
  }
  if (best_end - best_start < kLeast) {
    out->images_skipped = "no 32 MiB of the carve-out outside the window and the framebuffer";
    return;
  }
  MmioRegion region;
  if (!mmio_->map_cached(physical + best_start, best_end - best_start, &region)) [[unlikely]] {
    out->images_skipped = "the carve-out could not be mapped write-back";
    return;
  }
  UniquePointer<AmdImageHeap> heap = UniquePointer<AmdImageHeap>::make(allocator_, region.address(), mc + best_start, region.length());
  if (!heap || !heap->valid()) [[unlikely]] {
    out->images_skipped = "out of memory";
    return;
  }
  // (the probe through the heap's own allocation: writes, a read of every word, then the lines written back before the engine may use them)
  void* probe = heap->allocate(kImageProbeBytes);
  if (!probe) [[unlikely]] {
    out->images_skipped = "the heap refused its first allocation";
    return;
  }
  const ArrayView<uint32_t> words(static_cast<uint32_t*>(probe), kImageProbeBytes / 4);
  const uint64_t began = clock ? clock->now_us() : 0;
  for (uint64_t i = 0; i < words.size(); ++i) words[i] = static_cast<uint32_t>(i * 2654435761u);
  uint32_t mismatches = 0;
  for (uint64_t i = 0; i < words.size(); ++i) mismatches += words[i] != static_cast<uint32_t>(i * 2654435761u);
  out->images_probe_us = clock ? clock->now_us() - began : 0;
  write_back_lines(words_as_bytes(ArrayView<const uint32_t>(words.data(), words.size())));
  heap->deallocate(probe);
  if (mismatches != 0) [[unlikely]] {
    out->images_skipped = "the carve-out did not keep what the CPU wrote";
    return;
  }
  if (clock && out->images_probe_us > kImageProbeLimitUs) [[unlikely]] {
    out->images_skipped = "the CPU does not cache the carve-out (too slow)";
    return;
  }
  out->images_offset = best_start;
  out->images_bytes = best_end - best_start;
  amd_gfx11_->images = static_cast<UniquePointer<AmdImageHeap>&&>(heap);
  rings.set_image_heap(amd_gfx11_->images.get());
}

SystemVideoCodecs::AmdGfx11Start SystemVideoCodecs::start_amd_gfx11(filesystem::IFileSystem& files, uint64_t framebuffer_base, uint64_t framebuffer_bytes,
                                                                    const IClock* clock) {
  AmdGfx11Start out;
  if (amd_gfx11_ || !amd_vcn_ || !bar_sizer_ || !mmio_) return out;
  const AmdIpDiscoveryInfo& discovery = amd_vcn_->engine_status().discovery;
  if (!AmdGfx11Device::supported(discovery)) return out;
  out.tried = true;
  // The carve-out, as the firmware programmed the memory hub (MMHUB FB_LOCATION and FB_OFFSET, in 16 MiB units).
  const AmdSoc21State state = probe_amd_soc21();
  if (!state.valid || !state.fb_location_base.read || !state.fb_location_top.read || !state.fb_offset.read) [[unlikely]] {
    out.skipped = "the memory hub could not be read";
    return out;
  }
  const uint64_t base_units = state.fb_location_base.value & 0xFFFFFF, top_units = state.fb_location_top.value & 0xFFFFFF;
  if (top_units < base_units || state.fb_offset.value == 0) [[unlikely]] {
    out.skipped = "the firmware set up no video memory";
    return out;
  }
  const uint64_t mc = base_units << 24, physical = uint64_t{state.fb_offset.value & 0xFFFFFF} << 24;
  out.carve_out_bytes = (top_units - base_units + 1) << 24;
  // The firmware's framebuffer, as an offset into the carve-out: BAR 0 shows the carve-out from its start.
  const uint64_t bar0 = pci_.memory_bar(amd_vcn_device_.address, 0);
  uint64_t fb_offset = UINT64_MAX;
  if (framebuffer_bytes && framebuffer_base >= physical && framebuffer_base - physical < out.carve_out_bytes) fb_offset = framebuffer_base - physical;
  else if (framebuffer_bytes && bar0 && framebuffer_base >= bar0 && framebuffer_base - bar0 < out.carve_out_bytes) fb_offset = framebuffer_base - bar0;
  // A 192 MiB window at 256, 128 or 64 MiB that ends 64 MiB before the top and does not touch the framebuffer (Strix Halo's PSP alone asks for 140 MiB).
  constexpr uint64_t kWindow = 192u << 20, kTopReserve = 64u << 20;
  const uint64_t candidates[] = {256u << 20, 128u << 20, 64u << 20};
  for (uint64_t offset : candidates) {
    if (offset + kWindow + kTopReserve > out.carve_out_bytes) continue;
    if (fb_offset != UINT64_MAX && fb_offset < offset + kWindow && fb_offset + framebuffer_bytes > offset) continue;
    out.window_offset = offset;
    out.window_bytes = kWindow;
    break;
  }
  if (out.window_bytes == 0) [[unlikely]] {
    out.skipped = "the carve-out has no free 192 MiB";
    return out;
  }
  uint64_t bar_size = 0;
  if (!bar_sizer_->bar_size(amd_vcn_device_.address, 5, &bar_size) || bar_size == 0) [[unlikely]] {
    out.skipped = "the register BAR has no size";
    return out;
  }
  const MmioRegion bar = amd_registers(amd_vcn_device_, bar_size);
  MmioRegion window;
  if (!bar.valid() || !mmio_->map_uncached(physical + out.window_offset, out.window_bytes, &window)) [[unlikely]] {
    out.skipped = "the registers or the window could not be mapped (uncached)";
    return out;
  }
  AmdCarveOut(window, 0, 0).flush_cpu_caches();   // (lines cached while the firmware's mapping was write-back)
  // Is the window the GPU's memory? The last page is written from the CPU and read through BAR 0, then the other way round.
  uint64_t bar0_size = 0;
  if (bar0 && bar_sizer_->bar_size(amd_vcn_device_.address, 0, &bar0_size) && out.window_offset + out.window_bytes <= bar0_size) {
    MmioRegion aperture;
    if (mmio_->map_uncached(bar0 + out.window_offset + out.window_bytes - 4096, 4096, &aperture)) {
      const uint64_t page = out.window_bytes - 4096;
      out.alias_checked = true;
      for (uint32_t i = 0; i < 1024; ++i) window.write32(page + i * 4, 0x5A000000u | i);
      for (uint32_t i = 0; i < 1024; ++i) out.alias_cpu_to_bar += aperture.read32(i * 4) == (0x5A000000u | i);
      for (uint32_t i = 0; i < 1024; ++i) aperture.write32(i * 4, 0xA5000000u | i);
      for (uint32_t i = 0; i < 1024; ++i) out.alias_bar_to_cpu += window.read32(page + i * 4) == (0xA5000000u | i);
      for (uint32_t i = 0; i < 1024; ++i) window.write32(page + i * 4, 0);
    }
  }
  // The microcode, as linux-firmware names it for graphics 11.5.1 (Strix Halo). (11.5.0 and 11.5.2 have files of their own, not shipped here.)
  if (discovery.gc.revision != 1) [[unlikely]] {
    out.skipped = "only graphics 11.5.1's microcode is shipped";
    return out;
  }
  ByteBuffer sdma(allocator_), pfp(allocator_), me(allocator_), mec(allocator_), mes(allocator_), mes1(allocator_), imu(allocator_), rlc(allocator_), toc(allocator_);
  struct Want { const char* name; ByteBuffer* into; };
  const Want wanted[] = {{"sdma_6_1_1.bin", &sdma}, {"gc_11_5_1_pfp.bin", &pfp}, {"gc_11_5_1_me.bin", &me}, {"gc_11_5_1_mec.bin", &mec},
                         {"gc_11_5_1_mes_2.bin", &mes}, {"gc_11_5_1_mes1.bin", &mes1}, {"gc_11_5_1_imu.bin", &imu}, {"gc_11_5_1_rlc.bin", &rlc},
                         {"psp_14_0_1_toc.bin", &toc}};
  for (const Want& w : wanted) {
    if (!read_whole_firmware(files, allocator_, w.name, w.into)) [[unlikely]] {
      out.skipped = w.name;
      out.report.image = "a firmware file could not be read";
      return out;
    }
  }
  amd_gfx11_ = UniquePointer<AmdGfx11Parts>::make(allocator_, bar, window, mc + out.window_offset, physical + out.window_offset, bar_size / 4, discovery, clock);
  if (!amd_gfx11_) [[unlikely]] {
    out.skipped = "out of memory";
    return out;
  }

  const AmdGfx11Files gfx{sdma.view(), pfp.view(), me.view(), mec.view(), mes.view(), mes1.view(), imu.view(), rlc.view()};
  AmdGfx11Device::VideoMemory vram;
  vram.fb_start = mc;
  vram.fb_end = mc + out.carve_out_bytes - 1;
  vram.system_base = physical;
  // The doorbell BAR (BAR 2): its first page holds the kernel rings' doorbells.
  const uint64_t bar2 = pci_.memory_bar(amd_vcn_device_.address, 2);
  MmioRegion doorbells;
  if (bar2 && mmio_->map_uncached(bar2, 4096, &doorbells)) amd_gfx11_->device.set_doorbells(doorbells);
  out.report = amd_gfx11_->device.start(gfx, toc.view(), vram);
  if (out.report.step != AmdGfx11Device::Step::Done) {
    amd_gfx11_->device.stop();   // the PSP's ring down again; the engine is left to the firmware
    return out;
  }
  if (AmdGfx11Rings* rings = amd_gfx11_->device.draw_rings()) start_amd_images(*rings, mc, physical, fb_offset, framebuffer_bytes, clock, &out);
  return out;
}

// What the engine driver needs of a Gen9.5 GPU, found from its PCI function: the first 2 MiB of the register BAR, the global GTT table (halfway into the 16 MiB BAR,
// its size from the GMCH control word), and eight entries of it nothing uses.
struct IntelHardware {
  MmioRegion registers, ggtt_table;
  uint64_t first_page = 0;
};

bool SystemVideoCodecs::intel_hardware_setup(const PciDeviceInfo& d, IntelHardware* out, uint64_t register_bytes, bool fixed_ggtt) {
  constexpr uint16_t kPciCommand = 0x04, kGmchControl = 0x50;
  constexpr uint32_t kMemorySpace = 1u << 1;
  constexpr uint64_t kBarSize = 16u << 20, kGuardPages = 16;
  const uint64_t kRegisters = register_bytes;
  if (!mmio_ || !(pci_.read32(d.address, kPciCommand) & kMemorySpace)) return false;
  const uint64_t base = pci_.memory_bar(d.address, 0);
  intel_gt::GgttGeometry geometry;
  if (base == 0 || !(fixed_ggtt ? intel_gt::ggtt_geometry_xehp(kBarSize, &geometry) : intel_gt::ggtt_geometry(static_cast<uint16_t>(pci_.read32(d.address, kGmchControl)), kBarSize, &geometry))) return false;
  if (!mmio_->map_registers(base, kRegisters, &out->registers) || !mmio_->map_registers(base + geometry.table_offset, geometry.table_bytes, &out->ggtt_table)) [[unlikely]] return false;
  return intel_gt::find_unused_ggtt_range(out->ggtt_table, intel_gt::VcsDriver::kGgttPagesNeeded, kGuardPages, &out->first_page);
}

void SystemVideoCodecs::initialize() {
  PciDeviceInfo d;
  for (uint32_t i = 0; pci_.pci_device(i, &d); ++i) {
    if (d.class_code != kPciClassDisplay) continue;
    if (d.vendor_id == NvidiaVideoEngine::kPciVendor) try_add<NvidiaVideoEngine>(devices_, allocator_, d.device_id, nvidia_registers(d));
    else if (d.vendor_id == AmdVcnVideoEngine::kPciVendor) add_amd(d);
    else if (d.vendor_id == IntelMediaVideoEngine::kPciVendor) add_intel(d);
  }
  try_add<SoftwareVideoCodec>(devices_, allocator_);
}

void SystemVideoCodecs::add_intel(const PciDeviceInfo& d) {
  UniquePointer<IntelMediaVideoEngine> device = UniquePointer<IntelMediaVideoEngine>::make(allocator_, allocator_, d.device_id, intel_registers(d));
  if (!device) return;
  // A discrete card (Arc) has memory of its own behind a BAR of its own (BAR 2); how big the firmware left that window tells whether Resizable BAR is on.
  if (device->gpu().discrete && bar_sizer_) {
    constexpr uint16_t kPciCommand = 0x04;
    constexpr uint32_t kMemorySpace = 1u << 1;
    uint64_t local_memory = 0;
    if ((pci_.read32(d.address, kPciCommand) & kMemorySpace) && bar_sizer_->bar_size(d.address, 2, &local_memory)) device->set_local_memory_bar(local_memory);
  }
  IntelHardware hardware;
  // The engine driver follows the Gen9.5, Gen11, Xe-LP, Xe-LPG and Xe-HPG layouts only (Xe-LPG and Xe-HPG have a fixed 8 MiB global GTT) (its GTT geometry, its video box); no other generation gets its GTT looked at. Xe-LPG's video
  // boxes are on the media tile: 0x380000 into the BAR (IntelMediaEngineHw::kMediaTileBase), where the registers repeat; the driver gets a window onto that.
  const IntelGpuArchitecture architecture = device->gpu().architecture;
  const bool xe_lpg = (architecture == IntelGpuArchitecture::XeLpg && !device->gpu().discrete) || architecture == IntelGpuArchitecture::Xe2 || ((architecture == IntelGpuArchitecture::Xe3 || architecture == IntelGpuArchitecture::Xe3p) && !device->gpu().discrete);   // (the media tile: Meteor/Arrow Lake, Lunar Lake, Battlemage, Panther Lake)
  const bool xe_hpg = architecture == IntelGpuArchitecture::XeHpg && device->gpu().discrete;   // (Arc: registers at the start of the BAR, no media tile)
  if (intel_hardware_ && (architecture == IntelGpuArchitecture::Gen9_5 || architecture == IntelGpuArchitecture::Gen11 || xe_lpg || xe_hpg ||
                          (architecture == IntelGpuArchitecture::XeLp && !device->gpu().discrete)) && !intel_registers_bank_ &&
      intel_hardware_setup(d, &hardware, xe_lpg ? IntelMediaEngineHw::kMediaTileBase + 0x200000 : 0x200000, xe_lpg || xe_hpg)) {
    intel_registers_bank_ = UniquePointer<intel_gt::MmioRegisterBank>::make(allocator_, hardware.registers);
    if (intel_registers_bank_ && xe_lpg) intel_media_bank_ = UniquePointer<intel_gt::OffsetRegisterBank>::make(allocator_, *intel_registers_bank_, IntelMediaEngineHw::kMediaTileBase);
    if (intel_registers_bank_ && (!xe_lpg || intel_media_bank_)) {
      IntelMediaVideoEngine::HardwareSetup setup;
      setup.registers = xe_lpg ? static_cast<intel_gt::IRegisterBank*>(intel_media_bank_.get()) : static_cast<intel_gt::IRegisterBank*>(intel_registers_bank_.get());
      setup.ggtt_table = hardware.ggtt_table;
      setup.ggtt_first_page = hardware.first_page;
      setup.memory = gpu_memory_override_ ? gpu_memory_override_ : &gpu_memory_;
      device->set_hardware(setup);
    }
  }
  if (!device->initialize()) {
    device->shutdown();
    return;
  }
  devices_.push_back(UniquePointer<IVideoCodecDevice>(util::move(device)));
}

bool SystemVideoCodecs::add_device(UniquePointer<IVideoCodecDevice> device) {
  if (!device) return false;
  if (!device->initialize()) [[unlikely]] {
    device->shutdown();
    return false;
  }
  return devices_.insert(0, util::move(device));
}

void SystemVideoCodecs::shutdown() {
  if (amd_gfx11_) amd_gfx11_->device.stop();
  amd_gfx11_.reset();
  for (uint64_t i = devices_.count(); i > 0; --i) devices_[i - 1]->shutdown();
  devices_.clear();
}

uint32_t SystemVideoCodecs::decode_codecs() const {
  uint32_t mask = 0;
  for (const UniquePointer<IVideoCodecDevice>& d : devices_) mask |= d->info().decode_codecs;
  return mask;
}

bool SystemVideoCodecs::accelerated_decode(VideoCodec codec, uint32_t width, uint32_t height) const {
  for (const UniquePointer<IVideoCodecDevice>& d : devices_) {
    const VideoCodecInfo& info = d->info();
    if (!(info.decode_codecs & codec_mask(codec))) continue;
    if (!info.accelerated && !(info.accelerated_decode_codecs & codec_mask(codec))) continue;
    if ((info.max_width && width > info.max_width) || (info.max_height && height > info.max_height)) continue;
    return true;
  }
  return false;
}

uint32_t SystemVideoCodecs::encode_codecs() const {
  uint32_t mask = 0;
  for (const UniquePointer<IVideoCodecDevice>& d : devices_) mask |= d->info().encode_codecs;
  return mask;
}

UniquePointer<IVideoDecoder> SystemVideoCodecs::create_decoder(const DecoderConfig& config) {
  for (UniquePointer<IVideoCodecDevice>& d : devices_) {
    if (!d->can_decode(config.codec)) continue;
    UniquePointer<IVideoDecoder> session = d->create_decoder(config);
    if (session) return session;
  }
  return UniquePointer<IVideoDecoder>();
}

UniquePointer<IVideoEncoder> SystemVideoCodecs::create_encoder(const EncoderConfig& config) {
  for (UniquePointer<IVideoCodecDevice>& d : devices_) {
    if (!d->can_encode(config.codec)) continue;
    UniquePointer<IVideoEncoder> session = d->create_encoder(config);
    if (session) return session;
  }
  return UniquePointer<IVideoEncoder>();
}

}  // namespace hardware
