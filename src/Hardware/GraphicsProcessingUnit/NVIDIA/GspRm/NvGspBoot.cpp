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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspBoot.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspBytes.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspRegisters.hpp"

namespace hardware::nv_gsp {
namespace {

using S = NvGspBootStatus;

NvGspBootResult fail(NvGspBootStatus status, uint32_t code = 0) {
  NvGspBootResult result;
  result.status = status;
  result.code = code;
  return result;
}

NvGspBootResult falcon_fail(NvGspFalconStatus falcon) {
  NvGspBootResult result;
  result.status = S::FalconFailed;
  result.falcon = falcon;
  return result;
}

// A boot that ended: a halt that never came is HaltTimeout, anything else a falcon failure.
NvGspBootResult boot_fail(NvGspFalconStatus falcon) {
  NvGspBootResult result = falcon_fail(falcon);
  if (falcon == NvGspFalconStatus::Timeout) result.status = S::HaltTimeout;
  return result;
}

constexpr bool overlaps(uint64_t a, uint64_t a_size, uint64_t b, uint64_t b_size) { return a < b + b_size && b < a + a_size; }

// The bootloader's code and boot vector inside IMEM (8.2.4 step 2).
uint32_t bootloader_imem_address(const NvGspGenericBootloader& bootloader) {
  return kImemBytes - static_cast<uint32_t>(align_up(bootloader.code.size(), 256));
}

// Physical DMA through context index `index`: coherent system memory, physical (bits 2:0 = 5), the other bits kept (8.2.4 step 4).
void set_transcfg_physical(NvGspFalcon& falcon, uint32_t index) {
  const uint32_t offset = reg::kFalconFbifTranscfg0 + 4 * index;
  falcon.write(offset, (falcon.read(offset) & ~7u) | reg::kTranscfgCoherentPhysical);
}

NvGspBootResult run_fwsec_v2(NvGspFalcon& gsp, const NvGspFwsecDescriptor& descriptor, const NvGspFwsecImage& image,
                             const NvGspGenericBootloader& bootloader, allocators::IAllocator& allocator) {
  NvGspFwsecMirror mirror;
  if (bootloader.code.empty() || !nv_gsp_fwsec_mirror(descriptor, static_cast<uint32_t>(bootloader.code.size()), &mirror)) [[unlikely]] {
    return fail(S::BadImage);
  }
  if (image.imem().size() < uint64_t{mirror.non_secure_size} + mirror.secure_size || image.dmem().size() != mirror.data_size) [[unlikely]] {
    return fail(S::BadImage);
  }
  // Step 1: the mirror image in DMA memory.
  driver::DmaBuffer buffer;
  if (!buffer.allocate(allocator, mirror.total, 4096)) [[unlikely]] return fail(S::OutOfMemory);
  const ByteView mem = buffer.view();
  (void)mem.subview(mirror.non_secure_offset, mirror.non_secure_size).copy_from(image.imem().first(mirror.non_secure_size));
  (void)mem.subview(mirror.secure_offset, mirror.secure_size).copy_from(image.imem().subview(mirror.non_secure_size, mirror.secure_size));
  (void)mem.subview(mirror.data_offset, mirror.data_size).copy_from(image.dmem());
  buffer.clean();

  // Step 2: reset, physical DMA without a context (Falcon.md 7.3 step 3), the bootloader at the top of IMEM.
  NvGspFalconStatus status = gsp.reset();
  if (status != NvGspFalconStatus::Ok) [[unlikely]] return falcon_fail(status);
  gsp.allow_physical_dma();
  status = gsp.load_imem(bootloader_imem_address(bootloader), bootloader.start_tag, bootloader.code, false);
  if (status != NvGspFalconStatus::Ok) [[unlikely]] return falcon_fail(status);
  // Step 3: the descriptor at DMEM 0.
  uint8_t desc_bytes[kBlDmemDescBytes] = {};
  const ByteView desc(desc_bytes, sizeof(desc_bytes));
  nv_gsp_fill_bl_dmem_desc(mirror, buffer.bus(), desc);
  status = gsp.load_dmem(0, desc);
  if (status != NvGspFalconStatus::Ok) [[unlikely]] return falcon_fail(status);
  // Step 4: the context the descriptor names.
  set_transcfg_physical(gsp, kBlCtxDmaPhysSysmem);
  // Step 5.
  uint32_t mailbox0 = 0;
  status = gsp.boot(0, 0, bootloader.boot_vector(), &mailbox0, nullptr);
  if (status != NvGspFalconStatus::Ok) [[unlikely]] return boot_fail(status);
  NvGspBootResult result;
  result.code = mailbox0;
  return result;
}

NvGspBootResult run_fwsec_v3(NvGspFalcon& gsp, const NvGspFwsecDescriptor& descriptor, const NvGspFwsecImage& image) {
  if (image.imem().size() != descriptor.imem_load_size || image.dmem().size() < descriptor.dmem_load_size) [[unlikely]] return fail(S::BadImage);
  // Reset (the falcon core is selected by the reset), PIO-load IMEM tagged from its virtual base and the padded DMEM.
  NvGspFalconStatus status = gsp.reset();
  if (status != NvGspFalconStatus::Ok) [[unlikely]] return falcon_fail(status);
  status = gsp.load_imem(descriptor.imem_phys_base, descriptor.imem_virt_base >> 8, image.imem(), true);
  if (status != NvGspFalconStatus::Ok) [[unlikely]] return falcon_fail(status);
  status = gsp.load_dmem(descriptor.dmem_phys_base, image.dmem());
  if (status != NvGspFalconStatus::Ok) [[unlikely]] return falcon_fail(status);
  gsp.set_brom(descriptor.pkc_data_offset, descriptor.engine_id_mask, descriptor.ucode_id);
  uint32_t mailbox0 = 0;
  status = gsp.boot(0, 0, 0, &mailbox0, nullptr);
  if (status != NvGspFalconStatus::Ok) [[unlikely]] return boot_fail(status);
  NvGspBootResult result;
  result.code = mailbox0;
  return result;
}

NvGspBootResult fwsec_command(const NvGspChip& chip, NvGspFalcon& gsp, const NvGspFwsecInputs& inputs, uint32_t command, uint64_t frts_address,
                              uint64_t frts_size, driver::IRegisterSpace& bar0, allocators::IAllocator& allocator) {
  if (inputs.descriptor == nullptr) [[unlikely]] return fail(S::BadImage);
  const NvGspFwsecDescriptor& descriptor = *inputs.descriptor;
  // The descriptor version follows the chip: v3 through the BROM on GA10x and AD10x; v2 with the generic bootloader on Turing and GA100
  // (8.1 lists the generic bootloader for TU10x, TU11x and GA100).
  const bool turing = chip.boot_path() != NvGspBootPath::FwsecBrom;
  if ((turing && (descriptor.version != 2 || inputs.bootloader == nullptr)) || (!turing && descriptor.version != 3)) [[unlikely]] {
    return fail(S::BadImage);
  }
  uint32_t fuse = 0;
  if (descriptor.version == 3) fuse = bar0.read32(reg::kFuseGspUcode1Version + 4 * (descriptor.ucode_id - 1u));
  NvGspFwsecImage image(allocator);
  const NvGspFwsecStatus prepared = image.prepare(inputs.section, descriptor, command, frts_address, frts_size, fuse);
  if (prepared != NvGspFwsecStatus::Ok) [[unlikely]] {
    if (prepared == NvGspFwsecStatus::OutOfMemory) return fail(S::OutOfMemory);
    if (prepared == NvGspFwsecStatus::NoSignature) return fail(S::NoSignature, fuse);
    return fail(S::BadImage, static_cast<uint32_t>(prepared));
  }
  return nv_gsp_run_fwsec(gsp, descriptor, image, turing ? inputs.bootloader : nullptr, allocator);
}

}  // namespace

const char* nv_gsp_boot_status_name(NvGspBootStatus status) {
  switch (status) {
    case S::Ok: return "ok";
    case S::FalconFailed: return "falcon operation failed";
    case S::HaltTimeout: return "falcon did not halt";
    case S::BadImage: return "bad firmware image";
    case S::NoSignature: return "no signature for the fuse version";
    case S::OutOfMemory: return "out of memory";
    case S::FwsecError: return "FWSEC error";
    case S::Wpr2Missing: return "WPR2 not created";
    case S::Wpr2Mismatch: return "WPR2 at another address";
    case S::BooterError: return "booter error";
    case S::ScrubberFailed: return "scrubber hand-off missing";
    case S::NotActive: return "GSP RISC-V core not active";
    case S::DeviceDead: return "device reads all-ones";
  }
  return "unknown";
}

const char* nv_gsp_booter_step_name(NvGspBooterStep step) {
  switch (step) {
    case NvGspBooterStep::None: return "none";
    case NvGspBooterStep::Frts: return "FWSEC-FRTS";
    case NvGspBooterStep::PrepareRiscv: return "GSP RISC-V reset";
    case NvGspBooterStep::Scrubber: return "scrubber";
    case NvGspBooterStep::BooterLoad: return "booter_load";
    case NvGspBooterStep::StartRm: return "GSP-RM start";
  }
  return "unknown";
}

// --- FWSEC

bool nv_gsp_fwsec_mirror(const NvGspFwsecDescriptor& d, uint32_t bootloader_bytes, NvGspFwsecMirror* out) {
  *out = NvGspFwsecMirror{};
  const uint64_t bl = align_up(bootloader_bytes, 256);
  if (d.version != 2 || bl > kImemBytes || d.imem_sec_size > d.imem_load_size) [[unlikely]] return false;
  const uint64_t limit = kImemBytes - bl;
  const uint64_t non_secure = d.imem_load_size - d.imem_sec_size;
  // The bootloader DMAs 256-byte blocks to the IMEM address that equals the offset in the mirror.
  if (((d.imem_phys_base | d.imem_sec_base) & 0xff) != 0) [[unlikely]] return false;
  if (uint64_t{d.imem_phys_base} + non_secure > limit || uint64_t{d.imem_sec_base} + d.imem_sec_size > limit) [[unlikely]] return false;
  if (non_secure != 0 && d.imem_sec_size != 0 && overlaps(d.imem_phys_base, non_secure, d.imem_sec_base, d.imem_sec_size)) [[unlikely]] return false;
  // An empty part takes no IMEM.
  const uint64_t code_end_a = non_secure != 0 ? d.imem_phys_base + non_secure : 0;
  const uint64_t code_end_b = d.imem_sec_size != 0 ? uint64_t{d.imem_sec_base} + d.imem_sec_size : 0;
  const uint64_t code_end = code_end_a > code_end_b ? code_end_a : code_end_b;
  const uint64_t data = align_up(code_end, 256);
  out->non_secure_offset = d.imem_phys_base;
  out->non_secure_size = static_cast<uint32_t>(non_secure);
  out->secure_offset = d.imem_sec_base;
  out->secure_size = d.imem_sec_size;
  out->data_offset = static_cast<uint32_t>(data);
  out->data_size = d.dmem_load_size;
  out->total = static_cast<uint32_t>(data + d.dmem_load_size);   // data < 64 KiB, the DMEM image < 4 GiB - 64 KiB (checked by the find)
  return out->total > data;
}

void nv_gsp_fill_bl_dmem_desc(const NvGspFwsecMirror& mirror, uint64_t image_address, ByteView out) {
  const ByteView d = out.first(kBlDmemDescBytes);
  d.fill(0);                                   // reserved[4], signature[4]
  put32(d, 0x20, kBlCtxDmaPhysSysmem);         // ctx_dma
  put64(d, 0x24, image_address);               // code_dma_base
  put32(d, 0x2c, mirror.non_secure_offset);    // non_sec_code_off
  put32(d, 0x30, mirror.non_secure_size);      // non_sec_code_size
  put32(d, 0x34, mirror.secure_offset);        // sec_code_off
  put32(d, 0x38, mirror.secure_size);          // sec_code_size
  put32(d, 0x3c, 0);                           // code_entry_point
  put64(d, 0x40, image_address + mirror.data_offset);   // data_dma_base
  put32(d, 0x48, mirror.data_size);            // data_size
  put32(d, 0x4c, 0);                           // argc
  put32(d, 0x50, 0);                           // argv
}

NvGspBootResult nv_gsp_run_fwsec(NvGspFalcon& gsp, const NvGspFwsecDescriptor& descriptor, const NvGspFwsecImage& image,
                                 const NvGspGenericBootloader* bootloader, allocators::IAllocator& allocator) {
  if (image.image().empty()) [[unlikely]] return fail(S::BadImage);
  if (descriptor.version == 2) {
    if (bootloader == nullptr) [[unlikely]] return fail(S::BadImage);
    return run_fwsec_v2(gsp, descriptor, image, *bootloader, allocator);
  }
  if (descriptor.version == 3) return run_fwsec_v3(gsp, descriptor, image);
  return fail(S::BadImage);
}

NvGspBootResult nv_gsp_check_frts(driver::IRegisterSpace& bar0, uint64_t frts_offset) {
  const uint32_t scratch = bar0.read32(reg::kSwScratch0e);
  if (scratch == 0xffffffffu) [[unlikely]] return fail(S::DeviceDead);
  const uint32_t error = reg::kFrtsError.take(scratch);
  if (error != 0) [[unlikely]] return fail(S::FwsecError, error);
  const uint32_t hi = bar0.read32(reg::kWpr2AddrHi);
  if (hi == 0xffffffffu) [[unlikely]] return fail(S::DeviceDead);
  if (hi == 0) [[unlikely]] return fail(S::Wpr2Missing);
  const uint32_t start = reg::kWpr2Address.take(bar0.read32(reg::kWpr2AddrLo));
  if ((uint64_t{start} << 12) != frts_offset) [[unlikely]] return fail(S::Wpr2Mismatch, start);
  return NvGspBootResult{};
}

NvGspBootResult nv_gsp_check_sb(driver::IRegisterSpace& bar0) {
  const uint32_t scratch = bar0.read32(reg::kSwScratch15);
  if (scratch == 0xffffffffu) [[unlikely]] return fail(S::DeviceDead);
  const uint32_t error = reg::kSbError.take(scratch);
  if (error != 0) [[unlikely]] return fail(S::FwsecError, error);
  return NvGspBootResult{};
}

NvGspBootResult nv_gsp_fwsec_frts(const NvGspChip& chip, NvGspFalcon& gsp, driver::IRegisterSpace& bar0, const NvGspFwsecInputs& inputs,
                                  const NvGspWprLayout& layout, allocators::IAllocator& allocator) {
  if (!chip.booter()) [[unlikely]] return fail(S::BadImage);
  if (!chip.has_frts() || layout.frts_size == 0) {
    NvGspBootResult skipped;
    skipped.skipped = true;
    return skipped;
  }
  const NvGspBootResult ran = fwsec_command(chip, gsp, inputs, kFwsecCommandFrts, layout.frts_offset, layout.frts_size, bar0, allocator);
  if (!ran.ok()) [[unlikely]] return ran;
  return nv_gsp_check_frts(bar0, layout.frts_offset);
}

NvGspBootResult nv_gsp_fwsec_sb(const NvGspChip& chip, NvGspFalcon& gsp, driver::IRegisterSpace& bar0, const NvGspFwsecInputs& inputs,
                                allocators::IAllocator& allocator) {
  if (!chip.booter()) [[unlikely]] return fail(S::BadImage);
  const NvGspBootResult ran = fwsec_command(chip, gsp, inputs, kFwsecCommandSb, 0, 0, bar0, allocator);
  if (!ran.ok()) [[unlikely]] return ran;
  return nv_gsp_check_sb(bar0);
}

// --- heavy-secure images on SEC2

NvGspBootResult nv_gsp_run_hs_on_sec2(const NvGspChip& chip, NvGspFalcon& sec2, driver::IRegisterSpace& bar0, const NvGspHsImage& image,
                                      uint32_t mailbox0, uint32_t mailbox1, allocators::IAllocator& allocator) {
  if (!chip.booter()) [[unlikely]] return fail(S::BadImage);
  const bool brom = chip.boot_path() == NvGspBootPath::FwsecBrom;
  // The signature (8.3).
  uint32_t fuse = 0;
  if (brom) {
    if (!image.has_metadata || image.ucode_id < 1 || image.ucode_id > 16) [[unlikely]] return fail(S::BadImage);
    fuse = bar0.read32(reg::kFuseSec2Ucode1Version + 4 * (image.ucode_id - 1));
  }
  uint32_t index = 0;
  if (!nv_gsp_hs_signature_index(image, brom, fuse, &index)) [[unlikely]] return fail(S::NoSignature, fuse);
  ByteBuffer patched(allocator);
  NvGspFalconLoad load;
  const NvGspFirmwareError prepared = nv_gsp_prepare_hs_load(image, index, brom, patched, &load);
  if (prepared != NvGspFirmwareError::None) [[unlikely]] {
    return fail(prepared == NvGspFirmwareError::OutOfMemory ? S::OutOfMemory : S::BadImage, static_cast<uint32_t>(prepared));
  }

  NvGspFalconStatus status = sec2.reset();
  if (status != NvGspFalconStatus::Ok) [[unlikely]] return falcon_fail(status);
  driver::DmaBuffer dma;
  if (!brom) {
    // Turing, GA100 (Falcon.md 7.3 step 5): PIO, each code segment tagged by its IMEM address.
    for (uint32_t i = 0; i < load.imem_count; ++i) {
      const NvGspFalconLoad::Segment& segment = load.imem[i];
      status = sec2.load_imem(segment.target, segment.target >> 8, segment.bytes, segment.secure);
      if (status != NvGspFalconStatus::Ok) [[unlikely]] return falcon_fail(status);
    }
  } else {
    // GA10x, AD10x (Falcon.md 7.4 step 3): the secure code by physical DMA to IMEM 0, FBOFFS from app 0's image offset (the tag, so the
    // boot vector is that offset). The DMA moves whole 256-byte blocks, so the copy is padded with zeros to the last block.
    if ((image.app0_offset & 0xff) != 0 || image.app0_size == 0) [[unlikely]] return fail(S::BadImage);
    const uint64_t code_bytes = align_up(image.app0_size, 256);
    const uint64_t needed = align_up(uint64_t{image.app0_offset} + code_bytes, 256);
    if (needed > UINT32_MAX) [[unlikely]] return fail(S::BadImage);
    if (!dma.allocate(allocator, needed > patched.size() ? needed : patched.size(), 4096)) [[unlikely]] return fail(S::OutOfMemory);
    (void)dma.view().copy_from(patched.view());
    dma.clean();
    status = sec2.dma_load(dma.bus(), image.app0_offset, 0, static_cast<uint32_t>(code_bytes), true, true);
    if (status != NvGspFalconStatus::Ok) [[unlikely]] return falcon_fail(status);
  }
  // The OS data to DMEM 0 by PIO (exactly os_data_size bytes on both generations).
  status = sec2.load_dmem(load.dmem.target, load.dmem.bytes);
  if (status != NvGspFalconStatus::Ok) [[unlikely]] return falcon_fail(status);
  if (load.brom) sec2.set_brom(load.pkc_offset, load.engine_mask, load.ucode_id);

  uint32_t out0 = 0;
  status = sec2.boot(mailbox0, mailbox1, load.boot_vector, &out0, nullptr);
  if (status != NvGspFalconStatus::Ok) [[unlikely]] return boot_fail(status);
  NvGspBootResult result;
  result.code = out0;
  return result;
}

NvGspBootResult nv_gsp_run_booter(const NvGspChip& chip, NvGspFalcon& sec2, driver::IRegisterSpace& bar0, const NvGspHsImage& image, uint64_t argument,
                                  allocators::IAllocator& allocator) {
  const NvGspBootResult ran =
      nv_gsp_run_hs_on_sec2(chip, sec2, bar0, image, static_cast<uint32_t>(argument), static_cast<uint32_t>(argument >> 32), allocator);
  if (!ran.ok()) [[unlikely]] return ran;
  if (ran.code != 0) [[unlikely]] return fail(S::BooterError, ran.code);
  return NvGspBootResult{};
}

NvGspBootResult nv_gsp_run_scrubber(const NvGspChip& chip, NvGspFalcon& sec2, driver::IRegisterSpace& bar0, const NvGspHsImage& image,
                                    allocators::IAllocator& allocator) {
  const uint32_t before = bar0.read32(reg::kBsiSecureScratch15);
  if (before == 0xffffffffu) [[unlikely]] return fail(S::DeviceDead);
  if (reg::kScrubberHandoff.take(before) >= kScrubberHandoffDone) {
    NvGspBootResult skipped;
    skipped.skipped = true;
    return skipped;
  }
  const NvGspBootResult ran = nv_gsp_run_hs_on_sec2(chip, sec2, bar0, image, kMailboxSentinel, 0, allocator);
  if (!ran.ok()) [[unlikely]] return ran;
  const uint32_t after = bar0.read32(reg::kBsiSecureScratch15);
  if (after == 0xffffffffu) [[unlikely]] return fail(S::DeviceDead);
  const uint32_t handoff = reg::kScrubberHandoff.take(after);
  if (handoff < kScrubberHandoffDone) [[unlikely]] return fail(S::ScrubberFailed, handoff);
  return NvGspBootResult{};
}

// --- the GSP core

NvGspBootResult nv_gsp_prepare_riscv(NvGspFalcon& gsp, uint64_t libos_address) {
  const NvGspFalconStatus status = gsp.reset_into_riscv();
  if (status != NvGspFalconStatus::Ok) [[unlikely]] return falcon_fail(status);
  gsp.write(reg::kFalconMailbox0, static_cast<uint32_t>(libos_address));
  gsp.write(reg::kFalconMailbox1, static_cast<uint32_t>(libos_address >> 32));
  return NvGspBootResult{};
}

NvGspBootResult nv_gsp_start_rm(NvGspFalcon& gsp, driver::ITimeSource& time, uint32_t app_version) {
  gsp.write(reg::kFalconOs, app_version);
  const bool active = driver::IRegisterSpace::poll(time, kRiscvActiveTimeoutUs, kBootPollUs, [&] { return gsp.riscv_active(); });
  if (!active) [[unlikely]] return fail(S::NotActive);
  return NvGspBootResult{};
}

// --- 7.2 steps 3 to 7

NvGspBootResult nv_gsp_booter_boot(const NvGspBooterBootInputs& in, NvGspFalcon& gsp, NvGspFalcon& sec2, driver::IRegisterSpace& bar0,
                                   driver::ITimeSource& time, allocators::IAllocator& allocator, NvGspBooterStep* failed_step) {
  NvGspBooterStep ignored = NvGspBooterStep::None;
  NvGspBooterStep& step = failed_step ? *failed_step : ignored;
  step = NvGspBooterStep::None;
  if (in.chip == nullptr || in.layout == nullptr || in.booter_load == nullptr || !in.chip->booter() || !in.layout->host_placed) [[unlikely]] {
    return fail(S::BadImage);
  }
  const NvGspChip& chip = *in.chip;
  // Step 3: FWSEC-FRTS (skipped on GA100), result and WPR2.
  NvGspBootResult result = nv_gsp_fwsec_frts(chip, gsp, bar0, in.fwsec, *in.layout, allocator);
  if (!result.ok()) [[unlikely]] {
    step = NvGspBooterStep::Frts;
    return result;
  }
  // Step 4: GSP into RISC-V with the libos address; the AD10x scrubber when the reservation exceeds the pre-scrubbed 256 MiB.
  result = nv_gsp_prepare_riscv(gsp, in.libos_address);
  if (!result.ok()) [[unlikely]] {
    step = NvGspBooterStep::PrepareRiscv;
    return result;
  }
  if (in.layout->needs_scrubber) {
    if (in.scrubber == nullptr) [[unlikely]] {
      step = NvGspBooterStep::Scrubber;
      return fail(S::BadImage);
    }
    result = nv_gsp_run_scrubber(chip, sec2, bar0, *in.scrubber, allocator);
    if (!result.ok()) [[unlikely]] {
      step = NvGspBooterStep::Scrubber;
      return result;
    }
  }
  // Step 5: booter_load with the WPR metadata.
  result = nv_gsp_run_booter(chip, sec2, bar0, *in.booter_load, in.wpr_meta_address, allocator);
  if (!result.ok()) [[unlikely]] {
    step = NvGspBooterStep::BooterLoad;
    return result;
  }
  // Steps 6 and 7.
  result = nv_gsp_start_rm(gsp, time, in.app_version);
  if (!result.ok()) [[unlikely]] step = NvGspBooterStep::StartRm;
  return result;
}

}  // namespace hardware::nv_gsp
