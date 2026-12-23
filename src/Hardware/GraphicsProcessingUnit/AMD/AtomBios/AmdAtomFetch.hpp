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

// Fetching the video BIOS image (docs/Hardware/AMD/AtomBios.md sections 4, 5.2 and 7.1).
//
// The pieces, each usable on its own by the chip unit that owns the device:
//
//   - fetch_order() / fetch_image(): the source order of 7.1.1 for amdgpu APUs, amdgpu discrete GPUs and radeon, and the acceptance rule of
//     each driver (amdgpu: every candidate through AmdAtomImage::validate; radeon: 55 AA per source, the full 7.2 check once on the chosen
//     image, which is dropped with no further source tried when it fails). The chip unit reads each source through IAtomImageSources,
//     using the helpers below for the ones whose format or register sequence the document defines;
//   - find_vfct_image(): the ACPI VFCT walk (pure parser over the table bytes);
//   - read_atrm(): the ATRM loop of 4 KB pieces up to 256 KB over an ACPI method-call interface;
//   - copy_vram_image(): the first 256 KB of BAR 0 (VRAM copy) or of the SPM range;
//   - read_rom_port(): the ROM index/data port of SI, CIK, VI and SOC15+ (7.1.2), with the SOC15 register places of 5.2 resolved from the SMUIO
//     and NBIO IP versions (rom_port_soc15());
//   - read_disabled_rom_amdgpu() / read_disabled_rom_radeon(): the disabled-ROM sequences of 7.1.3, which save every register they change and
//     write them back whatever the outcome.
//
// Registers are reached through a driver::IRegisterSpace over the MMIO BAR: dword indices are converted to byte offsets (x 4) here, and every
// access is checked against the space's length first (an index beyond the BAR fails the read with BadArgument instead of stopping the OS).
// None of these functions take a lock: the chip unit holds whatever protects the registers (the SMC indirect lock for CIK/VI, 7.1.2 step 4).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomError.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/ByteBuffer.hpp"

namespace hardware::amd_atom {

// ---------------------------------------------------------------------------------------------------------------------------------------
// Sources and their order (7.1.1)

enum class AtomSource : uint8_t {
  Atrm,          // ACPI ATRM method
  Vfct,          // ACPI VFCT table
  Spm,           // system memory used as VRAM (amdgpu discrete only), 256 KB
  VramBar,       // first 256 KB of BAR 0
  RomBar,        // PCI expansion ROM BAR
  PlatformRom,   // the ROM the platform firmware handed over
  RomPort,       // ROM index/data port (7.1.2)
  DisabledRom,   // disabled-ROM sequence (7.1.3); radeon IGPs read the VRAM copy again here
};
constexpr const char* atom_source_name(AtomSource source) {
  switch (source) {
    case AtomSource::Atrm: return "ATRM";
    case AtomSource::Vfct: return "VFCT";
    case AtomSource::Spm: return "SPM";
    case AtomSource::VramBar: return "VRAM BAR";
    case AtomSource::RomBar: return "ROM BAR";
    case AtomSource::PlatformRom: return "platform ROM";
    case AtomSource::RomPort: return "ROM port";
    case AtomSource::DisabledRom: return "disabled ROM";
  }
  return "unknown";
}

enum class AtomFetchPolicy : uint8_t { AmdgpuApu, AmdgpuDiscrete, Radeon };

// What the order depends on; the chip unit fills it from the PCI device and the 7.4 post test.
struct AtomFetchFacts {
  bool igp = false;                        // radeon: an integrated GPU (ATRM skipped, the VRAM copy always tried, DisabledRom = VRAM copy)
  bool removable = false;                  // amdgpu discrete: behind a hot-plug bridge (no ATRM)
  bool posted = false;                     // the GPU does not need posting (7.4)
  bool bar0_present = true;                // BAR 0 has a non-zero length
  bool rom_shadow_or_boot_vga = false;     // amdgpu discrete: the ROM resource is a shadow copy, or the device is the boot VGA device
};

inline constexpr uint32_t kMaxFetchSources = 8;
struct AtomFetchOrder {
  AtomSource sources[kMaxFetchSources] = {};
  uint8_t count = 0;
};

// The order of 7.1.1 for a policy and the facts. A source whose condition does not hold is left out (amdgpu: ATRM on a removable GPU, the
// VRAM BAR on a GPU that needs posting or has no BAR 0; radeon: ATRM on an IGP, the VRAM copy on an un-posted discrete GPU).
AtomFetchOrder fetch_order(AtomFetchPolicy policy, const AtomFetchFacts& facts);

// The chip unit's side: reads one source into `out` (replacing what is there). False when the source is absent or its read failed; the next
// source is then tried.
class IAtomImageSources {
 public:
  [[nodiscard]] virtual bool read(AtomSource source, ByteBuffer& out) = 0;

