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

// HDCP 1.x and LVDS register tables of the Tegra unit (docs/Hardware/Nvidia/Tegra.md 12.13, 12.14), generated from that document by
// generate_hdcp_registers.py beside this file. Do not edit: change the document and generate again.
//
// Offsets are WORD offsets (byte = word * 4) in the register file of the transmitter: the HDMI block (Tegra20-124) or the SOR. A word of 0 means
// the transmitter has no such register.
#pragma once
#include <stdint.h>

namespace hardware::nv_tegra {

namespace hdcp_reg {

// The HDCP registers of one transmitter (12.13).
struct NvTegraHdcpWords {
  uint16_t an_msb;
  uint16_t an_lsb;
  uint16_t cn_msb;
  uint16_t cn_lsb;
  uint16_t aksv_msb;
  uint16_t aksv_lsb;
  uint16_t bksv_msb;
  uint16_t bksv_lsb;
  uint16_t cksv_msb;
  uint16_t cksv_lsb;
  uint16_t dksv_msb;
  uint16_t dksv_lsb;
  uint16_t ctrl;
  uint16_t cmode;
  uint16_t mprime_msb;
  uint16_t mprime_lsb;
  uint16_t sprime_msb;
  uint16_t sprime_lsb2;
  uint16_t sprime_lsb1;
  uint16_t ri;
  uint16_t cs_msb;
  uint16_t cs_lsb;
  uint16_t cya;
  uint16_t key_ctrl;
  uint16_t key_debug0;
  uint16_t key_debug1;
  uint16_t key_debug2;
  uint16_t key_hdcp_key_0;
  uint16_t key_hdcp_key_1;
  uint16_t key_hdcp_key_2;
  uint16_t key_hdcp_key_3;
  uint16_t key_hdcp_key_trig;
  uint16_t key_skey_index;
};

// the HDMI block
inline constexpr NvTegraHdcpWords kHdmiWords = {
    0x004,
    0x005,
    0x006,
    0x007,
    0x008,
    0x009,
    0x00a,
    0x00b,
    0x00c,
    0x00d,
    0x00e,
    0x00f,
    0x010,
    0x011,
    0x012,
    0x013,
    0x014,
    0x015,
    0x016,
    0x017,
    0x018,
    0x019,
    0x000,
    0x09a,
    0x09b,
    0x09c,
    0x09d,
    0x09e,
    0x09f,
    0x0a0,
    0x0a1,
    0x0a2,
    0x0a3,
};
// the SOR driving TMDS
inline constexpr NvTegraHdcpWords kSorTmdsWords = {
    0x080,
    0x081,
    0x082,
    0x083,
    0x084,
    0x085,
    0x086,
    0x087,
    0x088,
    0x089,
    0x08a,
    0x08b,
    0x08c,
    0x08d,
    0x08e,
    0x08f,
    0x090,
    0x091,
    0x092,
    0x093,
    0x094,
    0x095,
    0x000,
    0x0ea,
    0x0eb,
    0x0ec,
    0x0ed,
    0x0ee,
    0x0ef,
    0x0f0,
    0x0f1,
    0x0f2,
    0x0f3,
};
// the SOR driving DP
inline constexpr NvTegraHdcpWords kSorDpWords = {
    0x075,
    0x076,
    0x000,
    0x000,
    0x077,
    0x078,
    0x079,
    0x07a,
    0x000,
    0x000,
    0x000,
    0x000,
    0x07b,
    0x000,
    0x000,
    0x000,
    0x000,
    0x000,
    0x000,
    0x07c,
    0x000,
    0x000,
    0x07f,
    0x000,
    0x000,
    0x000,
    0x000,
    0x000,
    0x000,
    0x000,
    0x000,
    0x000,
    0x000,
};

// CTRL bits
inline constexpr uint32_t CTRL_RUN = 1u << 0;
inline constexpr uint32_t CTRL_CRYPT_ENABLED = 1u << 1;
inline constexpr uint32_t CTRL_ONEONE_ENABLED = 1u << 3;
inline constexpr uint32_t CTRL_AN_VALID = 1u << 8;
inline constexpr uint32_t CTRL_R0_VALID = 1u << 9;
inline constexpr uint32_t CTRL_SPRIME_VALID = 1u << 10;
inline constexpr uint32_t CTRL_MPRIME_VALID = 1u << 11;
inline constexpr uint32_t CTRL_SROM_ERR = 1u << 13;
// KEY_CTRL bits
inline constexpr uint32_t KEY_CTRL_LOCAL_KEYS = 1u << 0;
inline constexpr uint32_t KEY_CTRL_AUTOINC = 1u << 1;
inline constexpr uint32_t KEY_CTRL_WRITE16 = 1u << 4;
inline constexpr uint32_t KEY_CTRL_PKEY_RELOAD_TRIGGER = 1u << 5;
inline constexpr uint32_t KEY_CTRL_PKEY_LOADED = 1u << 6;

}  // namespace hdcp_reg

// SOR_LVDS (word 0x1c) fields (12.14).
namespace sor_lvds {
inline constexpr uint32_t SOR_LVDS_ROTDAT = 0x70000000;
constexpr uint32_t SOR_LVDS_ROTDAT_VALUE(uint32_t v) { return (v << 28) & 0x70000000u; }
inline constexpr uint32_t SOR_LVDS_ROTCLK = 0xf000000;
constexpr uint32_t SOR_LVDS_ROTCLK_VALUE(uint32_t v) { return (v << 24) & 0xf000000u; }
inline constexpr uint32_t SOR_LVDS_PLLDIV = 0x200000;
inline constexpr uint32_t SOR_LVDS_BALANCED = 0x80000;
inline constexpr uint32_t SOR_LVDS_NEW_MODE = 0x40000;
inline constexpr uint32_t SOR_LVDS_DUP_SYNC = 0x20000;
inline constexpr uint32_t SOR_LVDS_LVDS_EN = 0x10000;
inline constexpr uint32_t SOR_LVDS_LINKACTB = 0x8000;
inline constexpr uint32_t SOR_LVDS_LINKACTA = 0x4000;
inline constexpr uint32_t SOR_LVDS_MODE = 0x3000;
constexpr uint32_t SOR_LVDS_MODE_VALUE(uint32_t v) { return (v << 12) & 0x3000u; }
inline constexpr uint32_t SOR_LVDS_UPPER = 0x800;
inline constexpr uint32_t SOR_LVDS_PD_TXCB = 0x200;
inline constexpr uint32_t SOR_LVDS_PD_TXCA = 0x100;
inline constexpr uint32_t SOR_LVDS_PD_TXDB_3 = 0x80;
inline constexpr uint32_t SOR_LVDS_PD_TXDB_2 = 0x40;
inline constexpr uint32_t SOR_LVDS_PD_TXDB_1 = 0x20;
inline constexpr uint32_t SOR_LVDS_PD_TXDB_0 = 0x10;
inline constexpr uint32_t SOR_LVDS_PD_TXDB_ALL = 0xf0;
constexpr uint32_t SOR_LVDS_PD_TXDB_ALL_VALUE(uint32_t v) { return (v << 4) & 0xf0u; }
inline constexpr uint32_t SOR_LVDS_PD_TXDA_3 = 0x8;
inline constexpr uint32_t SOR_LVDS_PD_TXDA_2 = 0x4;
inline constexpr uint32_t SOR_LVDS_PD_TXDA_1 = 0x2;
inline constexpr uint32_t SOR_LVDS_PD_TXDA_0 = 0x1;
inline constexpr uint32_t SOR_LVDS_PD_TXDA_ALL = 0xf;
constexpr uint32_t SOR_LVDS_PD_TXDA_ALL_VALUE(uint32_t v) { return (v << 0) & 0xfu; }
}  // namespace sor_lvds

}  // namespace hardware::nv_tegra
