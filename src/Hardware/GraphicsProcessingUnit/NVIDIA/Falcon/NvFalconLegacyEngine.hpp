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

// The unsecured engine falcons of G98 .. GK1xx (docs/Hardware/Nvidia/Falcon.md 7.6, 10, 13.1, 13.3): MSVLD, MSPDEC, MSPPP (VP3/VP4 video), SEC
// (G98, MCP77, MCP79) and the GT215 .. GF1xx copy engines. The host brings each one up with nouveau's image (nouveau/nvXX_fucYYY, or the
// d/c pair; the copy engines' firmware is nouveau's built-in ce fuc, which the owner passes in as code and data), starts it, routes its
// interrupts, decodes the dispatch errors that SEC and CE report through SWGEN0, and stops it. The video microcode (VUC) that user space
// hands to the video engines is checked and measured here as well (13.1).
//
// Not synchronized: the owner of the engine serializes the calls (as for NvFalcon).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/FirmwareSource.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalcon.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalconFirmwareNames.hpp"
#include "Utility/ByteBuffer.hpp"

namespace hardware::nv_falcon {

// 0x618 before a self-bootstrap DMA (7.6 step 4).
inline constexpr uint32_t kLegacyDmaConfigTesla = 0x04000000;
inline constexpr uint32_t kLegacyDmaConfigFermi = 0x00000114;
inline constexpr uint32_t kLegacyDmaConfig = 0x618;
inline constexpr uint32_t kLegacyBootstrapCommand = 0x00006610;   // IMEM, 256 bytes, DMA index 6
inline constexpr uint32_t kLegacyVideoIrqDest = 0xfff2;
inline constexpr uint32_t kLegacyVideoIrqMaskTesla = 0xffd2;      // G98, GT215 class
inline constexpr uint32_t kLegacyVideoIrqMaskFermi = 0xfff2;      // GF100+
inline constexpr uint32_t kLegacyCeInstance = 0x084;              // GF100 CE: its instance number after start (13.3)

// The firmware of one legacy engine, as nouveau looks it up: the self-bootstrapping image first, then the data / code pair.
struct NvFalconLegacyImages {
  bool self_bootstrap = false;   // true: `code` is the one image (placed in video memory by the owner); `data` is empty
};
// Reads nouveau/nvXX_fucYYY, else nouveau/nvXX_fucYYYd and ...c. NoFirmware when neither is there; `missing` gets the name reported.
[[nodiscard]] NvFalconStatus nv_falcon_legacy_read_firmware(driver::IFirmwareSource* source, uint32_t chipset, uint32_t falcon_base, ByteBuffer& code,
                                                            ByteBuffer& data, NvFalconLegacyImages* images, FixedString<64>* missing = nullptr);

// --- SWGEN0 dispatch errors of SEC (G98) and the copy engines (10).
enum class NvFalconDispatchStatus : uint8_t { IllegalMethod, InvalidBitfield, InvalidEnum, Query, Unknown };
struct NvFalconDispatchError {
  uint16_t raw_status = 0;           // bits 15:0 of falcon + 0x040
  NvFalconDispatchStatus status = NvFalconDispatchStatus::Unknown;
  uint16_t address = 0;              // bits 31:16
  uint32_t method = 0;               // (address & 0x7ff) << 2
  uint8_t subchannel = 0;            // (address & 0x3800) >> 11
  uint32_t data = 0;                 // falcon + 0x044
  uint64_t instance = 0;             // the channel's instance block: CURCTX bits 29:0 << 12
};
const char* nv_falcon_dispatch_status_name(NvFalconDispatchStatus status);
// Decodes the two registers and CURCTX for SEC or CE (the status numbering differs). Any other engine decodes as Unknown.
NvFalconDispatchError nv_falcon_decode_dispatch(NvFalconEngine engine, uint32_t error, uint32_t data, uint32_t curctx);

class NvFalconLegacyEngine {
 public:
  NvFalconLegacyEngine(NvFalcon& falcon, const NvFalconChip& chip) : falcon_(falcon), chip_(chip) {}
  NvFalconLegacyEngine(const NvFalconLegacyEngine&) = delete;
  NvFalconLegacyEngine& operator=(const NvFalconLegacyEngine&) = delete;

  // 7.6 steps 1 to 3: capabilities, the boot-ROM wait of a secret falcon below version 4 (IRQSTAT bit 4 on version 0, IMEMC(0) bit 31
  // clear on 1..3, 2 s each, then IRQSCLR = 0x10), IRQMCLR = all. Unsupported for an engine that is not a legacy engine falcon.
  [[nodiscard]] NvFalconStatus init();
  // Step 4, DMA: the self-bootstrapping image at `address` in video memory (256-byte aligned, below 2^40): 0x618 = the generation's value,
  // DMATRFFBOFFS = 0, DMATRFBASE = address >> 8, DMATRFMOFFS = 0, DMATRFCMD = 0x6610.
  [[nodiscard]] NvFalconStatus load_self_bootstrap(uint64_t address);
  // Step 4, PIO: code to IMEM 0 (tag per 256 bytes on version 3+, the upload window below), data to DMEM 0, then the rest of DMEM zeroed.
  [[nodiscard]] NvFalconStatus load(ConstByteView code, ConstByteView data);
  // Steps 5 and 6: DMACTL = 1, BOOTVEC = 0, CPUCTL = 2, ITFEN = 3; the video engines' IRQMSET / IRQDEST; GF100 CE's instance number.
  [[nodiscard]] NvFalconStatus start();
  // Step 7: ITFEN bits 1:0 cleared, IRQMCLR = all.
  void stop();
  bool started() const { return started_; }

  // SWGEN0 on SEC or CE: reads and decodes the dispatch error, then IRQSCLR = 0x40 (10). False when SWGEN0 is not pending.
  [[nodiscard]] bool take_dispatch_error(NvFalconDispatchError* out);

  NvFalcon& falcon() { return falcon_; }

 private:
  [[nodiscard]] bool video() const;

  NvFalcon& falcon_;
  NvFalconChip chip_;
  bool initialized_ = false, loaded_ = false, started_ = false;
};

// --- VP3/VP4 video microcode (13.1).
inline constexpr uint32_t kVucBufferBytes = 0x4000;
struct NvFalconVuc {
  uint32_t used_size = 0;     // the file without its trailing words equal to the final word
  uint32_t size_word = 0;     // (prefix << 16) | (used_size - prefix): the value of method 0x70c of the VP class
};
// Checks the file (smaller than 0x4000 bytes, a nonzero multiple of 256), copies it into `buffer` (at least 16 KiB, the rest zeroed) and
// computes the used size and the size word. BadImage when the used size does not end in the codec's byte (0xe0, 0xac, 0x70) or is smaller
// than the prefix (0x2e0, 0x3ac, 0x370).
[[nodiscard]] NvFalconStatus nv_falcon_vuc_prepare(NvFalconVucCodec codec, ConstByteView file, ByteView buffer, NvFalconVuc* out);

}  // namespace hardware::nv_falcon