 protected:
  IAtomImageSources() = default;
  ~IAtomImageSources() = default;
};

struct AtomFetchResult {
  AtomError error = AtomError::NoImage;
  AtomSource source = AtomSource::Atrm;    // the source the image came from (valid when error is None)
  uint8_t tried = 0;                       // sources read
  uint8_t rejected = 0;                    // candidates read but refused by the per-source check
  bool ok() const { return error == AtomError::None; }
};

// Tries the sources in order and leaves the accepted image in `out`. amdgpu: a candidate that fails AmdAtomImage::validate is discarded and
// the next source is tried. radeon: a candidate is taken when it is non-empty and starts with 55 AA; the 7.2 check is then made once, and when it
// fails the image is dropped (`out` cleared) and the error returned, with no further source tried (7.1.1).
[[nodiscard]] AtomFetchResult fetch_image(AtomFetchPolicy policy, const AtomFetchOrder& order, IAtomImageSources& sources, ByteBuffer& out);

// ---------------------------------------------------------------------------------------------------------------------------------------
// ACPI VFCT (7.1.1)

// The PCI identity an image must match. `bus` is the bus number as the firmware saw it (amdgpu uses the upstream bridge's secondary bus where
// the OS renumbered buses: that is the caller's to give).
struct AtomPciIdentity {
  uint32_t bus = 0, device = 0, function = 0;
  uint16_t vendor_id = 0, device_id = 0;
};

// One VFCT image header as found (all fields, for logging), and where its image bytes are.
struct AtomVfctImage {
  uint32_t bus = 0, device = 0, function = 0;
  uint16_t vendor_id = 0, device_id = 0, subsystem_vendor = 0, subsystem_id = 0;
  uint32_t revision = 0;
  ConstByteView image;   // a view into the table bytes
};

inline constexpr uint32_t kVfctMinBytes = 0x38;   // up to and including VBIOSImageOffset

// Walks the VFCT table: the table length is the ACPI header's (u32 at +4), capped to the bytes given; VBIOSImageOffset (u32 at 0x34) is the first
// image; each 28-byte header is followed by its image. NoImage when nothing matches; TableMalformed when the table is shorter than its header
// or a header or image that the walk reaches runs past the table (the walk stops there, as amdgpu's does). The returned view points into `vfct`.
[[nodiscard]] AtomError find_vfct_image(ConstByteView vfct, const AtomPciIdentity& gpu, AtomVfctImage* found);

// ---------------------------------------------------------------------------------------------------------------------------------------
// ACPI ATRM (7.1.1)

inline constexpr uint32_t kAtrmPieceBytes = 4096;
inline constexpr uint32_t kAtrmMaxBytes = 256 * 1024;

// Calls the GPU's ATRM method with (offset, length) and appends the buffer it returns to `out`. False when the method is absent or the call
// failed. Appending fewer than `length` bytes marks the end of the image.
class IAtomAtrm {
 public:
  [[nodiscard]] virtual bool call_atrm(uint32_t offset, uint32_t length, ByteBuffer& out) = 0;

