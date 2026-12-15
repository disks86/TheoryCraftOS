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

// What the video BIOS says about driving a display output, which no driver can make up: the DisplayPort drive levels and scripts (BIT 'd',
// nouveau nvkm/subdev/bios/dp.c) and the output scripts the display supervisor runs around a mode set (BIT 'U', nvkm/subdev/bios/disp.c).
//
// Checked against nouveau in Linux 7.2, read as machine code: nvbios_dp_table, nvbios_dpout_parse, _match, nvbios_dpcfg_parse, _match,
// nvbios_disp_table, nvbios_outp_parse, _match, nvbios_ocfg_match, nvbios_oclk_match, nvkm_dp_train_init, nvkm_dp_train_links,
// nv50_disp_super_iedt, _ied_on, _ied_off, nv50_devinit_init. The tables here have not been compared with a real board's.
//
// The image is untrusted: every read goes through NvBios's checked reads, and a table that runs out of the image counts as absent. nouveau
// reads such bytes as 0 and goes on.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Nvkm/NvBios.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Nvkm/NvBiosTables.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Nvkm/NvChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Nvkm/NvDisplayMode.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Nvkm/NvInitScript.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Nvkm/NvRegisters.hpp"
#include "Utility/Optional.hpp"

namespace hardware {
namespace nv {

// A DisplayPort output's entry (nvbios_dpout), and where its drive levels are. Script offsets are 0 when the board has none.
struct NvBiosDpOutput {
  uint8_t version = 0;              // the table's: 0x20, 0x21, 0x30, 0x40, 0x41, 0x42
  uint8_t flags = 0;
  uint16_t script[5] = {};          // see DpScript
  uint16_t link_compare = 0;        // rate -> script: {u16 at most, u16 script} in 10 kHz before version 0x30, {u8 bandwidth code, u16 script} from it on
  uint32_t entry = 0;               // the entry's offset
  uint32_t levels = 0;              // the first drive level (nvbios_dpcfg), `level_bytes` each, `level_count` of them
  uint8_t level_bytes = 0, level_count = 0;
  uint8_t level_group = 0;          // versions 0x40 and later: which group of levels the output uses (its byte 0x11)
};
// The entry for an output (nvbios_dpout_match with its hasht and hashm). Empty: no table, an unknown version, or no such output.
[[nodiscard]] Optional<NvBiosDpOutput> find_dp_output(const NvBios& bios, uint16_t hasht, uint16_t hashm);
// The level for a voltage swing / pre-emphasis / post cursor 2 request (nvbios_dpcfg_match).
[[nodiscard]] Optional<DpDriveLevel> find_dp_drive_level(const NvBios& bios, const NvBiosDpOutput& output, uint32_t post_cursor, uint32_t swing, uint32_t pre);
// The script the link rate table at `table` gives for a bandwidth code: the first entry the rate reaches. 0: none.
[[nodiscard]] uint16_t find_dp_link_script(const NvBios& bios, uint32_t table, bool by_code, uint8_t bandwidth_code);

// An output's entry in the display table (nvbios_outp): its "off" scripts and its protocols' "on" scripts (nvbios_ocfg).
struct NvBiosDisplayOutput {
  uint16_t script[3] = {};
  uint32_t configs = 0;             // the first nvbios_ocfg
  uint8_t config_count = 0, config_bytes = 0;
};
[[nodiscard]] Optional<NvBiosDisplayOutput> find_display_output(const NvBios& bios, uint16_t hasht, uint16_t mask);
// The "on" script number `stage` (0: supervisor 2.2, 1: 3.0) for a protocol, its flags and a pixel clock (nvbios_ocfg_match, nvbios_oclk_match). 0: none.
[[nodiscard]] uint16_t find_display_on_script(const NvBios& bios, const NvBiosDisplayOutput& output, uint32_t stage, uint8_t protocol, uint8_t flags, uint32_t khz);

class NvOutputBios final : public INvOutputBios {
 public:
  // All must outlive the object. `hooks` (may be nullptr): the PLLs, I2C buses, AUX channels and GPIOs the scripts use; `vga` (may be
  // nullptr): the VGA ports; `board` (may be nullptr): the parsed tables, for the scripts that ask for GPIO entries and connector types.
  NvOutputBios(const NvBios& bios, const Chip& chip, INvRegisters& registers, INvInitHooks* hooks = nullptr, INvVgaIo* vga = nullptr,
               const BoardInfo* board = nullptr)
      : bios_(bios), chip_(chip), registers_(registers), hooks_(hooks), vga_(vga), board_(board) {}

  [[nodiscard]] bool drive_table(const DcbOutput& output, DpDriveTable* out) override;
  void run_dp_script(DpScript script, const DcbOutput& output, uint32_t sor, uint8_t link, uint8_t bandwidth_code) override;
  void run_output_script(OutputScript script, const DcbOutput& output, uint32_t head, uint32_t sor, uint8_t link, uint32_t protocol, uint8_t flags,
                         uint32_t khz) override;

  // The first script of every output of `board`, once after a POST that ran (nv50_devinit_init).
  void run_encoder_scripts(const BoardInfo& board);

  uint32_t scripts_run() const { return scripts_run_; }
  uint32_t scripts_failed() const { return scripts_failed_; }     // stopped by an error (nouveau ignores it, and so does the mode setter)

 private:
  void run(uint16_t offset, const DcbOutput& output, int head, uint32_t sor, uint8_t link);

  const NvBios& bios_;
  Chip chip_;
  INvRegisters& registers_;
  INvInitHooks* hooks_;
  INvVgaIo* vga_;
  const BoardInfo* board_;
  uint32_t scripts_run_ = 0, scripts_failed_ = 0;
};

}  // namespace nv
}  // namespace hardware
