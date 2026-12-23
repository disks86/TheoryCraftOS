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

// Display register tables of the Tegra unit (docs/Hardware/Nvidia/Tegra.md 5.4-5.6), generated from docs/Hardware/Nvidia/Tegra.DisplayRegisters.md
// by generate_display_registers.py beside this file. Do not edit: change the document and generate again.
//
// Offsets are WORD offsets (byte = word * 4). The display controller table covers two layouts (Tegra.DisplayRegisters.md): registers whose names
// contain CORE, COREPVT, PCALC, IHUB, WINDOWGROUP, WGRP, PRECOMP, CDE, CROPPED or PLANAR_STORAGE exist only on nvdisplay (Tegra186/194) and share
// words with legacy registers. The interrupt bits of DC_CMD_INT_STATUS/MASK/ENABLE/TYPE are listed under DC_CMD_INT_POLARITY_.
#pragma once
#include <stdint.h>

namespace hardware::nv_tegra {

namespace dc_reg {
inline constexpr uint32_t DC_CMD_GENERAL_INCR_SYNCPT = 0x000;
inline constexpr uint32_t DC_CMD_GENERAL_INCR_SYNCPT_CNTRL = 0x001;
namespace DC_CMD_GENERAL_INCR_SYNCPT_CNTRL_ {
  inline constexpr uint32_t SYNCPT_CNTRL_NO_STALL = 0x100;
  inline constexpr uint32_t SYNCPT_CNTRL_SOFT_RESET = 0x1;
}  // namespace DC_CMD_GENERAL_INCR_SYNCPT_CNTRL_
inline constexpr uint32_t DC_CMD_GENERAL_INCR_SYNCPT_ERROR = 0x002;
inline constexpr uint32_t DC_CMD_WIN_A_INCR_SYNCPT = 0x008;
inline constexpr uint32_t DC_CMD_WIN_A_INCR_SYNCPT_CNTRL = 0x009;
inline constexpr uint32_t DC_CMD_WIN_A_INCR_SYNCPT_ERROR = 0x00a;
inline constexpr uint32_t DC_CMD_WIN_B_INCR_SYNCPT = 0x010;
inline constexpr uint32_t DC_CMD_WIN_B_INCR_SYNCPT_CNTRL = 0x011;
inline constexpr uint32_t DC_CMD_WIN_B_INCR_SYNCPT_ERROR = 0x012;
inline constexpr uint32_t DC_CMD_WIN_C_INCR_SYNCPT = 0x018;
inline constexpr uint32_t DC_CMD_WIN_C_INCR_SYNCPT_CNTRL = 0x019;
inline constexpr uint32_t DC_CMD_WIN_C_INCR_SYNCPT_ERROR = 0x01a;
inline constexpr uint32_t DC_CMD_CONT_SYNCPT_VSYNC = 0x028;
namespace DC_CMD_CONT_SYNCPT_VSYNC_ {
  inline constexpr uint32_t SYNCPT_VSYNC_ENABLE = 0x100;
}  // namespace DC_CMD_CONT_SYNCPT_VSYNC_
inline constexpr uint32_t DC_CMD_DISPLAY_COMMAND_OPTION0 = 0x031;
inline constexpr uint32_t DC_CMD_DISPLAY_COMMAND = 0x032;
namespace DC_CMD_DISPLAY_COMMAND_ {
  inline constexpr uint32_t DISP_CTRL_MODE_STOP = 0;
  inline constexpr uint32_t DISP_CTRL_MODE_C_DISPLAY = 0x20;
  inline constexpr uint32_t DISP_CTRL_MODE_NC_DISPLAY = 0x40;
  inline constexpr uint32_t DISP_CTRL_MODE_MASK = 0x60;
}  // namespace DC_CMD_DISPLAY_COMMAND_
inline constexpr uint32_t DC_CMD_SIGNAL_RAISE = 0x033;
inline constexpr uint32_t DC_CMD_DISPLAY_POWER_CONTROL = 0x036;
namespace DC_CMD_DISPLAY_POWER_CONTROL_ {
  inline constexpr uint32_t PW0_ENABLE = 0x1;
  inline constexpr uint32_t PW1_ENABLE = 0x4;
  inline constexpr uint32_t PW2_ENABLE = 0x10;
  inline constexpr uint32_t PW3_ENABLE = 0x40;
  inline constexpr uint32_t PW4_ENABLE = 0x100;
  inline constexpr uint32_t PM0_ENABLE = 0x10000;
  inline constexpr uint32_t PM1_ENABLE = 0x40000;
}  // namespace DC_CMD_DISPLAY_POWER_CONTROL_
inline constexpr uint32_t DC_CMD_INT_STATUS = 0x037;
inline constexpr uint32_t DC_CMD_INT_MASK = 0x038;
inline constexpr uint32_t DC_CMD_INT_ENABLE = 0x039;
inline constexpr uint32_t DC_CMD_INT_TYPE = 0x03a;
inline constexpr uint32_t DC_CMD_INT_POLARITY = 0x03b;
namespace DC_CMD_INT_POLARITY_ {
  inline constexpr uint32_t CTXSW_INT = 0x1;
  inline constexpr uint32_t FRAME_END_INT = 0x2;
  inline constexpr uint32_t VBLANK_INT = 0x4;
  inline constexpr uint32_t V_PULSE3_INT = 0x10;
  inline constexpr uint32_t V_PULSE2_INT = 0x20;
  inline constexpr uint32_t REGION_CRC_INT = 0x40;
  inline constexpr uint32_t REG_TMOUT_INT = 0x80;
  inline constexpr uint32_t WIN_A_UF_INT = 0x100;
  inline constexpr uint32_t WIN_B_UF_INT = 0x200;
  inline constexpr uint32_t WIN_C_UF_INT = 0x400;
  inline constexpr uint32_t MSF_INT = 0x1000;
  inline constexpr uint32_t WIN_A_OF_INT = 0x4000;
  inline constexpr uint32_t WIN_B_OF_INT = 0x8000;
  inline constexpr uint32_t WIN_C_OF_INT = 0x10000;
  inline constexpr uint32_t HEAD_UF_INT = 0x800000;
  inline constexpr uint32_t SD3_BUCKET_WALK_DONE_INT = 0x1000000;
  inline constexpr uint32_t DSC_OBUF_UF_INT = 0x4000000;
  inline constexpr uint32_t DSC_RBUF_UF_INT = 0x8000000;
  inline constexpr uint32_t DSC_BBUF_UF_INT = 0x10000000;
  inline constexpr uint32_t DSC_TO_UF_INT = 0x20000000;
}  // namespace DC_CMD_INT_POLARITY_
inline constexpr uint32_t DC_CMD_SIGNAL_RAISE1 = 0x03c;
inline constexpr uint32_t DC_CMD_SIGNAL_RAISE2 = 0x03d;
inline constexpr uint32_t DC_CMD_SIGNAL_RAISE3 = 0x03e;
inline constexpr uint32_t DC_CMD_STATE_ACCESS = 0x040;
namespace DC_CMD_STATE_ACCESS_ {
  inline constexpr uint32_t READ_MUX = 0x1;
  inline constexpr uint32_t WRITE_MUX = 0x4;
}  // namespace DC_CMD_STATE_ACCESS_
inline constexpr uint32_t DC_CMD_STATE_CONTROL = 0x041;
namespace DC_CMD_STATE_CONTROL_ {
  inline constexpr uint32_t GENERAL_ACT_REQ = 0x1;
  inline constexpr uint32_t WIN_A_ACT_REQ = 0x2;
  inline constexpr uint32_t WIN_B_ACT_REQ = 0x4;
  inline constexpr uint32_t WIN_C_ACT_REQ = 0x8;
  inline constexpr uint32_t CURSOR_ACT_REQ = 0x80;
  inline constexpr uint32_t GENERAL_UPDATE = 0x100;
  inline constexpr uint32_t WIN_A_UPDATE = 0x200;
  inline constexpr uint32_t WIN_B_UPDATE = 0x400;
  inline constexpr uint32_t WIN_C_UPDATE = 0x800;
  inline constexpr uint32_t CURSOR_UPDATE = 0x8000;
  inline constexpr uint32_t COMMON_ACTREQ = 0x10000;
  inline constexpr uint32_t COMMON_UPDATE = 0x20000;
  inline constexpr uint32_t NC_HOST_TRIG = 0x1000000;
}  // namespace DC_CMD_STATE_CONTROL_
inline constexpr uint32_t DC_CMD_DISPLAY_WINDOW_HEADER = 0x042;
namespace DC_CMD_DISPLAY_WINDOW_HEADER_ {
  inline constexpr uint32_t WINDOW_A_SELECT = 0x10;
  inline constexpr uint32_t WINDOW_B_SELECT = 0x20;
  inline constexpr uint32_t WINDOW_C_SELECT = 0x40;
}  // namespace DC_CMD_DISPLAY_WINDOW_HEADER_
inline constexpr uint32_t DC_CMD_REG_ACT_CONTROL = 0x043;
inline constexpr uint32_t DC_COM_CRC_CONTROL = 0x300;
namespace DC_COM_CRC_CONTROL_ {
  inline constexpr uint32_t DC_COM_CRC_CONTROL_ALWAYS = 0x8;
  inline constexpr uint32_t DC_COM_CRC_CONTROL_FULL_FRAME = 0;
  inline constexpr uint32_t DC_COM_CRC_CONTROL_ACTIVE_DATA = 0x4;
  inline constexpr uint32_t DC_COM_CRC_CONTROL_WAIT = 0x2;
  inline constexpr uint32_t DC_COM_CRC_CONTROL_ENABLE = 0x1;
}  // namespace DC_COM_CRC_CONTROL_
inline constexpr uint32_t DC_COM_CRC_CHECKSUM = 0x301;
constexpr uint32_t DC_COM_PIN_OUTPUT_ENABLE(uint32_t x) { return 0x302 + 1 * x; }
constexpr uint32_t DC_COM_PIN_OUTPUT_POLARITY(uint32_t x) { return 0x306 + 1 * x; }
namespace DC_COM_PIN_OUTPUT_POLARITY_ {
  inline constexpr uint32_t LVS_OUTPUT_POLARITY_LOW = 0x10000000;
  inline constexpr uint32_t LHS_OUTPUT_POLARITY_LOW = 0x40000000;
}  // namespace DC_COM_PIN_OUTPUT_POLARITY_
constexpr uint32_t DC_COM_PIN_OUTPUT_DATA(uint32_t x) { return 0x30a + 1 * x; }
constexpr uint32_t DC_COM_PIN_INPUT_ENABLE(uint32_t x) { return 0x30e + 1 * x; }
constexpr uint32_t DC_COM_PIN_INPUT_DATA(uint32_t x) { return 0x312 + 1 * x; }
constexpr uint32_t DC_COM_PIN_OUTPUT_SELECT(uint32_t x) { return 0x314 + 1 * x; }
inline constexpr uint32_t DC_COM_PIN_MISC_CONTROL = 0x31b;
inline constexpr uint32_t DC_COM_PIN_PM0_CONTROL = 0x31c;
inline constexpr uint32_t DC_COM_PIN_PM0_DUTY_CYCLE = 0x31d;
inline constexpr uint32_t DC_COM_PIN_PM1_CONTROL = 0x31e;
inline constexpr uint32_t DC_COM_PIN_PM1_DUTY_CYCLE = 0x31f;
inline constexpr uint32_t DC_COM_SPI_CONTROL = 0x320;
inline constexpr uint32_t DC_COM_SPI_START_BYTE = 0x321;
inline constexpr uint32_t DC_COM_HSPI_WRITE_DATA_AB = 0x322;
inline constexpr uint32_t DC_COM_HSPI_WRITE_DATA_CD = 0x323;
inline constexpr uint32_t DC_COM_HSPI_CS_DC = 0x324;
inline constexpr uint32_t DC_COM_SCRATCH_REGISTER_A = 0x325;
inline constexpr uint32_t DC_COM_SCRATCH_REGISTER_B = 0x326;
inline constexpr uint32_t DC_COM_GPIO_CTRL = 0x327;
inline constexpr uint32_t DC_COM_GPIO_DEBOUNCE_COUNTER = 0x328;
inline constexpr uint32_t DC_COM_CRC_CHECKSUM_LATCHED = 0x329;
inline constexpr uint32_t DC_COM_RG_UNDERFLOW = 0x365;
namespace DC_COM_RG_UNDERFLOW_ {
  inline constexpr uint32_t UNDERFLOW_MODE_RED = 0x100;
  inline constexpr uint32_t UNDERFLOW_REPORT_ENABLE = 0x1;
}  // namespace DC_COM_RG_UNDERFLOW_
inline constexpr uint32_t DC_DISP_DISP_SIGNAL_OPTIONS0 = 0x400;
namespace DC_DISP_DISP_SIGNAL_OPTIONS0_ {
  inline constexpr uint32_t H_PULSE0_ENABLE = 0x100;
  inline constexpr uint32_t H_PULSE1_ENABLE = 0x400;
  inline constexpr uint32_t H_PULSE2_ENABLE = 0x1000;
}  // namespace DC_DISP_DISP_SIGNAL_OPTIONS0_
inline constexpr uint32_t DC_DISP_DISP_SIGNAL_OPTIONS1 = 0x401;
inline constexpr uint32_t DC_DISP_DISP_WIN_OPTIONS = 0x402;
namespace DC_DISP_DISP_WIN_OPTIONS_ {
  inline constexpr uint32_t HDMI_ENABLE = 0x40000000;
  inline constexpr uint32_t DSI_ENABLE = 0x20000000;
  inline constexpr uint32_t SOR1_TIMING_CYA = 0x8000000;
  inline constexpr uint32_t CURSOR_ENABLE = 0x10000;
  constexpr uint32_t SOR_ENABLE(uint32_t x) { return static_cast<uint32_t>((1 << (25 + (((x) > 1) ? ((x) + 1) : (x))))); }
}  // namespace DC_DISP_DISP_WIN_OPTIONS_
inline constexpr uint32_t DC_DISP_DISP_MEM_HIGH_PRIORITY = 0x403;
namespace DC_DISP_DISP_MEM_HIGH_PRIORITY_ {
  inline constexpr uint32_t CURSOR_THRESHOLD_SHIFT = 24;
  inline constexpr uint32_t CURSOR_THRESHOLD_FIELD = 0x3000000u;
  constexpr uint32_t CURSOR_THRESHOLD(uint32_t v) { return (v & 0x3u) << 24; }
  inline constexpr uint32_t WINDOW_A_THRESHOLD_SHIFT = 16;
  inline constexpr uint32_t WINDOW_A_THRESHOLD_FIELD = 0x7f0000u;
  constexpr uint32_t WINDOW_A_THRESHOLD(uint32_t v) { return (v & 0x7fu) << 16; }
  inline constexpr uint32_t WINDOW_B_THRESHOLD_SHIFT = 8;
  inline constexpr uint32_t WINDOW_B_THRESHOLD_FIELD = 0x7f00u;
  constexpr uint32_t WINDOW_B_THRESHOLD(uint32_t v) { return (v & 0x7fu) << 8; }
  inline constexpr uint32_t WINDOW_C_THRESHOLD_SHIFT = 0;
  inline constexpr uint32_t WINDOW_C_THRESHOLD_FIELD = 0xffu;
  constexpr uint32_t WINDOW_C_THRESHOLD(uint32_t v) { return (v & 0xffu) << 0; }
}  // namespace DC_DISP_DISP_MEM_HIGH_PRIORITY_
inline constexpr uint32_t DC_DISP_DISP_MEM_HIGH_PRIORITY_TIMER = 0x404;
namespace DC_DISP_DISP_MEM_HIGH_PRIORITY_TIMER_ {
  inline constexpr uint32_t CURSOR_DELAY_SHIFT = 24;
  inline constexpr uint32_t CURSOR_DELAY_FIELD = 0x3f000000u;
  constexpr uint32_t CURSOR_DELAY(uint32_t v) { return (v & 0x3fu) << 24; }
  inline constexpr uint32_t WINDOW_A_DELAY_SHIFT = 16;
  inline constexpr uint32_t WINDOW_A_DELAY_FIELD = 0x3f0000u;
  constexpr uint32_t WINDOW_A_DELAY(uint32_t v) { return (v & 0x3fu) << 16; }
  inline constexpr uint32_t WINDOW_B_DELAY_SHIFT = 8;
  inline constexpr uint32_t WINDOW_B_DELAY_FIELD = 0x3f00u;
  constexpr uint32_t WINDOW_B_DELAY(uint32_t v) { return (v & 0x3fu) << 8; }
  inline constexpr uint32_t WINDOW_C_DELAY_SHIFT = 0;
  inline constexpr uint32_t WINDOW_C_DELAY_FIELD = 0x3fu;
  constexpr uint32_t WINDOW_C_DELAY(uint32_t v) { return (v & 0x3fu) << 0; }
}  // namespace DC_DISP_DISP_MEM_HIGH_PRIORITY_TIMER_
inline constexpr uint32_t DC_DISP_DISP_TIMING_OPTIONS = 0x405;
namespace DC_DISP_DISP_TIMING_OPTIONS_ {
  inline constexpr uint32_t VSYNC_H_POSITION_SHIFT = 0;
  inline constexpr uint32_t VSYNC_H_POSITION_FIELD = 0xfffu;
  constexpr uint32_t VSYNC_H_POSITION(uint32_t v) { return (v & 0xfffu) << 0; }
}  // namespace DC_DISP_DISP_TIMING_OPTIONS_
inline constexpr uint32_t DC_DISP_REF_TO_SYNC = 0x406;
inline constexpr uint32_t DC_DISP_SYNC_WIDTH = 0x407;
inline constexpr uint32_t DC_DISP_BACK_PORCH = 0x408;
inline constexpr uint32_t DC_DISP_ACTIVE = 0x409;
inline constexpr uint32_t DC_DISP_FRONT_PORCH = 0x40a;
inline constexpr uint32_t DC_DISP_H_PULSE0_CONTROL = 0x40b;
inline constexpr uint32_t DC_DISP_H_PULSE0_POSITION_A = 0x40c;
inline constexpr uint32_t DC_DISP_H_PULSE0_POSITION_B = 0x40d;
inline constexpr uint32_t DC_DISP_H_PULSE0_POSITION_C = 0x40e;
inline constexpr uint32_t DC_DISP_H_PULSE0_POSITION_D = 0x40f;
inline constexpr uint32_t DC_DISP_H_PULSE1_CONTROL = 0x410;
inline constexpr uint32_t DC_DISP_H_PULSE1_POSITION_A = 0x411;
inline constexpr uint32_t DC_DISP_H_PULSE1_POSITION_B = 0x412;
inline constexpr uint32_t DC_DISP_H_PULSE1_POSITION_C = 0x413;
inline constexpr uint32_t DC_DISP_H_PULSE1_POSITION_D = 0x414;
inline constexpr uint32_t DC_DISP_H_PULSE2_CONTROL = 0x415;
inline constexpr uint32_t DC_DISP_H_PULSE2_POSITION_A = 0x416;
inline constexpr uint32_t DC_DISP_H_PULSE2_POSITION_B = 0x417;
inline constexpr uint32_t DC_DISP_H_PULSE2_POSITION_C = 0x418;
inline constexpr uint32_t DC_DISP_H_PULSE2_POSITION_D = 0x419;
inline constexpr uint32_t DC_DISP_V_PULSE0_CONTROL = 0x41a;
inline constexpr uint32_t DC_DISP_V_PULSE0_POSITION_A = 0x41b;
inline constexpr uint32_t DC_DISP_V_PULSE0_POSITION_B = 0x41c;
inline constexpr uint32_t DC_DISP_V_PULSE0_POSITION_C = 0x41d;
inline constexpr uint32_t DC_DISP_V_PULSE1_CONTROL = 0x41e;
inline constexpr uint32_t DC_DISP_V_PULSE1_POSITION_A = 0x41f;
inline constexpr uint32_t DC_DISP_V_PULSE1_POSITION_B = 0x420;
inline constexpr uint32_t DC_DISP_V_PULSE1_POSITION_C = 0x421;
inline constexpr uint32_t DC_DISP_V_PULSE2_CONTROL = 0x422;
inline constexpr uint32_t DC_DISP_V_PULSE2_POSITION_A = 0x423;
inline constexpr uint32_t DC_DISP_V_PULSE3_CONTROL = 0x424;
inline constexpr uint32_t DC_DISP_V_PULSE3_POSITION_A = 0x425;
inline constexpr uint32_t DC_DISP_M0_CONTROL = 0x426;
inline constexpr uint32_t DC_DISP_M1_CONTROL = 0x427;
inline constexpr uint32_t DC_DISP_DI_CONTROL = 0x428;
inline constexpr uint32_t DC_DISP_PP_CONTROL = 0x429;
inline constexpr uint32_t DC_DISP_PP_SELECT_A = 0x42a;
inline constexpr uint32_t DC_DISP_PP_SELECT_B = 0x42b;
inline constexpr uint32_t DC_DISP_PP_SELECT_C = 0x42c;
inline constexpr uint32_t DC_DISP_PP_SELECT_D = 0x42d;
namespace DC_DISP_PP_SELECT_D_ {
  inline constexpr uint32_t PULSE_MODE_NORMAL = 0;
  inline constexpr uint32_t PULSE_MODE_ONE_CLOCK = 0x8;
  inline constexpr uint32_t PULSE_POLARITY_HIGH = 0;
  inline constexpr uint32_t PULSE_POLARITY_LOW = 0x10;
  inline constexpr uint32_t PULSE_QUAL_ALWAYS = 0;
  inline constexpr uint32_t PULSE_QUAL_VACTIVE = 0x80;
  inline constexpr uint32_t PULSE_QUAL_VACTIVE1 = 0xc0;
  inline constexpr uint32_t PULSE_LAST_START_A = 0;
  inline constexpr uint32_t PULSE_LAST_END_A = 0x100;
  inline constexpr uint32_t PULSE_LAST_START_B = 0x200;
  inline constexpr uint32_t PULSE_LAST_END_B = 0x300;
  inline constexpr uint32_t PULSE_LAST_START_C = 0x400;
  inline constexpr uint32_t PULSE_LAST_END_C = 0x500;
  inline constexpr uint32_t PULSE_LAST_START_D = 0x600;
  inline constexpr uint32_t PULSE_LAST_END_D = 0x700;
  inline constexpr uint32_t PULSE_START_SHIFT = 0;
  inline constexpr uint32_t PULSE_START_FIELD = 0xfffu;
  constexpr uint32_t PULSE_START(uint32_t v) { return (v & 0xfffu) << 0; }
  inline constexpr uint32_t PULSE_END_SHIFT = 16;
  inline constexpr uint32_t PULSE_END_FIELD = 0xfff0000u;
  constexpr uint32_t PULSE_END(uint32_t v) { return (v & 0xfffu) << 16; }
}  // namespace DC_DISP_PP_SELECT_D_
inline constexpr uint32_t DC_DISP_DISP_CLOCK_CONTROL = 0x42e;
namespace DC_DISP_DISP_CLOCK_CONTROL_ {
  inline constexpr uint32_t PIXEL_CLK_DIVIDER_PCD1 = 0;
  inline constexpr uint32_t PIXEL_CLK_DIVIDER_PCD1H = 0x100;
  inline constexpr uint32_t PIXEL_CLK_DIVIDER_PCD2 = 0x200;
  inline constexpr uint32_t PIXEL_CLK_DIVIDER_PCD3 = 0x300;
  inline constexpr uint32_t PIXEL_CLK_DIVIDER_PCD4 = 0x400;
  inline constexpr uint32_t PIXEL_CLK_DIVIDER_PCD6 = 0x500;
  inline constexpr uint32_t PIXEL_CLK_DIVIDER_PCD8 = 0x600;
  inline constexpr uint32_t PIXEL_CLK_DIVIDER_PCD9 = 0x700;
  inline constexpr uint32_t PIXEL_CLK_DIVIDER_PCD12 = 0x800;
  inline constexpr uint32_t PIXEL_CLK_DIVIDER_PCD16 = 0x900;
  inline constexpr uint32_t PIXEL_CLK_DIVIDER_PCD18 = 0xa00;
  inline constexpr uint32_t PIXEL_CLK_DIVIDER_PCD24 = 0xb00;
  inline constexpr uint32_t PIXEL_CLK_DIVIDER_PCD13 = 0xc00;
  inline constexpr uint32_t SHIFT_CLK_DIVIDER_SHIFT = 0;
  inline constexpr uint32_t SHIFT_CLK_DIVIDER_FIELD = 0xffu;
  constexpr uint32_t SHIFT_CLK_DIVIDER(uint32_t v) { return (v & 0xffu) << 0; }
}  // namespace DC_DISP_DISP_CLOCK_CONTROL_
inline constexpr uint32_t DC_DISP_DISP_INTERFACE_CONTROL = 0x42f;
namespace DC_DISP_DISP_INTERFACE_CONTROL_ {
  inline constexpr uint32_t DISP_DATA_FORMAT_DF1P1C = 0;
  inline constexpr uint32_t DISP_DATA_FORMAT_DF1P2C24B = 0x1;
  inline constexpr uint32_t DISP_DATA_FORMAT_DF1P2C18B = 0x2;
  inline constexpr uint32_t DISP_DATA_FORMAT_DF1P2C16B = 0x3;
  inline constexpr uint32_t DISP_DATA_FORMAT_DF2S = 0x4;
  inline constexpr uint32_t DISP_DATA_FORMAT_DF3S = 0x5;
  inline constexpr uint32_t DISP_DATA_FORMAT_DFSPI = 0x6;
  inline constexpr uint32_t DISP_DATA_FORMAT_DF1P3C24B = 0x7;
  inline constexpr uint32_t DISP_DATA_FORMAT_DF1P3C18B = 0x8;
  inline constexpr uint32_t DISP_ALIGNMENT_MSB = 0;
  inline constexpr uint32_t DISP_ALIGNMENT_LSB = 0x100;
  inline constexpr uint32_t DISP_ORDER_RED_BLUE = 0;
  inline constexpr uint32_t DISP_ORDER_BLUE_RED = 0x200;
}  // namespace DC_DISP_DISP_INTERFACE_CONTROL_
inline constexpr uint32_t DC_DISP_DISP_COLOR_CONTROL = 0x430;
namespace DC_DISP_DISP_COLOR_CONTROL_ {
  inline constexpr uint32_t BASE_COLOR_SIZE666 = 0;
  inline constexpr uint32_t BASE_COLOR_SIZE111 = 0x1;
  inline constexpr uint32_t BASE_COLOR_SIZE222 = 0x2;
  inline constexpr uint32_t BASE_COLOR_SIZE333 = 0x3;
  inline constexpr uint32_t BASE_COLOR_SIZE444 = 0x4;
  inline constexpr uint32_t BASE_COLOR_SIZE555 = 0x5;
  inline constexpr uint32_t BASE_COLOR_SIZE565 = 0x6;
  inline constexpr uint32_t BASE_COLOR_SIZE332 = 0x7;
  inline constexpr uint32_t BASE_COLOR_SIZE888 = 0x8;
  inline constexpr uint32_t BASE_COLOR_SIZE101010 = 0xa;
  inline constexpr uint32_t BASE_COLOR_SIZE121212 = 0xc;
  inline constexpr uint32_t DITHER_CONTROL_MASK = 0x300;
  inline constexpr uint32_t DITHER_CONTROL_DISABLE = 0;
  inline constexpr uint32_t DITHER_CONTROL_ORDERED = 0x200;
  inline constexpr uint32_t DITHER_CONTROL_ERRDIFF = 0x300;
  inline constexpr uint32_t BASE_COLOR_SIZE_MASK = 0xf;
  inline constexpr uint32_t BASE_COLOR_SIZE_666 = 0;
  inline constexpr uint32_t BASE_COLOR_SIZE_111 = 0x1;
  inline constexpr uint32_t BASE_COLOR_SIZE_222 = 0x2;
  inline constexpr uint32_t BASE_COLOR_SIZE_333 = 0x3;
  inline constexpr uint32_t BASE_COLOR_SIZE_444 = 0x4;
  inline constexpr uint32_t BASE_COLOR_SIZE_555 = 0x5;
  inline constexpr uint32_t BASE_COLOR_SIZE_565 = 0x6;
  inline constexpr uint32_t BASE_COLOR_SIZE_332 = 0x7;
  inline constexpr uint32_t BASE_COLOR_SIZE_888 = 0x8;
  inline constexpr uint32_t BASE_COLOR_SIZE_101010 = 0xa;
  inline constexpr uint32_t BASE_COLOR_SIZE_121212 = 0xc;
  inline constexpr uint32_t CMU_ENABLE_ENABLE = 0x100000;
}  // namespace DC_DISP_DISP_COLOR_CONTROL_
inline constexpr uint32_t DC_DISP_SHIFT_CLOCK_OPTIONS = 0x431;
namespace DC_DISP_SHIFT_CLOCK_OPTIONS_ {
  inline constexpr uint32_t SC1_H_QUALIFIER_NONE = 0x10000;
  inline constexpr uint32_t SC0_H_QUALIFIER_NONE = 0x1;
}  // namespace DC_DISP_SHIFT_CLOCK_OPTIONS_
inline constexpr uint32_t DC_DISP_DATA_ENABLE_OPTIONS = 0x432;
namespace DC_DISP_DATA_ENABLE_OPTIONS_ {
  inline constexpr uint32_t DE_SELECT_ACTIVE_BLANK = 0;
  inline constexpr uint32_t DE_SELECT_ACTIVE = 0x1;
  inline constexpr uint32_t DE_SELECT_ACTIVE_IS = 0x2;
  inline constexpr uint32_t DE_CONTROL_ONECLK = 0;
  inline constexpr uint32_t DE_CONTROL_NORMAL = 0x4;
  inline constexpr uint32_t DE_CONTROL_EARLY_EXT = 0x8;
  inline constexpr uint32_t DE_CONTROL_EARLY = 0xc;
  inline constexpr uint32_t DE_CONTROL_ACTIVE_BLANK = 0x10;
}  // namespace DC_DISP_DATA_ENABLE_OPTIONS_
inline constexpr uint32_t DC_DISP_SERIAL_INTERFACE_OPTIONS = 0x433;
inline constexpr uint32_t DC_DISP_LCD_SPI_OPTIONS = 0x434;
inline constexpr uint32_t DC_DISP_BORDER_COLOR = 0x435;
inline constexpr uint32_t DC_DISP_COLOR_KEY0_LOWER = 0x436;
inline constexpr uint32_t DC_DISP_COLOR_KEY0_UPPER = 0x437;
inline constexpr uint32_t DC_DISP_COLOR_KEY1_LOWER = 0x438;
inline constexpr uint32_t DC_DISP_COLOR_KEY1_UPPER = 0x439;
inline constexpr uint32_t DC_DISP_CURSOR_FOREGROUND = 0x43c;
inline constexpr uint32_t DC_DISP_CURSOR_BACKGROUND = 0x43d;
inline constexpr uint32_t DC_DISP_CURSOR_START_ADDR = 0x43e;
namespace DC_DISP_CURSOR_START_ADDR_ {
  inline constexpr uint32_t CURSOR_CLIP_DISPLAY = 0;
  inline constexpr uint32_t CURSOR_CLIP_WIN_A = 0x10000000;
  inline constexpr uint32_t CURSOR_CLIP_WIN_B = 0x20000000;
  inline constexpr uint32_t CURSOR_CLIP_WIN_C = 0x30000000;
  inline constexpr uint32_t CURSOR_SIZE_32x32 = 0;
  inline constexpr uint32_t CURSOR_SIZE_64x64 = 0x1000000;
  inline constexpr uint32_t CURSOR_SIZE_128x128 = 0x2000000;
  inline constexpr uint32_t CURSOR_SIZE_256x256 = 0x3000000;
}  // namespace DC_DISP_CURSOR_START_ADDR_
inline constexpr uint32_t DC_DISP_CURSOR_START_ADDR_NS = 0x43f;
inline constexpr uint32_t DC_DISP_CURSOR_POSITION = 0x440;
inline constexpr uint32_t DC_DISP_CURSOR_POSITION_NS = 0x441;
inline constexpr uint32_t DC_DISP_INIT_SEQ_CONTROL = 0x442;
inline constexpr uint32_t DC_DISP_SPI_INIT_SEQ_DATA_A = 0x443;
inline constexpr uint32_t DC_DISP_SPI_INIT_SEQ_DATA_B = 0x444;
inline constexpr uint32_t DC_DISP_SPI_INIT_SEQ_DATA_C = 0x445;
inline constexpr uint32_t DC_DISP_SPI_INIT_SEQ_DATA_D = 0x446;
inline constexpr uint32_t DC_DISP_DC_MCCIF_FIFOCTRL = 0x480;
inline constexpr uint32_t DC_DISP_MCCIF_DISPLAY0A_HYST = 0x481;
inline constexpr uint32_t DC_DISP_MCCIF_DISPLAY0B_HYST = 0x482;
inline constexpr uint32_t DC_DISP_MCCIF_DISPLAY1A_HYST = 0x483;
inline constexpr uint32_t DC_DISP_MCCIF_DISPLAY1B_HYST = 0x484;
inline constexpr uint32_t DC_DISP_DAC_CRT_CTRL = 0x4c0;
inline constexpr uint32_t DC_DISP_DISP_MISC_CONTROL = 0x4c1;
inline constexpr uint32_t DC_DISP_SD_CONTROL = 0x4c2;
inline constexpr uint32_t DC_DISP_SD_CSC_COEFF = 0x4c3;
constexpr uint32_t DC_DISP_SD_LUT(uint32_t x) { return 0x4c4 + 1 * x; }
inline constexpr uint32_t DC_DISP_SD_FLICKER_CONTROL = 0x4cd;
inline constexpr uint32_t DC_DISP_DC_PIXEL_COUNT = 0x4ce;
constexpr uint32_t DC_DISP_SD_HISTOGRAM(uint32_t x) { return 0x4cf + 1 * x; }
inline constexpr uint32_t DC_DISP_SD_BL_PARAMETERS = 0x4d7;
constexpr uint32_t DC_DISP_SD_BL_TF(uint32_t x) { return 0x4d8 + 1 * x; }
inline constexpr uint32_t DC_DISP_SD_BL_CONTROL = 0x4dc;
inline constexpr uint32_t DC_DISP_SD_HW_K_VALUES = 0x4dd;
inline constexpr uint32_t DC_DISP_SD_MAN_K_VALUES = 0x4de;
inline constexpr uint32_t DC_DISP_BLEND_BACKGROUND_COLOR = 0x4e4;
namespace DC_DISP_BLEND_BACKGROUND_COLOR_ {
  inline constexpr uint32_t BACKGROUND_COLOR_ALPHA_SHIFT = 24;
  inline constexpr uint32_t BACKGROUND_COLOR_ALPHA_FIELD = 0xff000000u;
  constexpr uint32_t BACKGROUND_COLOR_ALPHA(uint32_t v) { return (v & 0xffu) << 24; }
  inline constexpr uint32_t BACKGROUND_COLOR_BLUE_SHIFT = 16;
  inline constexpr uint32_t BACKGROUND_COLOR_BLUE_FIELD = 0xff0000u;
  constexpr uint32_t BACKGROUND_COLOR_BLUE(uint32_t v) { return (v & 0xffu) << 16; }
  inline constexpr uint32_t BACKGROUND_COLOR_GREEN_SHIFT = 8;
  inline constexpr uint32_t BACKGROUND_COLOR_GREEN_FIELD = 0xff00u;
  constexpr uint32_t BACKGROUND_COLOR_GREEN(uint32_t v) { return (v & 0xffu) << 8; }
  inline constexpr uint32_t BACKGROUND_COLOR_RED_SHIFT = 0;
  inline constexpr uint32_t BACKGROUND_COLOR_RED_FIELD = 0xffu;
  constexpr uint32_t BACKGROUND_COLOR_RED(uint32_t v) { return (v & 0xffu) << 0; }
}  // namespace DC_DISP_BLEND_BACKGROUND_COLOR_
inline constexpr uint32_t DC_DISP_INTERLACE_CONTROL = 0x4e5;
namespace DC_DISP_INTERLACE_CONTROL_ {
  inline constexpr uint32_t INTERLACE_STATUS = 0x4;
  inline constexpr uint32_t INTERLACE_START = 0x2;
  inline constexpr uint32_t INTERLACE_ENABLE = 0x1;
}  // namespace DC_DISP_INTERLACE_CONTROL_
inline constexpr uint32_t DC_DISP_CURSOR_START_ADDR_HI = 0x4ec;
inline constexpr uint32_t DC_DISP_BLEND_CURSOR_CONTROL = 0x4f1;
namespace DC_DISP_BLEND_CURSOR_CONTROL_ {
  inline constexpr uint32_t CURSOR_COMPOSITION_MODE_BLEND = 0;
  inline constexpr uint32_t CURSOR_COMPOSITION_MODE_XOR = 0x2000000;
  inline constexpr uint32_t CURSOR_MODE_LEGACY = 0;
  inline constexpr uint32_t CURSOR_MODE_NORMAL = 0x1000000;
  inline constexpr uint32_t CURSOR_DST_BLEND_ZERO = 0;
  inline constexpr uint32_t CURSOR_DST_BLEND_K1 = 0x10000;
  inline constexpr uint32_t CURSOR_DST_BLEND_NEG_K1_TIMES_SRC = 0x20000;
  inline constexpr uint32_t CURSOR_DST_BLEND_MASK = 0x30000;
  inline constexpr uint32_t CURSOR_SRC_BLEND_K1 = 0;
  inline constexpr uint32_t CURSOR_SRC_BLEND_K1_TIMES_SRC = 0x100;
  inline constexpr uint32_t CURSOR_SRC_BLEND_MASK = 0x300;
  inline constexpr uint32_t CURSOR_ALPHA = 0xff;
}  // namespace DC_DISP_BLEND_CURSOR_CONTROL_
inline constexpr uint32_t DC_WIN_CORE_ACT_CONTROL = 0x50e;
namespace DC_WIN_CORE_ACT_CONTROL_ {
  inline constexpr uint32_t VCOUNTER = 0;
  inline constexpr uint32_t HCOUNTER = 0x1;
}  // namespace DC_WIN_CORE_ACT_CONTROL_
inline constexpr uint32_t DC_WIN_CORE_IHUB_WGRP_LATENCY_CTLA = 0x543;
namespace DC_WIN_CORE_IHUB_WGRP_LATENCY_CTLA_ {
  inline constexpr uint32_t LATENCY_CTL_MODE_ENABLE = 0x4;
}  // namespace DC_WIN_CORE_IHUB_WGRP_LATENCY_CTLA_
inline constexpr uint32_t DC_WIN_CORE_IHUB_WGRP_LATENCY_CTLB = 0x544;
namespace DC_WIN_CORE_IHUB_WGRP_LATENCY_CTLB_ {
  inline constexpr uint32_t WATERMARK_MASK = 0x1fffffff;
}  // namespace DC_WIN_CORE_IHUB_WGRP_LATENCY_CTLB_
inline constexpr uint32_t DC_WIN_CORE_PRECOMP_WGRP_PIPE_METER = 0x560;
namespace DC_WIN_CORE_PRECOMP_WGRP_PIPE_METER_ {
  inline constexpr uint32_t PIPE_METER_INT_SHIFT = 8;
  inline constexpr uint32_t PIPE_METER_INT_FIELD = 0xff00u;
  constexpr uint32_t PIPE_METER_INT(uint32_t v) { return (v & 0xffu) << 8; }
  inline constexpr uint32_t PIPE_METER_FRAC_SHIFT = 0;
  inline constexpr uint32_t PIPE_METER_FRAC_FIELD = 0xffu;
  constexpr uint32_t PIPE_METER_FRAC(uint32_t v) { return (v & 0xffu) << 0; }
}  // namespace DC_WIN_CORE_PRECOMP_WGRP_PIPE_METER_
inline constexpr uint32_t DC_WIN_CORE_IHUB_WGRP_POOL_CONFIG = 0x561;
namespace DC_WIN_CORE_IHUB_WGRP_POOL_CONFIG_ {
  inline constexpr uint32_t MEMPOOL_ENTRIES_SHIFT = 0;
  inline constexpr uint32_t MEMPOOL_ENTRIES_FIELD = 0xffffu;
  constexpr uint32_t MEMPOOL_ENTRIES(uint32_t v) { return (v & 0xffffu) << 0; }
}  // namespace DC_WIN_CORE_IHUB_WGRP_POOL_CONFIG_
inline constexpr uint32_t DC_WIN_CORE_IHUB_WGRP_FETCH_METER = 0x562;
namespace DC_WIN_CORE_IHUB_WGRP_FETCH_METER_ {
  inline constexpr uint32_t SLOTS_SHIFT = 0;
  inline constexpr uint32_t SLOTS_FIELD = 0xffu;
  constexpr uint32_t SLOTS(uint32_t v) { return (v & 0xffu) << 0; }
}  // namespace DC_WIN_CORE_IHUB_WGRP_FETCH_METER_
inline constexpr uint32_t DC_WIN_CORE_IHUB_LINEBUF_CONFIG = 0x563;
namespace DC_WIN_CORE_IHUB_LINEBUF_CONFIG_ {
  inline constexpr uint32_t MODE_TWO_LINES = 0;
  inline constexpr uint32_t MODE_FOUR_LINES = 0x4000;
}  // namespace DC_WIN_CORE_IHUB_LINEBUF_CONFIG_
inline constexpr uint32_t DC_WIN_CORE_IHUB_THREAD_GROUP = 0x568;
namespace DC_WIN_CORE_IHUB_THREAD_GROUP_ {
  inline constexpr uint32_t THREAD_NUM_MASK = 0x3e;
  inline constexpr uint32_t THREAD_NUM_SHIFT = 1;
  inline constexpr uint32_t THREAD_NUM_FIELD = 0x3eu;
  constexpr uint32_t THREAD_NUM(uint32_t v) { return (v & 0x1fu) << 1; }
  inline constexpr uint32_t THREAD_GROUP_ENABLE = 0x1;
}  // namespace DC_WIN_CORE_IHUB_THREAD_GROUP_
constexpr uint32_t DC_WIN_H_FILTER_P(uint32_t p) { return 0x601 + 1 * p; }
constexpr uint32_t DC_WIN_V_FILTER_P(uint32_t p) { return 0x619 + 1 * p; }
inline constexpr uint32_t DC_WIN_CSC_YOF = 0x611;
inline constexpr uint32_t DC_WIN_CSC_KYRGB = 0x612;
inline constexpr uint32_t DC_WIN_CSC_KUR = 0x613;
inline constexpr uint32_t DC_WIN_CSC_KVR = 0x614;
inline constexpr uint32_t DC_WIN_CSC_KUG = 0x615;
inline constexpr uint32_t DC_WIN_CSC_KVG = 0x616;
inline constexpr uint32_t DC_WIN_CSC_KUB = 0x617;
inline constexpr uint32_t DC_WIN_CSC_KVB = 0x618;
inline constexpr uint32_t DC_WIN_WIN_OPTIONS = 0x700;
namespace DC_WIN_WIN_OPTIONS_ {
  inline constexpr uint32_t H_DIRECTION = 0x1;
  inline constexpr uint32_t V_DIRECTION = 0x4;
  inline constexpr uint32_t COLOR_EXPAND = 0x40;
  inline constexpr uint32_t H_FILTER = 0x100;
  inline constexpr uint32_t V_FILTER = 0x400;
  inline constexpr uint32_t CSC_ENABLE = 0x40000;
  inline constexpr uint32_t WIN_ENABLE = 0x40000000;
}  // namespace DC_WIN_WIN_OPTIONS_
inline constexpr uint32_t DC_WIN_BYTE_SWAP = 0x701;
namespace DC_WIN_BYTE_SWAP_ {
  inline constexpr uint32_t BYTE_SWAP_NOSWAP = 0;
  inline constexpr uint32_t BYTE_SWAP_SWAP2 = 0x1;
  inline constexpr uint32_t BYTE_SWAP_SWAP4 = 0x2;
  inline constexpr uint32_t BYTE_SWAP_SWAP4HW = 0x3;
}  // namespace DC_WIN_BYTE_SWAP_
inline constexpr uint32_t DC_WIN_BUFFER_CONTROL = 0x702;
namespace DC_WIN_BUFFER_CONTROL_ {
  inline constexpr uint32_t BUFFER_CONTROL_HOST = 0;
  inline constexpr uint32_t BUFFER_CONTROL_VI = 0x1;
  inline constexpr uint32_t BUFFER_CONTROL_EPP = 0x2;
  inline constexpr uint32_t BUFFER_CONTROL_MPEGE = 0x3;
  inline constexpr uint32_t BUFFER_CONTROL_SB2D = 0x4;
}  // namespace DC_WIN_BUFFER_CONTROL_
inline constexpr uint32_t DC_WIN_COLOR_DEPTH = 0x703;
namespace DC_WIN_COLOR_DEPTH_ {
  inline constexpr uint32_t WIN_COLOR_DEPTH_P1 = 0;
  inline constexpr uint32_t WIN_COLOR_DEPTH_P2 = 0x1;
  inline constexpr uint32_t WIN_COLOR_DEPTH_P4 = 0x2;
  inline constexpr uint32_t WIN_COLOR_DEPTH_P8 = 0x3;
  inline constexpr uint32_t WIN_COLOR_DEPTH_B4G4R4A4 = 0x4;
  inline constexpr uint32_t WIN_COLOR_DEPTH_B5G5R5A1 = 0x5;
  inline constexpr uint32_t WIN_COLOR_DEPTH_B5G6R5 = 0x6;
  inline constexpr uint32_t WIN_COLOR_DEPTH_A1B5G5R5 = 0x7;
  inline constexpr uint32_t WIN_COLOR_DEPTH_B8G8R8A8 = 0xc;
  inline constexpr uint32_t WIN_COLOR_DEPTH_R8G8B8A8 = 0xd;
  inline constexpr uint32_t WIN_COLOR_DEPTH_B6x2G6x2R6x2A8 = 0xe;
  inline constexpr uint32_t WIN_COLOR_DEPTH_R6x2G6x2B6x2A8 = 0xf;
  inline constexpr uint32_t WIN_COLOR_DEPTH_YCbCr422 = 0x10;
  inline constexpr uint32_t WIN_COLOR_DEPTH_YUV422 = 0x11;
  inline constexpr uint32_t WIN_COLOR_DEPTH_YCbCr420P = 0x12;
  inline constexpr uint32_t WIN_COLOR_DEPTH_YUV420P = 0x13;
  inline constexpr uint32_t WIN_COLOR_DEPTH_YCbCr422P = 0x14;
  inline constexpr uint32_t WIN_COLOR_DEPTH_YUV422P = 0x15;
  inline constexpr uint32_t WIN_COLOR_DEPTH_YCbCr422R = 0x16;
  inline constexpr uint32_t WIN_COLOR_DEPTH_YUV422R = 0x17;
  inline constexpr uint32_t WIN_COLOR_DEPTH_YCbCr422RA = 0x18;
  inline constexpr uint32_t WIN_COLOR_DEPTH_YUV422RA = 0x19;
  inline constexpr uint32_t WIN_COLOR_DEPTH_R4G4B4A4 = 0x1b;
  inline constexpr uint32_t WIN_COLOR_DEPTH_R5G5B5A = 0x1c;
  inline constexpr uint32_t WIN_COLOR_DEPTH_AR5G5B5 = 0x1d;
  inline constexpr uint32_t WIN_COLOR_DEPTH_B5G5R5X1 = 0x1e;
  inline constexpr uint32_t WIN_COLOR_DEPTH_X1B5G5R5 = 0x1f;
  inline constexpr uint32_t WIN_COLOR_DEPTH_R5G5B5X1 = 0x20;
  inline constexpr uint32_t WIN_COLOR_DEPTH_X1R5G5B5 = 0x21;
  inline constexpr uint32_t WIN_COLOR_DEPTH_R5G6B5 = 0x22;
  inline constexpr uint32_t WIN_COLOR_DEPTH_A8R8G8B8 = 0x23;
  inline constexpr uint32_t WIN_COLOR_DEPTH_A8B8G8R8 = 0x24;
  inline constexpr uint32_t WIN_COLOR_DEPTH_B8G8R8X8 = 0x25;
  inline constexpr uint32_t WIN_COLOR_DEPTH_R8G8B8X8 = 0x26;
  inline constexpr uint32_t WIN_COLOR_DEPTH_YCbCr444P = 0x29;
  inline constexpr uint32_t WIN_COLOR_DEPTH_YCrCb420SP = 0x2a;
  inline constexpr uint32_t WIN_COLOR_DEPTH_YCbCr420SP = 0x2b;
  inline constexpr uint32_t WIN_COLOR_DEPTH_YCrCb422SP = 0x2c;
  inline constexpr uint32_t WIN_COLOR_DEPTH_YCbCr422SP = 0x2d;
  inline constexpr uint32_t WIN_COLOR_DEPTH_YCrCb444SP = 0x30;
  inline constexpr uint32_t WIN_COLOR_DEPTH_YCbCr444SP = 0x31;
  inline constexpr uint32_t WIN_COLOR_DEPTH_X8B8G8R8 = 0x41;
  inline constexpr uint32_t WIN_COLOR_DEPTH_X8R8G8B8 = 0x42;
}  // namespace DC_WIN_COLOR_DEPTH_
inline constexpr uint32_t DC_WIN_POSITION = 0x704;
namespace DC_WIN_POSITION_ {
  inline constexpr uint32_t H_POSITION_SHIFT = 0;
  inline constexpr uint32_t H_POSITION_FIELD = 0x1fffu;
  constexpr uint32_t H_POSITION(uint32_t v) { return (v & 0x1fffu) << 0; }
  inline constexpr uint32_t V_POSITION_SHIFT = 16;
  inline constexpr uint32_t V_POSITION_FIELD = 0x1fff0000u;
  constexpr uint32_t V_POSITION(uint32_t v) { return (v & 0x1fffu) << 16; }
}  // namespace DC_WIN_POSITION_
inline constexpr uint32_t DC_WIN_SIZE = 0x705;
namespace DC_WIN_SIZE_ {
  inline constexpr uint32_t H_SIZE_SHIFT = 0;
  inline constexpr uint32_t H_SIZE_FIELD = 0x1fffu;
  constexpr uint32_t H_SIZE(uint32_t v) { return (v & 0x1fffu) << 0; }
  inline constexpr uint32_t V_SIZE_SHIFT = 16;
  inline constexpr uint32_t V_SIZE_FIELD = 0x1fff0000u;
  constexpr uint32_t V_SIZE(uint32_t v) { return (v & 0x1fffu) << 16; }
}  // namespace DC_WIN_SIZE_
inline constexpr uint32_t DC_WIN_PRESCALED_SIZE = 0x706;
namespace DC_WIN_PRESCALED_SIZE_ {
  inline constexpr uint32_t H_PRESCALED_SIZE_SHIFT = 0;
  inline constexpr uint32_t H_PRESCALED_SIZE_FIELD = 0x7fffu;
  constexpr uint32_t H_PRESCALED_SIZE(uint32_t v) { return (v & 0x7fffu) << 0; }
  inline constexpr uint32_t V_PRESCALED_SIZE_SHIFT = 16;
  inline constexpr uint32_t V_PRESCALED_SIZE_FIELD = 0x1fff0000u;
  constexpr uint32_t V_PRESCALED_SIZE(uint32_t v) { return (v & 0x1fffu) << 16; }
}  // namespace DC_WIN_PRESCALED_SIZE_
inline constexpr uint32_t DC_WIN_H_INITIAL_DDA = 0x707;
inline constexpr uint32_t DC_WIN_V_INITIAL_DDA = 0x708;
inline constexpr uint32_t DC_WIN_DDA_INC = 0x709;
namespace DC_WIN_DDA_INC_ {
  inline constexpr uint32_t H_DDA_INC_SHIFT = 0;
  inline constexpr uint32_t H_DDA_INC_FIELD = 0xffffu;
  constexpr uint32_t H_DDA_INC(uint32_t v) { return (v & 0xffffu) << 0; }
  inline constexpr uint32_t V_DDA_INC_SHIFT = 16;
  inline constexpr uint32_t V_DDA_INC_FIELD = 0xffff0000u;
  constexpr uint32_t V_DDA_INC(uint32_t v) { return (v & 0xffffu) << 16; }
}  // namespace DC_WIN_DDA_INC_
inline constexpr uint32_t DC_WIN_LINE_STRIDE = 0x70a;
inline constexpr uint32_t DC_WIN_BUF_STRIDE = 0x70b;
inline constexpr uint32_t DC_WIN_UV_BUF_STRIDE = 0x70c;
inline constexpr uint32_t DC_WIN_BUFFER_ADDR_MODE = 0x70d;
namespace DC_WIN_BUFFER_ADDR_MODE_ {
  inline constexpr uint32_t DC_WIN_BUFFER_ADDR_MODE_LINEAR = 0;
  inline constexpr uint32_t DC_WIN_BUFFER_ADDR_MODE_TILE = 0x1;
  inline constexpr uint32_t DC_WIN_BUFFER_ADDR_MODE_LINEAR_UV = 0;
  inline constexpr uint32_t DC_WIN_BUFFER_ADDR_MODE_TILE_UV = 0x10000;
}  // namespace DC_WIN_BUFFER_ADDR_MODE_
inline constexpr uint32_t DC_WIN_DV_CONTROL = 0x70e;
inline constexpr uint32_t DC_WIN_BLEND_NOKEY = 0x70f;
namespace DC_WIN_BLEND_NOKEY_ {
  inline constexpr uint32_t BLEND_WEIGHT1_SHIFT = 16;
  inline constexpr uint32_t BLEND_WEIGHT1_FIELD = 0xff0000u;
  constexpr uint32_t BLEND_WEIGHT1(uint32_t v) { return (v & 0xffu) << 16; }
  inline constexpr uint32_t BLEND_WEIGHT0_SHIFT = 8;
  inline constexpr uint32_t BLEND_WEIGHT0_FIELD = 0xff00u;
  constexpr uint32_t BLEND_WEIGHT0(uint32_t v) { return (v & 0xffu) << 8; }
}  // namespace DC_WIN_BLEND_NOKEY_
inline constexpr uint32_t DC_WIN_BLEND_1WIN = 0x710;
namespace DC_WIN_BLEND_1WIN_ {
  inline constexpr uint32_t BLEND_CONTROL_FIX = 0;
  inline constexpr uint32_t BLEND_CONTROL_ALPHA = 0x4;
  inline constexpr uint32_t BLEND_COLOR_KEY_NONE = 0;
  inline constexpr uint32_t BLEND_COLOR_KEY_0 = 0x1;
  inline constexpr uint32_t BLEND_COLOR_KEY_1 = 0x2;
  inline constexpr uint32_t BLEND_COLOR_KEY_BOTH = 0x3;
}  // namespace DC_WIN_BLEND_1WIN_
inline constexpr uint32_t DC_WIN_BLEND_2WIN_X = 0x711;
namespace DC_WIN_BLEND_2WIN_X_ {
  inline constexpr uint32_t BLEND_CONTROL_DEPENDENT = 0x8;
}  // namespace DC_WIN_BLEND_2WIN_X_
inline constexpr uint32_t DC_WIN_BLEND_2WIN_Y = 0x712;
inline constexpr uint32_t DC_WIN_BLEND_3WIN_XY = 0x713;
inline constexpr uint32_t DC_WIN_HP_FETCH_CONTROL = 0x714;
inline constexpr uint32_t DC_WINBUF_START_ADDR = 0x800;
inline constexpr uint32_t DC_WINBUF_START_ADDR_NS = 0x801;
inline constexpr uint32_t DC_WINBUF_START_ADDR_U = 0x802;
inline constexpr uint32_t DC_WINBUF_START_ADDR_U_NS = 0x803;
inline constexpr uint32_t DC_WINBUF_START_ADDR_V = 0x804;
inline constexpr uint32_t DC_WINBUF_START_ADDR_V_NS = 0x805;
inline constexpr uint32_t DC_WINBUF_ADDR_H_OFFSET = 0x806;
inline constexpr uint32_t DC_WINBUF_ADDR_H_OFFSET_NS = 0x807;
inline constexpr uint32_t DC_WINBUF_ADDR_V_OFFSET = 0x808;
inline constexpr uint32_t DC_WINBUF_ADDR_V_OFFSET_NS = 0x809;
inline constexpr uint32_t DC_WINBUF_UFLOW_STATUS = 0x80a;
inline constexpr uint32_t DC_WINBUF_SURFACE_KIND = 0x80b;
namespace DC_WINBUF_SURFACE_KIND_ {
  inline constexpr uint32_t DC_WINBUF_SURFACE_KIND_PITCH = 0;
  inline constexpr uint32_t DC_WINBUF_SURFACE_KIND_TILED = 0x1;
  inline constexpr uint32_t DC_WINBUF_SURFACE_KIND_BLOCK = 0x2;
  inline constexpr uint32_t DC_WINBUF_SURFACE_KIND_BLOCK_HEIGHT_SHIFT = 4;
  inline constexpr uint32_t DC_WINBUF_SURFACE_KIND_BLOCK_HEIGHT_FIELD = 0x70u;
  constexpr uint32_t DC_WINBUF_SURFACE_KIND_BLOCK_HEIGHT(uint32_t v) { return (v & 0x7u) << 4; }
}  // namespace DC_WINBUF_SURFACE_KIND_
inline constexpr uint32_t DC_WINBUF_START_ADDR_HI = 0x80d;
inline constexpr uint32_t DC_WINBUF_START_ADDR_HI_U = 0x80f;
inline constexpr uint32_t DC_WINBUF_START_ADDR_HI_V = 0x811;
inline constexpr uint32_t DC_WINBUF_CDE_CONTROL = 0x82f;
namespace DC_WINBUF_CDE_CONTROL_ {
  inline constexpr uint32_t ENABLE_SURFACE = 0x1;
}  // namespace DC_WINBUF_CDE_CONTROL_
inline constexpr uint32_t DC_WINBUF_AD_UFLOW_STATUS = 0xbca;
inline constexpr uint32_t DC_WINBUF_BD_UFLOW_STATUS = 0xdca;
inline constexpr uint32_t DC_WINBUF_CD_UFLOW_STATUS = 0xfca;
constexpr uint32_t DC_DISP_CORE_SOR_SET_CONTROL(uint32_t x) { return 0x403 + 1 * x; }
namespace DC_DISP_CORE_SOR_SET_CONTROL_ {
  inline constexpr uint32_t PROTOCOL_MASK = 0xf00;
  inline constexpr uint32_t PROTOCOL_SINGLE_TMDS_A = 0x100;
}  // namespace DC_DISP_CORE_SOR_SET_CONTROL_
inline constexpr uint32_t DC_DISP_CORE_HEAD_SET_CONTROL_OUTPUT_LUT = 0x431;
namespace DC_DISP_CORE_HEAD_SET_CONTROL_OUTPUT_LUT_ {
  inline constexpr uint32_t OUTPUT_LUT_MODE_MASK = 0x60;
  inline constexpr uint32_t OUTPUT_LUT_MODE_INTERPOLATE = 0x20;
  inline constexpr uint32_t OUTPUT_LUT_SIZE_MASK = 0x6;
  inline constexpr uint32_t OUTPUT_LUT_SIZE_SIZE_1025 = 0x4;
}  // namespace DC_DISP_CORE_HEAD_SET_CONTROL_OUTPUT_LUT_
inline constexpr uint32_t DC_DISP_COREPVT_HEAD_SET_OUTPUT_LUT_BASE = 0x432;
inline constexpr uint32_t DC_DISP_COREPVT_HEAD_SET_OUTPUT_LUT_BASE_HI = 0x433;
inline constexpr uint32_t DC_DISP_PCALC_HEAD_SET_CROPPED_POINT_IN_CURSOR = 0x442;
inline constexpr uint32_t DC_DISP_PCALC_HEAD_SET_CROPPED_SIZE_IN_CURSOR = 0x446;
inline constexpr uint32_t DC_WINC_PRECOMP_WGRP_PIPE_CAPA = 0x500;
inline constexpr uint32_t DC_WINC_PRECOMP_WGRP_PIPE_CAPB = 0x501;
inline constexpr uint32_t DC_WINC_PRECOMP_WGRP_PIPE_CAPC = 0x502;
namespace DC_WINC_PRECOMP_WGRP_PIPE_CAPC_ {
  inline constexpr uint32_t MAX_PIXELS_5TAP444_SHIFT = 0;
  inline constexpr uint32_t MAX_PIXELS_5TAP444_FIELD = 0xffffu;
  constexpr uint32_t MAX_PIXELS_5TAP444(uint32_t v) { return (v & 0xffffu) << 0; }
}  // namespace DC_WINC_PRECOMP_WGRP_PIPE_CAPC_
inline constexpr uint32_t DC_WINC_PRECOMP_WGRP_PIPE_CAPD = 0x503;
inline constexpr uint32_t DC_WINC_PRECOMP_WGRP_PIPE_CAPE = 0x504;
namespace DC_WINC_PRECOMP_WGRP_PIPE_CAPE_ {
  inline constexpr uint32_t MAX_PIXELS_2TAP444_SHIFT = 0;
  inline constexpr uint32_t MAX_PIXELS_2TAP444_FIELD = 0xffffu;
  constexpr uint32_t MAX_PIXELS_2TAP444(uint32_t v) { return (v & 0xffffu) << 0; }
}  // namespace DC_WINC_PRECOMP_WGRP_PIPE_CAPE_
inline constexpr uint32_t DC_WINC_PRECOMP_WGRP_PIPE_CAPF = 0x505;
inline constexpr uint32_t DC_WIN_CORE_WINDOWGROUP_SET_CONTROL = 0x702;
namespace DC_WIN_CORE_WINDOWGROUP_SET_CONTROL_ {
  inline constexpr uint32_t OWNER_MASK = 0xf;
  inline constexpr uint32_t OWNER_SHIFT = 0;
  inline constexpr uint32_t OWNER_FIELD = 0xfu;
  constexpr uint32_t OWNER(uint32_t v) { return (v & 0xfu) << 0; }
}  // namespace DC_WIN_CORE_WINDOWGROUP_SET_CONTROL_
inline constexpr uint32_t DC_WIN_CROPPED_SIZE = 0x706;
inline constexpr uint32_t DC_WIN_SET_INPUT_SCALER_H_START_PHASE = 0x707;
inline constexpr uint32_t DC_WIN_SET_INPUT_SCALER_V_START_PHASE = 0x708;
inline constexpr uint32_t DC_WIN_PLANAR_STORAGE = 0x709;
namespace DC_WIN_PLANAR_STORAGE_ {
  constexpr uint32_t PITCH(uint32_t x) { return static_cast<uint32_t>((((x) >> 6) & 0x1fff)); }
}  // namespace DC_WIN_PLANAR_STORAGE_
inline constexpr uint32_t DC_WIN_PLANAR_STORAGE_UV = 0x70a;
namespace DC_WIN_PLANAR_STORAGE_UV_ {
  constexpr uint32_t PITCH_U(uint32_t x) { return static_cast<uint32_t>(((((x) >> 6) & 0x1fff) <<  0)); }
  constexpr uint32_t PITCH_V(uint32_t x) { return static_cast<uint32_t>(((((x) >> 6) & 0x1fff) << 16)); }
}  // namespace DC_WIN_PLANAR_STORAGE_UV_
inline constexpr uint32_t DC_WIN_SET_INPUT_SCALER_HPHASE_INCR = 0x70b;
inline constexpr uint32_t DC_WIN_SET_INPUT_SCALER_VPHASE_INCR = 0x70c;
inline constexpr uint32_t DC_WIN_SET_PARAMS = 0x70d;
namespace DC_WIN_SET_PARAMS_ {
  inline constexpr uint32_t CLAMP_BEFORE_BLEND = 0x8000;
  inline constexpr uint32_t DEGAMMA_NONE = 0;
  inline constexpr uint32_t DEGAMMA_SRGB = 0x2000;
  inline constexpr uint32_t DEGAMMA_YUV8_10 = 0x4000;
  inline constexpr uint32_t DEGAMMA_YUV12 = 0x6000;
  inline constexpr uint32_t INPUT_RANGE_BYPASS = 0;
  inline constexpr uint32_t INPUT_RANGE_LIMITED = 0x400;
  inline constexpr uint32_t INPUT_RANGE_FULL = 0x800;
  inline constexpr uint32_t COLOR_SPACE_RGB = 0;
  inline constexpr uint32_t COLOR_SPACE_YUV_601 = 0x100;
  inline constexpr uint32_t COLOR_SPACE_YUV_709 = 0x200;
  inline constexpr uint32_t COLOR_SPACE_YUV_2020 = 0x300;
}  // namespace DC_WIN_SET_PARAMS_
inline constexpr uint32_t DC_WIN_WINDOWGROUP_SET_CONTROL_INPUT_SCALER = 0x70e;
namespace DC_WIN_WINDOWGROUP_SET_CONTROL_INPUT_SCALER_ {
  inline constexpr uint32_t HORIZONTAL_TAPS_2 = 0x8;
  inline constexpr uint32_t HORIZONTAL_TAPS_5 = 0x20;
  inline constexpr uint32_t VERTICAL_TAPS_2 = 0x1;
  inline constexpr uint32_t VERTICAL_TAPS_5 = 0x4;
}  // namespace DC_WIN_WINDOWGROUP_SET_CONTROL_INPUT_SCALER_
inline constexpr uint32_t DC_WIN_WINDOWGROUP_SET_INPUT_SCALER_COEFF = 0x70f;
namespace DC_WIN_WINDOWGROUP_SET_INPUT_SCALER_COEFF_ {
  inline constexpr uint32_t COEFF_INDEX_SHIFT = 15;
  inline constexpr uint32_t COEFF_INDEX_FIELD = 0x7f8000u;
  constexpr uint32_t COEFF_INDEX(uint32_t v) { return (v & 0xffu) << 15; }
  inline constexpr uint32_t COEFF_DATA_SHIFT = 0;
  inline constexpr uint32_t COEFF_DATA_FIELD = 0x3ffu;
  constexpr uint32_t COEFF_DATA(uint32_t v) { return (v & 0x3ffu) << 0; }
}  // namespace DC_WIN_WINDOWGROUP_SET_INPUT_SCALER_COEFF_
inline constexpr uint32_t DC_WIN_WINDOWGROUP_SET_INPUT_SCALER_USAGE = 0x711;
namespace DC_WIN_WINDOWGROUP_SET_INPUT_SCALER_USAGE_ {
  inline constexpr uint32_t INPUT_SCALER_USE422 = 0x4;
  inline constexpr uint32_t INPUT_SCALER_VBYPASS = 0x2;
  inline constexpr uint32_t INPUT_SCALER_HBYPASS = 0x1;
}  // namespace DC_WIN_WINDOWGROUP_SET_INPUT_SCALER_USAGE_
inline constexpr uint32_t DC_WIN_BLEND_LAYER_CONTROL = 0x716;
namespace DC_WIN_BLEND_LAYER_CONTROL_ {
  inline constexpr uint32_t COLOR_KEY_NONE = 0;
  inline constexpr uint32_t COLOR_KEY_SRC = 0x2000000;
  inline constexpr uint32_t COLOR_KEY_DST = 0x4000000;
  inline constexpr uint32_t BLEND_BYPASS = 0x1000000;
  inline constexpr uint32_t K2_SHIFT = 16;
  inline constexpr uint32_t K2_FIELD = 0xff0000u;
  constexpr uint32_t K2(uint32_t v) { return (v & 0xffu) << 16; }
  inline constexpr uint32_t K1_SHIFT = 8;
  inline constexpr uint32_t K1_FIELD = 0xff00u;
  constexpr uint32_t K1(uint32_t v) { return (v & 0xffu) << 8; }
  inline constexpr uint32_t WINDOW_LAYER_DEPTH_SHIFT = 0;
  inline constexpr uint32_t WINDOW_LAYER_DEPTH_FIELD = 0xffu;
  constexpr uint32_t WINDOW_LAYER_DEPTH(uint32_t v) { return (v & 0xffu) << 0; }
}  // namespace DC_WIN_BLEND_LAYER_CONTROL_
inline constexpr uint32_t DC_WIN_BLEND_MATCH_SELECT = 0x717;
namespace DC_WIN_BLEND_MATCH_SELECT_ {
  inline constexpr uint32_t BLEND_FACTOR_DST_ALPHA_ZERO = 0;
  inline constexpr uint32_t BLEND_FACTOR_DST_ALPHA_ONE = 0x1000;
  inline constexpr uint32_t BLEND_FACTOR_DST_ALPHA_NEG_K1_TIMES_SRC = 0x2000;
  inline constexpr uint32_t BLEND_FACTOR_DST_ALPHA_K2 = 0x3000;
  inline constexpr uint32_t BLEND_FACTOR_SRC_ALPHA_ZERO = 0;
  inline constexpr uint32_t BLEND_FACTOR_SRC_ALPHA_K1 = 0x100;
  inline constexpr uint32_t BLEND_FACTOR_SRC_ALPHA_K2 = 0x200;
  inline constexpr uint32_t BLEND_FACTOR_SRC_ALPHA_NEG_K1_TIMES_DST = 0x300;
  inline constexpr uint32_t BLEND_FACTOR_DST_COLOR_ZERO = 0;
  inline constexpr uint32_t BLEND_FACTOR_DST_COLOR_ONE = 0x10;
  inline constexpr uint32_t BLEND_FACTOR_DST_COLOR_K1 = 0x20;
  inline constexpr uint32_t BLEND_FACTOR_DST_COLOR_K2 = 0x30;
  inline constexpr uint32_t BLEND_FACTOR_DST_COLOR_K1_TIMES_DST = 0x40;
  inline constexpr uint32_t BLEND_FACTOR_DST_COLOR_NEG_K1_TIMES_DST = 0x50;
  inline constexpr uint32_t BLEND_FACTOR_DST_COLOR_NEG_K1_TIMES_SRC = 0x60;
  inline constexpr uint32_t BLEND_FACTOR_DST_COLOR_NEG_K1 = 0x70;
  inline constexpr uint32_t BLEND_FACTOR_SRC_COLOR_ZERO = 0;
  inline constexpr uint32_t BLEND_FACTOR_SRC_COLOR_ONE = 0x1;
  inline constexpr uint32_t BLEND_FACTOR_SRC_COLOR_K1 = 0x2;
  inline constexpr uint32_t BLEND_FACTOR_SRC_COLOR_K1_TIMES_DST = 0x3;
  inline constexpr uint32_t BLEND_FACTOR_SRC_COLOR_NEG_K1_TIMES_DST = 0x4;
  inline constexpr uint32_t BLEND_FACTOR_SRC_COLOR_K1_TIMES_SRC = 0x5;
}  // namespace DC_WIN_BLEND_MATCH_SELECT_
inline constexpr uint32_t DC_WIN_BLEND_NOMATCH_SELECT = 0x718;
inline constexpr uint32_t DC_WIN_PRECOMP_WGRP_PARAMS = 0x724;
namespace DC_WIN_PRECOMP_WGRP_PARAMS_ {
  inline constexpr uint32_t SWAP_UV = 0x1;
}  // namespace DC_WIN_PRECOMP_WGRP_PARAMS_
inline constexpr uint32_t DC_WIN_WINDOW_SET_CONTROL = 0x730;
namespace DC_WIN_WINDOW_SET_CONTROL_ {
  inline constexpr uint32_t CONTROL_CSC_ENABLE = 0x20;
}  // namespace DC_WIN_WINDOW_SET_CONTROL_
inline constexpr uint32_t DC_WINBUF_CROPPED_POINT = 0x806;
namespace DC_WINBUF_CROPPED_POINT_ {
  inline constexpr uint32_t OFFSET_Y_SHIFT = 16;
  inline constexpr uint32_t OFFSET_Y_FIELD = 0xffff0000u;
  constexpr uint32_t OFFSET_Y(uint32_t v) { return (v & 0xffffu) << 16; }
  inline constexpr uint32_t OFFSET_X_SHIFT = 0;
  inline constexpr uint32_t OFFSET_X_FIELD = 0xffffu;
  constexpr uint32_t OFFSET_X(uint32_t v) { return (v & 0xffffu) << 0; }
}  // namespace DC_WINBUF_CROPPED_POINT_
}  // namespace dc_reg

namespace sor_reg {
inline constexpr uint32_t SOR_CTXSW = 0x000;
inline constexpr uint32_t SOR_SUPER_STATE0 = 0x001;
inline constexpr uint32_t SOR_SUPER_STATE1 = 0x002;
namespace SOR_SUPER_STATE1_ {
  inline constexpr uint32_t SOR_SUPER_STATE_ATTACHED = 0x8;
  inline constexpr uint32_t SOR_SUPER_STATE_MODE_NORMAL = 0x4;
  inline constexpr uint32_t SOR_SUPER_STATE_HEAD_MODE_MASK = 0x3;
  inline constexpr uint32_t SOR_SUPER_STATE_HEAD_MODE_AWAKE = 0x2;
  inline constexpr uint32_t SOR_SUPER_STATE_HEAD_MODE_SNOOZE = 0x1;
  inline constexpr uint32_t SOR_SUPER_STATE_HEAD_MODE_SLEEP = 0;
}  // namespace SOR_SUPER_STATE1_
inline constexpr uint32_t SOR_STATE0 = 0x003;
inline constexpr uint32_t SOR_STATE1 = 0x004;
namespace SOR_STATE1_ {
  inline constexpr uint32_t SOR_STATE_ASY_PIXELDEPTH_MASK = 0x1e0000;
  inline constexpr uint32_t SOR_STATE_ASY_PIXELDEPTH_BPP_18_444 = 0x40000;
  inline constexpr uint32_t SOR_STATE_ASY_PIXELDEPTH_BPP_24_444 = 0xa0000;
  inline constexpr uint32_t SOR_STATE_ASY_PIXELDEPTH_BPP_30_444 = 0xc0000;
  inline constexpr uint32_t SOR_STATE_ASY_PIXELDEPTH_BPP_36_444 = 0x100000;
  inline constexpr uint32_t SOR_STATE_ASY_PIXELDEPTH_BPP_48_444 = 0x120000;
  inline constexpr uint32_t SOR_STATE_ASY_VSYNCPOL = 0x2000;
  inline constexpr uint32_t SOR_STATE_ASY_HSYNCPOL = 0x1000;
  inline constexpr uint32_t SOR_STATE_ASY_PROTOCOL_MASK = 0xf00;
  inline constexpr uint32_t SOR_STATE_ASY_PROTOCOL_CUSTOM = 0xf00;
  inline constexpr uint32_t SOR_STATE_ASY_PROTOCOL_DP_A = 0x800;
  inline constexpr uint32_t SOR_STATE_ASY_PROTOCOL_DP_B = 0x900;
  inline constexpr uint32_t SOR_STATE_ASY_PROTOCOL_SINGLE_TMDS_A = 0x100;
  inline constexpr uint32_t SOR_STATE_ASY_PROTOCOL_LVDS = 0;
  inline constexpr uint32_t SOR_STATE_ASY_CRC_MODE_MASK = 0xc0;
  inline constexpr uint32_t SOR_STATE_ASY_CRC_MODE_NON_ACTIVE = 0x80;
  inline constexpr uint32_t SOR_STATE_ASY_CRC_MODE_COMPLETE = 0x40;
  inline constexpr uint32_t SOR_STATE_ASY_CRC_MODE_ACTIVE = 0;
  inline constexpr uint32_t SOR_STATE_ASY_SUBOWNER_MASK = 0x30;
  inline constexpr uint32_t SOR_STATE_ASY_OWNER_MASK = 0xf;
  inline constexpr uint32_t SOR_STATE_ASY_OWNER_SHIFT = 0;
  inline constexpr uint32_t SOR_STATE_ASY_OWNER_FIELD = 0xfu;
  constexpr uint32_t SOR_STATE_ASY_OWNER(uint32_t v) { return (v & 0xfu) << 0; }
}  // namespace SOR_STATE1_
constexpr uint32_t SOR_HEAD_STATE0(uint32_t x) { return 0x005 + 1 * x; }
namespace SOR_HEAD_STATE0_ {
  inline constexpr uint32_t SOR_HEAD_STATE_RANGECOMPRESS_MASK = 0x8;
  inline constexpr uint32_t SOR_HEAD_STATE_DYNRANGE_MASK = 0x4;
  inline constexpr uint32_t SOR_HEAD_STATE_DYNRANGE_VESA = 0;
  inline constexpr uint32_t SOR_HEAD_STATE_DYNRANGE_CEA = 0x4;
  inline constexpr uint32_t SOR_HEAD_STATE_COLORSPACE_MASK = 0x3;
  inline constexpr uint32_t SOR_HEAD_STATE_COLORSPACE_RGB = 0;
}  // namespace SOR_HEAD_STATE0_
constexpr uint32_t SOR_HEAD_STATE1(uint32_t x) { return 0x007 + 1 * x; }
constexpr uint32_t SOR_HEAD_STATE2(uint32_t x) { return 0x009 + 1 * x; }
constexpr uint32_t SOR_HEAD_STATE3(uint32_t x) { return 0x00b + 1 * x; }
constexpr uint32_t SOR_HEAD_STATE4(uint32_t x) { return 0x00d + 1 * x; }
constexpr uint32_t SOR_HEAD_STATE5(uint32_t x) { return 0x00f + 1 * x; }
inline constexpr uint32_t SOR_CRC_CNTRL = 0x011;
namespace SOR_CRC_CNTRL_ {
  inline constexpr uint32_t SOR_CRC_CNTRL_ENABLE = 0x1;
}  // namespace SOR_CRC_CNTRL_
inline constexpr uint32_t SOR_DP_DEBUG_MVID = 0x012;
inline constexpr uint32_t SOR_CLK_CNTRL = 0x013;
namespace SOR_CLK_CNTRL_ {
  inline constexpr uint32_t SOR_CLK_CNTRL_DP_LINK_SPEED_MASK = 0x7c;
  inline constexpr uint32_t SOR_CLK_CNTRL_DP_LINK_SPEED_SHIFT = 2;
  inline constexpr uint32_t SOR_CLK_CNTRL_DP_LINK_SPEED_FIELD = 0x7cu;
  constexpr uint32_t SOR_CLK_CNTRL_DP_LINK_SPEED(uint32_t v) { return (v & 0x1fu) << 2; }
  inline constexpr uint32_t SOR_CLK_CNTRL_DP_LINK_SPEED_G1_62 = 0x18;
  inline constexpr uint32_t SOR_CLK_CNTRL_DP_LINK_SPEED_G2_70 = 0x28;
  inline constexpr uint32_t SOR_CLK_CNTRL_DP_LINK_SPEED_G5_40 = 0x50;
  inline constexpr uint32_t SOR_CLK_CNTRL_DP_CLK_SEL_MASK = 0x3;
  inline constexpr uint32_t SOR_CLK_CNTRL_DP_CLK_SEL_SINGLE_PCLK = 0;
  inline constexpr uint32_t SOR_CLK_CNTRL_DP_CLK_SEL_DIFF_PCLK = 0x1;
  inline constexpr uint32_t SOR_CLK_CNTRL_DP_CLK_SEL_SINGLE_DPCLK = 0x2;
  inline constexpr uint32_t SOR_CLK_CNTRL_DP_CLK_SEL_DIFF_DPCLK = 0x3;
}  // namespace SOR_CLK_CNTRL_
inline constexpr uint32_t SOR_CAP = 0x014;
inline constexpr uint32_t SOR_PWR = 0x015;
namespace SOR_PWR_ {
  inline constexpr uint32_t SOR_PWR_TRIGGER = 0x80000000;
  inline constexpr uint32_t SOR_PWR_MODE_SAFE = 0x10000000;
  inline constexpr uint32_t SOR_PWR_NORMAL_STATE_PU = 0x1;
}  // namespace SOR_PWR_
inline constexpr uint32_t SOR_TEST = 0x016;
namespace SOR_TEST_ {
  inline constexpr uint32_t SOR_TEST_CRC_POST_SERIALIZE = 0x800000;
  inline constexpr uint32_t SOR_TEST_ATTACHED = 0x400;
  inline constexpr uint32_t SOR_TEST_HEAD_MODE_MASK = 0x300;
  inline constexpr uint32_t SOR_TEST_HEAD_MODE_AWAKE = 0x200;
}  // namespace SOR_TEST_
inline constexpr uint32_t SOR_PLL0 = 0x017;
namespace SOR_PLL0_ {
  inline constexpr uint32_t SOR_PLL0_ICHPMP_MASK = 0xf000000;
  inline constexpr uint32_t SOR_PLL0_ICHPMP_SHIFT = 24;
  inline constexpr uint32_t SOR_PLL0_ICHPMP_FIELD = 0xf000000u;
  constexpr uint32_t SOR_PLL0_ICHPMP(uint32_t v) { return (v & 0xfu) << 24; }
  inline constexpr uint32_t SOR_PLL0_FILTER_MASK = 0xf0000;
  inline constexpr uint32_t SOR_PLL0_FILTER_SHIFT = 16;
  inline constexpr uint32_t SOR_PLL0_FILTER_FIELD = 0xf0000u;
  constexpr uint32_t SOR_PLL0_FILTER(uint32_t v) { return (v & 0xfu) << 16; }
  inline constexpr uint32_t SOR_PLL0_VCOCAP_MASK = 0xf00;
  inline constexpr uint32_t SOR_PLL0_VCOCAP_SHIFT = 8;
  inline constexpr uint32_t SOR_PLL0_VCOCAP_FIELD = 0xf00u;
  constexpr uint32_t SOR_PLL0_VCOCAP(uint32_t v) { return (v & 0xfu) << 8; }
  inline constexpr uint32_t SOR_PLL0_VCOCAP_RST = SOR_PLL0_VCOCAP(3);
  inline constexpr uint32_t SOR_PLL0_PLLREG_MASK = 0xc0;
  inline constexpr uint32_t SOR_PLL0_PLLREG_LEVEL_SHIFT = 6;
  inline constexpr uint32_t SOR_PLL0_PLLREG_LEVEL_FIELD = 0xc0u;
  constexpr uint32_t SOR_PLL0_PLLREG_LEVEL(uint32_t v) { return (v & 0x3u) << 6; }
  inline constexpr uint32_t SOR_PLL0_PLLREG_LEVEL_V25 = SOR_PLL0_PLLREG_LEVEL(0);
  inline constexpr uint32_t SOR_PLL0_PLLREG_LEVEL_V15 = SOR_PLL0_PLLREG_LEVEL(1);
  inline constexpr uint32_t SOR_PLL0_PLLREG_LEVEL_V35 = SOR_PLL0_PLLREG_LEVEL(2);
  inline constexpr uint32_t SOR_PLL0_PLLREG_LEVEL_V45 = SOR_PLL0_PLLREG_LEVEL(3);
  inline constexpr uint32_t SOR_PLL0_PULLDOWN = 0x20;
  inline constexpr uint32_t SOR_PLL0_RESISTOR_EXT = 0x10;
  inline constexpr uint32_t SOR_PLL0_VCOPD = 0x4;
  inline constexpr uint32_t SOR_PLL0_PWR = 0x1;
}  // namespace SOR_PLL0_
inline constexpr uint32_t SOR_PLL1 = 0x018;
namespace SOR_PLL1_ {
  inline constexpr uint32_t SOR_PLL1_LOADADJ_MASK = 0xf00000;
  inline constexpr uint32_t SOR_PLL1_LOADADJ_SHIFT = 20;
  inline constexpr uint32_t SOR_PLL1_LOADADJ_FIELD = 0xf00000u;
  constexpr uint32_t SOR_PLL1_LOADADJ(uint32_t v) { return (v & 0xfu) << 20; }
  inline constexpr uint32_t SOR_PLL1_TERM_COMPOUT = 0x8000;
  inline constexpr uint32_t SOR_PLL1_TMDS_TERMADJ_MASK = 0x1e00;
  inline constexpr uint32_t SOR_PLL1_TMDS_TERMADJ_SHIFT = 9;
  inline constexpr uint32_t SOR_PLL1_TMDS_TERMADJ_FIELD = 0x1e00u;
  constexpr uint32_t SOR_PLL1_TMDS_TERMADJ(uint32_t v) { return (v & 0xfu) << 9; }
  inline constexpr uint32_t SOR_PLL1_TMDS_TERM = 0x100;
}  // namespace SOR_PLL1_
inline constexpr uint32_t SOR_PLL2 = 0x019;
namespace SOR_PLL2_ {
  inline constexpr uint32_t SOR_PLL2_LVDS_ENABLE = 0x2000000;
  inline constexpr uint32_t SOR_PLL2_SEQ_PLLCAPPD_ENFORCE = 0x1000000;
  inline constexpr uint32_t SOR_PLL2_PORT_POWERDOWN = 0x800000;
  inline constexpr uint32_t SOR_PLL2_BANDGAP_POWERDOWN = 0x400000;
  inline constexpr uint32_t SOR_PLL2_POWERDOWN_OVERRIDE = 0x40000;
  inline constexpr uint32_t SOR_PLL2_SEQ_PLLCAPPD = 0x20000;
  inline constexpr uint32_t SOR_PLL2_SEQ_PLL_PULLDOWN = 0x10000;
}  // namespace SOR_PLL2_
inline constexpr uint32_t SOR_PLL3 = 0x01a;
namespace SOR_PLL3_ {
  inline constexpr uint32_t SOR_PLL3_BG_TEMP_COEF_MASK = 0xf0000000;
  inline constexpr uint32_t SOR_PLL3_BG_TEMP_COEF_SHIFT = 28;
  inline constexpr uint32_t SOR_PLL3_BG_TEMP_COEF_FIELD = 0xf0000000u;
  constexpr uint32_t SOR_PLL3_BG_TEMP_COEF(uint32_t v) { return (v & 0xfu) << 28; }
  inline constexpr uint32_t SOR_PLL3_BG_VREF_LEVEL_MASK = 0xf000000;
  inline constexpr uint32_t SOR_PLL3_BG_VREF_LEVEL_SHIFT = 24;
  inline constexpr uint32_t SOR_PLL3_BG_VREF_LEVEL_FIELD = 0xf000000u;
  constexpr uint32_t SOR_PLL3_BG_VREF_LEVEL(uint32_t v) { return (v & 0xfu) << 24; }
  inline constexpr uint32_t SOR_PLL3_PLL_VDD_MODE_1V8 = 0;
  inline constexpr uint32_t SOR_PLL3_PLL_VDD_MODE_3V3 = 0x2000;
  inline constexpr uint32_t SOR_PLL3_AVDD10_LEVEL_MASK = 0xf00;
  inline constexpr uint32_t SOR_PLL3_AVDD10_LEVEL_SHIFT = 8;
  inline constexpr uint32_t SOR_PLL3_AVDD10_LEVEL_FIELD = 0xf00u;
  constexpr uint32_t SOR_PLL3_AVDD10_LEVEL(uint32_t v) { return (v & 0xfu) << 8; }
  inline constexpr uint32_t SOR_PLL3_AVDD14_LEVEL_MASK = 0xf0;
  inline constexpr uint32_t SOR_PLL3_AVDD14_LEVEL_SHIFT = 4;
  inline constexpr uint32_t SOR_PLL3_AVDD14_LEVEL_FIELD = 0xf0u;
  constexpr uint32_t SOR_PLL3_AVDD14_LEVEL(uint32_t v) { return (v & 0xfu) << 4; }
}  // namespace SOR_PLL3_
inline constexpr uint32_t SOR_CSTM = 0x01b;
namespace SOR_CSTM_ {
  inline constexpr uint32_t SOR_CSTM_ROTCLK_MASK = 0xf000000;
  inline constexpr uint32_t SOR_CSTM_ROTCLK_SHIFT = 24;
  inline constexpr uint32_t SOR_CSTM_ROTCLK_FIELD = 0xf000000u;
  constexpr uint32_t SOR_CSTM_ROTCLK(uint32_t v) { return (v & 0xfu) << 24; }
  inline constexpr uint32_t SOR_CSTM_LVDS = 0x10000;
  inline constexpr uint32_t SOR_CSTM_LINK_ACT_B = 0x8000;
  inline constexpr uint32_t SOR_CSTM_LINK_ACT_A = 0x4000;
  inline constexpr uint32_t SOR_CSTM_UPPER = 0x800;
}  // namespace SOR_CSTM_
inline constexpr uint32_t SOR_LVDS = 0x01c;
inline constexpr uint32_t SOR_CRCA = 0x01d;
namespace SOR_CRCA_ {
  inline constexpr uint32_t SOR_CRCA_VALID = 0x1;
  inline constexpr uint32_t SOR_CRCA_RESET = 0x1;
}  // namespace SOR_CRCA_
inline constexpr uint32_t SOR_CRCB = 0x01e;
inline constexpr uint32_t SOR_BLANK = 0x01f;
inline constexpr uint32_t SOR_SEQ_CTL = 0x020;
namespace SOR_SEQ_CTL_ {
  inline constexpr uint32_t SOR_SEQ_CTL_PD_PC_ALT_SHIFT = 12;
  inline constexpr uint32_t SOR_SEQ_CTL_PD_PC_ALT_FIELD = 0xf000u;
  constexpr uint32_t SOR_SEQ_CTL_PD_PC_ALT(uint32_t v) { return (v & 0xfu) << 12; }
  inline constexpr uint32_t SOR_SEQ_CTL_PD_PC_SHIFT = 8;
  inline constexpr uint32_t SOR_SEQ_CTL_PD_PC_FIELD = 0xf00u;
  constexpr uint32_t SOR_SEQ_CTL_PD_PC(uint32_t v) { return (v & 0xfu) << 8; }
  inline constexpr uint32_t SOR_SEQ_CTL_PU_PC_ALT_SHIFT = 4;
  inline constexpr uint32_t SOR_SEQ_CTL_PU_PC_ALT_FIELD = 0xf0u;
  constexpr uint32_t SOR_SEQ_CTL_PU_PC_ALT(uint32_t v) { return (v & 0xfu) << 4; }
  inline constexpr uint32_t SOR_SEQ_CTL_PU_PC_SHIFT = 0;
  inline constexpr uint32_t SOR_SEQ_CTL_PU_PC_FIELD = 0xfu;
  constexpr uint32_t SOR_SEQ_CTL_PU_PC(uint32_t v) { return (v & 0xfu) << 0; }
}  // namespace SOR_SEQ_CTL_
inline constexpr uint32_t SOR_LANE_SEQ_CTL = 0x021;
namespace SOR_LANE_SEQ_CTL_ {
  inline constexpr uint32_t SOR_LANE_SEQ_CTL_TRIGGER = 0x80000000;
  inline constexpr uint32_t SOR_LANE_SEQ_CTL_STATE_BUSY = 0x10000000;
  inline constexpr uint32_t SOR_LANE_SEQ_CTL_SEQUENCE_UP = 0;
  inline constexpr uint32_t SOR_LANE_SEQ_CTL_SEQUENCE_DOWN = 0x100000;
  inline constexpr uint32_t SOR_LANE_SEQ_CTL_POWER_STATE_UP = 0;
  inline constexpr uint32_t SOR_LANE_SEQ_CTL_POWER_STATE_DOWN = 0x10000;
  inline constexpr uint32_t SOR_LANE_SEQ_CTL_DELAY_SHIFT = 12;
  inline constexpr uint32_t SOR_LANE_SEQ_CTL_DELAY_FIELD = 0xf000u;
  constexpr uint32_t SOR_LANE_SEQ_CTL_DELAY(uint32_t v) { return (v & 0xfu) << 12; }
}  // namespace SOR_LANE_SEQ_CTL_
constexpr uint32_t SOR_SEQ_INST(uint32_t x) { return 0x022 + 1 * x; }
namespace SOR_SEQ_INST_ {
  inline constexpr uint32_t SOR_SEQ_INST_PLL_PULLDOWN = 0x80000000;
  inline constexpr uint32_t SOR_SEQ_INST_POWERDOWN_MACRO = 0x40000000;
  inline constexpr uint32_t SOR_SEQ_INST_ASSERT_PLL_RESET = 0x20000000;
  inline constexpr uint32_t SOR_SEQ_INST_BLANK_V = 0x10000000;
  inline constexpr uint32_t SOR_SEQ_INST_BLANK_H = 0x8000000;
  inline constexpr uint32_t SOR_SEQ_INST_BLANK_DE = 0x4000000;
  inline constexpr uint32_t SOR_SEQ_INST_BLACK_DATA = 0x2000000;
  inline constexpr uint32_t SOR_SEQ_INST_TRISTATE_IOS = 0x1000000;
  inline constexpr uint32_t SOR_SEQ_INST_DRIVE_PWM_OUT_LO = 0x800000;
  inline constexpr uint32_t SOR_SEQ_INST_PIN_B_LOW = 0;
  inline constexpr uint32_t SOR_SEQ_INST_PIN_B_HIGH = 0x400000;
  inline constexpr uint32_t SOR_SEQ_INST_PIN_A_LOW = 0;
  inline constexpr uint32_t SOR_SEQ_INST_PIN_A_HIGH = 0x200000;
  inline constexpr uint32_t SOR_SEQ_INST_SEQUENCE_UP = 0;
  inline constexpr uint32_t SOR_SEQ_INST_SEQUENCE_DOWN = 0x80000;
  inline constexpr uint32_t SOR_SEQ_INST_LANE_SEQ_STOP = 0;
  inline constexpr uint32_t SOR_SEQ_INST_LANE_SEQ_RUN = 0x40000;
  inline constexpr uint32_t SOR_SEQ_INST_PORT_POWERDOWN = 0x20000;
  inline constexpr uint32_t SOR_SEQ_INST_PLL_POWERDOWN = 0x10000;
  inline constexpr uint32_t SOR_SEQ_INST_HALT = 0x8000;
  inline constexpr uint32_t SOR_SEQ_INST_WAIT_US = 0;
  inline constexpr uint32_t SOR_SEQ_INST_WAIT_MS = 0x1000;
  inline constexpr uint32_t SOR_SEQ_INST_WAIT_VSYNC = 0x2000;
  inline constexpr uint32_t SOR_SEQ_INST_WAIT_SHIFT = 0;
  inline constexpr uint32_t SOR_SEQ_INST_WAIT_FIELD = 0x3ffu;
  constexpr uint32_t SOR_SEQ_INST_WAIT(uint32_t v) { return (v & 0x3ffu) << 0; }
}  // namespace SOR_SEQ_INST_
inline constexpr uint32_t SOR_PWM_DIV = 0x032;
namespace SOR_PWM_DIV_ {
  inline constexpr uint32_t SOR_PWM_DIV_MASK = 0xffffff;
}  // namespace SOR_PWM_DIV_
inline constexpr uint32_t SOR_PWM_CTL = 0x033;
namespace SOR_PWM_CTL_ {
  inline constexpr uint32_t SOR_PWM_CTL_TRIGGER = 0x80000000;
  inline constexpr uint32_t SOR_PWM_CTL_CLK_SEL = 0x40000000;
  inline constexpr uint32_t SOR_PWM_CTL_DUTY_CYCLE_MASK = 0xffffff;
}  // namespace SOR_PWM_CTL_
inline constexpr uint32_t SOR_VCRC_A0 = 0x034;
inline constexpr uint32_t SOR_VCRC_A1 = 0x035;
inline constexpr uint32_t SOR_VCRC_B0 = 0x036;
inline constexpr uint32_t SOR_VCRC_B1 = 0x037;
inline constexpr uint32_t SOR_CCRC_A0 = 0x038;
inline constexpr uint32_t SOR_CCRC_A1 = 0x039;
inline constexpr uint32_t SOR_CCRC_B0 = 0x03a;
inline constexpr uint32_t SOR_CCRC_B1 = 0x03b;
inline constexpr uint32_t SOR_EDATA_A0 = 0x03c;
inline constexpr uint32_t SOR_EDATA_A1 = 0x03d;
inline constexpr uint32_t SOR_EDATA_B0 = 0x03e;
inline constexpr uint32_t SOR_EDATA_B1 = 0x03f;
inline constexpr uint32_t SOR_COUNT_A0 = 0x040;
inline constexpr uint32_t SOR_COUNT_A1 = 0x041;
inline constexpr uint32_t SOR_COUNT_B0 = 0x042;
inline constexpr uint32_t SOR_COUNT_B1 = 0x043;
inline constexpr uint32_t SOR_DEBUG_A0 = 0x044;
inline constexpr uint32_t SOR_DEBUG_A1 = 0x045;
inline constexpr uint32_t SOR_DEBUG_B0 = 0x046;
inline constexpr uint32_t SOR_DEBUG_B1 = 0x047;
inline constexpr uint32_t SOR_TRIG = 0x048;
inline constexpr uint32_t SOR_MSCHECK = 0x049;
inline constexpr uint32_t SOR_XBAR_CTRL = 0x04a;
namespace SOR_XBAR_CTRL_ {
  constexpr uint32_t SOR_XBAR_CTRL_LINK1_XSEL(uint32_t value, uint32_t channel) { return static_cast<uint32_t>(((((value) & 0x7) << ((channel) * 3)) << 17)); }
  constexpr uint32_t SOR_XBAR_CTRL_LINK0_XSEL(uint32_t value, uint32_t channel) { return static_cast<uint32_t>(((((value) & 0x7) << ((channel) * 3)) <<  2)); }
  inline constexpr uint32_t SOR_XBAR_CTRL_LINK_SWAP = 0x2;
  inline constexpr uint32_t SOR_XBAR_CTRL_BYPASS = 0x1;
}  // namespace SOR_XBAR_CTRL_
inline constexpr uint32_t SOR_XBAR_POL = 0x04b;
inline constexpr uint32_t SOR_DP_LINKCTL0 = 0x04c;
namespace SOR_DP_LINKCTL0_ {
  inline constexpr uint32_t SOR_DP_LINKCTL_LANE_COUNT_MASK = 0x1f0000;
  constexpr uint32_t SOR_DP_LINKCTL_LANE_COUNT(uint32_t x) { return static_cast<uint32_t>((((1 << (x)) - 1) << 16)); }
  inline constexpr uint32_t SOR_DP_LINKCTL_ENHANCED_FRAME = 0x4000;
  inline constexpr uint32_t SOR_DP_LINKCTL_TU_SIZE_MASK = 0x1fc;
  inline constexpr uint32_t SOR_DP_LINKCTL_TU_SIZE_SHIFT = 2;
  inline constexpr uint32_t SOR_DP_LINKCTL_TU_SIZE_FIELD = 0x1fcu;
  constexpr uint32_t SOR_DP_LINKCTL_TU_SIZE(uint32_t v) { return (v & 0x7fu) << 2; }
  inline constexpr uint32_t SOR_DP_LINKCTL_ENABLE = 0x1;
}  // namespace SOR_DP_LINKCTL0_
inline constexpr uint32_t SOR_DP_LINKCTL1 = 0x04d;
inline constexpr uint32_t SOR_LANE_DRIVE_CURRENT0 = 0x04e;
inline constexpr uint32_t SOR_LANE_DRIVE_CURRENT1 = 0x04f;
inline constexpr uint32_t SOR_LANE4_DRIVE_CURRENT0 = 0x050;
inline constexpr uint32_t SOR_LANE4_DRIVE_CURRENT1 = 0x051;
namespace SOR_LANE4_DRIVE_CURRENT1_ {
  inline constexpr uint32_t SOR_LANE_DRIVE_CURRENT_LANE3_SHIFT = 24;
  inline constexpr uint32_t SOR_LANE_DRIVE_CURRENT_LANE3_FIELD = 0xff000000u;
  constexpr uint32_t SOR_LANE_DRIVE_CURRENT_LANE3(uint32_t v) { return (v & 0xffu) << 24; }
  inline constexpr uint32_t SOR_LANE_DRIVE_CURRENT_LANE2_SHIFT = 16;
  inline constexpr uint32_t SOR_LANE_DRIVE_CURRENT_LANE2_FIELD = 0xff0000u;
  constexpr uint32_t SOR_LANE_DRIVE_CURRENT_LANE2(uint32_t v) { return (v & 0xffu) << 16; }
  inline constexpr uint32_t SOR_LANE_DRIVE_CURRENT_LANE1_SHIFT = 8;
  inline constexpr uint32_t SOR_LANE_DRIVE_CURRENT_LANE1_FIELD = 0xff00u;
  constexpr uint32_t SOR_LANE_DRIVE_CURRENT_LANE1(uint32_t v) { return (v & 0xffu) << 8; }
  inline constexpr uint32_t SOR_LANE_DRIVE_CURRENT_LANE0_SHIFT = 0;
  inline constexpr uint32_t SOR_LANE_DRIVE_CURRENT_LANE0_FIELD = 0xffu;
  constexpr uint32_t SOR_LANE_DRIVE_CURRENT_LANE0(uint32_t v) { return (v & 0xffu) << 0; }
}  // namespace SOR_LANE4_DRIVE_CURRENT1_
inline constexpr uint32_t SOR_LANE_PREEMPHASIS0 = 0x052;
inline constexpr uint32_t SOR_LANE_PREEMPHASIS1 = 0x053;
inline constexpr uint32_t SOR_LANE4_PREEMPHASIS0 = 0x054;
inline constexpr uint32_t SOR_LANE4_PREEMPHASIS1 = 0x055;
namespace SOR_LANE4_PREEMPHASIS1_ {
  inline constexpr uint32_t SOR_LANE_PREEMPHASIS_LANE3_SHIFT = 24;
  inline constexpr uint32_t SOR_LANE_PREEMPHASIS_LANE3_FIELD = 0xff000000u;
  constexpr uint32_t SOR_LANE_PREEMPHASIS_LANE3(uint32_t v) { return (v & 0xffu) << 24; }
  inline constexpr uint32_t SOR_LANE_PREEMPHASIS_LANE2_SHIFT = 16;
  inline constexpr uint32_t SOR_LANE_PREEMPHASIS_LANE2_FIELD = 0xff0000u;
  constexpr uint32_t SOR_LANE_PREEMPHASIS_LANE2(uint32_t v) { return (v & 0xffu) << 16; }
  inline constexpr uint32_t SOR_LANE_PREEMPHASIS_LANE1_SHIFT = 8;
  inline constexpr uint32_t SOR_LANE_PREEMPHASIS_LANE1_FIELD = 0xff00u;
  constexpr uint32_t SOR_LANE_PREEMPHASIS_LANE1(uint32_t v) { return (v & 0xffu) << 8; }
  inline constexpr uint32_t SOR_LANE_PREEMPHASIS_LANE0_SHIFT = 0;
  inline constexpr uint32_t SOR_LANE_PREEMPHASIS_LANE0_FIELD = 0xffu;
  constexpr uint32_t SOR_LANE_PREEMPHASIS_LANE0(uint32_t v) { return (v & 0xffu) << 0; }
}  // namespace SOR_LANE4_PREEMPHASIS1_
inline constexpr uint32_t SOR_LANE_POSTCURSOR0 = 0x056;
inline constexpr uint32_t SOR_LANE_POSTCURSOR1 = 0x057;
namespace SOR_LANE_POSTCURSOR1_ {
  inline constexpr uint32_t SOR_LANE_POSTCURSOR_LANE3_SHIFT = 24;
  inline constexpr uint32_t SOR_LANE_POSTCURSOR_LANE3_FIELD = 0xff000000u;
  constexpr uint32_t SOR_LANE_POSTCURSOR_LANE3(uint32_t v) { return (v & 0xffu) << 24; }
  inline constexpr uint32_t SOR_LANE_POSTCURSOR_LANE2_SHIFT = 16;
  inline constexpr uint32_t SOR_LANE_POSTCURSOR_LANE2_FIELD = 0xff0000u;
  constexpr uint32_t SOR_LANE_POSTCURSOR_LANE2(uint32_t v) { return (v & 0xffu) << 16; }
  inline constexpr uint32_t SOR_LANE_POSTCURSOR_LANE1_SHIFT = 8;
  inline constexpr uint32_t SOR_LANE_POSTCURSOR_LANE1_FIELD = 0xff00u;
  constexpr uint32_t SOR_LANE_POSTCURSOR_LANE1(uint32_t v) { return (v & 0xffu) << 8; }
  inline constexpr uint32_t SOR_LANE_POSTCURSOR_LANE0_SHIFT = 0;
  inline constexpr uint32_t SOR_LANE_POSTCURSOR_LANE0_FIELD = 0xffu;
  constexpr uint32_t SOR_LANE_POSTCURSOR_LANE0(uint32_t v) { return (v & 0xffu) << 0; }
}  // namespace SOR_LANE_POSTCURSOR1_
inline constexpr uint32_t SOR_DP_CONFIG0 = 0x058;
namespace SOR_DP_CONFIG0_ {
  inline constexpr uint32_t SOR_DP_CONFIG_DISPARITY_NEGATIVE = 0x80000000;
  inline constexpr uint32_t SOR_DP_CONFIG_ACTIVE_SYM_ENABLE = 0x4000000;
  inline constexpr uint32_t SOR_DP_CONFIG_ACTIVE_SYM_POLARITY = 0x1000000;
  inline constexpr uint32_t SOR_DP_CONFIG_ACTIVE_SYM_FRAC_MASK = 0xf0000;
  inline constexpr uint32_t SOR_DP_CONFIG_ACTIVE_SYM_FRAC_SHIFT = 16;
  inline constexpr uint32_t SOR_DP_CONFIG_ACTIVE_SYM_FRAC_FIELD = 0xf0000u;
  constexpr uint32_t SOR_DP_CONFIG_ACTIVE_SYM_FRAC(uint32_t v) { return (v & 0xfu) << 16; }
  inline constexpr uint32_t SOR_DP_CONFIG_ACTIVE_SYM_COUNT_MASK = 0x7f00;
  inline constexpr uint32_t SOR_DP_CONFIG_ACTIVE_SYM_COUNT_SHIFT = 8;
  inline constexpr uint32_t SOR_DP_CONFIG_ACTIVE_SYM_COUNT_FIELD = 0x7f00u;
  constexpr uint32_t SOR_DP_CONFIG_ACTIVE_SYM_COUNT(uint32_t v) { return (v & 0x7fu) << 8; }
  inline constexpr uint32_t SOR_DP_CONFIG_WATERMARK_MASK = 0x3f;
  inline constexpr uint32_t SOR_DP_CONFIG_WATERMARK_SHIFT = 0;
  inline constexpr uint32_t SOR_DP_CONFIG_WATERMARK_FIELD = 0x3fu;
  constexpr uint32_t SOR_DP_CONFIG_WATERMARK(uint32_t v) { return (v & 0x3fu) << 0; }
}  // namespace SOR_DP_CONFIG0_
inline constexpr uint32_t SOR_DP_CONFIG1 = 0x059;
inline constexpr uint32_t SOR_DP_MN0 = 0x05a;
inline constexpr uint32_t SOR_DP_MN1 = 0x05b;
inline constexpr uint32_t SOR_DP_PADCTL0 = 0x05c;
namespace SOR_DP_PADCTL0_ {
  inline constexpr uint32_t SOR_DP_PADCTL_PAD_CAL_PD = 0x800000;
  inline constexpr uint32_t SOR_DP_PADCTL_TX_PU_ENABLE = 0x400000;
  inline constexpr uint32_t SOR_DP_PADCTL_TX_PU_MASK = 0xff00;
  inline constexpr uint32_t SOR_DP_PADCTL_TX_PU_SHIFT = 8;
  inline constexpr uint32_t SOR_DP_PADCTL_TX_PU_FIELD = 0xff00u;
  constexpr uint32_t SOR_DP_PADCTL_TX_PU(uint32_t v) { return (v & 0xffu) << 8; }
  inline constexpr uint32_t SOR_DP_PADCTL_CM_TXD_3 = 0x80;
  inline constexpr uint32_t SOR_DP_PADCTL_CM_TXD_2 = 0x40;
  inline constexpr uint32_t SOR_DP_PADCTL_CM_TXD_1 = 0x20;
  inline constexpr uint32_t SOR_DP_PADCTL_CM_TXD_0 = 0x10;
  constexpr uint32_t SOR_DP_PADCTL_CM_TXD(uint32_t x) { return static_cast<uint32_t>((1 << (4 + (x)))); }
  inline constexpr uint32_t SOR_DP_PADCTL_PD_TXD_3 = 0x8;
  inline constexpr uint32_t SOR_DP_PADCTL_PD_TXD_0 = 0x4;
  inline constexpr uint32_t SOR_DP_PADCTL_PD_TXD_1 = 0x2;
  inline constexpr uint32_t SOR_DP_PADCTL_PD_TXD_2 = 0x1;
  constexpr uint32_t SOR_DP_PADCTL_PD_TXD(uint32_t x) { return static_cast<uint32_t>((1 << (0 + (x)))); }
}  // namespace SOR_DP_PADCTL0_
inline constexpr uint32_t SOR_DP_PADCTL1 = 0x05d;
inline constexpr uint32_t SOR_DP_DEBUG0 = 0x05e;
inline constexpr uint32_t SOR_DP_DEBUG1 = 0x05f;
inline constexpr uint32_t SOR_DP_SPARE0 = 0x060;
namespace SOR_DP_SPARE0_ {
  inline constexpr uint32_t SOR_DP_SPARE_DISP_VIDEO_PREAMBLE = 0x8;
  inline constexpr uint32_t SOR_DP_SPARE_MACRO_SOR_CLK = 0x4;
  inline constexpr uint32_t SOR_DP_SPARE_PANEL_INTERNAL = 0x2;
  inline constexpr uint32_t SOR_DP_SPARE_SEQ_ENABLE = 0x1;
}  // namespace SOR_DP_SPARE0_
inline constexpr uint32_t SOR_DP_SPARE1 = 0x061;
inline constexpr uint32_t SOR_DP_AUDIO_CTRL = 0x062;
inline constexpr uint32_t SOR_DP_AUDIO_HBLANK_SYMBOLS = 0x063;
namespace SOR_DP_AUDIO_HBLANK_SYMBOLS_ {
  inline constexpr uint32_t SOR_DP_AUDIO_HBLANK_SYMBOLS_MASK = 0x1ffff;
}  // namespace SOR_DP_AUDIO_HBLANK_SYMBOLS_
inline constexpr uint32_t SOR_DP_AUDIO_VBLANK_SYMBOLS = 0x064;
namespace SOR_DP_AUDIO_VBLANK_SYMBOLS_ {
  inline constexpr uint32_t SOR_DP_AUDIO_VBLANK_SYMBOLS_MASK = 0x1fffff;
}  // namespace SOR_DP_AUDIO_VBLANK_SYMBOLS_
inline constexpr uint32_t SOR_DP_GENERIC_INFOFRAME_HEADER = 0x065;
inline constexpr uint32_t SOR_DP_GENERIC_INFOFRAME_SUBPACK0 = 0x066;
inline constexpr uint32_t SOR_DP_GENERIC_INFOFRAME_SUBPACK1 = 0x067;
inline constexpr uint32_t SOR_DP_GENERIC_INFOFRAME_SUBPACK2 = 0x068;
inline constexpr uint32_t SOR_DP_GENERIC_INFOFRAME_SUBPACK3 = 0x069;
inline constexpr uint32_t SOR_DP_GENERIC_INFOFRAME_SUBPACK4 = 0x06a;
inline constexpr uint32_t SOR_DP_GENERIC_INFOFRAME_SUBPACK5 = 0x06b;
inline constexpr uint32_t SOR_DP_GENERIC_INFOFRAME_SUBPACK6 = 0x06c;
inline constexpr uint32_t SOR_DP_TPG = 0x06d;
namespace SOR_DP_TPG_ {
  inline constexpr uint32_t SOR_DP_TPG_CHANNEL_CODING = 0x40;
  inline constexpr uint32_t SOR_DP_TPG_SCRAMBLER_MASK = 0x30;
  inline constexpr uint32_t SOR_DP_TPG_SCRAMBLER_FIBONACCI = 0x20;
  inline constexpr uint32_t SOR_DP_TPG_SCRAMBLER_GALIOS = 0x10;
  inline constexpr uint32_t SOR_DP_TPG_SCRAMBLER_NONE = 0;
  inline constexpr uint32_t SOR_DP_TPG_PATTERN_MASK = 0xf;
  inline constexpr uint32_t SOR_DP_TPG_PATTERN_HBR2 = 0x8;
  inline constexpr uint32_t SOR_DP_TPG_PATTERN_CSTM = 0x7;
  inline constexpr uint32_t SOR_DP_TPG_PATTERN_PRBS7 = 0x6;
  inline constexpr uint32_t SOR_DP_TPG_PATTERN_SBLERRRATE = 0x5;
  inline constexpr uint32_t SOR_DP_TPG_PATTERN_D102 = 0x4;
  inline constexpr uint32_t SOR_DP_TPG_PATTERN_TRAIN3 = 0x3;
  inline constexpr uint32_t SOR_DP_TPG_PATTERN_TRAIN2 = 0x2;
  inline constexpr uint32_t SOR_DP_TPG_PATTERN_TRAIN1 = 0x1;
  inline constexpr uint32_t SOR_DP_TPG_PATTERN_NONE = 0;
}  // namespace SOR_DP_TPG_
inline constexpr uint32_t SOR_DP_TPG_CONFIG = 0x06e;
inline constexpr uint32_t SOR_DP_LQ_CSTM0 = 0x06f;
inline constexpr uint32_t SOR_DP_LQ_CSTM1 = 0x070;
inline constexpr uint32_t SOR_DP_LQ_CSTM2 = 0x071;
inline constexpr uint32_t SOR_DP_PADCTL2 = 0x073;
namespace SOR_DP_PADCTL2_ {
  inline constexpr uint32_t SOR_DP_PADCTL_SPAREPLL_MASK = 0xff000000;
  inline constexpr uint32_t SOR_DP_PADCTL_SPAREPLL_SHIFT = 24;
  inline constexpr uint32_t SOR_DP_PADCTL_SPAREPLL_FIELD = 0xff000000u;
  constexpr uint32_t SOR_DP_PADCTL_SPAREPLL(uint32_t v) { return (v & 0xffu) << 24; }
}  // namespace SOR_DP_PADCTL2_
inline constexpr uint32_t SOR_HDMI_AUDIO_INFOFRAME_CTRL = 0x09a;
inline constexpr uint32_t SOR_HDMI_AUDIO_INFOFRAME_STATUS = 0x09b;
inline constexpr uint32_t SOR_HDMI_AUDIO_INFOFRAME_HEADER = 0x09c;
inline constexpr uint32_t SOR_HDMI_AVI_INFOFRAME_CTRL = 0x09f;
namespace SOR_HDMI_AVI_INFOFRAME_CTRL_ {
  inline constexpr uint32_t INFOFRAME_CTRL_CHECKSUM_ENABLE = 0x200;
  inline constexpr uint32_t INFOFRAME_CTRL_SINGLE = 0x100;
  inline constexpr uint32_t INFOFRAME_CTRL_OTHER = 0x10;
  inline constexpr uint32_t INFOFRAME_CTRL_ENABLE = 0x1;
}  // namespace SOR_HDMI_AVI_INFOFRAME_CTRL_
inline constexpr uint32_t SOR_HDMI_AVI_INFOFRAME_STATUS = 0x0a0;
namespace SOR_HDMI_AVI_INFOFRAME_STATUS_ {
  inline constexpr uint32_t INFOFRAME_STATUS_DONE = 0x1;
}  // namespace SOR_HDMI_AVI_INFOFRAME_STATUS_
inline constexpr uint32_t SOR_HDMI_AVI_INFOFRAME_HEADER = 0x0a1;
namespace SOR_HDMI_AVI_INFOFRAME_HEADER_ {
  inline constexpr uint32_t INFOFRAME_HEADER_LEN_SHIFT = 16;
  inline constexpr uint32_t INFOFRAME_HEADER_LEN_FIELD = 0xff0000u;
  constexpr uint32_t INFOFRAME_HEADER_LEN(uint32_t v) { return (v & 0xffu) << 16; }
  inline constexpr uint32_t INFOFRAME_HEADER_VERSION_SHIFT = 8;
  inline constexpr uint32_t INFOFRAME_HEADER_VERSION_FIELD = 0xff00u;
  constexpr uint32_t INFOFRAME_HEADER_VERSION(uint32_t v) { return (v & 0xffu) << 8; }
  inline constexpr uint32_t INFOFRAME_HEADER_TYPE_SHIFT = 0;
  inline constexpr uint32_t INFOFRAME_HEADER_TYPE_FIELD = 0xffu;
  constexpr uint32_t INFOFRAME_HEADER_TYPE(uint32_t v) { return (v & 0xffu) << 0; }
}  // namespace SOR_HDMI_AVI_INFOFRAME_HEADER_
inline constexpr uint32_t SOR_HDMI_ACR_CTRL = 0x0b1;
inline constexpr uint32_t SOR_HDMI_ACR_0320_SUBPACK_LOW = 0x0b2;
namespace SOR_HDMI_ACR_0320_SUBPACK_LOW_ {
  inline constexpr uint32_t SOR_HDMI_ACR_SUBPACK_LOW_SB1_SHIFT = 24;
  inline constexpr uint32_t SOR_HDMI_ACR_SUBPACK_LOW_SB1_FIELD = 0xff000000u;
  constexpr uint32_t SOR_HDMI_ACR_SUBPACK_LOW_SB1(uint32_t v) { return (v & 0xffu) << 24; }
}  // namespace SOR_HDMI_ACR_0320_SUBPACK_LOW_
inline constexpr uint32_t SOR_HDMI_ACR_0320_SUBPACK_HIGH = 0x0b3;
namespace SOR_HDMI_ACR_0320_SUBPACK_HIGH_ {
  inline constexpr uint32_t SOR_HDMI_ACR_SUBPACK_HIGH_ENABLE = 0x80000000;
}  // namespace SOR_HDMI_ACR_0320_SUBPACK_HIGH_
inline constexpr uint32_t SOR_HDMI_ACR_0441_SUBPACK_LOW = 0x0b4;
inline constexpr uint32_t SOR_HDMI_ACR_0441_SUBPACK_HIGH = 0x0b5;
inline constexpr uint32_t SOR_HDMI_CTRL = 0x0c0;
namespace SOR_HDMI_CTRL_ {
  inline constexpr uint32_t SOR_HDMI_CTRL_ENABLE = 0x40000000;
  inline constexpr uint32_t SOR_HDMI_CTRL_MAX_AC_PACKET_SHIFT = 16;
  inline constexpr uint32_t SOR_HDMI_CTRL_MAX_AC_PACKET_FIELD = 0x1f0000u;
  constexpr uint32_t SOR_HDMI_CTRL_MAX_AC_PACKET(uint32_t v) { return (v & 0x1fu) << 16; }
  inline constexpr uint32_t SOR_HDMI_CTRL_AUDIO_LAYOUT = 0x400;
  inline constexpr uint32_t SOR_HDMI_CTRL_REKEY_SHIFT = 0;
  inline constexpr uint32_t SOR_HDMI_CTRL_REKEY_FIELD = 0x7fu;
  constexpr uint32_t SOR_HDMI_CTRL_REKEY(uint32_t v) { return (v & 0x7fu) << 0; }
}  // namespace SOR_HDMI_CTRL_
inline constexpr uint32_t SOR_HDMI_SPARE = 0x0cb;
namespace SOR_HDMI_SPARE_ {
  inline constexpr uint32_t SOR_HDMI_SPARE_ACR_PRIORITY_HIGH = 0x80000000;
  inline constexpr uint32_t SOR_HDMI_SPARE_CTS_RESET_SHIFT = 16;
  inline constexpr uint32_t SOR_HDMI_SPARE_CTS_RESET_FIELD = 0x70000u;
  constexpr uint32_t SOR_HDMI_SPARE_CTS_RESET(uint32_t v) { return (v & 0x7u) << 16; }
  inline constexpr uint32_t SOR_HDMI_SPARE_HW_CTS_ENABLE = 0x1;
}  // namespace SOR_HDMI_SPARE_
inline constexpr uint32_t SOR_REFCLK = 0x0e6;
namespace SOR_REFCLK_ {
  constexpr uint32_t SOR_REFCLK_DIV_INT(uint32_t x) { return static_cast<uint32_t>(((((x) >> 2) & 0xff) << 8)); }
  inline constexpr uint32_t SOR_REFCLK_DIV_FRAC_SHIFT = 6;
  inline constexpr uint32_t SOR_REFCLK_DIV_FRAC_FIELD = 0xc0u;
  constexpr uint32_t SOR_REFCLK_DIV_FRAC(uint32_t v) { return (v & 0x3u) << 6; }
}  // namespace SOR_REFCLK_
inline constexpr uint32_t SOR_INPUT_CONTROL = 0x0e8;
namespace SOR_INPUT_CONTROL_ {
  inline constexpr uint32_t SOR_INPUT_CONTROL_ARM_VIDEO_RANGE_LIMITED = 0x2;
  inline constexpr uint32_t SOR_INPUT_CONTROL_HDMI_SRC_SELECT_SHIFT = 0;
  inline constexpr uint32_t SOR_INPUT_CONTROL_HDMI_SRC_SELECT_FIELD = 0x1u;
  constexpr uint32_t SOR_INPUT_CONTROL_HDMI_SRC_SELECT(uint32_t v) { return (v & 0x1u) << 0; }
}  // namespace SOR_INPUT_CONTROL_
inline constexpr uint32_t SOR_AUDIO_CNTRL = 0x0fc;
namespace SOR_AUDIO_CNTRL_ {
  inline constexpr uint32_t SOR_AUDIO_CNTRL_INJECT_NULLSMPL = 0x20000000;
  inline constexpr uint32_t SOR_AUDIO_CNTRL_SOURCE_SELECT_SHIFT = 20;
  inline constexpr uint32_t SOR_AUDIO_CNTRL_SOURCE_SELECT_FIELD = 0x300000u;
  constexpr uint32_t SOR_AUDIO_CNTRL_SOURCE_SELECT(uint32_t v) { return (v & 0x3u) << 20; }
  inline constexpr uint32_t SOURCE_SELECT_MASK = 0x3;
  inline constexpr uint32_t SOURCE_SELECT_HDA = 0x2;
  inline constexpr uint32_t SOURCE_SELECT_SPDIF = 0x1;
  inline constexpr uint32_t SOURCE_SELECT_AUTO = 0;
  inline constexpr uint32_t SOR_AUDIO_CNTRL_AFIFO_FLUSH = 0x1000;
}  // namespace SOR_AUDIO_CNTRL_
inline constexpr uint32_t SOR_AUDIO_SPARE = 0x0fe;
namespace SOR_AUDIO_SPARE_ {
  inline constexpr uint32_t SOR_AUDIO_SPARE_HBR_ENABLE = 0x8000000;
}  // namespace SOR_AUDIO_SPARE_
inline constexpr uint32_t SOR_AUDIO_NVAL_0320 = 0x0ff;
inline constexpr uint32_t SOR_AUDIO_NVAL_0441 = 0x100;
inline constexpr uint32_t SOR_AUDIO_NVAL_0882 = 0x101;
inline constexpr uint32_t SOR_AUDIO_NVAL_1764 = 0x102;
inline constexpr uint32_t SOR_AUDIO_NVAL_0480 = 0x103;
inline constexpr uint32_t SOR_AUDIO_NVAL_0960 = 0x104;
inline constexpr uint32_t SOR_AUDIO_NVAL_1920 = 0x105;
inline constexpr uint32_t SOR_AUDIO_HDA_CODEC_SCRATCH0 = 0x10a;
namespace SOR_AUDIO_HDA_CODEC_SCRATCH0_ {
  inline constexpr uint32_t SOR_AUDIO_HDA_CODEC_SCRATCH0_VALID = 0x40000000;
  inline constexpr uint32_t SOR_AUDIO_HDA_CODEC_SCRATCH0_FMT_MASK = 0xffff;
}  // namespace SOR_AUDIO_HDA_CODEC_SCRATCH0_
inline constexpr uint32_t SOR_AUDIO_HDA_ELD_BUFWR = 0x10c;
namespace SOR_AUDIO_HDA_ELD_BUFWR_ {
  inline constexpr uint32_t SOR_AUDIO_HDA_ELD_BUFWR_INDEX_SHIFT = 8;
  inline constexpr uint32_t SOR_AUDIO_HDA_ELD_BUFWR_INDEX_FIELD = 0xff00u;
  constexpr uint32_t SOR_AUDIO_HDA_ELD_BUFWR_INDEX(uint32_t v) { return (v & 0xffu) << 8; }
  inline constexpr uint32_t SOR_AUDIO_HDA_ELD_BUFWR_DATA_SHIFT = 0;
  inline constexpr uint32_t SOR_AUDIO_HDA_ELD_BUFWR_DATA_FIELD = 0xffu;
  constexpr uint32_t SOR_AUDIO_HDA_ELD_BUFWR_DATA(uint32_t v) { return (v & 0xffu) << 0; }
}  // namespace SOR_AUDIO_HDA_ELD_BUFWR_
inline constexpr uint32_t SOR_AUDIO_HDA_PRESENSE = 0x10d;
namespace SOR_AUDIO_HDA_PRESENSE_ {
  inline constexpr uint32_t SOR_AUDIO_HDA_PRESENSE_ELDV = 0x2;
  inline constexpr uint32_t SOR_AUDIO_HDA_PRESENSE_PD = 0x1;
}  // namespace SOR_AUDIO_HDA_PRESENSE_
inline constexpr uint32_t SOR_AUDIO_AVAL_0320 = 0x10f;
inline constexpr uint32_t SOR_AUDIO_AVAL_0441 = 0x110;
inline constexpr uint32_t SOR_AUDIO_AVAL_0882 = 0x111;
inline constexpr uint32_t SOR_AUDIO_AVAL_1764 = 0x112;
inline constexpr uint32_t SOR_AUDIO_AVAL_0480 = 0x113;
inline constexpr uint32_t SOR_AUDIO_AVAL_0960 = 0x114;
inline constexpr uint32_t SOR_AUDIO_AVAL_1920 = 0x115;
inline constexpr uint32_t SOR_INT_STATUS = 0x11c;
namespace SOR_INT_STATUS_ {
  inline constexpr uint32_t SOR_INT_CODEC_CP_REQUEST = 0x4;
  inline constexpr uint32_t SOR_INT_CODEC_SCRATCH1 = 0x2;
  inline constexpr uint32_t SOR_INT_CODEC_SCRATCH0 = 0x1;
}  // namespace SOR_INT_STATUS_
inline constexpr uint32_t SOR_INT_MASK = 0x11d;
inline constexpr uint32_t SOR_INT_ENABLE = 0x11e;
inline constexpr uint32_t SOR_HDMI_VSI_INFOFRAME_CTRL = 0x123;
inline constexpr uint32_t SOR_HDMI_VSI_INFOFRAME_STATUS = 0x124;
inline constexpr uint32_t SOR_HDMI_VSI_INFOFRAME_HEADER = 0x125;
inline constexpr uint32_t SOR_HDMI_AUDIO_N = 0x13c;
namespace SOR_HDMI_AUDIO_N_ {
  inline constexpr uint32_t SOR_HDMI_AUDIO_N_LOOKUP = 0x10000000;
  inline constexpr uint32_t SOR_HDMI_AUDIO_N_RESET = 0x100000;
}  // namespace SOR_HDMI_AUDIO_N_
inline constexpr uint32_t SOR_HDMI2_CTRL = 0x13e;
namespace SOR_HDMI2_CTRL_ {
  inline constexpr uint32_t SOR_HDMI2_CTRL_CLOCK_MODE_DIV_BY_4 = 0x2;
  inline constexpr uint32_t SOR_HDMI2_CTRL_SCRAMBLE = 0x1;
}  // namespace SOR_HDMI2_CTRL_
}  // namespace sor_reg

namespace hdmi_reg {
inline constexpr uint32_t HDMI_CTXSW = 0x000;
inline constexpr uint32_t HDMI_NV_PDISP_SOR_STATE0 = 0x001;
namespace HDMI_NV_PDISP_SOR_STATE0_ {
  inline constexpr uint32_t SOR_STATE_UPDATE = 0x1;
}  // namespace HDMI_NV_PDISP_SOR_STATE0_
inline constexpr uint32_t HDMI_NV_PDISP_SOR_STATE1 = 0x002;
namespace HDMI_NV_PDISP_SOR_STATE1_ {
  inline constexpr uint32_t SOR_STATE_ASY_HEAD_OPMODE_AWAKE = 0x2;
  inline constexpr uint32_t SOR_STATE_ASY_ORMODE_NORMAL = 0x4;
  inline constexpr uint32_t SOR_STATE_ATTACHED = 0x8;
}  // namespace HDMI_NV_PDISP_SOR_STATE1_
inline constexpr uint32_t HDMI_NV_PDISP_SOR_STATE2 = 0x003;
namespace HDMI_NV_PDISP_SOR_STATE2_ {
  inline constexpr uint32_t SOR_STATE_ASY_OWNER_NONE = 0;
  inline constexpr uint32_t SOR_STATE_ASY_OWNER_HEAD0 = 0x1;
  inline constexpr uint32_t SOR_STATE_ASY_SUBOWNER_NONE = 0;
  inline constexpr uint32_t SOR_STATE_ASY_SUBOWNER_SUBHEAD0 = 0x10;
  inline constexpr uint32_t SOR_STATE_ASY_SUBOWNER_SUBHEAD1 = 0x20;
  inline constexpr uint32_t SOR_STATE_ASY_SUBOWNER_BOTH = 0x30;
  inline constexpr uint32_t SOR_STATE_ASY_CRCMODE_ACTIVE = 0;
  inline constexpr uint32_t SOR_STATE_ASY_CRCMODE_COMPLETE = 0x40;
  inline constexpr uint32_t SOR_STATE_ASY_CRCMODE_NON_ACTIVE = 0x80;
  inline constexpr uint32_t SOR_STATE_ASY_PROTOCOL_SINGLE_TMDS_A = 0x100;
  inline constexpr uint32_t SOR_STATE_ASY_PROTOCOL_CUSTOM = 0xf00;
  inline constexpr uint32_t SOR_STATE_ASY_HSYNCPOL_POS = 0;
  inline constexpr uint32_t SOR_STATE_ASY_HSYNCPOL_NEG = 0x1000;
  inline constexpr uint32_t SOR_STATE_ASY_VSYNCPOL_POS = 0;
  inline constexpr uint32_t SOR_STATE_ASY_VSYNCPOL_NEG = 0x2000;
  inline constexpr uint32_t SOR_STATE_ASY_DEPOL_POS = 0;
  inline constexpr uint32_t SOR_STATE_ASY_DEPOL_NEG = 0x4000;
}  // namespace HDMI_NV_PDISP_SOR_STATE2_
inline constexpr uint32_t HDMI_NV_PDISP_RG_HDCP_AN_MSB = 0x004;
inline constexpr uint32_t HDMI_NV_PDISP_RG_HDCP_AN_LSB = 0x005;
inline constexpr uint32_t HDMI_NV_PDISP_RG_HDCP_CN_MSB = 0x006;
inline constexpr uint32_t HDMI_NV_PDISP_RG_HDCP_CN_LSB = 0x007;
inline constexpr uint32_t HDMI_NV_PDISP_RG_HDCP_AKSV_MSB = 0x008;
inline constexpr uint32_t HDMI_NV_PDISP_RG_HDCP_AKSV_LSB = 0x009;
inline constexpr uint32_t HDMI_NV_PDISP_RG_HDCP_BKSV_MSB = 0x00a;
inline constexpr uint32_t HDMI_NV_PDISP_RG_HDCP_BKSV_LSB = 0x00b;
inline constexpr uint32_t HDMI_NV_PDISP_RG_HDCP_CKSV_MSB = 0x00c;
inline constexpr uint32_t HDMI_NV_PDISP_RG_HDCP_CKSV_LSB = 0x00d;
inline constexpr uint32_t HDMI_NV_PDISP_RG_HDCP_DKSV_MSB = 0x00e;
inline constexpr uint32_t HDMI_NV_PDISP_RG_HDCP_DKSV_LSB = 0x00f;
inline constexpr uint32_t HDMI_NV_PDISP_RG_HDCP_CTRL = 0x010;
inline constexpr uint32_t HDMI_NV_PDISP_RG_HDCP_CMODE = 0x011;
inline constexpr uint32_t HDMI_NV_PDISP_RG_HDCP_MPRIME_MSB = 0x012;
inline constexpr uint32_t HDMI_NV_PDISP_RG_HDCP_MPRIME_LSB = 0x013;
inline constexpr uint32_t HDMI_NV_PDISP_RG_HDCP_SPRIME_MSB = 0x014;
inline constexpr uint32_t HDMI_NV_PDISP_RG_HDCP_SPRIME_LSB2 = 0x015;
inline constexpr uint32_t HDMI_NV_PDISP_RG_HDCP_SPRIME_LSB1 = 0x016;
inline constexpr uint32_t HDMI_NV_PDISP_RG_HDCP_RI = 0x017;
inline constexpr uint32_t HDMI_NV_PDISP_RG_HDCP_CS_MSB = 0x018;
inline constexpr uint32_t HDMI_NV_PDISP_RG_HDCP_CS_LSB = 0x019;
inline constexpr uint32_t HDMI_NV_PDISP_HDMI_AUDIO_EMU0 = 0x01a;
inline constexpr uint32_t HDMI_NV_PDISP_HDMI_AUDIO_EMU_RDATA0 = 0x01b;
inline constexpr uint32_t HDMI_NV_PDISP_HDMI_AUDIO_EMU1 = 0x01c;
inline constexpr uint32_t HDMI_NV_PDISP_HDMI_AUDIO_EMU2 = 0x01d;
inline constexpr uint32_t HDMI_NV_PDISP_HDMI_AUDIO_INFOFRAME_CTRL = 0x01e;
inline constexpr uint32_t HDMI_NV_PDISP_HDMI_AUDIO_INFOFRAME_STATUS = 0x01f;
inline constexpr uint32_t HDMI_NV_PDISP_HDMI_AUDIO_INFOFRAME_HEADER = 0x020;
inline constexpr uint32_t HDMI_NV_PDISP_HDMI_AUDIO_INFOFRAME_SUBPACK0_LOW = 0x021;
inline constexpr uint32_t HDMI_NV_PDISP_HDMI_AUDIO_INFOFRAME_SUBPACK0_HIGH = 0x022;
inline constexpr uint32_t HDMI_NV_PDISP_HDMI_AVI_INFOFRAME_CTRL = 0x023;
inline constexpr uint32_t HDMI_NV_PDISP_HDMI_AVI_INFOFRAME_STATUS = 0x024;
inline constexpr uint32_t HDMI_NV_PDISP_HDMI_AVI_INFOFRAME_HEADER = 0x025;
inline constexpr uint32_t HDMI_NV_PDISP_HDMI_AVI_INFOFRAME_SUBPACK0_LOW = 0x026;
inline constexpr uint32_t HDMI_NV_PDISP_HDMI_AVI_INFOFRAME_SUBPACK0_HIGH = 0x027;
inline constexpr uint32_t HDMI_NV_PDISP_HDMI_AVI_INFOFRAME_SUBPACK1_LOW = 0x028;
inline constexpr uint32_t HDMI_NV_PDISP_HDMI_AVI_INFOFRAME_SUBPACK1_HIGH = 0x029;
namespace HDMI_NV_PDISP_HDMI_AVI_INFOFRAME_SUBPACK1_HIGH_ {
  inline constexpr uint32_t INFOFRAME_CTRL_ENABLE = 0x1;
  inline constexpr uint32_t INFOFRAME_HEADER_TYPE_SHIFT = 0;
  inline constexpr uint32_t INFOFRAME_HEADER_TYPE_FIELD = 0xffu;
  constexpr uint32_t INFOFRAME_HEADER_TYPE(uint32_t v) { return (v & 0xffu) << 0; }
  inline constexpr uint32_t INFOFRAME_HEADER_VERSION_SHIFT = 8;
  inline constexpr uint32_t INFOFRAME_HEADER_VERSION_FIELD = 0xff00u;
  constexpr uint32_t INFOFRAME_HEADER_VERSION(uint32_t v) { return (v & 0xffu) << 8; }
  inline constexpr uint32_t INFOFRAME_HEADER_LEN_SHIFT = 16;
  inline constexpr uint32_t INFOFRAME_HEADER_LEN_FIELD = 0xf0000u;
  constexpr uint32_t INFOFRAME_HEADER_LEN(uint32_t v) { return (v & 0xfu) << 16; }
}  // namespace HDMI_NV_PDISP_HDMI_AVI_INFOFRAME_SUBPACK1_HIGH_
inline constexpr uint32_t HDMI_NV_PDISP_HDMI_GENERIC_CTRL = 0x02a;
namespace HDMI_NV_PDISP_HDMI_GENERIC_CTRL_ {
  inline constexpr uint32_t GENERIC_CTRL_ENABLE = 0x1;
  inline constexpr uint32_t GENERIC_CTRL_OTHER = 0x10;
  inline constexpr uint32_t GENERIC_CTRL_SINGLE = 0x100;
  inline constexpr uint32_t GENERIC_CTRL_HBLANK = 0x1000;
  inline constexpr uint32_t GENERIC_CTRL_AUDIO = 0x10000;
}  // namespace HDMI_NV_PDISP_HDMI_GENERIC_CTRL_
inline constexpr uint32_t HDMI_NV_PDISP_HDMI_GENERIC_STATUS = 0x02b;
inline constexpr uint32_t HDMI_NV_PDISP_HDMI_GENERIC_HEADER = 0x02c;
inline constexpr uint32_t HDMI_NV_PDISP_HDMI_GENERIC_SUBPACK0_LOW = 0x02d;
inline constexpr uint32_t HDMI_NV_PDISP_HDMI_GENERIC_SUBPACK0_HIGH = 0x02e;
inline constexpr uint32_t HDMI_NV_PDISP_HDMI_GENERIC_SUBPACK1_LOW = 0x02f;
inline constexpr uint32_t HDMI_NV_PDISP_HDMI_GENERIC_SUBPACK1_HIGH = 0x030;
inline constexpr uint32_t HDMI_NV_PDISP_HDMI_GENERIC_SUBPACK2_LOW = 0x031;
inline constexpr uint32_t HDMI_NV_PDISP_HDMI_GENERIC_SUBPACK2_HIGH = 0x032;
inline constexpr uint32_t HDMI_NV_PDISP_HDMI_GENERIC_SUBPACK3_LOW = 0x033;
inline constexpr uint32_t HDMI_NV_PDISP_HDMI_GENERIC_SUBPACK3_HIGH = 0x034;
inline constexpr uint32_t HDMI_NV_PDISP_HDMI_ACR_CTRL = 0x035;
inline constexpr uint32_t HDMI_NV_PDISP_HDMI_ACR_0320_SUBPACK_LOW = 0x036;
inline constexpr uint32_t HDMI_NV_PDISP_HDMI_ACR_0320_SUBPACK_HIGH = 0x037;
inline constexpr uint32_t HDMI_NV_PDISP_HDMI_ACR_0441_SUBPACK_LOW = 0x038;
inline constexpr uint32_t HDMI_NV_PDISP_HDMI_ACR_0441_SUBPACK_HIGH = 0x039;
inline constexpr uint32_t HDMI_NV_PDISP_HDMI_ACR_0882_SUBPACK_LOW = 0x03a;
inline constexpr uint32_t HDMI_NV_PDISP_HDMI_ACR_0882_SUBPACK_HIGH = 0x03b;
inline constexpr uint32_t HDMI_NV_PDISP_HDMI_ACR_1764_SUBPACK_LOW = 0x03c;
inline constexpr uint32_t HDMI_NV_PDISP_HDMI_ACR_1764_SUBPACK_HIGH = 0x03d;
inline constexpr uint32_t HDMI_NV_PDISP_HDMI_ACR_0480_SUBPACK_LOW = 0x03e;
inline constexpr uint32_t HDMI_NV_PDISP_HDMI_ACR_0480_SUBPACK_HIGH = 0x03f;
inline constexpr uint32_t HDMI_NV_PDISP_HDMI_ACR_0960_SUBPACK_LOW = 0x040;
inline constexpr uint32_t HDMI_NV_PDISP_HDMI_ACR_0960_SUBPACK_HIGH = 0x041;
inline constexpr uint32_t HDMI_NV_PDISP_HDMI_ACR_1920_SUBPACK_LOW = 0x042;
inline constexpr uint32_t HDMI_NV_PDISP_HDMI_ACR_1920_SUBPACK_HIGH = 0x043;
namespace HDMI_NV_PDISP_HDMI_ACR_1920_SUBPACK_HIGH_ {
  inline constexpr uint32_t ACR_SUBPACK_CTS_SHIFT = 8;
  inline constexpr uint32_t ACR_SUBPACK_CTS_FIELD = 0xffffff00u;
  constexpr uint32_t ACR_SUBPACK_CTS(uint32_t v) { return (v & 0xffffffu) << 8; }
  inline constexpr uint32_t ACR_SUBPACK_N_SHIFT = 0;
  inline constexpr uint32_t ACR_SUBPACK_N_FIELD = 0xffffffu;
  constexpr uint32_t ACR_SUBPACK_N(uint32_t v) { return (v & 0xffffffu) << 0; }
  inline constexpr uint32_t ACR_ENABLE = 0x80000000;
}  // namespace HDMI_NV_PDISP_HDMI_ACR_1920_SUBPACK_HIGH_
inline constexpr uint32_t HDMI_NV_PDISP_HDMI_CTRL = 0x044;
namespace HDMI_NV_PDISP_HDMI_CTRL_ {
  inline constexpr uint32_t HDMI_CTRL_REKEY_SHIFT = 0;
  inline constexpr uint32_t HDMI_CTRL_REKEY_FIELD = 0x7fu;
  constexpr uint32_t HDMI_CTRL_REKEY(uint32_t v) { return (v & 0x7fu) << 0; }
  inline constexpr uint32_t HDMI_CTRL_MAX_AC_PACKET_SHIFT = 16;
  inline constexpr uint32_t HDMI_CTRL_MAX_AC_PACKET_FIELD = 0x1f0000u;
  constexpr uint32_t HDMI_CTRL_MAX_AC_PACKET(uint32_t v) { return (v & 0x1fu) << 16; }
  inline constexpr uint32_t HDMI_CTRL_ENABLE = 0x40000000;
}  // namespace HDMI_NV_PDISP_HDMI_CTRL_
inline constexpr uint32_t HDMI_NV_PDISP_HDMI_VSYNC_KEEPOUT = 0x045;
inline constexpr uint32_t HDMI_NV_PDISP_HDMI_VSYNC_WINDOW = 0x046;
namespace HDMI_NV_PDISP_HDMI_VSYNC_WINDOW_ {
  inline constexpr uint32_t VSYNC_WINDOW_END_SHIFT = 0;
  inline constexpr uint32_t VSYNC_WINDOW_END_FIELD = 0x3ffu;
  constexpr uint32_t VSYNC_WINDOW_END(uint32_t v) { return (v & 0x3ffu) << 0; }
  inline constexpr uint32_t VSYNC_WINDOW_START_SHIFT = 16;
  inline constexpr uint32_t VSYNC_WINDOW_START_FIELD = 0x3ff0000u;
  constexpr uint32_t VSYNC_WINDOW_START(uint32_t v) { return (v & 0x3ffu) << 16; }
  inline constexpr uint32_t VSYNC_WINDOW_ENABLE = 0x80000000;
}  // namespace HDMI_NV_PDISP_HDMI_VSYNC_WINDOW_
inline constexpr uint32_t HDMI_NV_PDISP_HDMI_GCP_CTRL = 0x047;
inline constexpr uint32_t HDMI_NV_PDISP_HDMI_GCP_STATUS = 0x048;
inline constexpr uint32_t HDMI_NV_PDISP_HDMI_GCP_SUBPACK = 0x049;
inline constexpr uint32_t HDMI_NV_PDISP_HDMI_CHANNEL_STATUS1 = 0x04a;
inline constexpr uint32_t HDMI_NV_PDISP_HDMI_CHANNEL_STATUS2 = 0x04b;
inline constexpr uint32_t HDMI_NV_PDISP_HDMI_EMU0 = 0x04c;
inline constexpr uint32_t HDMI_NV_PDISP_HDMI_EMU1 = 0x04d;
inline constexpr uint32_t HDMI_NV_PDISP_HDMI_EMU1_RDATA = 0x04e;
inline constexpr uint32_t HDMI_NV_PDISP_HDMI_SPARE = 0x04f;
namespace HDMI_NV_PDISP_HDMI_SPARE_ {
  inline constexpr uint32_t SPARE_HW_CTS = 0x1;
  inline constexpr uint32_t SPARE_FORCE_SW_CTS = 0x2;
  inline constexpr uint32_t SPARE_CTS_RESET_VAL_SHIFT = 16;
  inline constexpr uint32_t SPARE_CTS_RESET_VAL_FIELD = 0x70000u;
  constexpr uint32_t SPARE_CTS_RESET_VAL(uint32_t v) { return (v & 0x7u) << 16; }
}  // namespace HDMI_NV_PDISP_HDMI_SPARE_
inline constexpr uint32_t HDMI_NV_PDISP_HDMI_SPDIF_CHN_STATUS1 = 0x050;
inline constexpr uint32_t HDMI_NV_PDISP_HDMI_SPDIF_CHN_STATUS2 = 0x051;
inline constexpr uint32_t HDMI_NV_PDISP_HDMI_HDCPRIF_ROM_CTRL = 0x053;
inline constexpr uint32_t HDMI_NV_PDISP_SOR_CAP = 0x054;
inline constexpr uint32_t HDMI_NV_PDISP_SOR_PWR = 0x055;
namespace HDMI_NV_PDISP_SOR_PWR_ {
  inline constexpr uint32_t SOR_PWR_NORMAL_STATE_PD = 0;
  inline constexpr uint32_t SOR_PWR_NORMAL_STATE_PU = 0x1;
  inline constexpr uint32_t SOR_PWR_NORMAL_START_NORMAL = 0;
  inline constexpr uint32_t SOR_PWR_NORMAL_START_ALT = 0x2;
  inline constexpr uint32_t SOR_PWR_SAFE_STATE_PD = 0;
  inline constexpr uint32_t SOR_PWR_SAFE_STATE_PU = 0x10000;
  inline constexpr uint32_t SOR_PWR_SETTING_NEW_DONE = 0;
  inline constexpr uint32_t SOR_PWR_SETTING_NEW_PENDING = 0x80000000;
  inline constexpr uint32_t SOR_PWR_SETTING_NEW_TRIGGER = 0x80000000;
}  // namespace HDMI_NV_PDISP_SOR_PWR_
inline constexpr uint32_t HDMI_NV_PDISP_SOR_TEST = 0x056;
inline constexpr uint32_t HDMI_NV_PDISP_SOR_PLL0 = 0x057;
namespace HDMI_NV_PDISP_SOR_PLL0_ {
  inline constexpr uint32_t SOR_PLL_PWR = 0x1;
  inline constexpr uint32_t SOR_PLL_PDBG = 0x2;
  inline constexpr uint32_t SOR_PLL_VCAPD = 0x4;
  inline constexpr uint32_t SOR_PLL_PDPORT = 0x8;
  inline constexpr uint32_t SOR_PLL_RESISTORSEL = 0x10;
  inline constexpr uint32_t SOR_PLL_PULLDOWN = 0x20;
  inline constexpr uint32_t SOR_PLL_VCOCAP_SHIFT = 8;
  inline constexpr uint32_t SOR_PLL_VCOCAP_FIELD = 0xf00u;
  constexpr uint32_t SOR_PLL_VCOCAP(uint32_t v) { return (v & 0xfu) << 8; }
  inline constexpr uint32_t SOR_PLL_BG_V17_S_SHIFT = 12;
  inline constexpr uint32_t SOR_PLL_BG_V17_S_FIELD = 0xf000u;
  constexpr uint32_t SOR_PLL_BG_V17_S(uint32_t v) { return (v & 0xfu) << 12; }
  inline constexpr uint32_t SOR_PLL_FILTER_SHIFT = 16;
  inline constexpr uint32_t SOR_PLL_FILTER_FIELD = 0xf0000u;
  constexpr uint32_t SOR_PLL_FILTER(uint32_t v) { return (v & 0xfu) << 16; }
  inline constexpr uint32_t SOR_PLL_ICHPMP_SHIFT = 24;
  inline constexpr uint32_t SOR_PLL_ICHPMP_FIELD = 0xf000000u;
  constexpr uint32_t SOR_PLL_ICHPMP(uint32_t v) { return (v & 0xfu) << 24; }
  inline constexpr uint32_t SOR_PLL_TX_REG_LOAD_SHIFT = 28;
  inline constexpr uint32_t SOR_PLL_TX_REG_LOAD_FIELD = 0xf0000000u;
  constexpr uint32_t SOR_PLL_TX_REG_LOAD(uint32_t v) { return (v & 0xfu) << 28; }
}  // namespace HDMI_NV_PDISP_SOR_PLL0_
inline constexpr uint32_t HDMI_NV_PDISP_SOR_PLL1 = 0x058;
namespace HDMI_NV_PDISP_SOR_PLL1_ {
  inline constexpr uint32_t SOR_PLL_TMDS_TERM_ENABLE = 0x100;
  inline constexpr uint32_t SOR_PLL_TMDS_TERMADJ_SHIFT = 9;
  inline constexpr uint32_t SOR_PLL_TMDS_TERMADJ_FIELD = 0x1e00u;
  constexpr uint32_t SOR_PLL_TMDS_TERMADJ(uint32_t v) { return (v & 0xfu) << 9; }
  inline constexpr uint32_t SOR_PLL_LOADADJ_SHIFT = 20;
  inline constexpr uint32_t SOR_PLL_LOADADJ_FIELD = 0xf00000u;
  constexpr uint32_t SOR_PLL_LOADADJ(uint32_t v) { return (v & 0xfu) << 20; }
  inline constexpr uint32_t SOR_PLL_PE_EN = 0x10000000;
  inline constexpr uint32_t SOR_PLL_HALF_FULL_PE = 0x20000000;
  inline constexpr uint32_t SOR_PLL_S_D_PIN_PE = 0x40000000;
}  // namespace HDMI_NV_PDISP_SOR_PLL1_
inline constexpr uint32_t HDMI_NV_PDISP_SOR_PLL2 = 0x059;
inline constexpr uint32_t HDMI_NV_PDISP_SOR_CSTM = 0x05a;
namespace HDMI_NV_PDISP_SOR_CSTM_ {
  inline constexpr uint32_t SOR_CSTM_ROTCLK_SHIFT = 24;
  inline constexpr uint32_t SOR_CSTM_ROTCLK_FIELD = 0xf000000u;
  constexpr uint32_t SOR_CSTM_ROTCLK(uint32_t v) { return (v & 0xfu) << 24; }
  inline constexpr uint32_t SOR_CSTM_PLLDIV = 0x200000;
  inline constexpr uint32_t SOR_CSTM_LVDS_ENABLE = 0x10000;
  inline constexpr uint32_t SOR_CSTM_MODE_LVDS = 0;
  inline constexpr uint32_t SOR_CSTM_MODE_TMDS = 0x1000;
  inline constexpr uint32_t SOR_CSTM_MODE_MASK = 0x3000;
}  // namespace HDMI_NV_PDISP_SOR_CSTM_
inline constexpr uint32_t HDMI_NV_PDISP_SOR_LVDS = 0x05b;
inline constexpr uint32_t HDMI_NV_PDISP_SOR_CRCA = 0x05c;
inline constexpr uint32_t HDMI_NV_PDISP_SOR_CRCB = 0x05d;
inline constexpr uint32_t HDMI_NV_PDISP_SOR_BLANK = 0x05e;
inline constexpr uint32_t HDMI_NV_PDISP_SOR_SEQ_CTL = 0x05f;
namespace HDMI_NV_PDISP_SOR_SEQ_CTL_ {
  inline constexpr uint32_t SOR_SEQ_PU_PC_SHIFT = 0;
  inline constexpr uint32_t SOR_SEQ_PU_PC_FIELD = 0xfu;
  constexpr uint32_t SOR_SEQ_PU_PC(uint32_t v) { return (v & 0xfu) << 0; }
  inline constexpr uint32_t SOR_SEQ_PU_PC_ALT_SHIFT = 4;
  inline constexpr uint32_t SOR_SEQ_PU_PC_ALT_FIELD = 0xf0u;
  constexpr uint32_t SOR_SEQ_PU_PC_ALT(uint32_t v) { return (v & 0xfu) << 4; }
  inline constexpr uint32_t SOR_SEQ_PD_PC_SHIFT = 8;
  inline constexpr uint32_t SOR_SEQ_PD_PC_FIELD = 0xf00u;
  constexpr uint32_t SOR_SEQ_PD_PC(uint32_t v) { return (v & 0xfu) << 8; }
  inline constexpr uint32_t SOR_SEQ_PD_PC_ALT_SHIFT = 12;
  inline constexpr uint32_t SOR_SEQ_PD_PC_ALT_FIELD = 0xf000u;
  constexpr uint32_t SOR_SEQ_PD_PC_ALT(uint32_t v) { return (v & 0xfu) << 12; }
  inline constexpr uint32_t SOR_SEQ_PC_SHIFT = 16;
  inline constexpr uint32_t SOR_SEQ_PC_FIELD = 0xf0000u;
  constexpr uint32_t SOR_SEQ_PC(uint32_t v) { return (v & 0xfu) << 16; }
  inline constexpr uint32_t SOR_SEQ_STATUS = 0x10000000;
  inline constexpr uint32_t SOR_SEQ_SWITCH = 0x40000000;
}  // namespace HDMI_NV_PDISP_SOR_SEQ_CTL_
constexpr uint32_t HDMI_NV_PDISP_SOR_SEQ_INST(uint32_t x) { return 0x060 + 1 * x; }
namespace HDMI_NV_PDISP_SOR_SEQ_INST_ {
  inline constexpr uint32_t SOR_SEQ_INST_WAIT_TIME_SHIFT = 0;
  inline constexpr uint32_t SOR_SEQ_INST_WAIT_TIME_FIELD = 0x3ffu;
  constexpr uint32_t SOR_SEQ_INST_WAIT_TIME(uint32_t v) { return (v & 0x3ffu) << 0; }
  inline constexpr uint32_t SOR_SEQ_INST_WAIT_UNITS_VSYNC = 0x2000;
  inline constexpr uint32_t SOR_SEQ_INST_HALT = 0x8000;
  inline constexpr uint32_t SOR_SEQ_INST_PIN_A_LOW = 0;
  inline constexpr uint32_t SOR_SEQ_INST_PIN_A_HIGH = 0x200000;
  inline constexpr uint32_t SOR_SEQ_INST_PIN_B_LOW = 0;
  inline constexpr uint32_t SOR_SEQ_INST_PIN_B_HIGH = 0x400000;
  inline constexpr uint32_t SOR_SEQ_INST_DRIVE_PWM_OUT_LO = 0x800000;
}  // namespace HDMI_NV_PDISP_SOR_SEQ_INST_
inline constexpr uint32_t HDMI_NV_PDISP_SOR_VCRCA0 = 0x072;
inline constexpr uint32_t HDMI_NV_PDISP_SOR_VCRCA1 = 0x073;
inline constexpr uint32_t HDMI_NV_PDISP_SOR_CCRCA0 = 0x074;
inline constexpr uint32_t HDMI_NV_PDISP_SOR_CCRCA1 = 0x075;
inline constexpr uint32_t HDMI_NV_PDISP_SOR_EDATAA0 = 0x076;
inline constexpr uint32_t HDMI_NV_PDISP_SOR_EDATAA1 = 0x077;
inline constexpr uint32_t HDMI_NV_PDISP_SOR_COUNTA0 = 0x078;
inline constexpr uint32_t HDMI_NV_PDISP_SOR_COUNTA1 = 0x079;
inline constexpr uint32_t HDMI_NV_PDISP_SOR_DEBUGA0 = 0x07a;
inline constexpr uint32_t HDMI_NV_PDISP_SOR_DEBUGA1 = 0x07b;
inline constexpr uint32_t HDMI_NV_PDISP_SOR_TRIG = 0x07c;
inline constexpr uint32_t HDMI_NV_PDISP_SOR_MSCHECK = 0x07d;
inline constexpr uint32_t HDMI_NV_PDISP_SOR_LANE_DRIVE_CURRENT = 0x07e;
namespace HDMI_NV_PDISP_SOR_LANE_DRIVE_CURRENT_ {
  inline constexpr uint32_t DRIVE_CURRENT_LANE0_SHIFT = 0;
  inline constexpr uint32_t DRIVE_CURRENT_LANE0_FIELD = 0x3fu;
  constexpr uint32_t DRIVE_CURRENT_LANE0(uint32_t v) { return (v & 0x3fu) << 0; }
  inline constexpr uint32_t DRIVE_CURRENT_LANE1_SHIFT = 8;
  inline constexpr uint32_t DRIVE_CURRENT_LANE1_FIELD = 0x3f00u;
  constexpr uint32_t DRIVE_CURRENT_LANE1(uint32_t v) { return (v & 0x3fu) << 8; }
  inline constexpr uint32_t DRIVE_CURRENT_LANE2_SHIFT = 16;
  inline constexpr uint32_t DRIVE_CURRENT_LANE2_FIELD = 0x3f0000u;
  constexpr uint32_t DRIVE_CURRENT_LANE2(uint32_t v) { return (v & 0x3fu) << 16; }
  inline constexpr uint32_t DRIVE_CURRENT_LANE3_SHIFT = 24;
  inline constexpr uint32_t DRIVE_CURRENT_LANE3_FIELD = 0x3f000000u;
  constexpr uint32_t DRIVE_CURRENT_LANE3(uint32_t v) { return (v & 0x3fu) << 24; }
  inline constexpr uint32_t DRIVE_CURRENT_LANE0_T114_SHIFT = 0;
  inline constexpr uint32_t DRIVE_CURRENT_LANE0_T114_FIELD = 0x7fu;
  constexpr uint32_t DRIVE_CURRENT_LANE0_T114(uint32_t v) { return (v & 0x7fu) << 0; }
  inline constexpr uint32_t DRIVE_CURRENT_LANE1_T114_SHIFT = 8;
  inline constexpr uint32_t DRIVE_CURRENT_LANE1_T114_FIELD = 0x7f00u;
  constexpr uint32_t DRIVE_CURRENT_LANE1_T114(uint32_t v) { return (v & 0x7fu) << 8; }
  inline constexpr uint32_t DRIVE_CURRENT_LANE2_T114_SHIFT = 16;
  inline constexpr uint32_t DRIVE_CURRENT_LANE2_T114_FIELD = 0x7f0000u;
  constexpr uint32_t DRIVE_CURRENT_LANE2_T114(uint32_t v) { return (v & 0x7fu) << 16; }
  inline constexpr uint32_t DRIVE_CURRENT_LANE3_T114_SHIFT = 24;
  inline constexpr uint32_t DRIVE_CURRENT_LANE3_T114_FIELD = 0x7f000000u;
  constexpr uint32_t DRIVE_CURRENT_LANE3_T114(uint32_t v) { return (v & 0x7fu) << 24; }
  inline constexpr uint32_t DRIVE_CURRENT_1_500_mA = 0;
  inline constexpr uint32_t DRIVE_CURRENT_1_875_mA = 0x1;
  inline constexpr uint32_t DRIVE_CURRENT_2_250_mA = 0x2;
  inline constexpr uint32_t DRIVE_CURRENT_2_625_mA = 0x3;
  inline constexpr uint32_t DRIVE_CURRENT_3_000_mA = 0x4;
  inline constexpr uint32_t DRIVE_CURRENT_3_375_mA = 0x5;
  inline constexpr uint32_t DRIVE_CURRENT_3_750_mA = 0x6;
  inline constexpr uint32_t DRIVE_CURRENT_4_125_mA = 0x7;
  inline constexpr uint32_t DRIVE_CURRENT_4_500_mA = 0x8;
  inline constexpr uint32_t DRIVE_CURRENT_4_875_mA = 0x9;
  inline constexpr uint32_t DRIVE_CURRENT_5_250_mA = 0xa;
  inline constexpr uint32_t DRIVE_CURRENT_5_625_mA = 0xb;
  inline constexpr uint32_t DRIVE_CURRENT_6_000_mA = 0xc;
  inline constexpr uint32_t DRIVE_CURRENT_6_375_mA = 0xd;
  inline constexpr uint32_t DRIVE_CURRENT_6_750_mA = 0xe;
  inline constexpr uint32_t DRIVE_CURRENT_7_125_mA = 0xf;
  inline constexpr uint32_t DRIVE_CURRENT_7_500_mA = 0x10;
  inline constexpr uint32_t DRIVE_CURRENT_7_875_mA = 0x11;
  inline constexpr uint32_t DRIVE_CURRENT_8_250_mA = 0x12;
  inline constexpr uint32_t DRIVE_CURRENT_8_625_mA = 0x13;
  inline constexpr uint32_t DRIVE_CURRENT_9_000_mA = 0x14;
  inline constexpr uint32_t DRIVE_CURRENT_9_375_mA = 0x15;
  inline constexpr uint32_t DRIVE_CURRENT_9_750_mA = 0x16;
  inline constexpr uint32_t DRIVE_CURRENT_10_125_mA = 0x17;
  inline constexpr uint32_t DRIVE_CURRENT_10_500_mA = 0x18;
  inline constexpr uint32_t DRIVE_CURRENT_10_875_mA = 0x19;
  inline constexpr uint32_t DRIVE_CURRENT_11_250_mA = 0x1a;
  inline constexpr uint32_t DRIVE_CURRENT_11_625_mA = 0x1b;
  inline constexpr uint32_t DRIVE_CURRENT_12_000_mA = 0x1c;
  inline constexpr uint32_t DRIVE_CURRENT_12_375_mA = 0x1d;
  inline constexpr uint32_t DRIVE_CURRENT_12_750_mA = 0x1e;
  inline constexpr uint32_t DRIVE_CURRENT_13_125_mA = 0x1f;
  inline constexpr uint32_t DRIVE_CURRENT_13_500_mA = 0x20;
  inline constexpr uint32_t DRIVE_CURRENT_13_875_mA = 0x21;
  inline constexpr uint32_t DRIVE_CURRENT_14_250_mA = 0x22;
  inline constexpr uint32_t DRIVE_CURRENT_14_625_mA = 0x23;
  inline constexpr uint32_t DRIVE_CURRENT_15_000_mA = 0x24;
  inline constexpr uint32_t DRIVE_CURRENT_15_375_mA = 0x25;
  inline constexpr uint32_t DRIVE_CURRENT_15_750_mA = 0x26;
  inline constexpr uint32_t DRIVE_CURRENT_16_125_mA = 0x27;
  inline constexpr uint32_t DRIVE_CURRENT_16_500_mA = 0x28;
  inline constexpr uint32_t DRIVE_CURRENT_16_875_mA = 0x29;
  inline constexpr uint32_t DRIVE_CURRENT_17_250_mA = 0x2a;
  inline constexpr uint32_t DRIVE_CURRENT_17_625_mA = 0x2b;
  inline constexpr uint32_t DRIVE_CURRENT_18_000_mA = 0x2c;
  inline constexpr uint32_t DRIVE_CURRENT_18_375_mA = 0x2d;
  inline constexpr uint32_t DRIVE_CURRENT_18_750_mA = 0x2e;
  inline constexpr uint32_t DRIVE_CURRENT_19_125_mA = 0x2f;
  inline constexpr uint32_t DRIVE_CURRENT_19_500_mA = 0x30;
  inline constexpr uint32_t DRIVE_CURRENT_19_875_mA = 0x31;
  inline constexpr uint32_t DRIVE_CURRENT_20_250_mA = 0x32;
  inline constexpr uint32_t DRIVE_CURRENT_20_625_mA = 0x33;
  inline constexpr uint32_t DRIVE_CURRENT_21_000_mA = 0x34;
  inline constexpr uint32_t DRIVE_CURRENT_21_375_mA = 0x35;
  inline constexpr uint32_t DRIVE_CURRENT_21_750_mA = 0x36;
  inline constexpr uint32_t DRIVE_CURRENT_22_125_mA = 0x37;
  inline constexpr uint32_t DRIVE_CURRENT_22_500_mA = 0x38;
  inline constexpr uint32_t DRIVE_CURRENT_22_875_mA = 0x39;
  inline constexpr uint32_t DRIVE_CURRENT_23_250_mA = 0x3a;
  inline constexpr uint32_t DRIVE_CURRENT_23_625_mA = 0x3b;
  inline constexpr uint32_t DRIVE_CURRENT_24_000_mA = 0x3c;
  inline constexpr uint32_t DRIVE_CURRENT_24_375_mA = 0x3d;
  inline constexpr uint32_t DRIVE_CURRENT_24_750_mA = 0x3e;
  inline constexpr uint32_t DRIVE_CURRENT_0_000_mA_T114 = 0;
  inline constexpr uint32_t DRIVE_CURRENT_0_400_mA_T114 = 0x1;
  inline constexpr uint32_t DRIVE_CURRENT_0_800_mA_T114 = 0x2;
  inline constexpr uint32_t DRIVE_CURRENT_1_200_mA_T114 = 0x3;
  inline constexpr uint32_t DRIVE_CURRENT_1_600_mA_T114 = 0x4;
  inline constexpr uint32_t DRIVE_CURRENT_2_000_mA_T114 = 0x5;
  inline constexpr uint32_t DRIVE_CURRENT_2_400_mA_T114 = 0x6;
  inline constexpr uint32_t DRIVE_CURRENT_2_800_mA_T114 = 0x7;
  inline constexpr uint32_t DRIVE_CURRENT_3_200_mA_T114 = 0x8;
  inline constexpr uint32_t DRIVE_CURRENT_3_600_mA_T114 = 0x9;
  inline constexpr uint32_t DRIVE_CURRENT_4_000_mA_T114 = 0xa;
  inline constexpr uint32_t DRIVE_CURRENT_4_400_mA_T114 = 0xb;
  inline constexpr uint32_t DRIVE_CURRENT_4_800_mA_T114 = 0xc;
  inline constexpr uint32_t DRIVE_CURRENT_5_200_mA_T114 = 0xd;
  inline constexpr uint32_t DRIVE_CURRENT_5_600_mA_T114 = 0xe;
  inline constexpr uint32_t DRIVE_CURRENT_6_000_mA_T114 = 0xf;
  inline constexpr uint32_t DRIVE_CURRENT_6_400_mA_T114 = 0x10;
  inline constexpr uint32_t DRIVE_CURRENT_6_800_mA_T114 = 0x11;
  inline constexpr uint32_t DRIVE_CURRENT_7_200_mA_T114 = 0x12;
  inline constexpr uint32_t DRIVE_CURRENT_7_600_mA_T114 = 0x13;
  inline constexpr uint32_t DRIVE_CURRENT_8_000_mA_T114 = 0x14;
  inline constexpr uint32_t DRIVE_CURRENT_8_400_mA_T114 = 0x15;
  inline constexpr uint32_t DRIVE_CURRENT_8_800_mA_T114 = 0x16;
  inline constexpr uint32_t DRIVE_CURRENT_9_200_mA_T114 = 0x17;
  inline constexpr uint32_t DRIVE_CURRENT_9_600_mA_T114 = 0x18;
  inline constexpr uint32_t DRIVE_CURRENT_10_000_mA_T114 = 0x19;
  inline constexpr uint32_t DRIVE_CURRENT_10_400_mA_T114 = 0x1a;
  inline constexpr uint32_t DRIVE_CURRENT_10_800_mA_T114 = 0x1b;
  inline constexpr uint32_t DRIVE_CURRENT_11_200_mA_T114 = 0x1c;
  inline constexpr uint32_t DRIVE_CURRENT_11_600_mA_T114 = 0x1d;
  inline constexpr uint32_t DRIVE_CURRENT_12_000_mA_T114 = 0x1e;
  inline constexpr uint32_t DRIVE_CURRENT_12_400_mA_T114 = 0x1f;
  inline constexpr uint32_t DRIVE_CURRENT_12_800_mA_T114 = 0x20;
  inline constexpr uint32_t DRIVE_CURRENT_13_200_mA_T114 = 0x21;
  inline constexpr uint32_t DRIVE_CURRENT_13_600_mA_T114 = 0x22;
  inline constexpr uint32_t DRIVE_CURRENT_14_000_mA_T114 = 0x23;
  inline constexpr uint32_t DRIVE_CURRENT_14_400_mA_T114 = 0x24;
  inline constexpr uint32_t DRIVE_CURRENT_14_800_mA_T114 = 0x25;
  inline constexpr uint32_t DRIVE_CURRENT_15_200_mA_T114 = 0x26;
  inline constexpr uint32_t DRIVE_CURRENT_15_600_mA_T114 = 0x27;
  inline constexpr uint32_t DRIVE_CURRENT_16_000_mA_T114 = 0x28;
  inline constexpr uint32_t DRIVE_CURRENT_16_400_mA_T114 = 0x29;
  inline constexpr uint32_t DRIVE_CURRENT_16_800_mA_T114 = 0x2a;
  inline constexpr uint32_t DRIVE_CURRENT_17_200_mA_T114 = 0x2b;
  inline constexpr uint32_t DRIVE_CURRENT_17_600_mA_T114 = 0x2c;
  inline constexpr uint32_t DRIVE_CURRENT_18_000_mA_T114 = 0x2d;
  inline constexpr uint32_t DRIVE_CURRENT_18_400_mA_T114 = 0x2e;
  inline constexpr uint32_t DRIVE_CURRENT_18_800_mA_T114 = 0x2f;
  inline constexpr uint32_t DRIVE_CURRENT_19_200_mA_T114 = 0x30;
  inline constexpr uint32_t DRIVE_CURRENT_19_600_mA_T114 = 0x31;
  inline constexpr uint32_t DRIVE_CURRENT_20_000_mA_T114 = 0x32;
  inline constexpr uint32_t DRIVE_CURRENT_20_400_mA_T114 = 0x33;
  inline constexpr uint32_t DRIVE_CURRENT_20_800_mA_T114 = 0x34;
  inline constexpr uint32_t DRIVE_CURRENT_21_200_mA_T114 = 0x35;
  inline constexpr uint32_t DRIVE_CURRENT_21_600_mA_T114 = 0x36;
  inline constexpr uint32_t DRIVE_CURRENT_22_000_mA_T114 = 0x37;
  inline constexpr uint32_t DRIVE_CURRENT_22_400_mA_T114 = 0x38;
  inline constexpr uint32_t DRIVE_CURRENT_22_800_mA_T114 = 0x39;
  inline constexpr uint32_t DRIVE_CURRENT_23_200_mA_T114 = 0x3a;
  inline constexpr uint32_t DRIVE_CURRENT_23_600_mA_T114 = 0x3b;
  inline constexpr uint32_t DRIVE_CURRENT_24_000_mA_T114 = 0x3c;
  inline constexpr uint32_t DRIVE_CURRENT_24_400_mA_T114 = 0x3d;
  inline constexpr uint32_t DRIVE_CURRENT_24_800_mA_T114 = 0x3e;
  inline constexpr uint32_t DRIVE_CURRENT_25_200_mA_T114 = 0x3f;
  inline constexpr uint32_t DRIVE_CURRENT_25_400_mA_T114 = 0x40;
  inline constexpr uint32_t DRIVE_CURRENT_25_800_mA_T114 = 0x41;
  inline constexpr uint32_t DRIVE_CURRENT_26_200_mA_T114 = 0x42;
  inline constexpr uint32_t DRIVE_CURRENT_26_600_mA_T114 = 0x43;
  inline constexpr uint32_t DRIVE_CURRENT_27_000_mA_T114 = 0x44;
  inline constexpr uint32_t DRIVE_CURRENT_27_400_mA_T114 = 0x45;
  inline constexpr uint32_t DRIVE_CURRENT_27_800_mA_T114 = 0x46;
  inline constexpr uint32_t DRIVE_CURRENT_28_200_mA_T114 = 0x47;
}  // namespace HDMI_NV_PDISP_SOR_LANE_DRIVE_CURRENT_
inline constexpr uint32_t HDMI_NV_PDISP_AUDIO_DEBUG0 = 0x07f;
inline constexpr uint32_t HDMI_NV_PDISP_AUDIO_DEBUG1 = 0x080;
inline constexpr uint32_t HDMI_NV_PDISP_AUDIO_DEBUG2 = 0x081;
constexpr uint32_t HDMI_NV_PDISP_AUDIO_FS(uint32_t x) { return 0x082 + 1 * x; }
namespace HDMI_NV_PDISP_AUDIO_FS_ {
  inline constexpr uint32_t AUDIO_FS_LOW_SHIFT = 0;
  inline constexpr uint32_t AUDIO_FS_LOW_FIELD = 0xfffu;
  constexpr uint32_t AUDIO_FS_LOW(uint32_t v) { return (v & 0xfffu) << 0; }
  inline constexpr uint32_t AUDIO_FS_HIGH_SHIFT = 16;
  inline constexpr uint32_t AUDIO_FS_HIGH_FIELD = 0xfff0000u;
  constexpr uint32_t AUDIO_FS_HIGH(uint32_t v) { return (v & 0xfffu) << 16; }
}  // namespace HDMI_NV_PDISP_AUDIO_FS_
inline constexpr uint32_t HDMI_NV_PDISP_AUDIO_PULSE_WIDTH = 0x089;
inline constexpr uint32_t HDMI_NV_PDISP_AUDIO_THRESHOLD = 0x08a;
inline constexpr uint32_t HDMI_NV_PDISP_AUDIO_CNTRL0 = 0x08b;
namespace HDMI_NV_PDISP_AUDIO_CNTRL0_ {
  inline constexpr uint32_t AUDIO_CNTRL0_ERROR_TOLERANCE_SHIFT = 0;
  inline constexpr uint32_t AUDIO_CNTRL0_ERROR_TOLERANCE_FIELD = 0xffu;
  constexpr uint32_t AUDIO_CNTRL0_ERROR_TOLERANCE(uint32_t v) { return (v & 0xffu) << 0; }
  inline constexpr uint32_t AUDIO_CNTRL0_SOURCE_SELECT_AUTO = 0;
  inline constexpr uint32_t AUDIO_CNTRL0_SOURCE_SELECT_SPDIF = 0x100000;
  inline constexpr uint32_t AUDIO_CNTRL0_SOURCE_SELECT_HDAL = 0x200000;
  inline constexpr uint32_t AUDIO_CNTRL0_FRAMES_PER_BLOCK_SHIFT = 24;
  inline constexpr uint32_t AUDIO_CNTRL0_FRAMES_PER_BLOCK_FIELD = 0xff000000u;
  constexpr uint32_t AUDIO_CNTRL0_FRAMES_PER_BLOCK(uint32_t v) { return (v & 0xffu) << 24; }
}  // namespace HDMI_NV_PDISP_AUDIO_CNTRL0_
inline constexpr uint32_t HDMI_NV_PDISP_AUDIO_N = 0x08c;
namespace HDMI_NV_PDISP_AUDIO_N_ {
  inline constexpr uint32_t AUDIO_N_VALUE_SHIFT = 0;
  inline constexpr uint32_t AUDIO_N_VALUE_FIELD = 0xfffffu;
  constexpr uint32_t AUDIO_N_VALUE(uint32_t v) { return (v & 0xfffffu) << 0; }
  inline constexpr uint32_t AUDIO_N_RESETF = 0x100000;
  inline constexpr uint32_t AUDIO_N_GENERATE_NORMAL = 0;
  inline constexpr uint32_t AUDIO_N_GENERATE_ALTERNATE = 0x1000000;
}  // namespace HDMI_NV_PDISP_AUDIO_N_
inline constexpr uint32_t HDMI_NV_PDISP_HDCPRIF_ROM_TIMING = 0x094;
inline constexpr uint32_t HDMI_NV_PDISP_SOR_REFCLK = 0x095;
namespace HDMI_NV_PDISP_SOR_REFCLK_ {
  inline constexpr uint32_t SOR_REFCLK_DIV_INT_SHIFT = 8;
  inline constexpr uint32_t SOR_REFCLK_DIV_INT_FIELD = 0xff00u;
  constexpr uint32_t SOR_REFCLK_DIV_INT(uint32_t v) { return (v & 0xffu) << 8; }
  inline constexpr uint32_t SOR_REFCLK_DIV_FRAC_SHIFT = 6;
  inline constexpr uint32_t SOR_REFCLK_DIV_FRAC_FIELD = 0xc0u;
  constexpr uint32_t SOR_REFCLK_DIV_FRAC(uint32_t v) { return (v & 0x3u) << 6; }
}  // namespace HDMI_NV_PDISP_SOR_REFCLK_
inline constexpr uint32_t HDMI_NV_PDISP_CRC_CONTROL = 0x096;
inline constexpr uint32_t HDMI_NV_PDISP_INPUT_CONTROL = 0x097;
namespace HDMI_NV_PDISP_INPUT_CONTROL_ {
  inline constexpr uint32_t HDMI_SRC_DISPLAYA = 0;
  inline constexpr uint32_t HDMI_SRC_DISPLAYB = 0x1;
  inline constexpr uint32_t ARM_VIDEO_RANGE_FULL = 0;
  inline constexpr uint32_t ARM_VIDEO_RANGE_LIMITED = 0x2;
}  // namespace HDMI_NV_PDISP_INPUT_CONTROL_
inline constexpr uint32_t HDMI_NV_PDISP_SCRATCH = 0x098;
inline constexpr uint32_t HDMI_NV_PDISP_PE_CURRENT = 0x099;
namespace HDMI_NV_PDISP_PE_CURRENT_ {
  inline constexpr uint32_t PE_CURRENT0_SHIFT = 0;
  inline constexpr uint32_t PE_CURRENT0_FIELD = 0xfu;
  constexpr uint32_t PE_CURRENT0(uint32_t v) { return (v & 0xfu) << 0; }
  inline constexpr uint32_t PE_CURRENT1_SHIFT = 8;
  inline constexpr uint32_t PE_CURRENT1_FIELD = 0xf00u;
  constexpr uint32_t PE_CURRENT1(uint32_t v) { return (v & 0xfu) << 8; }
  inline constexpr uint32_t PE_CURRENT2_SHIFT = 16;
  inline constexpr uint32_t PE_CURRENT2_FIELD = 0xf0000u;
  constexpr uint32_t PE_CURRENT2(uint32_t v) { return (v & 0xfu) << 16; }
  inline constexpr uint32_t PE_CURRENT3_SHIFT = 24;
  inline constexpr uint32_t PE_CURRENT3_FIELD = 0xf000000u;
  constexpr uint32_t PE_CURRENT3(uint32_t v) { return (v & 0xfu) << 24; }
  inline constexpr uint32_t PE_CURRENT_0_0_mA = 0;
  inline constexpr uint32_t PE_CURRENT_0_5_mA = 0x1;
  inline constexpr uint32_t PE_CURRENT_1_0_mA = 0x2;
  inline constexpr uint32_t PE_CURRENT_1_5_mA = 0x3;
  inline constexpr uint32_t PE_CURRENT_2_0_mA = 0x4;
  inline constexpr uint32_t PE_CURRENT_2_5_mA = 0x5;
  inline constexpr uint32_t PE_CURRENT_3_0_mA = 0x6;
  inline constexpr uint32_t PE_CURRENT_3_5_mA = 0x7;
  inline constexpr uint32_t PE_CURRENT_4_0_mA = 0x8;
  inline constexpr uint32_t PE_CURRENT_4_5_mA = 0x9;
  inline constexpr uint32_t PE_CURRENT_5_0_mA = 0xa;
  inline constexpr uint32_t PE_CURRENT_5_5_mA = 0xb;
  inline constexpr uint32_t PE_CURRENT_6_0_mA = 0xc;
  inline constexpr uint32_t PE_CURRENT_6_5_mA = 0xd;
  inline constexpr uint32_t PE_CURRENT_7_0_mA = 0xe;
  inline constexpr uint32_t PE_CURRENT_7_5_mA = 0xf;
  inline constexpr uint32_t PE_CURRENT_0_mA_T114 = 0;
  inline constexpr uint32_t PE_CURRENT_1_mA_T114 = 0x1;
  inline constexpr uint32_t PE_CURRENT_2_mA_T114 = 0x2;
  inline constexpr uint32_t PE_CURRENT_3_mA_T114 = 0x3;
  inline constexpr uint32_t PE_CURRENT_4_mA_T114 = 0x4;
  inline constexpr uint32_t PE_CURRENT_5_mA_T114 = 0x5;
  inline constexpr uint32_t PE_CURRENT_6_mA_T114 = 0x6;
  inline constexpr uint32_t PE_CURRENT_7_mA_T114 = 0x7;
  inline constexpr uint32_t PE_CURRENT_8_mA_T114 = 0x8;
  inline constexpr uint32_t PE_CURRENT_9_mA_T114 = 0x9;
  inline constexpr uint32_t PE_CURRENT_10_mA_T114 = 0xa;
  inline constexpr uint32_t PE_CURRENT_11_mA_T114 = 0xb;
  inline constexpr uint32_t PE_CURRENT_12_mA_T114 = 0xc;
  inline constexpr uint32_t PE_CURRENT_13_mA_T114 = 0xd;
  inline constexpr uint32_t PE_CURRENT_14_mA_T114 = 0xe;
  inline constexpr uint32_t PE_CURRENT_15_mA_T114 = 0xf;
}  // namespace HDMI_NV_PDISP_PE_CURRENT_
inline constexpr uint32_t HDMI_NV_PDISP_KEY_CTRL = 0x09a;
inline constexpr uint32_t HDMI_NV_PDISP_KEY_DEBUG0 = 0x09b;
inline constexpr uint32_t HDMI_NV_PDISP_KEY_DEBUG1 = 0x09c;
inline constexpr uint32_t HDMI_NV_PDISP_KEY_DEBUG2 = 0x09d;
inline constexpr uint32_t HDMI_NV_PDISP_KEY_HDCP_KEY_0 = 0x09e;
inline constexpr uint32_t HDMI_NV_PDISP_KEY_HDCP_KEY_1 = 0x09f;
inline constexpr uint32_t HDMI_NV_PDISP_KEY_HDCP_KEY_2 = 0x0a0;
inline constexpr uint32_t HDMI_NV_PDISP_KEY_HDCP_KEY_3 = 0x0a1;
inline constexpr uint32_t HDMI_NV_PDISP_KEY_HDCP_KEY_TRIG = 0x0a2;
inline constexpr uint32_t HDMI_NV_PDISP_KEY_SKEY_INDEX = 0x0a3;
inline constexpr uint32_t HDMI_NV_PDISP_SOR_AUDIO_CNTRL0 = 0x0ac;
namespace HDMI_NV_PDISP_SOR_AUDIO_CNTRL0_ {
  inline constexpr uint32_t SOR_AUDIO_CNTRL0_SOURCE_SELECT_AUTO = 0;
  inline constexpr uint32_t SOR_AUDIO_CNTRL0_SOURCE_SELECT_SPDIF = 0x100000;
  inline constexpr uint32_t SOR_AUDIO_CNTRL0_SOURCE_SELECT_HDAL = 0x200000;
  inline constexpr uint32_t SOR_AUDIO_CNTRL0_INJECT_NULLSMPL = 0x20000000;
}  // namespace HDMI_NV_PDISP_SOR_AUDIO_CNTRL0_
inline constexpr uint32_t HDMI_NV_PDISP_SOR_AUDIO_SPARE0 = 0x0ae;
namespace HDMI_NV_PDISP_SOR_AUDIO_SPARE0_ {
  inline constexpr uint32_t SOR_AUDIO_SPARE0_HBR_ENABLE = 0x8000000;
}  // namespace HDMI_NV_PDISP_SOR_AUDIO_SPARE0_
inline constexpr uint32_t HDMI_NV_PDISP_SOR_AUDIO_HDA_CODEC_SCRATCH0 = 0x0ba;
namespace HDMI_NV_PDISP_SOR_AUDIO_HDA_CODEC_SCRATCH0_ {
  inline constexpr uint32_t SOR_AUDIO_HDA_CODEC_SCRATCH0_VALID = 0x40000000;
  inline constexpr uint32_t SOR_AUDIO_HDA_CODEC_SCRATCH0_FMT_MASK = 0xffff;
}  // namespace HDMI_NV_PDISP_SOR_AUDIO_HDA_CODEC_SCRATCH0_
inline constexpr uint32_t HDMI_NV_PDISP_SOR_AUDIO_HDA_CODEC_SCRATCH1 = 0x0bb;
inline constexpr uint32_t HDMI_NV_PDISP_SOR_AUDIO_HDA_ELD_BUFWR = 0x0bc;
inline constexpr uint32_t HDMI_NV_PDISP_SOR_AUDIO_HDA_PRESENSE = 0x0bd;
namespace HDMI_NV_PDISP_SOR_AUDIO_HDA_PRESENSE_ {
  inline constexpr uint32_t SOR_AUDIO_HDA_PRESENSE_VALID = 0x2;
  inline constexpr uint32_t SOR_AUDIO_HDA_PRESENSE_PRESENT = 0x1;
}  // namespace HDMI_NV_PDISP_SOR_AUDIO_HDA_PRESENSE_
inline constexpr uint32_t HDMI_NV_PDISP_SOR_AUDIO_AVAL_0320 = 0x0bf;
inline constexpr uint32_t HDMI_NV_PDISP_SOR_AUDIO_AVAL_0441 = 0x0c0;
inline constexpr uint32_t HDMI_NV_PDISP_SOR_AUDIO_AVAL_0882 = 0x0c1;
inline constexpr uint32_t HDMI_NV_PDISP_SOR_AUDIO_AVAL_1764 = 0x0c2;
inline constexpr uint32_t HDMI_NV_PDISP_SOR_AUDIO_AVAL_0480 = 0x0c3;
inline constexpr uint32_t HDMI_NV_PDISP_SOR_AUDIO_AVAL_0960 = 0x0c4;
inline constexpr uint32_t HDMI_NV_PDISP_SOR_AUDIO_AVAL_1920 = 0x0c5;
inline constexpr uint32_t HDMI_NV_PDISP_SOR_AUDIO_AVAL_DEFAULT = 0x0c5;
inline constexpr uint32_t HDMI_NV_PDISP_INT_STATUS = 0x0cc;
namespace HDMI_NV_PDISP_INT_STATUS_ {
  inline constexpr uint32_t INT_SCRATCH = 0x8;
  inline constexpr uint32_t INT_CP_REQUEST = 0x4;
  inline constexpr uint32_t INT_CODEC_SCRATCH1 = 0x2;
  inline constexpr uint32_t INT_CODEC_SCRATCH0 = 0x1;
}  // namespace HDMI_NV_PDISP_INT_STATUS_
inline constexpr uint32_t HDMI_NV_PDISP_INT_MASK = 0x0cd;
inline constexpr uint32_t HDMI_NV_PDISP_INT_ENABLE = 0x0ce;
inline constexpr uint32_t HDMI_NV_PDISP_SOR_IO_PEAK_CURRENT = 0x0d1;
namespace HDMI_NV_PDISP_SOR_IO_PEAK_CURRENT_ {
  inline constexpr uint32_t PEAK_CURRENT_LANE0_SHIFT = 0;
  inline constexpr uint32_t PEAK_CURRENT_LANE0_FIELD = 0x7fu;
  constexpr uint32_t PEAK_CURRENT_LANE0(uint32_t v) { return (v & 0x7fu) << 0; }
  inline constexpr uint32_t PEAK_CURRENT_LANE1_SHIFT = 8;
  inline constexpr uint32_t PEAK_CURRENT_LANE1_FIELD = 0x7f00u;
  constexpr uint32_t PEAK_CURRENT_LANE1(uint32_t v) { return (v & 0x7fu) << 8; }
  inline constexpr uint32_t PEAK_CURRENT_LANE2_SHIFT = 16;
  inline constexpr uint32_t PEAK_CURRENT_LANE2_FIELD = 0x7f0000u;
  constexpr uint32_t PEAK_CURRENT_LANE2(uint32_t v) { return (v & 0x7fu) << 16; }
  inline constexpr uint32_t PEAK_CURRENT_LANE3_SHIFT = 24;
  inline constexpr uint32_t PEAK_CURRENT_LANE3_FIELD = 0x7f000000u;
  constexpr uint32_t PEAK_CURRENT_LANE3(uint32_t v) { return (v & 0x7fu) << 24; }
  inline constexpr uint32_t PEAK_CURRENT_0_000_mA = 0;
  inline constexpr uint32_t PEAK_CURRENT_0_200_mA = 0x1;
  inline constexpr uint32_t PEAK_CURRENT_0_400_mA = 0x2;
  inline constexpr uint32_t PEAK_CURRENT_0_600_mA = 0x3;
  inline constexpr uint32_t PEAK_CURRENT_0_800_mA = 0x4;
  inline constexpr uint32_t PEAK_CURRENT_1_000_mA = 0x5;
  inline constexpr uint32_t PEAK_CURRENT_1_200_mA = 0x6;
  inline constexpr uint32_t PEAK_CURRENT_1_400_mA = 0x7;
  inline constexpr uint32_t PEAK_CURRENT_1_600_mA = 0x8;
  inline constexpr uint32_t PEAK_CURRENT_1_800_mA = 0x9;
  inline constexpr uint32_t PEAK_CURRENT_2_000_mA = 0xa;
  inline constexpr uint32_t PEAK_CURRENT_2_200_mA = 0xb;
  inline constexpr uint32_t PEAK_CURRENT_2_400_mA = 0xc;
  inline constexpr uint32_t PEAK_CURRENT_2_600_mA = 0xd;
  inline constexpr uint32_t PEAK_CURRENT_2_800_mA = 0xe;
  inline constexpr uint32_t PEAK_CURRENT_3_000_mA = 0xf;
  inline constexpr uint32_t PEAK_CURRENT_3_200_mA = 0x10;
  inline constexpr uint32_t PEAK_CURRENT_3_400_mA = 0x11;
  inline constexpr uint32_t PEAK_CURRENT_3_600_mA = 0x12;
  inline constexpr uint32_t PEAK_CURRENT_3_800_mA = 0x13;
  inline constexpr uint32_t PEAK_CURRENT_4_000_mA = 0x14;
  inline constexpr uint32_t PEAK_CURRENT_4_200_mA = 0x15;
  inline constexpr uint32_t PEAK_CURRENT_4_400_mA = 0x16;
  inline constexpr uint32_t PEAK_CURRENT_4_600_mA = 0x17;
  inline constexpr uint32_t PEAK_CURRENT_4_800_mA = 0x18;
  inline constexpr uint32_t PEAK_CURRENT_5_000_mA = 0x19;
  inline constexpr uint32_t PEAK_CURRENT_5_200_mA = 0x1a;
  inline constexpr uint32_t PEAK_CURRENT_5_400_mA = 0x1b;
  inline constexpr uint32_t PEAK_CURRENT_5_600_mA = 0x1c;
  inline constexpr uint32_t PEAK_CURRENT_5_800_mA = 0x1d;
  inline constexpr uint32_t PEAK_CURRENT_6_000_mA = 0x1e;
  inline constexpr uint32_t PEAK_CURRENT_6_200_mA = 0x1f;
  inline constexpr uint32_t PEAK_CURRENT_6_400_mA = 0x20;
  inline constexpr uint32_t PEAK_CURRENT_6_600_mA = 0x21;
  inline constexpr uint32_t PEAK_CURRENT_6_800_mA = 0x22;
  inline constexpr uint32_t PEAK_CURRENT_7_000_mA = 0x23;
  inline constexpr uint32_t PEAK_CURRENT_7_200_mA = 0x24;
  inline constexpr uint32_t PEAK_CURRENT_7_400_mA = 0x25;
  inline constexpr uint32_t PEAK_CURRENT_7_600_mA = 0x26;
  inline constexpr uint32_t PEAK_CURRENT_7_800_mA = 0x27;
  inline constexpr uint32_t PEAK_CURRENT_8_000_mA = 0x28;
  inline constexpr uint32_t PEAK_CURRENT_8_200_mA = 0x29;
  inline constexpr uint32_t PEAK_CURRENT_8_400_mA = 0x2a;
  inline constexpr uint32_t PEAK_CURRENT_8_600_mA = 0x2b;
  inline constexpr uint32_t PEAK_CURRENT_8_800_mA = 0x2c;
  inline constexpr uint32_t PEAK_CURRENT_9_000_mA = 0x2d;
  inline constexpr uint32_t PEAK_CURRENT_9_200_mA = 0x2e;
  inline constexpr uint32_t PEAK_CURRENT_9_400_mA = 0x2f;
}  // namespace HDMI_NV_PDISP_SOR_IO_PEAK_CURRENT_
inline constexpr uint32_t HDMI_NV_PDISP_SOR_PAD_CTLS0 = 0x0d2;
}  // namespace hdmi_reg

namespace dsi_reg {
inline constexpr uint32_t DSI_INCR_SYNCPT = 0x000;
inline constexpr uint32_t DSI_INCR_SYNCPT_CONTROL = 0x001;
inline constexpr uint32_t DSI_INCR_SYNCPT_ERROR = 0x002;
inline constexpr uint32_t DSI_CTXSW = 0x008;
inline constexpr uint32_t DSI_RD_DATA = 0x009;
inline constexpr uint32_t DSI_WR_DATA = 0x00a;
inline constexpr uint32_t DSI_POWER_CONTROL = 0x00b;
namespace DSI_POWER_CONTROL_ {
  inline constexpr uint32_t DSI_POWER_CONTROL_ENABLE = 0x1;
}  // namespace DSI_POWER_CONTROL_
inline constexpr uint32_t DSI_INT_ENABLE = 0x00c;
inline constexpr uint32_t DSI_INT_STATUS = 0x00d;
inline constexpr uint32_t DSI_INT_MASK = 0x00e;
inline constexpr uint32_t DSI_HOST_CONTROL = 0x00f;
namespace DSI_HOST_CONTROL_ {
  inline constexpr uint32_t DSI_HOST_CONTROL_FIFO_RESET = 0x200000;
  inline constexpr uint32_t DSI_HOST_CONTROL_CRC_RESET = 0x100000;
  inline constexpr uint32_t DSI_HOST_CONTROL_TX_TRIG_SOL = 0;
  inline constexpr uint32_t DSI_HOST_CONTROL_TX_TRIG_FIFO = 0x1000;
  inline constexpr uint32_t DSI_HOST_CONTROL_TX_TRIG_HOST = 0x2000;
  inline constexpr uint32_t DSI_HOST_CONTROL_RAW = 0x40;
  inline constexpr uint32_t DSI_HOST_CONTROL_HS = 0x20;
  inline constexpr uint32_t DSI_HOST_CONTROL_FIFO_SEL = 0x10;
  inline constexpr uint32_t DSI_HOST_CONTROL_IMM_BTA = 0x8;
  inline constexpr uint32_t DSI_HOST_CONTROL_PKT_BTA = 0x4;
  inline constexpr uint32_t DSI_HOST_CONTROL_CS = 0x2;
  inline constexpr uint32_t DSI_HOST_CONTROL_ECC = 0x1;
}  // namespace DSI_HOST_CONTROL_
inline constexpr uint32_t DSI_CONTROL = 0x010;
namespace DSI_CONTROL_ {
  inline constexpr uint32_t DSI_CONTROL_HS_CLK_CTRL = 0x100000;
  inline constexpr uint32_t DSI_CONTROL_CHANNEL_SHIFT = 16;
  inline constexpr uint32_t DSI_CONTROL_CHANNEL_FIELD = 0x30000u;
  constexpr uint32_t DSI_CONTROL_CHANNEL(uint32_t v) { return (v & 0x3u) << 16; }
  inline constexpr uint32_t DSI_CONTROL_FORMAT_SHIFT = 12;
  inline constexpr uint32_t DSI_CONTROL_FORMAT_FIELD = 0x3000u;
  constexpr uint32_t DSI_CONTROL_FORMAT(uint32_t v) { return (v & 0x3u) << 12; }
  inline constexpr uint32_t DSI_CONTROL_TX_TRIG_SHIFT = 8;
  inline constexpr uint32_t DSI_CONTROL_TX_TRIG_FIELD = 0x300u;
  constexpr uint32_t DSI_CONTROL_TX_TRIG(uint32_t v) { return (v & 0x3u) << 8; }
  inline constexpr uint32_t DSI_CONTROL_LANES_SHIFT = 4;
  inline constexpr uint32_t DSI_CONTROL_LANES_FIELD = 0x30u;
  constexpr uint32_t DSI_CONTROL_LANES(uint32_t v) { return (v & 0x3u) << 4; }
  inline constexpr uint32_t DSI_CONTROL_DCS_ENABLE = 0x8;
  inline constexpr uint32_t DSI_CONTROL_SOURCE_SHIFT = 2;
  inline constexpr uint32_t DSI_CONTROL_SOURCE_FIELD = 0x4u;
  constexpr uint32_t DSI_CONTROL_SOURCE(uint32_t v) { return (v & 0x1u) << 2; }
  inline constexpr uint32_t DSI_CONTROL_VIDEO_ENABLE = 0x2;
  inline constexpr uint32_t DSI_CONTROL_HOST_ENABLE = 0x1;
}  // namespace DSI_CONTROL_
inline constexpr uint32_t DSI_SOL_DELAY = 0x011;
inline constexpr uint32_t DSI_MAX_THRESHOLD = 0x012;
inline constexpr uint32_t DSI_TRIGGER = 0x013;
namespace DSI_TRIGGER_ {
  inline constexpr uint32_t DSI_TRIGGER_HOST = 0x2;
  inline constexpr uint32_t DSI_TRIGGER_VIDEO = 0x1;
}  // namespace DSI_TRIGGER_
inline constexpr uint32_t DSI_TX_CRC = 0x014;
inline constexpr uint32_t DSI_STATUS = 0x015;
namespace DSI_STATUS_ {
  inline constexpr uint32_t DSI_STATUS_IDLE = 0x400;
  inline constexpr uint32_t DSI_STATUS_UNDERFLOW = 0x200;
  inline constexpr uint32_t DSI_STATUS_OVERFLOW = 0x100;
}  // namespace DSI_STATUS_
inline constexpr uint32_t DSI_INIT_SEQ_CONTROL = 0x01a;
inline constexpr uint32_t DSI_INIT_SEQ_DATA_0 = 0x01b;
inline constexpr uint32_t DSI_INIT_SEQ_DATA_1 = 0x01c;
inline constexpr uint32_t DSI_INIT_SEQ_DATA_2 = 0x01d;
inline constexpr uint32_t DSI_INIT_SEQ_DATA_3 = 0x01e;
inline constexpr uint32_t DSI_INIT_SEQ_DATA_4 = 0x01f;
inline constexpr uint32_t DSI_INIT_SEQ_DATA_5 = 0x020;
inline constexpr uint32_t DSI_INIT_SEQ_DATA_6 = 0x021;
inline constexpr uint32_t DSI_INIT_SEQ_DATA_7 = 0x022;
inline constexpr uint32_t DSI_PKT_SEQ_0_LO = 0x023;
inline constexpr uint32_t DSI_PKT_SEQ_0_HI = 0x024;
inline constexpr uint32_t DSI_PKT_SEQ_1_LO = 0x025;
inline constexpr uint32_t DSI_PKT_SEQ_1_HI = 0x026;
inline constexpr uint32_t DSI_PKT_SEQ_2_LO = 0x027;
inline constexpr uint32_t DSI_PKT_SEQ_2_HI = 0x028;
inline constexpr uint32_t DSI_PKT_SEQ_3_LO = 0x029;
inline constexpr uint32_t DSI_PKT_SEQ_3_HI = 0x02a;
inline constexpr uint32_t DSI_PKT_SEQ_4_LO = 0x02b;
inline constexpr uint32_t DSI_PKT_SEQ_4_HI = 0x02c;
inline constexpr uint32_t DSI_PKT_SEQ_5_LO = 0x02d;
inline constexpr uint32_t DSI_PKT_SEQ_5_HI = 0x02e;
inline constexpr uint32_t DSI_DCS_CMDS = 0x033;
inline constexpr uint32_t DSI_PKT_LEN_0_1 = 0x034;
inline constexpr uint32_t DSI_PKT_LEN_2_3 = 0x035;
inline constexpr uint32_t DSI_PKT_LEN_4_5 = 0x036;
inline constexpr uint32_t DSI_PKT_LEN_6_7 = 0x037;
inline constexpr uint32_t DSI_PHY_TIMING_0 = 0x03c;
inline constexpr uint32_t DSI_PHY_TIMING_1 = 0x03d;
inline constexpr uint32_t DSI_PHY_TIMING_2 = 0x03e;
inline constexpr uint32_t DSI_BTA_TIMING = 0x03f;
namespace DSI_BTA_TIMING_ {
  // DSI_TIMING_FIELD: ((DIV_ROUND_CLOSEST(value, period) - (hwinc)) & 0xff) (computed where it is used)
}  // namespace DSI_BTA_TIMING_
inline constexpr uint32_t DSI_TIMEOUT_0 = 0x044;
namespace DSI_TIMEOUT_0_ {
  inline constexpr uint32_t DSI_TIMEOUT_LRX_SHIFT = 16;
  inline constexpr uint32_t DSI_TIMEOUT_LRX_FIELD = 0xffff0000u;
  constexpr uint32_t DSI_TIMEOUT_LRX(uint32_t v) { return (v & 0xffffu) << 16; }
  inline constexpr uint32_t DSI_TIMEOUT_HTX_SHIFT = 0;
  inline constexpr uint32_t DSI_TIMEOUT_HTX_FIELD = 0xffffu;
  constexpr uint32_t DSI_TIMEOUT_HTX(uint32_t v) { return (v & 0xffffu) << 0; }
}  // namespace DSI_TIMEOUT_0_
inline constexpr uint32_t DSI_TIMEOUT_1 = 0x045;
namespace DSI_TIMEOUT_1_ {
  inline constexpr uint32_t DSI_TIMEOUT_PR_SHIFT = 16;
  inline constexpr uint32_t DSI_TIMEOUT_PR_FIELD = 0xffff0000u;
  constexpr uint32_t DSI_TIMEOUT_PR(uint32_t v) { return (v & 0xffffu) << 16; }
  inline constexpr uint32_t DSI_TIMEOUT_TA_SHIFT = 0;
  inline constexpr uint32_t DSI_TIMEOUT_TA_FIELD = 0xffffu;
  constexpr uint32_t DSI_TIMEOUT_TA(uint32_t v) { return (v & 0xffffu) << 0; }
}  // namespace DSI_TIMEOUT_1_
inline constexpr uint32_t DSI_TO_TALLY = 0x046;
namespace DSI_TO_TALLY_ {
  inline constexpr uint32_t DSI_TALLY_TA_SHIFT = 16;
  inline constexpr uint32_t DSI_TALLY_TA_FIELD = 0xff0000u;
  constexpr uint32_t DSI_TALLY_TA(uint32_t v) { return (v & 0xffu) << 16; }
  inline constexpr uint32_t DSI_TALLY_LRX_SHIFT = 8;
  inline constexpr uint32_t DSI_TALLY_LRX_FIELD = 0xff00u;
  constexpr uint32_t DSI_TALLY_LRX(uint32_t v) { return (v & 0xffu) << 8; }
  inline constexpr uint32_t DSI_TALLY_HTX_SHIFT = 0;
  inline constexpr uint32_t DSI_TALLY_HTX_FIELD = 0xffu;
  constexpr uint32_t DSI_TALLY_HTX(uint32_t v) { return (v & 0xffu) << 0; }
}  // namespace DSI_TO_TALLY_
inline constexpr uint32_t DSI_PAD_CONTROL_0 = 0x04b;
namespace DSI_PAD_CONTROL_0_ {
  inline constexpr uint32_t DSI_PAD_CONTROL_PULLDN_ENAB_SHIFT = 28;
  inline constexpr uint32_t DSI_PAD_CONTROL_PULLDN_ENAB_FIELD = 0x10000000u;
  constexpr uint32_t DSI_PAD_CONTROL_PULLDN_ENAB(uint32_t v) { return (v & 0x1u) << 28; }
  inline constexpr uint32_t DSI_PAD_CONTROL_SLEWUPADJ_SHIFT = 24;
  inline constexpr uint32_t DSI_PAD_CONTROL_SLEWUPADJ_FIELD = 0x7000000u;
  constexpr uint32_t DSI_PAD_CONTROL_SLEWUPADJ(uint32_t v) { return (v & 0x7u) << 24; }
  inline constexpr uint32_t DSI_PAD_CONTROL_SLEWDNADJ_SHIFT = 20;
  inline constexpr uint32_t DSI_PAD_CONTROL_SLEWDNADJ_FIELD = 0x700000u;
  constexpr uint32_t DSI_PAD_CONTROL_SLEWDNADJ(uint32_t v) { return (v & 0x7u) << 20; }
  inline constexpr uint32_t DSI_PAD_CONTROL_PREEMP_EN_SHIFT = 19;
  inline constexpr uint32_t DSI_PAD_CONTROL_PREEMP_EN_FIELD = 0x80000u;
  constexpr uint32_t DSI_PAD_CONTROL_PREEMP_EN(uint32_t v) { return (v & 0x1u) << 19; }
  inline constexpr uint32_t DSI_PAD_CONTROL_PDIO_CLK_SHIFT = 18;
  inline constexpr uint32_t DSI_PAD_CONTROL_PDIO_CLK_FIELD = 0x40000u;
  constexpr uint32_t DSI_PAD_CONTROL_PDIO_CLK(uint32_t v) { return (v & 0x1u) << 18; }
  inline constexpr uint32_t DSI_PAD_CONTROL_PDIO_SHIFT = 16;
  inline constexpr uint32_t DSI_PAD_CONTROL_PDIO_FIELD = 0x30000u;
  constexpr uint32_t DSI_PAD_CONTROL_PDIO(uint32_t v) { return (v & 0x3u) << 16; }
  inline constexpr uint32_t DSI_PAD_CONTROL_LPUPADJ_SHIFT = 14;
  inline constexpr uint32_t DSI_PAD_CONTROL_LPUPADJ_FIELD = 0xc000u;
  constexpr uint32_t DSI_PAD_CONTROL_LPUPADJ(uint32_t v) { return (v & 0x3u) << 14; }
  inline constexpr uint32_t DSI_PAD_CONTROL_LPDNADJ_SHIFT = 12;
  inline constexpr uint32_t DSI_PAD_CONTROL_LPDNADJ_FIELD = 0x3000u;
  constexpr uint32_t DSI_PAD_CONTROL_LPDNADJ(uint32_t v) { return (v & 0x3u) << 12; }
  inline constexpr uint32_t DSI_PAD_CONTROL_VS1_PDIO_SHIFT = 0;
  inline constexpr uint32_t DSI_PAD_CONTROL_VS1_PDIO_FIELD = 0xfu;
  constexpr uint32_t DSI_PAD_CONTROL_VS1_PDIO(uint32_t v) { return (v & 0xfu) << 0; }
  inline constexpr uint32_t DSI_PAD_CONTROL_VS1_PDIO_CLK = 0x100;
  inline constexpr uint32_t DSI_PAD_CONTROL_VS1_PULLDN_SHIFT = 16;
  inline constexpr uint32_t DSI_PAD_CONTROL_VS1_PULLDN_FIELD = 0xf0000u;
  constexpr uint32_t DSI_PAD_CONTROL_VS1_PULLDN(uint32_t v) { return (v & 0xfu) << 16; }
  inline constexpr uint32_t DSI_PAD_CONTROL_VS1_PULLDN_CLK = 0x1000000;
}  // namespace DSI_PAD_CONTROL_0_
inline constexpr uint32_t DSI_PAD_CONTROL_CD = 0x04c;
inline constexpr uint32_t DSI_PAD_CD_STATUS = 0x04d;
inline constexpr uint32_t DSI_VIDEO_MODE_CONTROL = 0x04e;
inline constexpr uint32_t DSI_PAD_CONTROL_1 = 0x04f;
inline constexpr uint32_t DSI_PAD_CONTROL_2 = 0x050;
namespace DSI_PAD_CONTROL_2_ {
  inline constexpr uint32_t DSI_PAD_OUT_CLK_SHIFT = 0;
  inline constexpr uint32_t DSI_PAD_OUT_CLK_FIELD = 0x7u;
  constexpr uint32_t DSI_PAD_OUT_CLK(uint32_t v) { return (v & 0x7u) << 0; }
  inline constexpr uint32_t DSI_PAD_LP_DN_SHIFT = 4;
  inline constexpr uint32_t DSI_PAD_LP_DN_FIELD = 0x70u;
  constexpr uint32_t DSI_PAD_LP_DN(uint32_t v) { return (v & 0x7u) << 4; }
  inline constexpr uint32_t DSI_PAD_LP_UP_SHIFT = 8;
  inline constexpr uint32_t DSI_PAD_LP_UP_FIELD = 0x700u;
  constexpr uint32_t DSI_PAD_LP_UP(uint32_t v) { return (v & 0x7u) << 8; }
  inline constexpr uint32_t DSI_PAD_SLEW_DN_SHIFT = 12;
  inline constexpr uint32_t DSI_PAD_SLEW_DN_FIELD = 0x7000u;
  constexpr uint32_t DSI_PAD_SLEW_DN(uint32_t v) { return (v & 0x7u) << 12; }
  inline constexpr uint32_t DSI_PAD_SLEW_UP_SHIFT = 16;
  inline constexpr uint32_t DSI_PAD_SLEW_UP_FIELD = 0x70000u;
  constexpr uint32_t DSI_PAD_SLEW_UP(uint32_t v) { return (v & 0x7u) << 16; }
}  // namespace DSI_PAD_CONTROL_2_
inline constexpr uint32_t DSI_PAD_CONTROL_3 = 0x051;
namespace DSI_PAD_CONTROL_3_ {
  inline constexpr uint32_t DSI_PAD_PREEMP_PD_CLK_SHIFT = 12;
  inline constexpr uint32_t DSI_PAD_PREEMP_PD_CLK_FIELD = 0x3000u;
  constexpr uint32_t DSI_PAD_PREEMP_PD_CLK(uint32_t v) { return (v & 0x3u) << 12; }
  inline constexpr uint32_t DSI_PAD_PREEMP_PU_CLK_SHIFT = 8;
  inline constexpr uint32_t DSI_PAD_PREEMP_PU_CLK_FIELD = 0x300u;
  constexpr uint32_t DSI_PAD_PREEMP_PU_CLK(uint32_t v) { return (v & 0x3u) << 8; }
  inline constexpr uint32_t DSI_PAD_PREEMP_PD_SHIFT = 4;
  inline constexpr uint32_t DSI_PAD_PREEMP_PD_FIELD = 0x30u;
  constexpr uint32_t DSI_PAD_PREEMP_PD(uint32_t v) { return (v & 0x3u) << 4; }
  inline constexpr uint32_t DSI_PAD_PREEMP_PU_SHIFT = 0;
  inline constexpr uint32_t DSI_PAD_PREEMP_PU_FIELD = 0x3u;
  constexpr uint32_t DSI_PAD_PREEMP_PU(uint32_t v) { return (v & 0x3u) << 0; }
}  // namespace DSI_PAD_CONTROL_3_
inline constexpr uint32_t DSI_PAD_CONTROL_4 = 0x052;
inline constexpr uint32_t DSI_GANGED_MODE_CONTROL = 0x053;
namespace DSI_GANGED_MODE_CONTROL_ {
  inline constexpr uint32_t DSI_GANGED_MODE_CONTROL_ENABLE = 0x1;
}  // namespace DSI_GANGED_MODE_CONTROL_
inline constexpr uint32_t DSI_GANGED_MODE_START = 0x054;
inline constexpr uint32_t DSI_GANGED_MODE_SIZE = 0x055;
inline constexpr uint32_t DSI_RAW_DATA_BYTE_COUNT = 0x056;
inline constexpr uint32_t DSI_ULTRA_LOW_POWER_CONTROL = 0x057;
inline constexpr uint32_t DSI_INIT_SEQ_DATA_8 = 0x058;
inline constexpr uint32_t DSI_INIT_SEQ_DATA_9 = 0x059;
inline constexpr uint32_t DSI_INIT_SEQ_DATA_10 = 0x05a;
inline constexpr uint32_t DSI_INIT_SEQ_DATA_11 = 0x05b;
inline constexpr uint32_t DSI_INIT_SEQ_DATA_12 = 0x05c;
inline constexpr uint32_t DSI_INIT_SEQ_DATA_13 = 0x05d;
inline constexpr uint32_t DSI_INIT_SEQ_DATA_14 = 0x05e;
inline constexpr uint32_t DSI_INIT_SEQ_DATA_15 = 0x05f;
}  // namespace dsi_reg

namespace dpaux_reg {
inline constexpr uint32_t DPAUX_CTXSW = 0x000;
inline constexpr uint32_t DPAUX_INTR_EN_AUX = 0x001;
inline constexpr uint32_t DPAUX_INTR_AUX = 0x005;
namespace DPAUX_INTR_AUX_ {
  inline constexpr uint32_t DPAUX_INTR_AUX_DONE = 0x8;
  inline constexpr uint32_t DPAUX_INTR_IRQ_EVENT = 0x4;
  inline constexpr uint32_t DPAUX_INTR_UNPLUG_EVENT = 0x2;
  inline constexpr uint32_t DPAUX_INTR_PLUG_EVENT = 0x1;
}  // namespace DPAUX_INTR_AUX_
constexpr uint32_t DPAUX_DP_AUXDATA_WRITE(uint32_t x) { return 0x009 + 4 * x; }
constexpr uint32_t DPAUX_DP_AUXDATA_READ(uint32_t x) { return 0x019 + 4 * x; }
inline constexpr uint32_t DPAUX_DP_AUXADDR = 0x029;
inline constexpr uint32_t DPAUX_DP_AUXCTL = 0x02d;
namespace DPAUX_DP_AUXCTL_ {
  inline constexpr uint32_t DPAUX_DP_AUXCTL_TRANSACTREQ = 0x10000;
  inline constexpr uint32_t DPAUX_DP_AUXCTL_CMD_AUX_RD = 0x9000;
  inline constexpr uint32_t DPAUX_DP_AUXCTL_CMD_AUX_WR = 0x8000;
  inline constexpr uint32_t DPAUX_DP_AUXCTL_CMD_MOT_RQ = 0x6000;
  inline constexpr uint32_t DPAUX_DP_AUXCTL_CMD_MOT_RD = 0x5000;
  inline constexpr uint32_t DPAUX_DP_AUXCTL_CMD_MOT_WR = 0x4000;
  inline constexpr uint32_t DPAUX_DP_AUXCTL_CMD_I2C_RQ = 0x2000;
  inline constexpr uint32_t DPAUX_DP_AUXCTL_CMD_I2C_RD = 0x1000;
  inline constexpr uint32_t DPAUX_DP_AUXCTL_CMD_I2C_WR = 0;
  inline constexpr uint32_t DPAUX_DP_AUXCTL_CMD_ADDRESS_ONLY = 0x100;
  inline constexpr uint32_t DPAUX_DP_AUXCTL_CMDLEN_SHIFT = 0;
  inline constexpr uint32_t DPAUX_DP_AUXCTL_CMDLEN_FIELD = 0xffu;
  constexpr uint32_t DPAUX_DP_AUXCTL_CMDLEN(uint32_t v) { return (v & 0xffu) << 0; }
}  // namespace DPAUX_DP_AUXCTL_
inline constexpr uint32_t DPAUX_DP_AUXSTAT = 0x031;
namespace DPAUX_DP_AUXSTAT_ {
  inline constexpr uint32_t DPAUX_DP_AUXSTAT_HPD_STATUS = 0x10000000;
  inline constexpr uint32_t DPAUX_DP_AUXSTAT_REPLY_TYPE_MASK = 0xf0000;
  inline constexpr uint32_t DPAUX_DP_AUXSTAT_NO_STOP_ERROR = 0x800;
  inline constexpr uint32_t DPAUX_DP_AUXSTAT_SINKSTAT_ERROR = 0x400;
  inline constexpr uint32_t DPAUX_DP_AUXSTAT_RX_ERROR = 0x200;
  inline constexpr uint32_t DPAUX_DP_AUXSTAT_TIMEOUT_ERROR = 0x100;
  inline constexpr uint32_t DPAUX_DP_AUXSTAT_REPLY_MASK = 0xff;
}  // namespace DPAUX_DP_AUXSTAT_
inline constexpr uint32_t DPAUX_DP_AUX_SINKSTAT_LO = 0x035;
inline constexpr uint32_t DPAUX_DP_AUX_SINKSTAT_HI = 0x039;
inline constexpr uint32_t DPAUX_HPD_CONFIG = 0x03d;
namespace DPAUX_HPD_CONFIG_ {
  inline constexpr uint32_t DPAUX_HPD_CONFIG_UNPLUG_MIN_TIME_SHIFT = 16;
  inline constexpr uint32_t DPAUX_HPD_CONFIG_UNPLUG_MIN_TIME_FIELD = 0xffff0000u;
  constexpr uint32_t DPAUX_HPD_CONFIG_UNPLUG_MIN_TIME(uint32_t v) { return (v & 0xffffu) << 16; }
  inline constexpr uint32_t DPAUX_HPD_CONFIG_PLUG_MIN_TIME_SHIFT = 0;
  inline constexpr uint32_t DPAUX_HPD_CONFIG_PLUG_MIN_TIME_FIELD = 0xffffu;
  constexpr uint32_t DPAUX_HPD_CONFIG_PLUG_MIN_TIME(uint32_t v) { return (v & 0xffffu) << 0; }
}  // namespace DPAUX_HPD_CONFIG_
inline constexpr uint32_t DPAUX_HPD_IRQ_CONFIG = 0x041;
namespace DPAUX_HPD_IRQ_CONFIG_ {
  inline constexpr uint32_t DPAUX_HPD_IRQ_CONFIG_MIN_LOW_TIME_SHIFT = 0;
  inline constexpr uint32_t DPAUX_HPD_IRQ_CONFIG_MIN_LOW_TIME_FIELD = 0xffffu;
  constexpr uint32_t DPAUX_HPD_IRQ_CONFIG_MIN_LOW_TIME(uint32_t v) { return (v & 0xffffu) << 0; }
}  // namespace DPAUX_HPD_IRQ_CONFIG_
inline constexpr uint32_t DPAUX_DP_AUX_CONFIG = 0x045;
inline constexpr uint32_t DPAUX_HYBRID_PADCTL = 0x049;
namespace DPAUX_HYBRID_PADCTL_ {
  inline constexpr uint32_t DPAUX_HYBRID_PADCTL_I2C_SDA_INPUT_RCV = 0x8000;
  inline constexpr uint32_t DPAUX_HYBRID_PADCTL_I2C_SCL_INPUT_RCV = 0x4000;
  inline constexpr uint32_t DPAUX_HYBRID_PADCTL_AUX_CMH_SHIFT = 12;
  inline constexpr uint32_t DPAUX_HYBRID_PADCTL_AUX_CMH_FIELD = 0x3000u;
  constexpr uint32_t DPAUX_HYBRID_PADCTL_AUX_CMH(uint32_t v) { return (v & 0x3u) << 12; }
  inline constexpr uint32_t DPAUX_HYBRID_PADCTL_AUX_DRVZ_SHIFT = 8;
  inline constexpr uint32_t DPAUX_HYBRID_PADCTL_AUX_DRVZ_FIELD = 0x700u;
  constexpr uint32_t DPAUX_HYBRID_PADCTL_AUX_DRVZ(uint32_t v) { return (v & 0x7u) << 8; }
  inline constexpr uint32_t DPAUX_HYBRID_PADCTL_AUX_DRVI_SHIFT = 2;
  inline constexpr uint32_t DPAUX_HYBRID_PADCTL_AUX_DRVI_FIELD = 0xfcu;
  constexpr uint32_t DPAUX_HYBRID_PADCTL_AUX_DRVI(uint32_t v) { return (v & 0x3fu) << 2; }
  inline constexpr uint32_t DPAUX_HYBRID_PADCTL_AUX_INPUT_RCV = 0x2;
  inline constexpr uint32_t DPAUX_HYBRID_PADCTL_MODE_I2C = 0x1;
  inline constexpr uint32_t DPAUX_HYBRID_PADCTL_MODE_AUX = 0;
}  // namespace DPAUX_HYBRID_PADCTL_
inline constexpr uint32_t DPAUX_HYBRID_SPARE = 0x04d;
namespace DPAUX_HYBRID_SPARE_ {
  inline constexpr uint32_t DPAUX_HYBRID_SPARE_PAD_POWER_DOWN = 0x1;
}  // namespace DPAUX_HYBRID_SPARE_
inline constexpr uint32_t DPAUX_SCRATCH_REG0 = 0x051;
inline constexpr uint32_t DPAUX_SCRATCH_REG1 = 0x055;
inline constexpr uint32_t DPAUX_SCRATCH_REG2 = 0x059;
}  // namespace dpaux_reg

}  // namespace hardware::nv_tegra