 protected:
  IAtomAtrm() = default;
  ~IAtomAtrm() = default;
};

struct AtomAtrmRead {
  AtomError error = AtomError::NoImage;
  uint32_t full_pieces = 0;   // pieces that came back complete (radeon accepts the image only when this is at least 1)
  bool ok() const { return error == AtomError::None; }
};

// Reads 4 KB pieces from offset 0 until a piece comes back short (or the call fails) or 256 KB were read. `out` is replaced with the bytes read;
// a piece longer than asked is cut to the length asked. NoImage when nothing was read (a call that could not append for lack of memory returns
// false, which ends the read like a missing method).
[[nodiscard]] AtomAtrmRead read_atrm(IAtomAtrm& atrm, ByteBuffer& out);

// ---------------------------------------------------------------------------------------------------------------------------------------
// VRAM BAR and SPM copies (7.1.1)

inline constexpr uint32_t kVramImageBytes = 256 * 1024;

// Copies the first 256 KB of `region` (BAR 0 mapped by the caller, or the SPM range), or all of it when it is shorter, into `out`. NoImage when the
// region is empty, OutOfMemory when the copy could not be made. The 7.2 check is fetch_image's.
[[nodiscard]] AtomError copy_vram_image(ConstByteView region, ByteBuffer& out);

// ---------------------------------------------------------------------------------------------------------------------------------------
// ROM index/data port (5.2, 7.1.2)

enum class AtomRomPortKind : uint8_t { Si, Cik, Vi, Soc15 };

struct AtomRomPort {
  AtomRomPortKind kind = AtomRomPortKind::Si;
  // Soc15: the absolute dword indices of SMUIO ROM_INDEX / ROM_DATA (segment 0 base + the version's offset), and the start address in the
  // flash (ROM_OFFSET << 17, from rom_start_soc15()). Ignored for the other kinds, whose registers are fixed.
  uint32_t index_register = 0, data_register = 0;
  uint32_t start_address = 0;
};

// An IP version as IP discovery reports it.
struct AtomIpVersion {
  uint8_t major = 0, minor = 0, revision = 0;
  constexpr bool is(uint8_t a, uint8_t b, uint8_t c) const { return major == a && minor == b && revision == c; }
};

// 5.2: the SMUIO ROM_INDEX / ROM_DATA offsets (dwords in SMUIO segment 0) of a SMUIO version. False for the versions without a ROM port
// (13.0.3, 13.0.11, 15.0.0, 15.0.3, 15.0.5) and for every version the document does not list.
[[nodiscard]] bool smuio_rom_port_offsets(AtomIpVersion smuio, uint32_t* index_offset, uint32_t* data_offset);

// 5.2: whether the NBIO/NBIF version has REGS_ROM_OFFSET_CTRL (dword 0xCC23 of NBIO segment 5) for Linux, and the start address from its value:
// ROM_OFFSET (bits 6:0) << 17, with 1 added to the field first on NBIO 6.3.2. Every other version starts at 0.
inline constexpr uint32_t kRomOffsetCtrl = 0xCC23;
[[nodiscard]] bool nbio_has_rom_offset(AtomIpVersion nbio);
uint32_t rom_start_from_offset_ctrl(AtomIpVersion nbio, uint32_t rom_offset_ctrl);

// Builds the SOC15 port for the given versions and segment bases (dword indices from IP discovery), reading REGS_ROM_OFFSET_CTRL when the NBIO
// version has it. BadArgument on an APU, on a SMUIO version without a port, or when a register lies outside `mmio`.
[[nodiscard]] AtomError rom_port_soc15(driver::IRegisterSpace& mmio, bool apu, AtomIpVersion smuio, uint32_t smuio_segment0, AtomIpVersion nbio,
                                       uint32_t nbio_segment5, AtomRomPort* port);

inline constexpr uint32_t kRomPortHeaderBytes = 0x3C;

// 7.1.2: reads the 0x3C-byte header, checks 55 AA and " 761295520" at 0x30, then reads byte 2 x 512 bytes (rounded up to 4) into `out` and validates
// it (7.2). NoRomSignature / NoAtiSignature when the header is wrong, TooShort when byte 2 is 0, BadArgument when a register is outside `mmio`.
[[nodiscard]] AtomError read_rom_port(driver::IRegisterSpace& mmio, const AtomRomPort& port, ByteBuffer& out);

// ---------------------------------------------------------------------------------------------------------------------------------------
// Disabled ROM BAR (7.1.3)

// Maps the ROM BAR with decode enabled, copies it into `out` (replacing what is there) and unmaps it. False when there is no ROM BAR or it
// could not be mapped.
class IAtomRomBar {
 public:
  [[nodiscard]] virtual bool copy_rom_bar(ByteBuffer& out) = 0;

 protected:
  IAtomRomBar() = default;
  ~IAtomRomBar() = default;
};

enum class AtomAmdgpuRomFamily : uint8_t { Si, Cik, Vi };

// amdgpu SI/CIK/VI (7.1.3): BUS_CNTL.BIOS_ROM_DIS cleared; with display controllers, D1/D2VGA_CONTROL MODE_ENABLE and TIMING_SELECT and
// VGA_RENDER_CONTROL VSTATUS_CNTL cleared; ROM_CNTL.SCK_OVERWRITE set (SI: MMIO; CIK/VI: SMC indirect 0xC0600000 through SMC_IND_INDEX/DATA
// 0 (CIK) or 11 (VI)); copy; validate; every changed register written back. NoImage when the copy failed.
[[nodiscard]] AtomError read_disabled_rom_amdgpu(driver::IRegisterSpace& mmio, AtomAmdgpuRomFamily family, bool has_display, IAtomRomBar& rom,
                                                 ByteBuffer& out);

enum class AtomRadeonRomFamily : uint8_t {
  Igp,        // no register sequence: the step is the VRAM copy (the caller reads that source instead; this returns BadArgument)
  Barts,      // BARTS and later (Northern Islands, SI, CIK on radeon)
  R700,       // RV770 up to Evergreen
  R600,       // R600 up to RV770
  Avivo,      // RS600, RS690, RS740, R5xx
  Legacy,     // older
};

struct AtomRadeonRomFacts {
  AtomRadeonRomFamily family = AtomRadeonRomFamily::Legacy;
  bool has_display = true;     // Barts: AVIVO VGA bits skipped on chips without a display engine
  bool rv730 = false;          // R700: the SPLL bypass dance
  bool pcie = false;           // Legacy: RV370_BUS_CNTL instead of RADEON_BUS_CNTL
  bool dual_crtc = false;      // Legacy: CRTC2_GEN_CNTL
  uint16_t device_id = 0;      // Legacy: 0x5159 ("QY") also turns FP2 off
};

// The RV730 poll of CG_SPLL_STATUS.SPLL_CHG_STATUS: Linux waits without a limit; this one gives up after this long (both when entering and when
// restoring) and returns Timeout, the registers restored.
inline constexpr uint64_t kSpllPollTimeoutUs = 100'000;
inline constexpr uint64_t kSpllPollIntervalUs = 10;

// radeon (7.1.3): saves every register of the family's sequence, writes the changes, copies the ROM BAR (accepted only when it starts with
// 55 AA, else NoRomSignature), and writes every saved value back. RV730 enters with VIP, BUS_CNTL and the VGA bits, then SPLL bypass and its
// bounded wait, then ROM_CNTL; it restores CG_SPLL_FUNC_CNTL first, waits again, then the rest. Igp returns BadArgument (the step is the VRAM
// copy, a source of its own); a register outside `mmio` returns BadArgument with nothing touched.
[[nodiscard]] AtomError read_disabled_rom_radeon(driver::IRegisterSpace& mmio, const AtomRadeonRomFacts& facts, IAtomRomBar& rom,
                                                 driver::ITimeSource& time, ByteBuffer& out);

}  // namespace hardware::amd_atom
