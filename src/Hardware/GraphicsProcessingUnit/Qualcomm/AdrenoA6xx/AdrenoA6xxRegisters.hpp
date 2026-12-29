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

// Every register of docs/Hardware/Qualcomm/AdrenoA6xx.Registers.md: offsets (dword indices), array sizes and strides, and fields. Generated
// from that table by generate_tables.py beside this file, so that the two cannot drift: change the document and generate again; do not
// edit this file.
//
// k<Name> is the dword offset (the byte offset in the region is 4 times it). An array gives its first element, k<Name>Count and
// k<Name>Stride (in dwords). k<Name>_<Field> is the field as a driver::RegisterField (shift, bits). A field the companion marks
// "value>>N" (it holds the value shifted right by N) also has k<Name>_<Field>Shr = N.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"

namespace hardware::adreno_a6xx::reg {

using Field = driver::RegisterField;

namespace gpu {
inline constexpr uint32_t kRbbmVbifClientQosCntl = 0x00010;   // RBBM_VBIF_CLIENT_QOS_CNTL
inline constexpr uint32_t kRbbmGbifClientQosCntl = 0x00011;   // RBBM_GBIF_CLIENT_QOS_CNTL
inline constexpr uint32_t kRbbmGbifHalt = 0x00016;   // RBBM_GBIF_HALT
inline constexpr uint32_t kRbbmGbifHaltAck = 0x00017;   // RBBM_GBIF_HALT_ACK
inline constexpr uint32_t kRbbmGpr0Cntl = 0x00018;   // RBBM_GPR0_CNTL
inline constexpr uint32_t kRbbmWaitIdleClocksCntl = 0x0001a;   // RBBM_WAIT_IDLE_CLOCKS_CNTL
inline constexpr uint32_t kRbbmWaitIdleClocksCntl2 = 0x0001b;   // RBBM_WAIT_IDLE_CLOCKS_CNTL2
inline constexpr uint32_t kRbbmWaitForGpuIdleCmd = 0x0001c;   // RBBM_WAIT_FOR_GPU_IDLE_CMD
inline constexpr Field kRbbmWaitForGpuIdleCmd_WaitGpuIdle{0, 1};
inline constexpr uint32_t kRbbmInterfaceHangIntCntl = 0x0001f;   // RBBM_INTERFACE_HANG_INT_CNTL
inline constexpr uint32_t kRbbmIntClearCmd = 0x00037;   // RBBM_INT_CLEAR_CMD
inline constexpr Field kRbbmIntClearCmd_RbbmGpuIdle{0, 1};
inline constexpr Field kRbbmIntClearCmd_CpAhbError{1, 1};
inline constexpr Field kRbbmIntClearCmd_RbbmAtbAsyncfifoOverflow{6, 1};
inline constexpr Field kRbbmIntClearCmd_RbbmGpcError{7, 1};
inline constexpr Field kRbbmIntClearCmd_CpSw{8, 1};
inline constexpr Field kRbbmIntClearCmd_CpHwError{9, 1};
inline constexpr Field kRbbmIntClearCmd_CpCcuFlushDepthTs{10, 1};
inline constexpr Field kRbbmIntClearCmd_CpCcuFlushColorTs{11, 1};
inline constexpr Field kRbbmIntClearCmd_CpCcuResolveTs{12, 1};
inline constexpr Field kRbbmIntClearCmd_CpIb2{13, 1};
inline constexpr Field kRbbmIntClearCmd_CpIb1{14, 1};
inline constexpr Field kRbbmIntClearCmd_CpRb{15, 1};
inline constexpr Field kRbbmIntClearCmd_CpRbDoneTs{17, 1};
inline constexpr Field kRbbmIntClearCmd_CpWtDoneTs{18, 1};
inline constexpr Field kRbbmIntClearCmd_CpCacheFlushTs{20, 1};
inline constexpr Field kRbbmIntClearCmd_RbbmAtbBusOverflow{22, 1};
inline constexpr Field kRbbmIntClearCmd_RbbmHangDetect{23, 1};
inline constexpr Field kRbbmIntClearCmd_UcheOobAccess{24, 1};
inline constexpr Field kRbbmIntClearCmd_UcheTrapIntr{25, 1};
inline constexpr Field kRbbmIntClearCmd_DebbusIntr0{26, 1};
inline constexpr Field kRbbmIntClearCmd_DebbusIntr1{27, 1};
inline constexpr Field kRbbmIntClearCmd_IsdbCpuIrq{30, 1};
inline constexpr Field kRbbmIntClearCmd_IsdbUnderDebug{31, 1};
inline constexpr uint32_t kRbbmInt0Mask = 0x00038;   // RBBM_INT_0_MASK
inline constexpr Field kRbbmInt0Mask_RbbmGpuIdle{0, 1};
inline constexpr Field kRbbmInt0Mask_CpAhbError{1, 1};
inline constexpr Field kRbbmInt0Mask_RbbmAtbAsyncfifoOverflow{6, 1};
inline constexpr Field kRbbmInt0Mask_RbbmGpcError{7, 1};
inline constexpr Field kRbbmInt0Mask_CpSw{8, 1};
inline constexpr Field kRbbmInt0Mask_CpHwError{9, 1};
inline constexpr Field kRbbmInt0Mask_CpCcuFlushDepthTs{10, 1};
inline constexpr Field kRbbmInt0Mask_CpCcuFlushColorTs{11, 1};
inline constexpr Field kRbbmInt0Mask_CpCcuResolveTs{12, 1};
inline constexpr Field kRbbmInt0Mask_CpIb2{13, 1};
inline constexpr Field kRbbmInt0Mask_CpIb1{14, 1};
inline constexpr Field kRbbmInt0Mask_CpRb{15, 1};
inline constexpr Field kRbbmInt0Mask_CpRbDoneTs{17, 1};
inline constexpr Field kRbbmInt0Mask_CpWtDoneTs{18, 1};
inline constexpr Field kRbbmInt0Mask_CpCacheFlushTs{20, 1};
inline constexpr Field kRbbmInt0Mask_RbbmAtbBusOverflow{22, 1};
inline constexpr Field kRbbmInt0Mask_RbbmHangDetect{23, 1};
inline constexpr Field kRbbmInt0Mask_UcheOobAccess{24, 1};
inline constexpr Field kRbbmInt0Mask_UcheTrapIntr{25, 1};
inline constexpr Field kRbbmInt0Mask_DebbusIntr0{26, 1};
inline constexpr Field kRbbmInt0Mask_DebbusIntr1{27, 1};
inline constexpr Field kRbbmInt0Mask_IsdbCpuIrq{30, 1};
inline constexpr Field kRbbmInt0Mask_IsdbUnderDebug{31, 1};
inline constexpr uint32_t kRbbmSpHystCnt = 0x00042;   // RBBM_SP_HYST_CNT
inline constexpr uint32_t kRbbmSwResetCmd = 0x00043;   // RBBM_SW_RESET_CMD
inline constexpr uint32_t kRbbmRacThresholdCnt = 0x00044;   // RBBM_RAC_THRESHOLD_CNT
inline constexpr uint32_t kRbbmBlockSwResetCmd = 0x00045;   // RBBM_BLOCK_SW_RESET_CMD
inline constexpr uint32_t kRbbmBlockSwResetCmd2 = 0x00046;   // RBBM_BLOCK_SW_RESET_CMD2
inline constexpr uint32_t kRbbmClockCntl = 0x000ae;   // RBBM_CLOCK_CNTL
inline constexpr uint32_t kRbbmClockCntlSp0 = 0x000b0;   // RBBM_CLOCK_CNTL_SP0
inline constexpr uint32_t kRbbmClockCntlSp1 = 0x000b1;   // RBBM_CLOCK_CNTL_SP1
inline constexpr uint32_t kRbbmClockCntlSp2 = 0x000b2;   // RBBM_CLOCK_CNTL_SP2
inline constexpr uint32_t kRbbmClockCntlSp3 = 0x000b3;   // RBBM_CLOCK_CNTL_SP3
inline constexpr uint32_t kRbbmClockCntl2Sp0 = 0x000b4;   // RBBM_CLOCK_CNTL2_SP0
inline constexpr uint32_t kRbbmClockCntl2Sp1 = 0x000b5;   // RBBM_CLOCK_CNTL2_SP1
inline constexpr uint32_t kRbbmClockCntl2Sp2 = 0x000b6;   // RBBM_CLOCK_CNTL2_SP2
inline constexpr uint32_t kRbbmClockCntl2Sp3 = 0x000b7;   // RBBM_CLOCK_CNTL2_SP3
inline constexpr uint32_t kRbbmClockDelaySp0 = 0x000b8;   // RBBM_CLOCK_DELAY_SP0
inline constexpr uint32_t kRbbmClockDelaySp1 = 0x000b9;   // RBBM_CLOCK_DELAY_SP1
inline constexpr uint32_t kRbbmClockDelaySp2 = 0x000ba;   // RBBM_CLOCK_DELAY_SP2
inline constexpr uint32_t kRbbmClockDelaySp3 = 0x000bb;   // RBBM_CLOCK_DELAY_SP3
inline constexpr uint32_t kRbbmClockHystSp0 = 0x000bc;   // RBBM_CLOCK_HYST_SP0
inline constexpr uint32_t kRbbmClockHystSp1 = 0x000bd;   // RBBM_CLOCK_HYST_SP1
inline constexpr uint32_t kRbbmClockHystSp2 = 0x000be;   // RBBM_CLOCK_HYST_SP2
inline constexpr uint32_t kRbbmClockHystSp3 = 0x000bf;   // RBBM_CLOCK_HYST_SP3
inline constexpr uint32_t kRbbmClockCntlTp0 = 0x000c0;   // RBBM_CLOCK_CNTL_TP0
inline constexpr uint32_t kRbbmClockCntlTp1 = 0x000c1;   // RBBM_CLOCK_CNTL_TP1
inline constexpr uint32_t kRbbmClockCntlTp2 = 0x000c2;   // RBBM_CLOCK_CNTL_TP2
inline constexpr uint32_t kRbbmClockCntlTp3 = 0x000c3;   // RBBM_CLOCK_CNTL_TP3
inline constexpr uint32_t kRbbmClockCntl2Tp0 = 0x000c4;   // RBBM_CLOCK_CNTL2_TP0
inline constexpr uint32_t kRbbmClockCntl2Tp1 = 0x000c5;   // RBBM_CLOCK_CNTL2_TP1
inline constexpr uint32_t kRbbmClockCntl2Tp2 = 0x000c6;   // RBBM_CLOCK_CNTL2_TP2
inline constexpr uint32_t kRbbmClockCntl2Tp3 = 0x000c7;   // RBBM_CLOCK_CNTL2_TP3
inline constexpr uint32_t kRbbmClockCntl3Tp0 = 0x000c8;   // RBBM_CLOCK_CNTL3_TP0
inline constexpr uint32_t kRbbmClockCntl3Tp1 = 0x000c9;   // RBBM_CLOCK_CNTL3_TP1
inline constexpr uint32_t kRbbmClockCntl3Tp2 = 0x000ca;   // RBBM_CLOCK_CNTL3_TP2
inline constexpr uint32_t kRbbmClockCntl3Tp3 = 0x000cb;   // RBBM_CLOCK_CNTL3_TP3
inline constexpr uint32_t kRbbmClockCntl4Tp0 = 0x000cc;   // RBBM_CLOCK_CNTL4_TP0
inline constexpr uint32_t kRbbmClockCntl4Tp1 = 0x000cd;   // RBBM_CLOCK_CNTL4_TP1
inline constexpr uint32_t kRbbmClockCntl4Tp2 = 0x000ce;   // RBBM_CLOCK_CNTL4_TP2
inline constexpr uint32_t kRbbmClockCntl4Tp3 = 0x000cf;   // RBBM_CLOCK_CNTL4_TP3
inline constexpr uint32_t kRbbmClockDelayTp0 = 0x000d0;   // RBBM_CLOCK_DELAY_TP0
inline constexpr uint32_t kRbbmClockDelayTp1 = 0x000d1;   // RBBM_CLOCK_DELAY_TP1
inline constexpr uint32_t kRbbmClockDelayTp2 = 0x000d2;   // RBBM_CLOCK_DELAY_TP2
inline constexpr uint32_t kRbbmClockDelayTp3 = 0x000d3;   // RBBM_CLOCK_DELAY_TP3
inline constexpr uint32_t kRbbmClockDelay2Tp0 = 0x000d4;   // RBBM_CLOCK_DELAY2_TP0
inline constexpr uint32_t kRbbmClockDelay2Tp1 = 0x000d5;   // RBBM_CLOCK_DELAY2_TP1
inline constexpr uint32_t kRbbmClockDelay2Tp2 = 0x000d6;   // RBBM_CLOCK_DELAY2_TP2
inline constexpr uint32_t kRbbmClockDelay2Tp3 = 0x000d7;   // RBBM_CLOCK_DELAY2_TP3
inline constexpr uint32_t kRbbmClockDelay3Tp0 = 0x000d8;   // RBBM_CLOCK_DELAY3_TP0
inline constexpr uint32_t kRbbmClockDelay3Tp1 = 0x000d9;   // RBBM_CLOCK_DELAY3_TP1
inline constexpr uint32_t kRbbmClockDelay3Tp2 = 0x000da;   // RBBM_CLOCK_DELAY3_TP2
inline constexpr uint32_t kRbbmClockDelay3Tp3 = 0x000db;   // RBBM_CLOCK_DELAY3_TP3
inline constexpr uint32_t kRbbmClockDelay4Tp0 = 0x000dc;   // RBBM_CLOCK_DELAY4_TP0
inline constexpr uint32_t kRbbmClockDelay4Tp1 = 0x000dd;   // RBBM_CLOCK_DELAY4_TP1
inline constexpr uint32_t kRbbmClockDelay4Tp2 = 0x000de;   // RBBM_CLOCK_DELAY4_TP2
inline constexpr uint32_t kRbbmClockDelay4Tp3 = 0x000df;   // RBBM_CLOCK_DELAY4_TP3
inline constexpr uint32_t kRbbmClockHystTp0 = 0x000e0;   // RBBM_CLOCK_HYST_TP0
inline constexpr uint32_t kRbbmClockHystTp1 = 0x000e1;   // RBBM_CLOCK_HYST_TP1
inline constexpr uint32_t kRbbmClockHystTp2 = 0x000e2;   // RBBM_CLOCK_HYST_TP2
inline constexpr uint32_t kRbbmClockHystTp3 = 0x000e3;   // RBBM_CLOCK_HYST_TP3
inline constexpr uint32_t kRbbmClockHyst2Tp0 = 0x000e4;   // RBBM_CLOCK_HYST2_TP0
inline constexpr uint32_t kRbbmClockHyst2Tp1 = 0x000e5;   // RBBM_CLOCK_HYST2_TP1
inline constexpr uint32_t kRbbmClockHyst2Tp2 = 0x000e6;   // RBBM_CLOCK_HYST2_TP2
inline constexpr uint32_t kRbbmClockHyst2Tp3 = 0x000e7;   // RBBM_CLOCK_HYST2_TP3
inline constexpr uint32_t kRbbmClockHyst3Tp0 = 0x000e8;   // RBBM_CLOCK_HYST3_TP0
inline constexpr uint32_t kRbbmClockHyst3Tp1 = 0x000e9;   // RBBM_CLOCK_HYST3_TP1
inline constexpr uint32_t kRbbmClockHyst3Tp2 = 0x000ea;   // RBBM_CLOCK_HYST3_TP2
inline constexpr uint32_t kRbbmClockHyst3Tp3 = 0x000eb;   // RBBM_CLOCK_HYST3_TP3
inline constexpr uint32_t kRbbmClockHyst4Tp0 = 0x000ec;   // RBBM_CLOCK_HYST4_TP0
inline constexpr uint32_t kRbbmClockHyst4Tp1 = 0x000ed;   // RBBM_CLOCK_HYST4_TP1
inline constexpr uint32_t kRbbmClockHyst4Tp2 = 0x000ee;   // RBBM_CLOCK_HYST4_TP2
inline constexpr uint32_t kRbbmClockHyst4Tp3 = 0x000ef;   // RBBM_CLOCK_HYST4_TP3
inline constexpr uint32_t kRbbmClockCntlRb0 = 0x000f0;   // RBBM_CLOCK_CNTL_RB0
inline constexpr uint32_t kRbbmClockCntlRb1 = 0x000f1;   // RBBM_CLOCK_CNTL_RB1
inline constexpr uint32_t kRbbmClockCntlRb2 = 0x000f2;   // RBBM_CLOCK_CNTL_RB2
inline constexpr uint32_t kRbbmClockCntlRb3 = 0x000f3;   // RBBM_CLOCK_CNTL_RB3
inline constexpr uint32_t kRbbmClockCntl2Rb0 = 0x000f4;   // RBBM_CLOCK_CNTL2_RB0
inline constexpr uint32_t kRbbmClockCntl2Rb1 = 0x000f5;   // RBBM_CLOCK_CNTL2_RB1
inline constexpr uint32_t kRbbmClockCntl2Rb2 = 0x000f6;   // RBBM_CLOCK_CNTL2_RB2
inline constexpr uint32_t kRbbmClockCntl2Rb3 = 0x000f7;   // RBBM_CLOCK_CNTL2_RB3
inline constexpr uint32_t kRbbmClockCntlCcu0 = 0x000f8;   // RBBM_CLOCK_CNTL_CCU0
inline constexpr uint32_t kRbbmClockCntlCcu1 = 0x000f9;   // RBBM_CLOCK_CNTL_CCU1
inline constexpr uint32_t kRbbmClockCntlCcu2 = 0x000fa;   // RBBM_CLOCK_CNTL_CCU2
inline constexpr uint32_t kRbbmClockCntlCcu3 = 0x000fb;   // RBBM_CLOCK_CNTL_CCU3
inline constexpr uint32_t kRbbmClockHystRbCcu0 = 0x00100;   // RBBM_CLOCK_HYST_RB_CCU0
inline constexpr uint32_t kRbbmClockHystRbCcu1 = 0x00101;   // RBBM_CLOCK_HYST_RB_CCU1
inline constexpr uint32_t kRbbmClockHystRbCcu2 = 0x00102;   // RBBM_CLOCK_HYST_RB_CCU2
inline constexpr uint32_t kRbbmClockHystRbCcu3 = 0x00103;   // RBBM_CLOCK_HYST_RB_CCU3
inline constexpr uint32_t kRbbmClockCntlRac = 0x00104;   // RBBM_CLOCK_CNTL_RAC
inline constexpr uint32_t kRbbmClockCntl2Rac = 0x00105;   // RBBM_CLOCK_CNTL2_RAC
inline constexpr uint32_t kRbbmClockDelayRac = 0x00106;   // RBBM_CLOCK_DELAY_RAC
inline constexpr uint32_t kRbbmClockHystRac = 0x00107;   // RBBM_CLOCK_HYST_RAC
inline constexpr uint32_t kRbbmClockCntlTseRasRbbm = 0x00108;   // RBBM_CLOCK_CNTL_TSE_RAS_RBBM
inline constexpr uint32_t kRbbmClockDelayTseRasRbbm = 0x00109;   // RBBM_CLOCK_DELAY_TSE_RAS_RBBM
inline constexpr uint32_t kRbbmClockHystTseRasRbbm = 0x0010a;   // RBBM_CLOCK_HYST_TSE_RAS_RBBM
inline constexpr uint32_t kRbbmClockCntlUche = 0x0010b;   // RBBM_CLOCK_CNTL_UCHE
inline constexpr uint32_t kRbbmClockCntl2Uche = 0x0010c;   // RBBM_CLOCK_CNTL2_UCHE
inline constexpr uint32_t kRbbmClockCntl3Uche = 0x0010d;   // RBBM_CLOCK_CNTL3_UCHE
inline constexpr uint32_t kRbbmClockCntl4Uche = 0x0010e;   // RBBM_CLOCK_CNTL4_UCHE
inline constexpr uint32_t kRbbmClockDelayUche = 0x0010f;   // RBBM_CLOCK_DELAY_UCHE
inline constexpr uint32_t kRbbmClockHystUche = 0x00110;   // RBBM_CLOCK_HYST_UCHE
inline constexpr uint32_t kRbbmClockModeVfd = 0x00111;   // RBBM_CLOCK_MODE_VFD
inline constexpr uint32_t kRbbmClockDelayVfd = 0x00112;   // RBBM_CLOCK_DELAY_VFD
inline constexpr uint32_t kRbbmClockHystVfd = 0x00113;   // RBBM_CLOCK_HYST_VFD
inline constexpr uint32_t kRbbmClockModeGpc = 0x00114;   // RBBM_CLOCK_MODE_GPC
inline constexpr uint32_t kRbbmClockDelayGpc = 0x00115;   // RBBM_CLOCK_DELAY_GPC
inline constexpr uint32_t kRbbmClockHystGpc = 0x00116;   // RBBM_CLOCK_HYST_GPC
inline constexpr uint32_t kRbbmClockDelayHlsq2 = 0x00117;   // RBBM_CLOCK_DELAY_HLSQ_2
inline constexpr uint32_t kRbbmClockCntlGmuGx = 0x00118;   // RBBM_CLOCK_CNTL_GMU_GX
inline constexpr uint32_t kRbbmClockDelayGmuGx = 0x00119;   // RBBM_CLOCK_DELAY_GMU_GX
inline constexpr uint32_t kRbbmClockHystGmuGx = 0x0011a;   // RBBM_CLOCK_HYST_GMU_GX
inline constexpr uint32_t kRbbmClockModeHlsq = 0x0011b;   // RBBM_CLOCK_MODE_HLSQ
inline constexpr uint32_t kRbbmClockDelayHlsq = 0x0011c;   // RBBM_CLOCK_DELAY_HLSQ
inline constexpr uint32_t kRbbmClockHystHlsq = 0x0011d;   // RBBM_CLOCK_HYST_HLSQ
inline constexpr uint32_t kRbbmClockCntlTexFche = 0x00120;   // RBBM_CLOCK_CNTL_TEX_FCHE
inline constexpr uint32_t kRbbmClockDelayTexFche = 0x00121;   // RBBM_CLOCK_DELAY_TEX_FCHE
inline constexpr uint32_t kRbbmClockHystTexFche = 0x00122;   // RBBM_CLOCK_HYST_TEX_FCHE
inline constexpr uint32_t kRbbmClockCntlFche = 0x00123;   // RBBM_CLOCK_CNTL_FCHE
inline constexpr uint32_t kRbbmClockDelayFche = 0x00124;   // RBBM_CLOCK_DELAY_FCHE
inline constexpr uint32_t kRbbmClockHystFche = 0x00125;   // RBBM_CLOCK_HYST_FCHE
inline constexpr uint32_t kRbbmClockCntlMhub = 0x00126;   // RBBM_CLOCK_CNTL_MHUB
inline constexpr uint32_t kRbbmClockDelayMhub = 0x00127;   // RBBM_CLOCK_DELAY_MHUB
inline constexpr uint32_t kRbbmClockHystMhub = 0x00128;   // RBBM_CLOCK_HYST_MHUB
inline constexpr uint32_t kRbbmClockDelayGlc = 0x00129;   // RBBM_CLOCK_DELAY_GLC
inline constexpr uint32_t kRbbmClockHystGlc = 0x0012a;   // RBBM_CLOCK_HYST_GLC
inline constexpr uint32_t kRbbmClockCntlGlc = 0x0012b;   // RBBM_CLOCK_CNTL_GLC
inline constexpr uint32_t kRbbmInt0Status = 0x00201;   // RBBM_INT_0_STATUS
inline constexpr Field kRbbmInt0Status_RbbmGpuIdle{0, 1};
inline constexpr Field kRbbmInt0Status_CpAhbError{1, 1};
inline constexpr Field kRbbmInt0Status_RbbmAtbAsyncfifoOverflow{6, 1};
inline constexpr Field kRbbmInt0Status_RbbmGpcError{7, 1};
inline constexpr Field kRbbmInt0Status_CpSw{8, 1};
inline constexpr Field kRbbmInt0Status_CpHwError{9, 1};
inline constexpr Field kRbbmInt0Status_CpCcuFlushDepthTs{10, 1};
inline constexpr Field kRbbmInt0Status_CpCcuFlushColorTs{11, 1};
inline constexpr Field kRbbmInt0Status_CpCcuResolveTs{12, 1};
inline constexpr Field kRbbmInt0Status_CpIb2{13, 1};
inline constexpr Field kRbbmInt0Status_CpIb1{14, 1};
inline constexpr Field kRbbmInt0Status_CpRb{15, 1};
inline constexpr Field kRbbmInt0Status_CpRbDoneTs{17, 1};
inline constexpr Field kRbbmInt0Status_CpWtDoneTs{18, 1};
inline constexpr Field kRbbmInt0Status_CpCacheFlushTs{20, 1};
inline constexpr Field kRbbmInt0Status_RbbmAtbBusOverflow{22, 1};
inline constexpr Field kRbbmInt0Status_RbbmHangDetect{23, 1};
inline constexpr Field kRbbmInt0Status_UcheOobAccess{24, 1};
inline constexpr Field kRbbmInt0Status_UcheTrapIntr{25, 1};
inline constexpr Field kRbbmInt0Status_DebbusIntr0{26, 1};
inline constexpr Field kRbbmInt0Status_DebbusIntr1{27, 1};
inline constexpr Field kRbbmInt0Status_IsdbCpuIrq{30, 1};
inline constexpr Field kRbbmInt0Status_IsdbUnderDebug{31, 1};
inline constexpr uint32_t kRbbmStatus = 0x00210;   // RBBM_STATUS
inline constexpr Field kRbbmStatus_GpuBusyIgnAhb{23, 1};
inline constexpr Field kRbbmStatus_GpuBusyIgnAhbCp{22, 1};
inline constexpr Field kRbbmStatus_HlsqBusy{21, 1};
inline constexpr Field kRbbmStatus_VscBusy{20, 1};
inline constexpr Field kRbbmStatus_Tpl1Busy{19, 1};
inline constexpr Field kRbbmStatus_SpBusy{18, 1};
inline constexpr Field kRbbmStatus_UcheBusy{17, 1};
inline constexpr Field kRbbmStatus_VpcBusy{16, 1};
inline constexpr Field kRbbmStatus_VfdBusy{15, 1};
inline constexpr Field kRbbmStatus_TessBusy{14, 1};
inline constexpr Field kRbbmStatus_PcVsdBusy{13, 1};
inline constexpr Field kRbbmStatus_PcDcallBusy{12, 1};
inline constexpr Field kRbbmStatus_ComDcomBusy{11, 1};
inline constexpr Field kRbbmStatus_LrzBusy{10, 1};
inline constexpr Field kRbbmStatus_A2dBusy{9, 1};
inline constexpr Field kRbbmStatus_CcuBusy{8, 1};
inline constexpr Field kRbbmStatus_RbBusy{7, 1};
inline constexpr Field kRbbmStatus_RasBusy{6, 1};
inline constexpr Field kRbbmStatus_TseBusy{5, 1};
inline constexpr Field kRbbmStatus_VbifBusy{4, 1};
inline constexpr Field kRbbmStatus_GfxDbgcBusy{3, 1};
inline constexpr Field kRbbmStatus_CpBusy{2, 1};
inline constexpr Field kRbbmStatus_CpAhbBusyCpMaster{1, 1};
inline constexpr Field kRbbmStatus_CpAhbBusyCxMaster{0, 1};
inline constexpr uint32_t kRbbmStatus1 = 0x00211;   // RBBM_STATUS1
inline constexpr uint32_t kRbbmStatus2 = 0x00212;   // RBBM_STATUS2
inline constexpr uint32_t kRbbmStatus3 = 0x00213;   // RBBM_STATUS3
inline constexpr Field kRbbmStatus3_SmmuStalledOnFault{24, 1};
inline constexpr uint32_t kRbbmVbifGxResetStatus = 0x00215;   // RBBM_VBIF_GX_RESET_STATUS
inline constexpr uint32_t kRbbmPerfctrCp = 0x00400;   // RBBM_PERFCTR_CP[14] (stride 0x2)
inline constexpr uint32_t kRbbmPerfctrCpCount = 14, kRbbmPerfctrCpStride = 2;
inline constexpr uint32_t kRbbmPerfctrRbbm = 0x0041c;   // RBBM_PERFCTR_RBBM[4] (stride 0x2)
inline constexpr uint32_t kRbbmPerfctrRbbmCount = 4, kRbbmPerfctrRbbmStride = 2;
inline constexpr uint32_t kRbbmPerfctrPc = 0x00424;   // RBBM_PERFCTR_PC[8] (stride 0x2)
inline constexpr uint32_t kRbbmPerfctrPcCount = 8, kRbbmPerfctrPcStride = 2;
inline constexpr uint32_t kRbbmPerfctrVfd = 0x00434;   // RBBM_PERFCTR_VFD[8] (stride 0x2)
inline constexpr uint32_t kRbbmPerfctrVfdCount = 8, kRbbmPerfctrVfdStride = 2;
inline constexpr uint32_t kRbbmPerfctrHlsq = 0x00444;   // RBBM_PERFCTR_HLSQ[6] (stride 0x2)
inline constexpr uint32_t kRbbmPerfctrHlsqCount = 6, kRbbmPerfctrHlsqStride = 2;
inline constexpr uint32_t kRbbmPerfctrVpc = 0x00450;   // RBBM_PERFCTR_VPC[6] (stride 0x2)
inline constexpr uint32_t kRbbmPerfctrVpcCount = 6, kRbbmPerfctrVpcStride = 2;
inline constexpr uint32_t kRbbmPerfctrCcu = 0x0045c;   // RBBM_PERFCTR_CCU[5] (stride 0x2)
inline constexpr uint32_t kRbbmPerfctrCcuCount = 5, kRbbmPerfctrCcuStride = 2;
inline constexpr uint32_t kRbbmPerfctrTse = 0x00466;   // RBBM_PERFCTR_TSE[4] (stride 0x2)
inline constexpr uint32_t kRbbmPerfctrTseCount = 4, kRbbmPerfctrTseStride = 2;
inline constexpr uint32_t kRbbmPerfctrRas = 0x0046e;   // RBBM_PERFCTR_RAS[4] (stride 0x2)
inline constexpr uint32_t kRbbmPerfctrRasCount = 4, kRbbmPerfctrRasStride = 2;
inline constexpr uint32_t kRbbmPerfctrUche = 0x00476;   // RBBM_PERFCTR_UCHE[12] (stride 0x2)
inline constexpr uint32_t kRbbmPerfctrUcheCount = 12, kRbbmPerfctrUcheStride = 2;
inline constexpr uint32_t kRbbmPerfctrTp = 0x0048e;   // RBBM_PERFCTR_TP[12] (stride 0x2)
inline constexpr uint32_t kRbbmPerfctrTpCount = 12, kRbbmPerfctrTpStride = 2;
inline constexpr uint32_t kRbbmPerfctrSp = 0x004a6;   // RBBM_PERFCTR_SP[24] (stride 0x2)
inline constexpr uint32_t kRbbmPerfctrSpCount = 24, kRbbmPerfctrSpStride = 2;
inline constexpr uint32_t kRbbmPerfctrRb = 0x004d6;   // RBBM_PERFCTR_RB[8] (stride 0x2)
inline constexpr uint32_t kRbbmPerfctrRbCount = 8, kRbbmPerfctrRbStride = 2;
inline constexpr uint32_t kRbbmPerfctrVsc = 0x004e6;   // RBBM_PERFCTR_VSC[2] (stride 0x2)
inline constexpr uint32_t kRbbmPerfctrVscCount = 2, kRbbmPerfctrVscStride = 2;
inline constexpr uint32_t kRbbmPerfctrLrz = 0x004ea;   // RBBM_PERFCTR_LRZ[4] (stride 0x2)
inline constexpr uint32_t kRbbmPerfctrLrzCount = 4, kRbbmPerfctrLrzStride = 2;
inline constexpr uint32_t kRbbmPerfctrCmp = 0x004f2;   // RBBM_PERFCTR_CMP[4] (stride 0x2)
inline constexpr uint32_t kRbbmPerfctrCmpCount = 4, kRbbmPerfctrCmpStride = 2;
inline constexpr uint32_t kRbbmPerfctrCntl = 0x00500;   // RBBM_PERFCTR_CNTL
inline constexpr uint32_t kRbbmPerfctrLoadCmd0 = 0x00501;   // RBBM_PERFCTR_LOAD_CMD0
inline constexpr uint32_t kRbbmPerfctrLoadCmd1 = 0x00502;   // RBBM_PERFCTR_LOAD_CMD1
inline constexpr uint32_t kRbbmPerfctrLoadCmd2 = 0x00503;   // RBBM_PERFCTR_LOAD_CMD2
inline constexpr uint32_t kRbbmPerfctrLoadCmd3 = 0x00504;   // RBBM_PERFCTR_LOAD_CMD3
inline constexpr uint32_t kRbbmPerfctrLoadValue = 0x00505;   // RBBM_PERFCTR_LOAD_VALUE, 64-bit
inline constexpr uint32_t kRbbmPerfctrRbbmSel = 0x00507;   // RBBM_PERFCTR_RBBM_SEL[4] (stride 0x1)
inline constexpr uint32_t kRbbmPerfctrRbbmSelCount = 4, kRbbmPerfctrRbbmSelStride = 1;
inline constexpr uint32_t kRbbmPerfctrGpuBusyMasked = 0x0050b;   // RBBM_PERFCTR_GPU_BUSY_MASKED
inline constexpr uint32_t kRbbmPerfctrSramInitCmd = 0x0050e;   // RBBM_PERFCTR_SRAM_INIT_CMD
inline constexpr uint32_t kRbbmPerfctrSramInitStatus = 0x0050f;   // RBBM_PERFCTR_SRAM_INIT_STATUS
inline constexpr uint32_t kRbbmIsdbCnt = 0x00533;   // RBBM_ISDB_CNT
inline constexpr uint32_t kRbbmNcModeCntl = 0x00534;   // RBBM_NC_MODE_CNTL
inline constexpr uint32_t kRbbmPipestatIavertices = 0x00540;   // RBBM_PIPESTAT_IAVERTICES, 64-bit
inline constexpr uint32_t kRbbmPipestatIaprimitives = 0x00542;   // RBBM_PIPESTAT_IAPRIMITIVES, 64-bit
inline constexpr uint32_t kRbbmPipestatVsinvocations = 0x00544;   // RBBM_PIPESTAT_VSINVOCATIONS, 64-bit
inline constexpr uint32_t kRbbmPipestatHsinvocations = 0x00546;   // RBBM_PIPESTAT_HSINVOCATIONS, 64-bit
inline constexpr uint32_t kRbbmPipestatDsinvocations = 0x00548;   // RBBM_PIPESTAT_DSINVOCATIONS, 64-bit
inline constexpr uint32_t kRbbmPipestatGsinvocations = 0x0054a;   // RBBM_PIPESTAT_GSINVOCATIONS, 64-bit
inline constexpr uint32_t kRbbmPipestatGsprimitives = 0x0054c;   // RBBM_PIPESTAT_GSPRIMITIVES, 64-bit
inline constexpr uint32_t kRbbmPipestatCinvocations = 0x0054e;   // RBBM_PIPESTAT_CINVOCATIONS, 64-bit
inline constexpr uint32_t kRbbmPipestatCprimitives = 0x00550;   // RBBM_PIPESTAT_CPRIMITIVES, 64-bit
inline constexpr uint32_t kRbbmPipestatPsinvocations = 0x00552;   // RBBM_PIPESTAT_PSINVOCATIONS, 64-bit
inline constexpr uint32_t kRbbmPipestatCsinvocations = 0x00554;   // RBBM_PIPESTAT_CSINVOCATIONS, 64-bit
inline constexpr uint32_t kRbbmLpacGbifClientQosCntl = 0x005ff;   // RBBM_LPAC_GBIF_CLIENT_QOS_CNTL
inline constexpr uint32_t kDbgcCfgDbgbusSelA = 0x00600;   // DBGC_CFG_DBGBUS_SEL_A
inline constexpr uint32_t kDbgcCfgDbgbusSelB = 0x00601;   // DBGC_CFG_DBGBUS_SEL_B
inline constexpr uint32_t kDbgcCfgDbgbusSelC = 0x00602;   // DBGC_CFG_DBGBUS_SEL_C
inline constexpr uint32_t kDbgcCfgDbgbusSelD = 0x00603;   // DBGC_CFG_DBGBUS_SEL_D
inline constexpr Field kDbgcCfgDbgbusSelD_PingIndex{0, 8};
inline constexpr Field kDbgcCfgDbgbusSelD_PingBlkSel{8, 8};
inline constexpr uint32_t kDbgcCfgDbgbusCntlt = 0x00604;   // DBGC_CFG_DBGBUS_CNTLT
inline constexpr Field kDbgcCfgDbgbusCntlt_Traceen{0, 6};
inline constexpr Field kDbgcCfgDbgbusCntlt_Granu{12, 3};
inline constexpr Field kDbgcCfgDbgbusCntlt_Segt{28, 4};
inline constexpr uint32_t kDbgcCfgDbgbusCntlm = 0x00605;   // DBGC_CFG_DBGBUS_CNTLM
inline constexpr Field kDbgcCfgDbgbusCntlm_Enable{24, 4};
inline constexpr uint32_t kDbgcCfgDbgbusOpl = 0x00606;   // DBGC_CFG_DBGBUS_OPL
inline constexpr uint32_t kDbgcCfgDbgbusOpe = 0x00607;   // DBGC_CFG_DBGBUS_OPE
inline constexpr uint32_t kDbgcCfgDbgbusIvtl0 = 0x00608;   // DBGC_CFG_DBGBUS_IVTL_0
inline constexpr uint32_t kDbgcCfgDbgbusIvtl1 = 0x00609;   // DBGC_CFG_DBGBUS_IVTL_1
inline constexpr uint32_t kDbgcCfgDbgbusIvtl2 = 0x0060a;   // DBGC_CFG_DBGBUS_IVTL_2
inline constexpr uint32_t kDbgcCfgDbgbusIvtl3 = 0x0060b;   // DBGC_CFG_DBGBUS_IVTL_3
inline constexpr uint32_t kDbgcCfgDbgbusMaskl0 = 0x0060c;   // DBGC_CFG_DBGBUS_MASKL_0
inline constexpr uint32_t kDbgcCfgDbgbusMaskl1 = 0x0060d;   // DBGC_CFG_DBGBUS_MASKL_1
inline constexpr uint32_t kDbgcCfgDbgbusMaskl2 = 0x0060e;   // DBGC_CFG_DBGBUS_MASKL_2
inline constexpr uint32_t kDbgcCfgDbgbusMaskl3 = 0x0060f;   // DBGC_CFG_DBGBUS_MASKL_3
inline constexpr uint32_t kDbgcCfgDbgbusBytel0 = 0x00610;   // DBGC_CFG_DBGBUS_BYTEL_0
inline constexpr Field kDbgcCfgDbgbusBytel0_Bytel0{0, 4};
inline constexpr Field kDbgcCfgDbgbusBytel0_Bytel1{4, 4};
inline constexpr Field kDbgcCfgDbgbusBytel0_Bytel2{8, 4};
inline constexpr Field kDbgcCfgDbgbusBytel0_Bytel3{12, 4};
inline constexpr Field kDbgcCfgDbgbusBytel0_Bytel4{16, 4};
inline constexpr Field kDbgcCfgDbgbusBytel0_Bytel5{20, 4};
inline constexpr Field kDbgcCfgDbgbusBytel0_Bytel6{24, 4};
inline constexpr Field kDbgcCfgDbgbusBytel0_Bytel7{28, 4};
inline constexpr uint32_t kDbgcCfgDbgbusBytel1 = 0x00611;   // DBGC_CFG_DBGBUS_BYTEL_1
inline constexpr Field kDbgcCfgDbgbusBytel1_Bytel8{0, 4};
inline constexpr Field kDbgcCfgDbgbusBytel1_Bytel9{4, 4};
inline constexpr Field kDbgcCfgDbgbusBytel1_Bytel10{8, 4};
inline constexpr Field kDbgcCfgDbgbusBytel1_Bytel11{12, 4};
inline constexpr Field kDbgcCfgDbgbusBytel1_Bytel12{16, 4};
inline constexpr Field kDbgcCfgDbgbusBytel1_Bytel13{20, 4};
inline constexpr Field kDbgcCfgDbgbusBytel1_Bytel14{24, 4};
inline constexpr Field kDbgcCfgDbgbusBytel1_Bytel15{28, 4};
inline constexpr uint32_t kDbgcCfgDbgbusIvte0 = 0x00612;   // DBGC_CFG_DBGBUS_IVTE_0
inline constexpr uint32_t kDbgcCfgDbgbusIvte1 = 0x00613;   // DBGC_CFG_DBGBUS_IVTE_1
inline constexpr uint32_t kDbgcCfgDbgbusIvte2 = 0x00614;   // DBGC_CFG_DBGBUS_IVTE_2
inline constexpr uint32_t kDbgcCfgDbgbusIvte3 = 0x00615;   // DBGC_CFG_DBGBUS_IVTE_3
inline constexpr uint32_t kDbgcCfgDbgbusMaske0 = 0x00616;   // DBGC_CFG_DBGBUS_MASKE_0
inline constexpr uint32_t kDbgcCfgDbgbusMaske1 = 0x00617;   // DBGC_CFG_DBGBUS_MASKE_1
inline constexpr uint32_t kDbgcCfgDbgbusMaske2 = 0x00618;   // DBGC_CFG_DBGBUS_MASKE_2
inline constexpr uint32_t kDbgcCfgDbgbusMaske3 = 0x00619;   // DBGC_CFG_DBGBUS_MASKE_3
inline constexpr uint32_t kDbgcCfgDbgbusNibblee = 0x0061a;   // DBGC_CFG_DBGBUS_NIBBLEE
inline constexpr uint32_t kDbgcCfgDbgbusPtrc0 = 0x0061b;   // DBGC_CFG_DBGBUS_PTRC0
inline constexpr uint32_t kDbgcCfgDbgbusPtrc1 = 0x0061c;   // DBGC_CFG_DBGBUS_PTRC1
inline constexpr uint32_t kDbgcCfgDbgbusLoadreg = 0x0061d;   // DBGC_CFG_DBGBUS_LOADREG
inline constexpr uint32_t kDbgcCfgDbgbusIdx = 0x0061e;   // DBGC_CFG_DBGBUS_IDX
inline constexpr uint32_t kDbgcCfgDbgbusClrc = 0x0061f;   // DBGC_CFG_DBGBUS_CLRC
inline constexpr uint32_t kDbgcCfgDbgbusLoadivt = 0x00620;   // DBGC_CFG_DBGBUS_LOADIVT
inline constexpr uint32_t kDbgcVbifDbgCntl = 0x00621;   // DBGC_VBIF_DBG_CNTL
inline constexpr uint32_t kDbgcDbgLoHiGpio = 0x00622;   // DBGC_DBG_LO_HI_GPIO
inline constexpr uint32_t kDbgcExtTraceBusCntl = 0x00623;   // DBGC_EXT_TRACE_BUS_CNTL
inline constexpr uint32_t kDbgcReadAhbThroughDbg = 0x00624;   // DBGC_READ_AHB_THROUGH_DBG
inline constexpr uint32_t kDbgcCfgDbgbusEventLogic = 0x00625;   // DBGC_CFG_DBGBUS_EVENT_LOGIC
inline constexpr uint32_t kDbgcCfgDbgbusOver = 0x00626;   // DBGC_CFG_DBGBUS_OVER
inline constexpr uint32_t kDbgcCfgDbgbusCount0 = 0x00627;   // DBGC_CFG_DBGBUS_COUNT0
inline constexpr uint32_t kDbgcCfgDbgbusCount1 = 0x00628;   // DBGC_CFG_DBGBUS_COUNT1
inline constexpr uint32_t kDbgcCfgDbgbusCount2 = 0x00629;   // DBGC_CFG_DBGBUS_COUNT2
inline constexpr uint32_t kDbgcCfgDbgbusCount3 = 0x0062a;   // DBGC_CFG_DBGBUS_COUNT3
inline constexpr uint32_t kDbgcCfgDbgbusCount4 = 0x0062b;   // DBGC_CFG_DBGBUS_COUNT4
inline constexpr uint32_t kDbgcCfgDbgbusCount5 = 0x0062c;   // DBGC_CFG_DBGBUS_COUNT5
inline constexpr uint32_t kDbgcCfgDbgbusTraceAddr = 0x0062d;   // DBGC_CFG_DBGBUS_TRACE_ADDR
inline constexpr uint32_t kDbgcCfgDbgbusTraceBuf0 = 0x0062e;   // DBGC_CFG_DBGBUS_TRACE_BUF0
inline constexpr uint32_t kDbgcCfgDbgbusTraceBuf1 = 0x0062f;   // DBGC_CFG_DBGBUS_TRACE_BUF1
inline constexpr uint32_t kDbgcCfgDbgbusTraceBuf2 = 0x00630;   // DBGC_CFG_DBGBUS_TRACE_BUF2
inline constexpr uint32_t kDbgcCfgDbgbusTraceBuf3 = 0x00631;   // DBGC_CFG_DBGBUS_TRACE_BUF3
inline constexpr uint32_t kDbgcCfgDbgbusTraceBuf4 = 0x00632;   // DBGC_CFG_DBGBUS_TRACE_BUF4
inline constexpr uint32_t kDbgcCfgDbgbusMisr0 = 0x00633;   // DBGC_CFG_DBGBUS_MISR0
inline constexpr uint32_t kDbgcCfgDbgbusMisr1 = 0x00634;   // DBGC_CFG_DBGBUS_MISR1
inline constexpr uint32_t kDbgcEvtCfg = 0x00635;   // DBGC_EVT_CFG
inline constexpr uint32_t kDbgcEvtIntfSel0 = 0x00636;   // DBGC_EVT_INTF_SEL_0
inline constexpr uint32_t kDbgcEvtIntfSel1 = 0x00637;   // DBGC_EVT_INTF_SEL_1
inline constexpr uint32_t kDbgcEvtSliceCfg = 0x00638;   // DBGC_EVT_SLICE_CFG
inline constexpr uint32_t kDbgcQdssTimestamp0 = 0x00639;   // DBGC_QDSS_TIMESTAMP_0
inline constexpr uint32_t kDbgcQdssTimestamp1 = 0x0063a;   // DBGC_QDSS_TIMESTAMP_1
inline constexpr uint32_t kDbgcEcoCntl = 0x0063b;   // DBGC_ECO_CNTL
inline constexpr uint32_t kDbgcAhbDbgCntl = 0x0063c;   // DBGC_AHB_DBG_CNTL
inline constexpr uint32_t kDbgcEvtIntfSel2 = 0x0063d;   // DBGC_EVT_INTF_SEL_2
inline constexpr uint32_t kDbgcCfgDbgbusPongSelA = 0x00640;   // DBGC_CFG_DBGBUS_PONG_SEL_A
inline constexpr uint32_t kDbgcCfgDbgbusPongSelB = 0x00641;   // DBGC_CFG_DBGBUS_PONG_SEL_B
inline constexpr uint32_t kDbgcCfgDbgbusPongSelC = 0x00642;   // DBGC_CFG_DBGBUS_PONG_SEL_C
inline constexpr uint32_t kDbgcCfgDbgbusPongSelD = 0x00643;   // DBGC_CFG_DBGBUS_PONG_SEL_D
inline constexpr uint32_t kDbgcCfgDbgbusMiscMode = 0x00644;   // DBGC_CFG_DBGBUS_MISC_MODE
inline constexpr uint32_t kDbgcEvtIntfSel30 = 0x00650;   // DBGC_EVT_INTF_SEL_3_0
inline constexpr uint32_t kDbgcEvtIntfSel31 = 0x00651;   // DBGC_EVT_INTF_SEL_3_1
inline constexpr uint32_t kDbgcEvtIntfSel32 = 0x00652;   // DBGC_EVT_INTF_SEL_3_2
inline constexpr uint32_t kDbgcEvtIntfSel33 = 0x00653;   // DBGC_EVT_INTF_SEL_3_3
inline constexpr uint32_t kDbgcEvtIntfSel34 = 0x00654;   // DBGC_EVT_INTF_SEL_3_4
inline constexpr uint32_t kDbgcEvtIntfSel35 = 0x00655;   // DBGC_EVT_INTF_SEL_3_5
inline constexpr uint32_t kDbgcTraceBufferStatus = 0x00660;   // DBGC_TRACE_BUFFER_STATUS
inline constexpr uint32_t kDbgcTraceBufferCmd = 0x00661;   // DBGC_TRACE_BUFFER_CMD
inline constexpr uint32_t kDbgcDbgTraceBufferRdAddr = 0x00662;   // DBGC_DBG_TRACE_BUFFER_RD_ADDR
inline constexpr uint32_t kDbgcDbgTraceBufferRdData = 0x00663;   // DBGC_DBG_TRACE_BUFFER_RD_DATA
inline constexpr uint32_t kDbgcTraceBufferAtbRdStatus = 0x00664;   // DBGC_TRACE_BUFFER_ATB_RD_STATUS
inline constexpr uint32_t kDbgcSmmuFaultBlockHaltCfg = 0x00665;   // DBGC_SMMU_FAULT_BLOCK_HALT_CFG
inline constexpr uint32_t kDbgcDbgLopcSbRdAddr = 0x00666;   // DBGC_DBG_LOPC_SB_RD_ADDR
inline constexpr uint32_t kDbgcDbgLopcSbRdData = 0x00667;   // DBGC_DBG_LOPC_SB_RD_DATA
inline constexpr uint32_t kDbgcDbgLopcSbWrAddr = 0x00668;   // DBGC_DBG_LOPC_SB_WR_ADDR
inline constexpr uint32_t kDbgcDbgLopcSbWrData = 0x00669;   // DBGC_DBG_LOPC_SB_WR_DATA
inline constexpr uint32_t kDbgcInterruptStatus = 0x0066a;   // DBGC_INTERRUPT_STATUS
inline constexpr uint32_t kDbgcGbifDbgBase = 0x00680;   // DBGC_GBIF_DBG_BASE, 64-bit
inline constexpr uint32_t kDbgcGbifDbgBuffSize = 0x00682;   // DBGC_GBIF_DBG_BUFF_SIZE
inline constexpr uint32_t kDbgcGbifDbgCntl = 0x00683;   // DBGC_GBIF_DBG_CNTL
inline constexpr uint32_t kDbgcGbifDbgCmd = 0x00684;   // DBGC_GBIF_DBG_CMD
inline constexpr uint32_t kDbgcGbifDbgStatus = 0x00685;   // DBGC_GBIF_DBG_STATUS
inline constexpr uint32_t kCpRbBase = 0x00800;   // CP_RB_BASE, 64-bit
inline constexpr uint32_t kCpRbCntl = 0x00802;   // CP_RB_CNTL
inline constexpr uint32_t kCpRbRptrAddr = 0x00804;   // CP_RB_RPTR_ADDR, 64-bit
inline constexpr uint32_t kCpRbRptr = 0x00806;   // CP_RB_RPTR
inline constexpr uint32_t kCpRbWptr = 0x00807;   // CP_RB_WPTR
inline constexpr uint32_t kCpSqeCntl = 0x00808;   // CP_SQE_CNTL
inline constexpr uint32_t kCpCp2gmuStatus = 0x00812;   // CP_CP2GMU_STATUS
inline constexpr Field kCpCp2gmuStatus_Ifpc{0, 1};
inline constexpr uint32_t kCpHwFault = 0x00821;   // CP_HW_FAULT
inline constexpr uint32_t kCpInterruptStatus = 0x00823;   // CP_INTERRUPT_STATUS
inline constexpr Field kCpInterruptStatus_CpOpcodeError{0, 1};
inline constexpr Field kCpInterruptStatus_CpUcodeError{1, 1};
inline constexpr Field kCpInterruptStatus_CpHwFaultError{2, 1};
inline constexpr Field kCpInterruptStatus_CpRegisterProtectionError{4, 1};
inline constexpr Field kCpInterruptStatus_CpAhbError{5, 1};
inline constexpr Field kCpInterruptStatus_CpVsdParityError{6, 1};
inline constexpr Field kCpInterruptStatus_CpIllegalInstrError{7, 1};
inline constexpr uint32_t kCpProtectStatus = 0x00824;   // CP_PROTECT_STATUS
inline constexpr Field kCpProtectStatus_Addr{0, 18};
inline constexpr Field kCpProtectStatus_Read{20, 1};
inline constexpr Field kCpProtectStatus_CpHalted{21, 1};
inline constexpr Field kCpProtectStatus_AccessViolation{22, 1};
inline constexpr uint32_t kCpStatus1 = 0x00825;   // CP_STATUS_1
inline constexpr uint32_t kCpSqeInstrBase = 0x00830;   // CP_SQE_INSTR_BASE, 64-bit
inline constexpr uint32_t kCpMiscCntl = 0x00840;   // CP_MISC_CNTL
inline constexpr uint32_t kCpChickenDbg = 0x00841;   // CP_CHICKEN_DBG
inline constexpr uint32_t kCpAddrModeCntl = 0x00842;   // CP_ADDR_MODE_CNTL
inline constexpr uint32_t kCpDbgEcoCntl = 0x00843;   // CP_DBG_ECO_CNTL
inline constexpr uint32_t kCpAprivCntl = 0x00844;   // CP_APRIV_CNTL
inline constexpr Field kCpAprivCntl_Cdwrite{6, 1};
inline constexpr Field kCpAprivCntl_Cdread{5, 1};
inline constexpr Field kCpAprivCntl_Scratchwt{4, 1};
inline constexpr Field kCpAprivCntl_Rbrpwb{3, 1};
inline constexpr Field kCpAprivCntl_Rbprivlevel{2, 1};
inline constexpr Field kCpAprivCntl_Rbfetch{1, 1};
inline constexpr Field kCpAprivCntl_Icache{0, 1};
inline constexpr uint32_t kCpProtectCntl = 0x0084f;   // CP_PROTECT_CNTL
inline constexpr Field kCpProtectCntl_LastSpanInfRange{3, 1};
inline constexpr Field kCpProtectCntl_AccessFaultOnViolEn{1, 1};
inline constexpr Field kCpProtectCntl_AccessProtEn{0, 1};
inline constexpr uint32_t kCpProtect = 0x00850;   // CP_PROTECT[i].REG
inline constexpr uint32_t kCpProtectCount = 32, kCpProtectStride = 1;
inline constexpr Field kCpProtect_BaseAddr{0, 18};
inline constexpr Field kCpProtect_MaskLen{18, 13};
inline constexpr Field kCpProtect_Read{31, 1};
inline constexpr uint32_t kCpScratch = 0x00883;   // CP_SCRATCH[i].REG
inline constexpr uint32_t kCpScratchCount = 8, kCpScratchStride = 1;
inline constexpr uint32_t kCpContextSwitchCntl = 0x008a0;   // CP_CONTEXT_SWITCH_CNTL
inline constexpr Field kCpContextSwitchCntl_Stop{0, 1};
inline constexpr Field kCpContextSwitchCntl_Level{6, 2};
inline constexpr Field kCpContextSwitchCntl_UsesGmem{8, 1};
inline constexpr Field kCpContextSwitchCntl_SkipSaveRestore{9, 1};
inline constexpr uint32_t kCpContextSwitchSmmuInfo = 0x008a1;   // CP_CONTEXT_SWITCH_SMMU_INFO, 64-bit
inline constexpr uint32_t kCpContextSwitchPrivNonSecureRestoreAddr = 0x008a3;   // CP_CONTEXT_SWITCH_PRIV_NON_SECURE_RESTORE_ADDR, 64-bit
inline constexpr uint32_t kCpContextSwitchPrivSecureRestoreAddr = 0x008a5;   // CP_CONTEXT_SWITCH_PRIV_SECURE_RESTORE_ADDR, 64-bit
inline constexpr uint32_t kCpContextSwitchNonPrivRestoreAddr = 0x008a7;   // CP_CONTEXT_SWITCH_NON_PRIV_RESTORE_ADDR, 64-bit
inline constexpr uint32_t kCpPreemptThreshold = 0x008c0;   // CP_PREEMPT_THRESHOLD
inline constexpr uint32_t kCpRoqThresholds1 = 0x008c1;   // CP_ROQ_THRESHOLDS_1
inline constexpr Field kCpRoqThresholds1_MrbStart{0, 8};
inline constexpr uint32_t kCpRoqThresholds1_MrbStartShr = 2;
inline constexpr Field kCpRoqThresholds1_VsdStart{8, 8};
inline constexpr uint32_t kCpRoqThresholds1_VsdStartShr = 2;
inline constexpr Field kCpRoqThresholds1_Ib1Start{16, 8};
inline constexpr uint32_t kCpRoqThresholds1_Ib1StartShr = 2;
inline constexpr Field kCpRoqThresholds1_Ib2Start{24, 8};
inline constexpr uint32_t kCpRoqThresholds1_Ib2StartShr = 2;
inline constexpr uint32_t kCpRoqThresholds2 = 0x008c2;   // CP_ROQ_THRESHOLDS_2
inline constexpr Field kCpRoqThresholds2_SdsStart{0, 9};
inline constexpr uint32_t kCpRoqThresholds2_SdsStartShr = 2;
inline constexpr Field kCpRoqThresholds2_RoqSize{16, 16};
inline constexpr uint32_t kCpRoqThresholds2_RoqSizeShr = 2;
inline constexpr uint32_t kCpMemPoolSize = 0x008c3;   // CP_MEM_POOL_SIZE
inline constexpr uint32_t kCpPerfctrCpSel = 0x008d0;   // CP_PERFCTR_CP_SEL[14] (stride 0x1)
inline constexpr uint32_t kCpPerfctrCpSelCount = 14, kCpPerfctrCpSelStride = 1;
inline constexpr uint32_t kCpCrashDumpScriptBase = 0x00900;   // CP_CRASH_DUMP_SCRIPT_BASE, 64-bit
inline constexpr uint32_t kCpCrashDumpCntl = 0x00902;   // CP_CRASH_DUMP_CNTL
inline constexpr uint32_t kCpCrashDumpStatus = 0x00903;   // CP_CRASH_DUMP_STATUS
inline constexpr uint32_t kCpSqeStatAddr = 0x00908;   // CP_SQE_STAT_ADDR
inline constexpr uint32_t kCpSqeStatData = 0x00909;   // CP_SQE_STAT_DATA
inline constexpr uint32_t kCpDrawStateAddr = 0x0090a;   // CP_DRAW_STATE_ADDR
inline constexpr uint32_t kCpDrawStateData = 0x0090b;   // CP_DRAW_STATE_DATA
inline constexpr uint32_t kCpRoqDbgAddr = 0x0090c;   // CP_ROQ_DBG_ADDR
inline constexpr uint32_t kCpRoqDbgData = 0x0090d;   // CP_ROQ_DBG_DATA
inline constexpr uint32_t kCpMemPoolDbgAddr = 0x0090e;   // CP_MEM_POOL_DBG_ADDR
inline constexpr uint32_t kCpMemPoolDbgData = 0x0090f;   // CP_MEM_POOL_DBG_DATA
inline constexpr uint32_t kCpSqeUcodeDbgAddr = 0x00910;   // CP_SQE_UCODE_DBG_ADDR
inline constexpr uint32_t kCpSqeUcodeDbgData = 0x00911;   // CP_SQE_UCODE_DBG_DATA
inline constexpr uint32_t kCpIb1Base = 0x00928;   // CP_IB1_BASE, 64-bit
inline constexpr uint32_t kCpIb1RemSize = 0x0092a;   // CP_IB1_REM_SIZE
inline constexpr uint32_t kCpIb2Base = 0x0092b;   // CP_IB2_BASE, 64-bit
inline constexpr uint32_t kCpIb2RemSize = 0x0092d;   // CP_IB2_REM_SIZE
inline constexpr uint32_t kCpSdsBase = 0x0092e;   // CP_SDS_BASE, 64-bit
inline constexpr uint32_t kCpSdsRemSize = 0x00930;   // CP_SDS_REM_SIZE
inline constexpr uint32_t kCpMrbBase = 0x00931;   // CP_MRB_BASE, 64-bit
inline constexpr uint32_t kCpMrbRemSize = 0x00933;   // CP_MRB_REM_SIZE
inline constexpr uint32_t kCpVsdBase = 0x00934;   // CP_VSD_BASE, 64-bit
inline constexpr uint32_t kCpRoqRbStatus = 0x00939;   // CP_ROQ_RB_STATUS
inline constexpr Field kCpRoqRbStatus_Rptr{0, 10};
inline constexpr Field kCpRoqRbStatus_Wptr{16, 10};
inline constexpr uint32_t kCpRoqIb1Status = 0x0093a;   // CP_ROQ_IB1_STATUS
inline constexpr Field kCpRoqIb1Status_Rptr{0, 10};
inline constexpr Field kCpRoqIb1Status_Wptr{16, 10};
inline constexpr uint32_t kCpRoqIb2Status = 0x0093b;   // CP_ROQ_IB2_STATUS
inline constexpr Field kCpRoqIb2Status_Rptr{0, 10};
inline constexpr Field kCpRoqIb2Status_Wptr{16, 10};
inline constexpr uint32_t kCpRoqSdsStatus = 0x0093c;   // CP_ROQ_SDS_STATUS
inline constexpr Field kCpRoqSdsStatus_Rptr{0, 10};
inline constexpr Field kCpRoqSdsStatus_Wptr{16, 10};
inline constexpr uint32_t kCpRoqMrbStatus = 0x0093d;   // CP_ROQ_MRB_STATUS
inline constexpr Field kCpRoqMrbStatus_Rptr{0, 10};
inline constexpr Field kCpRoqMrbStatus_Wptr{16, 10};
inline constexpr uint32_t kCpRoqVsdStatus = 0x0093e;   // CP_ROQ_VSD_STATUS
inline constexpr Field kCpRoqVsdStatus_Rptr{0, 10};
inline constexpr Field kCpRoqVsdStatus_Wptr{16, 10};
inline constexpr uint32_t kCpIb1InitSize = 0x00943;   // CP_IB1_INIT_SIZE
inline constexpr uint32_t kCpIb2InitSize = 0x00944;   // CP_IB2_INIT_SIZE
inline constexpr uint32_t kCpSdsInitSize = 0x00945;   // CP_SDS_INIT_SIZE
inline constexpr uint32_t kCpMrbInitSize = 0x00946;   // CP_MRB_INIT_SIZE
inline constexpr uint32_t kCpVsdInitSize = 0x00947;   // CP_VSD_INIT_SIZE
inline constexpr uint32_t kCpRoqAvailRb = 0x00948;   // CP_ROQ_AVAIL_RB
inline constexpr Field kCpRoqAvailRb_Rem{16, 16};
inline constexpr uint32_t kCpRoqAvailIb1 = 0x00949;   // CP_ROQ_AVAIL_IB1
inline constexpr Field kCpRoqAvailIb1_Rem{16, 16};
inline constexpr uint32_t kCpRoqAvailIb2 = 0x0094a;   // CP_ROQ_AVAIL_IB2
inline constexpr Field kCpRoqAvailIb2_Rem{16, 16};
inline constexpr uint32_t kCpRoqAvailSds = 0x0094b;   // CP_ROQ_AVAIL_SDS
inline constexpr Field kCpRoqAvailSds_Rem{16, 16};
inline constexpr uint32_t kCpRoqAvailMrb = 0x0094c;   // CP_ROQ_AVAIL_MRB
inline constexpr Field kCpRoqAvailMrb_Rem{16, 16};
inline constexpr uint32_t kCpRoqAvailVsd = 0x0094d;   // CP_ROQ_AVAIL_VSD
inline constexpr Field kCpRoqAvailVsd_Rem{16, 16};
inline constexpr uint32_t kCpAlwaysOnCounter = 0x00980;   // CP_ALWAYS_ON_COUNTER, 64-bit
inline constexpr uint32_t kCpAlwaysOnContext = 0x00982;   // CP_ALWAYS_ON_CONTEXT, 64-bit
inline constexpr uint32_t kCpAhbCntl = 0x0098d;   // CP_AHB_CNTL
inline constexpr uint32_t kCpApertureCntlHost = 0x00a00;   // CP_APERTURE_CNTL_HOST
inline constexpr uint32_t kCpApertureCntlSqe = 0x00a01;   // CP_APERTURE_CNTL_SQE
inline constexpr uint32_t kCpApertureCntlCd = 0x00a03;   // CP_APERTURE_CNTL_CD
inline constexpr uint32_t kCpLpacSqeCntl = 0x00b81;   // CP_LPAC_SQE_CNTL
inline constexpr uint32_t kCpLpacSqeInstrBase = 0x00b82;   // CP_LPAC_SQE_INSTR_BASE, 64-bit
inline constexpr uint32_t kVscDbgEcoCntl = 0x00c00;   // VSC_DBG_ECO_CNTL
inline constexpr uint32_t kVscAddrModeCntl = 0x00c01;   // VSC_ADDR_MODE_CNTL
inline constexpr uint32_t kVscBinSize = 0x00c02;   // VSC_BIN_SIZE, usage cmd
inline constexpr Field kVscBinSize_Binw{0, 8};
inline constexpr uint32_t kVscBinSize_BinwShr = 5;
inline constexpr Field kVscBinSize_Binh{8, 9};
inline constexpr uint32_t kVscBinSize_BinhShr = 4;
inline constexpr uint32_t kVscSizeBase = 0x00c03;   // VSC_SIZE_BASE, 64-bit, usage cmd
inline constexpr uint32_t kVscExpandedBinCntl = 0x00c06;   // VSC_EXPANDED_BIN_CNTL, usage cmd
inline constexpr Field kVscExpandedBinCntl_Nx{1, 10};
inline constexpr Field kVscExpandedBinCntl_Ny{11, 10};
inline constexpr uint32_t kVscPipeConfig = 0x00c10;   // VSC_PIPE_CONFIG[i].REG, usage cmd
inline constexpr uint32_t kVscPipeConfigCount = 32, kVscPipeConfigStride = 1;
inline constexpr Field kVscPipeConfig_X{0, 10};
inline constexpr Field kVscPipeConfig_Y{10, 10};
inline constexpr Field kVscPipeConfig_W{20, 6};
inline constexpr Field kVscPipeConfig_H{26, 6};
inline constexpr uint32_t kVscPipeDataPrimBase = 0x00c30;   // VSC_PIPE_DATA_PRIM_BASE, 64-bit, usage cmd
inline constexpr uint32_t kVscPipeDataPrimStride = 0x00c32;   // VSC_PIPE_DATA_PRIM_STRIDE, usage cmd
inline constexpr uint32_t kVscPipeDataPrimLength = 0x00c33;   // VSC_PIPE_DATA_PRIM_LENGTH, usage cmd
inline constexpr uint32_t kVscPipeDataDrawBase = 0x00c34;   // VSC_PIPE_DATA_DRAW_BASE, 64-bit, usage cmd
inline constexpr uint32_t kVscPipeDataDrawStride = 0x00c36;   // VSC_PIPE_DATA_DRAW_STRIDE, usage cmd
inline constexpr uint32_t kVscPipeDataDrawLength = 0x00c37;   // VSC_PIPE_DATA_DRAW_LENGTH, usage cmd
inline constexpr uint32_t kVscChannelVisibility = 0x00c38;   // VSC_CHANNEL_VISIBILITY[i].REG, usage cmd
inline constexpr uint32_t kVscChannelVisibilityCount = 32, kVscChannelVisibilityStride = 1;
inline constexpr uint32_t kVscPipeDataPrimSize = 0x00c58;   // VSC_PIPE_DATA_PRIM_SIZE[i].REG, usage cmd
inline constexpr uint32_t kVscPipeDataPrimSizeCount = 32, kVscPipeDataPrimSizeStride = 1;
inline constexpr uint32_t kVscPipeDataDrawSize = 0x00c78;   // VSC_PIPE_DATA_DRAW_SIZE[i].REG, usage cmd
inline constexpr uint32_t kVscPipeDataDrawSizeCount = 32, kVscPipeDataDrawSizeStride = 1;
inline constexpr uint32_t kVscPerfctrVscSel = 0x00cd8;   // VSC_PERFCTR_VSC_SEL[2] (stride 0x1)
inline constexpr uint32_t kVscPerfctrVscSelCount = 2, kVscPerfctrVscSelStride = 1;
inline constexpr uint32_t kUcheAddrModeCntl = 0x00e00;   // UCHE_ADDR_MODE_CNTL
inline constexpr uint32_t kUcheModeCntl = 0x00e01;   // UCHE_MODE_CNTL
inline constexpr uint32_t kUcheWriteRangeMax = 0x00e05;   // UCHE_WRITE_RANGE_MAX, 64-bit
inline constexpr uint32_t kUcheWriteThruBase = 0x00e07;   // UCHE_WRITE_THRU_BASE, 64-bit
inline constexpr uint32_t kUcheTrapBase = 0x00e09;   // UCHE_TRAP_BASE, 64-bit
inline constexpr uint32_t kUcheGmemRangeMin = 0x00e0b;   // UCHE_GMEM_RANGE_MIN, 64-bit
inline constexpr uint32_t kUcheGmemRangeMax = 0x00e0d;   // UCHE_GMEM_RANGE_MAX, 64-bit
inline constexpr uint32_t kUcheUnknown0e12 = 0x00e12;   // UCHE_UNKNOWN_0E12, usage init
inline constexpr uint32_t kUcheCacheWays = 0x00e17;   // UCHE_CACHE_WAYS, usage init
inline constexpr uint32_t kUcheFilterCntl = 0x00e18;   // UCHE_FILTER_CNTL
inline constexpr uint32_t kUcheClientPf = 0x00e19;   // UCHE_CLIENT_PF, usage init
inline constexpr Field kUcheClientPf_Perfsel{0, 8};
inline constexpr uint32_t kUchePerfctrUcheSel = 0x00e1c;   // UCHE_PERFCTR_UCHE_SEL[12] (stride 0x1)
inline constexpr uint32_t kUchePerfctrUcheSelCount = 12, kUchePerfctrUcheSelStride = 1;
inline constexpr uint32_t kUcheGbifGxConfig = 0x00e3a;   // UCHE_GBIF_GX_CONFIG
inline constexpr uint32_t kUcheCmdqConfig = 0x00e3c;   // UCHE_CMDQ_CONFIG
inline constexpr uint32_t kVbifVersion = 0x03000;   // VBIF_VERSION
inline constexpr uint32_t kVbifClkon = 0x03001;   // VBIF_CLKON
inline constexpr Field kVbifClkon_ForceOnTestbus{1, 1};
inline constexpr uint32_t kVbifGateOffWrreqEn = 0x0302a;   // VBIF_GATE_OFF_WRREQ_EN
inline constexpr uint32_t kVbifXinHaltCtrl0 = 0x03080;   // VBIF_XIN_HALT_CTRL0
inline constexpr uint32_t kVbifXinHaltCtrl1 = 0x03081;   // VBIF_XIN_HALT_CTRL1
inline constexpr uint32_t kVbifTestBusOutCtrl = 0x03084;   // VBIF_TEST_BUS_OUT_CTRL
inline constexpr uint32_t kVbifTestBus1Ctrl0 = 0x03085;   // VBIF_TEST_BUS1_CTRL0
inline constexpr uint32_t kVbifTestBus1Ctrl1 = 0x03086;   // VBIF_TEST_BUS1_CTRL1
inline constexpr Field kVbifTestBus1Ctrl1_DataSel{0, 4};
inline constexpr uint32_t kVbifTestBus2Ctrl0 = 0x03087;   // VBIF_TEST_BUS2_CTRL0
inline constexpr uint32_t kVbifTestBus2Ctrl1 = 0x03088;   // VBIF_TEST_BUS2_CTRL1
inline constexpr Field kVbifTestBus2Ctrl1_DataSel{0, 9};
inline constexpr uint32_t kVbifTestBusOut = 0x0308c;   // VBIF_TEST_BUS_OUT
inline constexpr uint32_t kVbifPerfCntSel0 = 0x030d0;   // VBIF_PERF_CNT_SEL0
inline constexpr uint32_t kVbifPerfCntSel1 = 0x030d1;   // VBIF_PERF_CNT_SEL1
inline constexpr uint32_t kVbifPerfCntSel2 = 0x030d2;   // VBIF_PERF_CNT_SEL2
inline constexpr uint32_t kVbifPerfCntSel3 = 0x030d3;   // VBIF_PERF_CNT_SEL3
inline constexpr uint32_t kVbifPerfCntLow0 = 0x030d8;   // VBIF_PERF_CNT_LOW0
inline constexpr uint32_t kVbifPerfCntLow1 = 0x030d9;   // VBIF_PERF_CNT_LOW1
inline constexpr uint32_t kVbifPerfCntLow2 = 0x030da;   // VBIF_PERF_CNT_LOW2
inline constexpr uint32_t kVbifPerfCntLow3 = 0x030db;   // VBIF_PERF_CNT_LOW3
inline constexpr uint32_t kVbifPerfCntHigh0 = 0x030e0;   // VBIF_PERF_CNT_HIGH0
inline constexpr uint32_t kVbifPerfCntHigh1 = 0x030e1;   // VBIF_PERF_CNT_HIGH1
inline constexpr uint32_t kVbifPerfCntHigh2 = 0x030e2;   // VBIF_PERF_CNT_HIGH2
inline constexpr uint32_t kVbifPerfCntHigh3 = 0x030e3;   // VBIF_PERF_CNT_HIGH3
inline constexpr uint32_t kVbifPerfPwrCntEn0 = 0x03100;   // VBIF_PERF_PWR_CNT_EN0
inline constexpr uint32_t kVbifPerfPwrCntEn1 = 0x03101;   // VBIF_PERF_PWR_CNT_EN1
inline constexpr uint32_t kVbifPerfPwrCntEn2 = 0x03102;   // VBIF_PERF_PWR_CNT_EN2
inline constexpr uint32_t kVbifPerfPwrCntLow0 = 0x03110;   // VBIF_PERF_PWR_CNT_LOW0
inline constexpr uint32_t kVbifPerfPwrCntLow1 = 0x03111;   // VBIF_PERF_PWR_CNT_LOW1
inline constexpr uint32_t kVbifPerfPwrCntLow2 = 0x03112;   // VBIF_PERF_PWR_CNT_LOW2
inline constexpr uint32_t kVbifPerfPwrCntHigh0 = 0x03118;   // VBIF_PERF_PWR_CNT_HIGH0
inline constexpr uint32_t kVbifPerfPwrCntHigh1 = 0x03119;   // VBIF_PERF_PWR_CNT_HIGH1
inline constexpr uint32_t kVbifPerfPwrCntHigh2 = 0x0311a;   // VBIF_PERF_PWR_CNT_HIGH2
inline constexpr uint32_t kGbifCxConfig = 0x03c00;   // GBIF_CX_CONFIG
inline constexpr uint32_t kGbifScacheCntl0 = 0x03c01;   // GBIF_SCACHE_CNTL0
inline constexpr uint32_t kGbifScacheCntl1 = 0x03c02;   // GBIF_SCACHE_CNTL1
inline constexpr uint32_t kGbifQsbSide0 = 0x03c03;   // GBIF_QSB_SIDE0
inline constexpr uint32_t kGbifQsbSide1 = 0x03c04;   // GBIF_QSB_SIDE1
inline constexpr uint32_t kGbifQsbSide2 = 0x03c05;   // GBIF_QSB_SIDE2
inline constexpr uint32_t kGbifQsbSide3 = 0x03c06;   // GBIF_QSB_SIDE3
inline constexpr uint32_t kGbifHalt = 0x03c45;   // GBIF_HALT
inline constexpr uint32_t kGbifHaltAck = 0x03c46;   // GBIF_HALT_ACK
inline constexpr uint32_t kGbifPerfPwrCntEn = 0x03cc0;   // GBIF_PERF_PWR_CNT_EN
inline constexpr uint32_t kGbifPerfPwrCntClr = 0x03cc1;   // GBIF_PERF_PWR_CNT_CLR
inline constexpr uint32_t kGbifPerfCntSel = 0x03cc2;   // GBIF_PERF_CNT_SEL
inline constexpr uint32_t kGbifPerfPwrCntSel = 0x03cc3;   // GBIF_PERF_PWR_CNT_SEL
inline constexpr uint32_t kGbifPerfCntLow0 = 0x03cc4;   // GBIF_PERF_CNT_LOW0
inline constexpr uint32_t kGbifPerfCntLow1 = 0x03cc5;   // GBIF_PERF_CNT_LOW1
inline constexpr uint32_t kGbifPerfCntLow2 = 0x03cc6;   // GBIF_PERF_CNT_LOW2
inline constexpr uint32_t kGbifPerfCntLow3 = 0x03cc7;   // GBIF_PERF_CNT_LOW3
inline constexpr uint32_t kGbifPerfCntHigh0 = 0x03cc8;   // GBIF_PERF_CNT_HIGH0
inline constexpr uint32_t kGbifPerfCntHigh1 = 0x03cc9;   // GBIF_PERF_CNT_HIGH1
inline constexpr uint32_t kGbifPerfCntHigh2 = 0x03cca;   // GBIF_PERF_CNT_HIGH2
inline constexpr uint32_t kGbifPerfCntHigh3 = 0x03ccb;   // GBIF_PERF_CNT_HIGH3
inline constexpr uint32_t kGbifPwrCntLow0 = 0x03ccc;   // GBIF_PWR_CNT_LOW0
inline constexpr uint32_t kGbifPwrCntLow1 = 0x03ccd;   // GBIF_PWR_CNT_LOW1
inline constexpr uint32_t kGbifPwrCntLow2 = 0x03cce;   // GBIF_PWR_CNT_LOW2
inline constexpr uint32_t kGbifPwrCntHigh0 = 0x03ccf;   // GBIF_PWR_CNT_HIGH0
inline constexpr uint32_t kGbifPwrCntHigh1 = 0x03cd0;   // GBIF_PWR_CNT_HIGH1
inline constexpr uint32_t kGbifPwrCntHigh2 = 0x03cd1;   // GBIF_PWR_CNT_HIGH2
inline constexpr uint32_t kGrasClCntl = 0x08000;   // GRAS_CL_CNTL, usage draw
inline constexpr Field kGrasClCntl_ClipDisable{0, 1};
inline constexpr Field kGrasClCntl_ZnearClipDisable{1, 1};
inline constexpr Field kGrasClCntl_ZfarClipDisable{2, 1};
inline constexpr Field kGrasClCntl_ZClampEnable{5, 1};
inline constexpr Field kGrasClCntl_ZeroGbScaleZ{6, 1};
inline constexpr Field kGrasClCntl_VpClipCodeIgnore{7, 1};
inline constexpr Field kGrasClCntl_VpXformDisable{8, 1};
inline constexpr Field kGrasClCntl_PerspDivisionDisable{9, 1};
inline constexpr uint32_t kGrasClVsClipCullDistance = 0x08001;   // GRAS_CL_VS_CLIP_CULL_DISTANCE, usage draw
inline constexpr Field kGrasClVsClipCullDistance_ClipMask{0, 8};
inline constexpr Field kGrasClVsClipCullDistance_CullMask{8, 8};
inline constexpr uint32_t kGrasClDsClipCullDistance = 0x08002;   // GRAS_CL_DS_CLIP_CULL_DISTANCE, usage draw
inline constexpr Field kGrasClDsClipCullDistance_ClipMask{0, 8};
inline constexpr Field kGrasClDsClipCullDistance_CullMask{8, 8};
inline constexpr uint32_t kGrasClGsClipCullDistance = 0x08003;   // GRAS_CL_GS_CLIP_CULL_DISTANCE, usage draw
inline constexpr Field kGrasClGsClipCullDistance_ClipMask{0, 8};
inline constexpr Field kGrasClGsClipCullDistance_CullMask{8, 8};
inline constexpr uint32_t kGrasClArraySize = 0x08004;   // GRAS_CL_ARRAY_SIZE, usage draw
inline constexpr Field kGrasClArraySize_Value{0, 11};
inline constexpr uint32_t kGrasClInterpCntl = 0x08005;   // GRAS_CL_INTERP_CNTL, usage draw
inline constexpr Field kGrasClInterpCntl_IjPerspPixel{0, 1};
inline constexpr Field kGrasClInterpCntl_IjPerspCentroid{1, 1};
inline constexpr Field kGrasClInterpCntl_IjPerspSample{2, 1};
inline constexpr Field kGrasClInterpCntl_IjLinearPixel{3, 1};
inline constexpr Field kGrasClInterpCntl_IjLinearCentroid{4, 1};
inline constexpr Field kGrasClInterpCntl_IjLinearSample{5, 1};
inline constexpr Field kGrasClInterpCntl_CoordMask{6, 4};
inline constexpr uint32_t kGrasClGuardbandClipAdj = 0x08006;   // GRAS_CL_GUARDBAND_CLIP_ADJ, usage draw
inline constexpr Field kGrasClGuardbandClipAdj_Horz{0, 9};
inline constexpr Field kGrasClGuardbandClipAdj_Vert{10, 9};
inline constexpr uint32_t kGrasClViewportXoffset = 0x08010;   // GRAS_CL_VIEWPORT[i].XOFFSET, usage draw
inline constexpr uint32_t kGrasClViewportXoffsetCount = 16, kGrasClViewportXoffsetStride = 6;
inline constexpr uint32_t kGrasClViewportXscale = 0x08011;   // GRAS_CL_VIEWPORT[i].XSCALE, usage draw
inline constexpr uint32_t kGrasClViewportXscaleCount = 16, kGrasClViewportXscaleStride = 6;
inline constexpr uint32_t kGrasClViewportYoffset = 0x08012;   // GRAS_CL_VIEWPORT[i].YOFFSET, usage draw
inline constexpr uint32_t kGrasClViewportYoffsetCount = 16, kGrasClViewportYoffsetStride = 6;
inline constexpr uint32_t kGrasClViewportYscale = 0x08013;   // GRAS_CL_VIEWPORT[i].YSCALE, usage draw
inline constexpr uint32_t kGrasClViewportYscaleCount = 16, kGrasClViewportYscaleStride = 6;
inline constexpr uint32_t kGrasClViewportZoffset = 0x08014;   // GRAS_CL_VIEWPORT[i].ZOFFSET, usage draw
inline constexpr uint32_t kGrasClViewportZoffsetCount = 16, kGrasClViewportZoffsetStride = 6;
inline constexpr uint32_t kGrasClViewportZscale = 0x08015;   // GRAS_CL_VIEWPORT[i].ZSCALE, usage draw
inline constexpr uint32_t kGrasClViewportZscaleCount = 16, kGrasClViewportZscaleStride = 6;
inline constexpr uint32_t kGrasClViewportZclampMin = 0x08070;   // GRAS_CL_VIEWPORT_ZCLAMP[i].MIN, usage draw
inline constexpr uint32_t kGrasClViewportZclampMinCount = 16, kGrasClViewportZclampMinStride = 2;
inline constexpr uint32_t kGrasClViewportZclampMax = 0x08071;   // GRAS_CL_VIEWPORT_ZCLAMP[i].MAX, usage draw
inline constexpr uint32_t kGrasClViewportZclampMaxCount = 16, kGrasClViewportZclampMaxStride = 2;
inline constexpr uint32_t kGrasSuCntl = 0x08090;   // GRAS_SU_CNTL, usage draw
inline constexpr Field kGrasSuCntl_CullFront{0, 1};
inline constexpr Field kGrasSuCntl_CullBack{1, 1};
inline constexpr Field kGrasSuCntl_FrontCw{2, 1};
inline constexpr Field kGrasSuCntl_Linehalfwidth{3, 8};
inline constexpr Field kGrasSuCntl_PolyOffset{11, 1};
inline constexpr Field kGrasSuCntl_Unk12{12, 1};
inline constexpr Field kGrasSuCntl_LineMode{13, 1};
inline constexpr Field kGrasSuCntl_Unk15{15, 2};
inline constexpr Field kGrasSuCntl_MultiviewEnable{17, 1};
inline constexpr Field kGrasSuCntl_Rendertargetindexincr{18, 1};
inline constexpr Field kGrasSuCntl_Viewportindexincr{19, 1};
inline constexpr Field kGrasSuCntl_Unk20{20, 3};
inline constexpr uint32_t kGrasSuPointMinmax = 0x08091;   // GRAS_SU_POINT_MINMAX, usage draw
inline constexpr Field kGrasSuPointMinmax_Min{0, 16};
inline constexpr Field kGrasSuPointMinmax_Max{16, 16};
inline constexpr uint32_t kGrasSuPointSize = 0x08092;   // GRAS_SU_POINT_SIZE, usage draw
inline constexpr Field kGrasSuPointSize_Value{0, 16};
inline constexpr uint32_t kGrasSuDepthPlaneCntl = 0x08094;   // GRAS_SU_DEPTH_PLANE_CNTL, usage draw
inline constexpr Field kGrasSuDepthPlaneCntl_ZMode{0, 2};
inline constexpr uint32_t kGrasSuPolyOffsetScale = 0x08095;   // GRAS_SU_POLY_OFFSET_SCALE, usage draw
inline constexpr uint32_t kGrasSuPolyOffsetOffset = 0x08096;   // GRAS_SU_POLY_OFFSET_OFFSET, usage draw
inline constexpr uint32_t kGrasSuPolyOffsetOffsetClamp = 0x08097;   // GRAS_SU_POLY_OFFSET_OFFSET_CLAMP, usage draw
inline constexpr uint32_t kGrasSuDepthBufferInfo = 0x08098;   // GRAS_SU_DEPTH_BUFFER_INFO, usage draw
inline constexpr Field kGrasSuDepthBufferInfo_DepthFormat{0, 3};
inline constexpr Field kGrasSuDepthBufferInfo_ReadOnly{3, 1};
inline constexpr uint32_t kGrasSuConservativeRasCntl = 0x08099;   // GRAS_SU_CONSERVATIVE_RAS_CNTL, usage cmd
inline constexpr Field kGrasSuConservativeRasCntl_Conservativerasen{0, 1};
inline constexpr Field kGrasSuConservativeRasCntl_Shiftamount{1, 2};
inline constexpr Field kGrasSuConservativeRasCntl_Innerconservativerasen{3, 1};
inline constexpr Field kGrasSuConservativeRasCntl_Unk4{4, 2};
inline constexpr uint32_t kGrasSuPathRenderingCntl = 0x0809a;   // GRAS_SU_PATH_RENDERING_CNTL
inline constexpr Field kGrasSuPathRenderingCntl_Unk0{0, 1};
inline constexpr Field kGrasSuPathRenderingCntl_Linelengthen{1, 1};
inline constexpr uint32_t kGrasSuVsSivCntl = 0x0809b;   // GRAS_SU_VS_SIV_CNTL, usage draw
inline constexpr Field kGrasSuVsSivCntl_WritesLayer{0, 1};
inline constexpr Field kGrasSuVsSivCntl_WritesView{1, 1};
inline constexpr uint32_t kGrasSuGsSivCntl = 0x0809c;   // GRAS_SU_GS_SIV_CNTL, usage draw
inline constexpr Field kGrasSuGsSivCntl_WritesLayer{0, 1};
inline constexpr Field kGrasSuGsSivCntl_WritesView{1, 1};
inline constexpr uint32_t kGrasSuDsSivCntl = 0x0809d;   // GRAS_SU_DS_SIV_CNTL, usage draw
inline constexpr Field kGrasSuDsSivCntl_WritesLayer{0, 1};
inline constexpr Field kGrasSuDsSivCntl_WritesView{1, 1};
inline constexpr uint32_t kGrasScCntl = 0x080a0;   // GRAS_SC_CNTL, usage draw
inline constexpr Field kGrasScCntl_SinglePrimMode{3, 2};
inline constexpr Field kGrasScCntl_RasterMode{5, 1};
inline constexpr Field kGrasScCntl_RasterDirection{6, 2};
inline constexpr Field kGrasScCntl_SequencedThreadDistribution{8, 1};
inline constexpr Field kGrasScCntl_Unk9{9, 1};
inline constexpr Field kGrasScCntl_Rotation{10, 2};
inline constexpr Field kGrasScCntl_Earlyvizouten{12, 1};
inline constexpr Field kGrasScCntl_Ccusinglecachelinesize{0, 3};
inline constexpr uint32_t kGrasScBinCntl = 0x080a1;   // GRAS_SC_BIN_CNTL, usage cmd
inline constexpr Field kGrasScBinCntl_Binw{0, 6};
inline constexpr uint32_t kGrasScBinCntl_BinwShr = 5;
inline constexpr Field kGrasScBinCntl_Binh{8, 7};
inline constexpr uint32_t kGrasScBinCntl_BinhShr = 4;
inline constexpr Field kGrasScBinCntl_RenderMode{18, 3};
inline constexpr Field kGrasScBinCntl_ForceLrzWriteDis{21, 1};
inline constexpr Field kGrasScBinCntl_BuffersLocation{22, 2};
inline constexpr Field kGrasScBinCntl_LrzFeedbackZmodeMask{24, 3};
inline constexpr Field kGrasScBinCntl_ForceLrzDis{27, 1};
inline constexpr uint32_t kGrasScRasMsaaCntl = 0x080a2;   // GRAS_SC_RAS_MSAA_CNTL, usage draw
inline constexpr Field kGrasScRasMsaaCntl_Samples{0, 2};
inline constexpr Field kGrasScRasMsaaCntl_Unk2{2, 1};
inline constexpr Field kGrasScRasMsaaCntl_Unk3{3, 1};
inline constexpr uint32_t kGrasScDestMsaaCntl = 0x080a3;   // GRAS_SC_DEST_MSAA_CNTL, usage draw
inline constexpr Field kGrasScDestMsaaCntl_Samples{0, 2};
inline constexpr Field kGrasScDestMsaaCntl_MsaaDisable{2, 1};
inline constexpr uint32_t kGrasScMsaaSamplePosCntl = 0x080a4;   // GRAS_SC_MSAA_SAMPLE_POS_CNTL, usage draw
inline constexpr Field kGrasScMsaaSamplePosCntl_Unk0{0, 1};
inline constexpr Field kGrasScMsaaSamplePosCntl_LocationEnable{1, 1};
inline constexpr uint32_t kGrasScProgrammableMsaaPos0 = 0x080a5;   // GRAS_SC_PROGRAMMABLE_MSAA_POS_0, usage draw
inline constexpr Field kGrasScProgrammableMsaaPos0_Sample0X{0, 4};
inline constexpr Field kGrasScProgrammableMsaaPos0_Sample0Y{4, 4};
inline constexpr Field kGrasScProgrammableMsaaPos0_Sample1X{8, 4};
inline constexpr Field kGrasScProgrammableMsaaPos0_Sample1Y{12, 4};
inline constexpr Field kGrasScProgrammableMsaaPos0_Sample2X{16, 4};
inline constexpr Field kGrasScProgrammableMsaaPos0_Sample2Y{20, 4};
inline constexpr Field kGrasScProgrammableMsaaPos0_Sample3X{24, 4};
inline constexpr Field kGrasScProgrammableMsaaPos0_Sample3Y{28, 4};
inline constexpr uint32_t kGrasScProgrammableMsaaPos1 = 0x080a6;   // GRAS_SC_PROGRAMMABLE_MSAA_POS_1, usage draw
inline constexpr Field kGrasScProgrammableMsaaPos1_Sample0X{0, 4};
inline constexpr Field kGrasScProgrammableMsaaPos1_Sample0Y{4, 4};
inline constexpr Field kGrasScProgrammableMsaaPos1_Sample1X{8, 4};
inline constexpr Field kGrasScProgrammableMsaaPos1_Sample1Y{12, 4};
inline constexpr Field kGrasScProgrammableMsaaPos1_Sample2X{16, 4};
inline constexpr Field kGrasScProgrammableMsaaPos1_Sample2Y{20, 4};
inline constexpr Field kGrasScProgrammableMsaaPos1_Sample3X{24, 4};
inline constexpr Field kGrasScProgrammableMsaaPos1_Sample3Y{28, 4};
inline constexpr uint32_t kGrasScScreenScissorCntl = 0x080af;   // GRAS_SC_SCREEN_SCISSOR_CNTL, usage cmd
inline constexpr Field kGrasScScreenScissorCntl_ScissorDisable{0, 1};
inline constexpr uint32_t kGrasScScreenScissorTl = 0x080b0;   // GRAS_SC_SCREEN_SCISSOR[i].TL, usage draw
inline constexpr uint32_t kGrasScScreenScissorTlCount = 16, kGrasScScreenScissorTlStride = 2;
inline constexpr Field kGrasScScreenScissorTl_X{0, 16};
inline constexpr Field kGrasScScreenScissorTl_Y{16, 16};
inline constexpr uint32_t kGrasScScreenScissorBr = 0x080b1;   // GRAS_SC_SCREEN_SCISSOR[i].BR, usage draw
inline constexpr uint32_t kGrasScScreenScissorBrCount = 16, kGrasScScreenScissorBrStride = 2;
inline constexpr Field kGrasScScreenScissorBr_X{0, 16};
inline constexpr Field kGrasScScreenScissorBr_Y{16, 16};
inline constexpr uint32_t kGrasScViewportScissorTl = 0x080d0;   // GRAS_SC_VIEWPORT_SCISSOR[i].TL, usage draw
inline constexpr uint32_t kGrasScViewportScissorTlCount = 16, kGrasScViewportScissorTlStride = 2;
inline constexpr Field kGrasScViewportScissorTl_X{0, 16};
inline constexpr Field kGrasScViewportScissorTl_Y{16, 16};
inline constexpr uint32_t kGrasScViewportScissorBr = 0x080d1;   // GRAS_SC_VIEWPORT_SCISSOR[i].BR, usage draw
inline constexpr uint32_t kGrasScViewportScissorBrCount = 16, kGrasScViewportScissorBrStride = 2;
inline constexpr Field kGrasScViewportScissorBr_X{0, 16};
inline constexpr Field kGrasScViewportScissorBr_Y{16, 16};
inline constexpr uint32_t kGrasScWindowScissorTl = 0x080f0;   // GRAS_SC_WINDOW_SCISSOR_TL, usage draw
inline constexpr Field kGrasScWindowScissorTl_X{0, 14};
inline constexpr Field kGrasScWindowScissorTl_Y{16, 14};
inline constexpr uint32_t kGrasScWindowScissorBr = 0x080f1;   // GRAS_SC_WINDOW_SCISSOR_BR, usage draw
inline constexpr Field kGrasScWindowScissorBr_X{0, 14};
inline constexpr Field kGrasScWindowScissorBr_Y{16, 14};
inline constexpr uint32_t kGrasLrzCntl = 0x08100;   // GRAS_LRZ_CNTL, usage draw
inline constexpr Field kGrasLrzCntl_Enable{0, 1};
inline constexpr Field kGrasLrzCntl_LrzWrite{1, 1};
inline constexpr Field kGrasLrzCntl_Greater{2, 1};
inline constexpr Field kGrasLrzCntl_ZWriteEnable{4, 1};
inline constexpr Field kGrasLrzCntl_ZBoundsEnable{5, 1};
inline constexpr Field kGrasLrzCntl_Dir{6, 2};
inline constexpr Field kGrasLrzCntl_DirWrite{8, 1};
inline constexpr Field kGrasLrzCntl_FcEnable{3, 1};
inline constexpr Field kGrasLrzCntl_DisableOnWrongDir{9, 1};
inline constexpr uint32_t kGrasLrzPsInputCntl = 0x08101;   // GRAS_LRZ_PS_INPUT_CNTL, usage draw
inline constexpr Field kGrasLrzPsInputCntl_Sampleid{0, 1};
inline constexpr Field kGrasLrzPsInputCntl_Fragcoordsamplemode{1, 2};
inline constexpr uint32_t kGrasLrzMrtBufferInfo0 = 0x08102;   // GRAS_LRZ_MRT_BUFFER_INFO_0, usage draw
inline constexpr Field kGrasLrzMrtBufferInfo0_ColorFormat{0, 8};
inline constexpr uint32_t kGrasLrzBufferBase = 0x08103;   // GRAS_LRZ_BUFFER_BASE, 64-bit, usage draw
inline constexpr uint32_t kGrasLrzBufferPitch = 0x08105;   // GRAS_LRZ_BUFFER_PITCH, usage draw
inline constexpr Field kGrasLrzBufferPitch_Pitch{0, 8};
inline constexpr uint32_t kGrasLrzBufferPitch_PitchShr = 6;
inline constexpr Field kGrasLrzBufferPitch_ArrayPitch{10, 19};
inline constexpr uint32_t kGrasLrzBufferPitch_ArrayPitchShr = 8;
inline constexpr uint32_t kGrasLrzFastClearBufferBase = 0x08106;   // GRAS_LRZ_FAST_CLEAR_BUFFER_BASE, 64-bit, usage resolve
inline constexpr uint32_t kGrasLrzPsSamplefreqCntl = 0x08109;   // GRAS_LRZ_PS_SAMPLEFREQ_CNTL, usage draw
inline constexpr Field kGrasLrzPsSamplefreqCntl_PerSampMode{0, 1};
inline constexpr uint32_t kGrasLrzViewInfo = 0x0810a;   // GRAS_LRZ_VIEW_INFO, usage cmd
inline constexpr Field kGrasLrzViewInfo_BaseLayer{0, 11};
inline constexpr Field kGrasLrzViewInfo_LayerCount{16, 11};
inline constexpr Field kGrasLrzViewInfo_BaseMipLevel{28, 4};
inline constexpr uint32_t kGrasModeCntl = 0x08110;   // GRAS_MODE_CNTL, usage cmd
inline constexpr Field kGrasModeCntl_Value{0, 2};
inline constexpr uint32_t kGrasSuDepthCntl = 0x08114;   // GRAS_SU_DEPTH_CNTL, usage draw
inline constexpr Field kGrasSuDepthCntl_ZTestEnable{0, 1};
inline constexpr uint32_t kGrasSuStencilCntl = 0x08115;   // GRAS_SU_STENCIL_CNTL, usage draw
inline constexpr Field kGrasSuStencilCntl_StencilEnable{0, 1};
inline constexpr uint32_t kGrasA2dBltCntl = 0x08400;   // GRAS_A2D_BLT_CNTL, usage blit
inline constexpr Field kGrasA2dBltCntl_Rotate{0, 3};
inline constexpr Field kGrasA2dBltCntl_Overwriteen{3, 1};
inline constexpr Field kGrasA2dBltCntl_Unk4{4, 3};
inline constexpr Field kGrasA2dBltCntl_SolidColor{7, 1};
inline constexpr Field kGrasA2dBltCntl_ColorFormat{8, 8};
inline constexpr Field kGrasA2dBltCntl_Scissor{16, 1};
inline constexpr Field kGrasA2dBltCntl_Unk17{17, 2};
inline constexpr Field kGrasA2dBltCntl_IsSrcYuv{19, 1};
inline constexpr Field kGrasA2dBltCntl_Mask{20, 4};
inline constexpr Field kGrasA2dBltCntl_Ifmt{24, 3};
inline constexpr Field kGrasA2dBltCntl_FullRangeYuv{27, 1};
inline constexpr Field kGrasA2dBltCntl_LinearYuv{28, 1};
inline constexpr Field kGrasA2dBltCntl_RasterMode{29, 1};
inline constexpr uint32_t kGrasA2dSrcXmin = 0x08401;   // GRAS_A2D_SRC_XMIN, usage blit
inline constexpr Field kGrasA2dSrcXmin_Value{8, 17};
inline constexpr uint32_t kGrasA2dSrcXmax = 0x08402;   // GRAS_A2D_SRC_XMAX, usage blit
inline constexpr Field kGrasA2dSrcXmax_Value{8, 17};
inline constexpr uint32_t kGrasA2dSrcYmin = 0x08403;   // GRAS_A2D_SRC_YMIN, usage blit
inline constexpr Field kGrasA2dSrcYmin_Value{8, 17};
inline constexpr uint32_t kGrasA2dSrcYmax = 0x08404;   // GRAS_A2D_SRC_YMAX, usage blit
inline constexpr Field kGrasA2dSrcYmax_Value{8, 17};
inline constexpr uint32_t kGrasA2dDestTl = 0x08405;   // GRAS_A2D_DEST_TL, usage blit
inline constexpr Field kGrasA2dDestTl_X{0, 14};
inline constexpr Field kGrasA2dDestTl_Y{16, 14};
inline constexpr uint32_t kGrasA2dDestBr = 0x08406;   // GRAS_A2D_DEST_BR, usage blit
inline constexpr Field kGrasA2dDestBr_X{0, 14};
inline constexpr Field kGrasA2dDestBr_Y{16, 14};
inline constexpr uint32_t kGrasA2dUnknown8407 = 0x08407;   // GRAS_A2D_UNKNOWN_8407, usage blit
inline constexpr Field kGrasA2dUnknown8407_Value{0, 32};
inline constexpr uint32_t kGrasA2dUnknown8408 = 0x08408;   // GRAS_A2D_UNKNOWN_8408, usage blit
inline constexpr Field kGrasA2dUnknown8408_Value{0, 32};
inline constexpr uint32_t kGrasA2dUnknown8409 = 0x08409;   // GRAS_A2D_UNKNOWN_8409, usage blit
inline constexpr Field kGrasA2dUnknown8409_Value{0, 32};
inline constexpr uint32_t kGrasA2dScissorTl = 0x0840a;   // GRAS_A2D_SCISSOR_TL, usage blit
inline constexpr Field kGrasA2dScissorTl_X{0, 14};
inline constexpr Field kGrasA2dScissorTl_Y{16, 14};
inline constexpr uint32_t kGrasA2dScissorBr = 0x0840b;   // GRAS_A2D_SCISSOR_BR, usage blit
inline constexpr Field kGrasA2dScissorBr_X{0, 14};
inline constexpr Field kGrasA2dScissorBr_Y{16, 14};
inline constexpr uint32_t kGrasDbgEcoCntl = 0x08600;   // GRAS_DBG_ECO_CNTL, usage init
inline constexpr Field kGrasDbgEcoCntl_Unk7{7, 1};
inline constexpr Field kGrasDbgEcoCntl_Lrzcachelockdis{11, 1};
inline constexpr uint32_t kGrasAddrModeCntl = 0x08601;   // GRAS_ADDR_MODE_CNTL
inline constexpr Field kGrasAddrModeCntl_Value{0, 1};
inline constexpr uint32_t kGrasPerfctrTseSel = 0x08610;   // GRAS_PERFCTR_TSE_SEL[4] (stride 0x1)
inline constexpr uint32_t kGrasPerfctrTseSelCount = 4, kGrasPerfctrTseSelStride = 1;
inline constexpr uint32_t kGrasPerfctrRasSel = 0x08614;   // GRAS_PERFCTR_RAS_SEL[4] (stride 0x1)
inline constexpr uint32_t kGrasPerfctrRasSelCount = 4, kGrasPerfctrRasSelStride = 1;
inline constexpr uint32_t kGrasPerfctrLrzSel = 0x08618;   // GRAS_PERFCTR_LRZ_SEL[4] (stride 0x1)
inline constexpr uint32_t kGrasPerfctrLrzSelCount = 4, kGrasPerfctrLrzSelStride = 1;
inline constexpr uint32_t kRbCntl = 0x08800;   // RB_CNTL, usage cmd
inline constexpr Field kRbCntl_Binw{0, 6};
inline constexpr uint32_t kRbCntl_BinwShr = 5;
inline constexpr Field kRbCntl_Binh{8, 7};
inline constexpr uint32_t kRbCntl_BinhShr = 4;
inline constexpr Field kRbCntl_RenderMode{18, 3};
inline constexpr Field kRbCntl_ForceLrzWriteDis{21, 1};
inline constexpr Field kRbCntl_BuffersLocation{22, 2};
inline constexpr Field kRbCntl_LrzFeedbackZmodeMask{24, 3};
inline constexpr Field kRbCntl_ForceLrzDis{27, 1};
inline constexpr uint32_t kRbRenderCntl = 0x08801;   // RB_RENDER_CNTL, usage draw
inline constexpr Field kRbRenderCntl_Ccusinglecachelinesize{3, 3};
inline constexpr Field kRbRenderCntl_Earlyvizouten{6, 1};
inline constexpr Field kRbRenderCntl_FsDisable{7, 1};
inline constexpr Field kRbRenderCntl_Unk8{8, 3};
inline constexpr Field kRbRenderCntl_RasterMode{8, 1};
inline constexpr Field kRbRenderCntl_RasterDirection{9, 2};
inline constexpr Field kRbRenderCntl_Conservativerasen{11, 1};
inline constexpr Field kRbRenderCntl_Innerconservativerasen{12, 1};
inline constexpr Field kRbRenderCntl_FlagDepth{14, 1};
inline constexpr Field kRbRenderCntl_FlagMrts{16, 8};
inline constexpr uint32_t kRbRasMsaaCntl = 0x08802;   // RB_RAS_MSAA_CNTL, usage draw
inline constexpr Field kRbRasMsaaCntl_Samples{0, 2};
inline constexpr Field kRbRasMsaaCntl_Unk2{2, 1};
inline constexpr Field kRbRasMsaaCntl_Unk3{3, 1};
inline constexpr uint32_t kRbDestMsaaCntl = 0x08803;   // RB_DEST_MSAA_CNTL, usage draw
inline constexpr Field kRbDestMsaaCntl_Samples{0, 2};
inline constexpr Field kRbDestMsaaCntl_MsaaDisable{2, 1};
inline constexpr uint32_t kRbMsaaSamplePosCntl = 0x08804;   // RB_MSAA_SAMPLE_POS_CNTL, usage draw
inline constexpr Field kRbMsaaSamplePosCntl_Unk0{0, 1};
inline constexpr Field kRbMsaaSamplePosCntl_LocationEnable{1, 1};
inline constexpr uint32_t kRbProgrammableMsaaPos0 = 0x08805;   // RB_PROGRAMMABLE_MSAA_POS_0, usage draw
inline constexpr Field kRbProgrammableMsaaPos0_Sample0X{0, 4};
inline constexpr Field kRbProgrammableMsaaPos0_Sample0Y{4, 4};
inline constexpr Field kRbProgrammableMsaaPos0_Sample1X{8, 4};
inline constexpr Field kRbProgrammableMsaaPos0_Sample1Y{12, 4};
inline constexpr Field kRbProgrammableMsaaPos0_Sample2X{16, 4};
inline constexpr Field kRbProgrammableMsaaPos0_Sample2Y{20, 4};
inline constexpr Field kRbProgrammableMsaaPos0_Sample3X{24, 4};
inline constexpr Field kRbProgrammableMsaaPos0_Sample3Y{28, 4};
inline constexpr uint32_t kRbProgrammableMsaaPos1 = 0x08806;   // RB_PROGRAMMABLE_MSAA_POS_1, usage draw
inline constexpr Field kRbProgrammableMsaaPos1_Sample0X{0, 4};
inline constexpr Field kRbProgrammableMsaaPos1_Sample0Y{4, 4};
inline constexpr Field kRbProgrammableMsaaPos1_Sample1X{8, 4};
inline constexpr Field kRbProgrammableMsaaPos1_Sample1Y{12, 4};
inline constexpr Field kRbProgrammableMsaaPos1_Sample2X{16, 4};
inline constexpr Field kRbProgrammableMsaaPos1_Sample2Y{20, 4};
inline constexpr Field kRbProgrammableMsaaPos1_Sample3X{24, 4};
inline constexpr Field kRbProgrammableMsaaPos1_Sample3Y{28, 4};
inline constexpr uint32_t kRbInterpCntl = 0x08809;   // RB_INTERP_CNTL, usage draw
inline constexpr Field kRbInterpCntl_IjPerspPixel{0, 1};
inline constexpr Field kRbInterpCntl_IjPerspCentroid{1, 1};
inline constexpr Field kRbInterpCntl_IjPerspSample{2, 1};
inline constexpr Field kRbInterpCntl_IjLinearPixel{3, 1};
inline constexpr Field kRbInterpCntl_IjLinearCentroid{4, 1};
inline constexpr Field kRbInterpCntl_IjLinearSample{5, 1};
inline constexpr Field kRbInterpCntl_CoordMask{6, 4};
inline constexpr Field kRbInterpCntl_InterpEn{10, 1};
inline constexpr uint32_t kRbPsInputCntl = 0x0880a;   // RB_PS_INPUT_CNTL, usage draw
inline constexpr Field kRbPsInputCntl_Samplemask{0, 1};
inline constexpr Field kRbPsInputCntl_Postdepthcoverage{1, 1};
inline constexpr Field kRbPsInputCntl_Faceness{2, 1};
inline constexpr Field kRbPsInputCntl_Sampleid{3, 1};
inline constexpr Field kRbPsInputCntl_Fragcoordsamplemode{4, 2};
inline constexpr Field kRbPsInputCntl_Centerrhw{6, 1};
inline constexpr Field kRbPsInputCntl_Linelengthen{7, 1};
inline constexpr Field kRbPsInputCntl_Foveation{8, 1};
inline constexpr uint32_t kRbPsOutputCntl = 0x0880b;   // RB_PS_OUTPUT_CNTL, usage draw
inline constexpr Field kRbPsOutputCntl_DualColorInEnable{0, 1};
inline constexpr Field kRbPsOutputCntl_FragWritesZ{1, 1};
inline constexpr Field kRbPsOutputCntl_FragWritesSampmask{2, 1};
inline constexpr Field kRbPsOutputCntl_FragWritesStencilref{3, 1};
inline constexpr uint32_t kRbPsMrtCntl = 0x0880c;   // RB_PS_MRT_CNTL, usage draw
inline constexpr Field kRbPsMrtCntl_Mrt{0, 4};
inline constexpr uint32_t kRbPsOutputMask = 0x0880d;   // RB_PS_OUTPUT_MASK, usage draw
inline constexpr Field kRbPsOutputMask_Rt0{0, 4};
inline constexpr Field kRbPsOutputMask_Rt1{4, 4};
inline constexpr Field kRbPsOutputMask_Rt2{8, 4};
inline constexpr Field kRbPsOutputMask_Rt3{12, 4};
inline constexpr Field kRbPsOutputMask_Rt4{16, 4};
inline constexpr Field kRbPsOutputMask_Rt5{20, 4};
inline constexpr Field kRbPsOutputMask_Rt6{24, 4};
inline constexpr Field kRbPsOutputMask_Rt7{28, 4};
inline constexpr uint32_t kRbDitherCntl = 0x0880e;   // RB_DITHER_CNTL, usage cmd
inline constexpr Field kRbDitherCntl_DitherModeMrt0{0, 2};
inline constexpr Field kRbDitherCntl_DitherModeMrt1{2, 2};
inline constexpr Field kRbDitherCntl_DitherModeMrt2{4, 2};
inline constexpr Field kRbDitherCntl_DitherModeMrt3{6, 2};
inline constexpr Field kRbDitherCntl_DitherModeMrt4{8, 2};
inline constexpr Field kRbDitherCntl_DitherModeMrt5{10, 2};
inline constexpr Field kRbDitherCntl_DitherModeMrt6{12, 2};
inline constexpr Field kRbDitherCntl_DitherModeMrt7{14, 2};
inline constexpr uint32_t kRbSrgbCntl = 0x0880f;   // RB_SRGB_CNTL, usage draw
inline constexpr Field kRbSrgbCntl_SrgbMrt0{0, 1};
inline constexpr Field kRbSrgbCntl_SrgbMrt1{1, 1};
inline constexpr Field kRbSrgbCntl_SrgbMrt2{2, 1};
inline constexpr Field kRbSrgbCntl_SrgbMrt3{3, 1};
inline constexpr Field kRbSrgbCntl_SrgbMrt4{4, 1};
inline constexpr Field kRbSrgbCntl_SrgbMrt5{5, 1};
inline constexpr Field kRbSrgbCntl_SrgbMrt6{6, 1};
inline constexpr Field kRbSrgbCntl_SrgbMrt7{7, 1};
inline constexpr uint32_t kRbPsSamplefreqCntl = 0x08810;   // RB_PS_SAMPLEFREQ_CNTL, usage draw
inline constexpr Field kRbPsSamplefreqCntl_PerSampMode{0, 1};
inline constexpr uint32_t kRbModeCntl = 0x08811;   // RB_MODE_CNTL, usage cmd
inline constexpr Field kRbModeCntl_Value{4, 3};
inline constexpr uint32_t kRbUnknown8818 = 0x08818;   // RB_UNKNOWN_8818, usage cmd
inline constexpr Field kRbUnknown8818_Value{0, 7};
inline constexpr uint32_t kRbUnknown8819 = 0x08819;   // RB_UNKNOWN_8819, usage cmd
inline constexpr uint32_t kRbUnknown881a = 0x0881a;   // RB_UNKNOWN_881A, usage cmd
inline constexpr uint32_t kRbUnknown881b = 0x0881b;   // RB_UNKNOWN_881B, usage cmd
inline constexpr uint32_t kRbUnknown881c = 0x0881c;   // RB_UNKNOWN_881C, usage cmd
inline constexpr uint32_t kRbUnknown881d = 0x0881d;   // RB_UNKNOWN_881D, usage cmd
inline constexpr uint32_t kRbUnknown881e = 0x0881e;   // RB_UNKNOWN_881E, usage cmd
inline constexpr uint32_t kRbMrtControl = 0x08820;   // RB_MRT[i].CONTROL, usage draw
inline constexpr uint32_t kRbMrtControlCount = 8, kRbMrtControlStride = 8;
inline constexpr Field kRbMrtControl_ColorBlendEn{0, 1};
inline constexpr Field kRbMrtControl_AlphaBlendEn{1, 1};
inline constexpr Field kRbMrtControl_RopEnable{2, 1};
inline constexpr Field kRbMrtControl_RopCode{3, 4};
inline constexpr Field kRbMrtControl_ComponentEnable{7, 4};
inline constexpr uint32_t kRbMrtBlendControl = 0x08821;   // RB_MRT[i].BLEND_CONTROL, usage draw
inline constexpr uint32_t kRbMrtBlendControlCount = 8, kRbMrtBlendControlStride = 8;
inline constexpr Field kRbMrtBlendControl_RgbSrcFactor{0, 5};
inline constexpr Field kRbMrtBlendControl_RgbBlendOpcode{5, 3};
inline constexpr Field kRbMrtBlendControl_RgbDestFactor{8, 5};
inline constexpr Field kRbMrtBlendControl_AlphaSrcFactor{16, 5};
inline constexpr Field kRbMrtBlendControl_AlphaBlendOpcode{21, 3};
inline constexpr Field kRbMrtBlendControl_AlphaDestFactor{24, 5};
inline constexpr uint32_t kRbMrtBufInfo = 0x08822;   // RB_MRT[i].BUF_INFO, usage draw
inline constexpr uint32_t kRbMrtBufInfoCount = 8, kRbMrtBufInfoStride = 8;
inline constexpr Field kRbMrtBufInfo_ColorFormat{0, 8};
inline constexpr Field kRbMrtBufInfo_ColorTileMode{8, 2};
inline constexpr Field kRbMrtBufInfo_Unk10{10, 1};
inline constexpr Field kRbMrtBufInfo_ColorSwap{13, 2};
inline constexpr uint32_t kRbMrtPitch = 0x08823;   // RB_MRT[i].PITCH, usage draw
inline constexpr uint32_t kRbMrtPitchCount = 8, kRbMrtPitchStride = 8;
inline constexpr uint32_t kRbMrtArrayPitch = 0x08824;   // RB_MRT[i].ARRAY_PITCH, usage draw
inline constexpr uint32_t kRbMrtArrayPitchCount = 8, kRbMrtArrayPitchStride = 8;
inline constexpr uint32_t kRbMrtBase = 0x08825;   // RB_MRT[i].BASE, 64-bit, usage draw
inline constexpr uint32_t kRbMrtBaseCount = 8, kRbMrtBaseStride = 8;
inline constexpr uint32_t kRbMrtBaseGmem = 0x08827;   // RB_MRT[i].BASE_GMEM, usage draw
inline constexpr uint32_t kRbMrtBaseGmemCount = 8, kRbMrtBaseGmemStride = 8;
inline constexpr Field kRbMrtBaseGmem_Value{12, 20};
inline constexpr uint32_t kRbMrtBaseGmem_ValueShr = 12;
inline constexpr uint32_t kRbBlendConstantRedFp32 = 0x08860;   // RB_BLEND_CONSTANT_RED_FP32, usage draw
inline constexpr uint32_t kRbBlendConstantGreenFp32 = 0x08861;   // RB_BLEND_CONSTANT_GREEN_FP32, usage draw
inline constexpr uint32_t kRbBlendConstantBlueFp32 = 0x08862;   // RB_BLEND_CONSTANT_BLUE_FP32, usage draw
inline constexpr uint32_t kRbBlendConstantAlphaFp32 = 0x08863;   // RB_BLEND_CONSTANT_ALPHA_FP32, usage draw
inline constexpr uint32_t kRbAlphaTestCntl = 0x08864;   // RB_ALPHA_TEST_CNTL, usage cmd
inline constexpr Field kRbAlphaTestCntl_AlphaRef{0, 8};
inline constexpr Field kRbAlphaTestCntl_AlphaTest{8, 1};
inline constexpr Field kRbAlphaTestCntl_AlphaTestFunc{9, 3};
inline constexpr uint32_t kRbBlendCntl = 0x08865;   // RB_BLEND_CNTL, usage draw
inline constexpr Field kRbBlendCntl_BlendReadsDest{0, 8};
inline constexpr Field kRbBlendCntl_IndependentBlend{8, 1};
inline constexpr Field kRbBlendCntl_DualColorInEnable{9, 1};
inline constexpr Field kRbBlendCntl_AlphaToCoverage{10, 1};
inline constexpr Field kRbBlendCntl_AlphaToOne{11, 1};
inline constexpr Field kRbBlendCntl_SampleMask{16, 16};
inline constexpr uint32_t kRbDepthPlaneCntl = 0x08870;   // RB_DEPTH_PLANE_CNTL, usage draw
inline constexpr Field kRbDepthPlaneCntl_ZMode{0, 2};
inline constexpr uint32_t kRbDepthCntl = 0x08871;   // RB_DEPTH_CNTL, usage draw
inline constexpr Field kRbDepthCntl_ZTestEnable{0, 1};
inline constexpr Field kRbDepthCntl_ZWriteEnable{1, 1};
inline constexpr Field kRbDepthCntl_Zfunc{2, 3};
inline constexpr Field kRbDepthCntl_ZClampEnable{5, 1};
inline constexpr Field kRbDepthCntl_ZReadEnable{6, 1};
inline constexpr Field kRbDepthCntl_ZBoundsEnable{7, 1};
inline constexpr uint32_t kRbDepthBufferInfo = 0x08872;   // RB_DEPTH_BUFFER_INFO, usage draw
inline constexpr Field kRbDepthBufferInfo_DepthFormat{0, 3};
inline constexpr Field kRbDepthBufferInfo_ReadOnly{3, 1};
inline constexpr uint32_t kRbDepthBufferPitch = 0x08873;   // RB_DEPTH_BUFFER_PITCH, usage draw
inline constexpr Field kRbDepthBufferPitch_Value{0, 14};
inline constexpr uint32_t kRbDepthBufferPitch_ValueShr = 6;
inline constexpr uint32_t kRbDepthBufferArrayPitch = 0x08874;   // RB_DEPTH_BUFFER_ARRAY_PITCH, usage draw
inline constexpr Field kRbDepthBufferArrayPitch_Value{0, 28};
inline constexpr uint32_t kRbDepthBufferArrayPitch_ValueShr = 6;
inline constexpr uint32_t kRbDepthBufferBase = 0x08875;   // RB_DEPTH_BUFFER_BASE, 64-bit, usage draw
inline constexpr uint32_t kRbDepthGmemBase = 0x08877;   // RB_DEPTH_GMEM_BASE, usage draw
inline constexpr Field kRbDepthGmemBase_Value{12, 20};
inline constexpr uint32_t kRbDepthGmemBase_ValueShr = 12;
inline constexpr uint32_t kRbDepthBoundMin = 0x08878;   // RB_DEPTH_BOUND_MIN, usage draw
inline constexpr uint32_t kRbDepthBoundMax = 0x08879;   // RB_DEPTH_BOUND_MAX, usage draw
inline constexpr uint32_t kRbStencilCntl = 0x08880;   // RB_STENCIL_CNTL, usage draw
inline constexpr Field kRbStencilCntl_StencilEnable{0, 1};
inline constexpr Field kRbStencilCntl_StencilEnableBf{1, 1};
inline constexpr Field kRbStencilCntl_StencilRead{2, 1};
inline constexpr Field kRbStencilCntl_Func{8, 3};
inline constexpr Field kRbStencilCntl_Fail{11, 3};
inline constexpr Field kRbStencilCntl_Zpass{14, 3};
inline constexpr Field kRbStencilCntl_Zfail{17, 3};
inline constexpr Field kRbStencilCntl_FuncBf{20, 3};
inline constexpr Field kRbStencilCntl_FailBf{23, 3};
inline constexpr Field kRbStencilCntl_ZpassBf{26, 3};
inline constexpr Field kRbStencilCntl_ZfailBf{29, 3};
inline constexpr uint32_t kRbStencilBufferInfo = 0x08881;   // RB_STENCIL_BUFFER_INFO, usage draw
inline constexpr Field kRbStencilBufferInfo_SeparateStencil{0, 1};
inline constexpr Field kRbStencilBufferInfo_Unk1{1, 1};
inline constexpr uint32_t kRbStencilBufferPitch = 0x08882;   // RB_STENCIL_BUFFER_PITCH, usage draw
inline constexpr Field kRbStencilBufferPitch_Value{0, 12};
inline constexpr uint32_t kRbStencilBufferPitch_ValueShr = 6;
inline constexpr uint32_t kRbStencilBufferArrayPitch = 0x08883;   // RB_STENCIL_BUFFER_ARRAY_PITCH, usage draw
inline constexpr Field kRbStencilBufferArrayPitch_Value{0, 24};
inline constexpr uint32_t kRbStencilBufferArrayPitch_ValueShr = 6;
inline constexpr uint32_t kRbStencilBufferBase = 0x08884;   // RB_STENCIL_BUFFER_BASE, 64-bit, usage draw
inline constexpr uint32_t kRbStencilGmemBase = 0x08886;   // RB_STENCIL_GMEM_BASE, usage draw
inline constexpr Field kRbStencilGmemBase_Value{12, 20};
inline constexpr uint32_t kRbStencilGmemBase_ValueShr = 12;
inline constexpr uint32_t kRbStencilRefCntl = 0x08887;   // RB_STENCIL_REF_CNTL, usage draw
inline constexpr Field kRbStencilRefCntl_Ref{0, 8};
inline constexpr Field kRbStencilRefCntl_Bfref{8, 8};
inline constexpr uint32_t kRbStencilMask = 0x08888;   // RB_STENCIL_MASK, usage draw
inline constexpr Field kRbStencilMask_Mask{0, 8};
inline constexpr Field kRbStencilMask_Bfmask{8, 8};
inline constexpr uint32_t kRbStencilWriteMask = 0x08889;   // RB_STENCIL_WRITE_MASK, usage draw
inline constexpr Field kRbStencilWriteMask_Wrmask{0, 8};
inline constexpr Field kRbStencilWriteMask_Bfwrmask{8, 8};
inline constexpr uint32_t kRbWindowOffset = 0x08890;   // RB_WINDOW_OFFSET, usage cmd
inline constexpr Field kRbWindowOffset_X{0, 14};
inline constexpr Field kRbWindowOffset_Y{16, 14};
inline constexpr uint32_t kRbSampleCounterCntl = 0x08891;   // RB_SAMPLE_COUNTER_CNTL, usage cmd
inline constexpr Field kRbSampleCounterCntl_Disable{0, 1};
inline constexpr Field kRbSampleCounterCntl_Copy{1, 1};
inline constexpr uint32_t kRbLrzCntl = 0x08898;   // RB_LRZ_CNTL, usage draw
inline constexpr Field kRbLrzCntl_Enable{0, 1};
inline constexpr uint32_t kRbViewportZclampMin = 0x088c0;   // RB_VIEWPORT_ZCLAMP_MIN, usage draw
inline constexpr uint32_t kRbViewportZclampMax = 0x088c1;   // RB_VIEWPORT_ZCLAMP_MAX, usage draw
inline constexpr uint32_t kRbResolveCntl0 = 0x088d0;   // RB_RESOLVE_CNTL_0, usage resolve
inline constexpr Field kRbResolveCntl0_YuvPlaneId{0, 2};
inline constexpr uint32_t kRbResolveCntl1 = 0x088d1;   // RB_RESOLVE_CNTL_1, usage resolve
inline constexpr Field kRbResolveCntl1_X{0, 14};
inline constexpr Field kRbResolveCntl1_Y{16, 14};
inline constexpr uint32_t kRbResolveCntl2 = 0x088d2;   // RB_RESOLVE_CNTL_2, usage resolve
inline constexpr Field kRbResolveCntl2_X{0, 14};
inline constexpr Field kRbResolveCntl2_Y{16, 14};
inline constexpr uint32_t kRbResolveCntl3 = 0x088d3;   // RB_RESOLVE_CNTL_3, usage resolve
inline constexpr Field kRbResolveCntl3_Binw{0, 6};
inline constexpr uint32_t kRbResolveCntl3_BinwShr = 5;
inline constexpr Field kRbResolveCntl3_Binh{8, 7};
inline constexpr uint32_t kRbResolveCntl3_BinhShr = 4;
inline constexpr uint32_t kRbResolveWindowOffset = 0x088d4;   // RB_RESOLVE_WINDOW_OFFSET, usage resolve
inline constexpr Field kRbResolveWindowOffset_X{0, 14};
inline constexpr Field kRbResolveWindowOffset_Y{16, 14};
inline constexpr uint32_t kRbResolveGmemBufferInfo = 0x088d5;   // RB_RESOLVE_GMEM_BUFFER_INFO, usage resolve
inline constexpr Field kRbResolveGmemBufferInfo_Samples{3, 2};
inline constexpr uint32_t kRbResolveGmemBufferBase = 0x088d6;   // RB_RESOLVE_GMEM_BUFFER_BASE, usage resolve
inline constexpr Field kRbResolveGmemBufferBase_Value{12, 20};
inline constexpr uint32_t kRbResolveGmemBufferBase_ValueShr = 12;
inline constexpr uint32_t kRbResolveSystemBufferInfo = 0x088d7;   // RB_RESOLVE_SYSTEM_BUFFER_INFO, usage resolve
inline constexpr Field kRbResolveSystemBufferInfo_TileMode{0, 2};
inline constexpr Field kRbResolveSystemBufferInfo_Flags{2, 1};
inline constexpr Field kRbResolveSystemBufferInfo_Samples{3, 2};
inline constexpr Field kRbResolveSystemBufferInfo_ColorSwap{5, 2};
inline constexpr Field kRbResolveSystemBufferInfo_ColorFormat{7, 8};
inline constexpr Field kRbResolveSystemBufferInfo_Unk15{15, 1};
inline constexpr uint32_t kRbResolveSystemBufferBase = 0x088d8;   // RB_RESOLVE_SYSTEM_BUFFER_BASE, 64-bit, usage resolve
inline constexpr uint32_t kRbResolveSystemBufferPitch = 0x088da;   // RB_RESOLVE_SYSTEM_BUFFER_PITCH, usage resolve
inline constexpr Field kRbResolveSystemBufferPitch_Value{0, 16};
inline constexpr uint32_t kRbResolveSystemBufferPitch_ValueShr = 6;
inline constexpr uint32_t kRbResolveSystemBufferArrayPitch = 0x088db;   // RB_RESOLVE_SYSTEM_BUFFER_ARRAY_PITCH, usage resolve
inline constexpr Field kRbResolveSystemBufferArrayPitch_Value{0, 29};
inline constexpr uint32_t kRbResolveSystemBufferArrayPitch_ValueShr = 6;
inline constexpr uint32_t kRbResolveSystemFlagBufferBase = 0x088dc;   // RB_RESOLVE_SYSTEM_FLAG_BUFFER_BASE, 64-bit, usage resolve
inline constexpr uint32_t kRbResolveSystemFlagBufferPitch = 0x088de;   // RB_RESOLVE_SYSTEM_FLAG_BUFFER_PITCH, usage resolve
inline constexpr Field kRbResolveSystemFlagBufferPitch_Pitch{0, 11};
inline constexpr uint32_t kRbResolveSystemFlagBufferPitch_PitchShr = 6;
inline constexpr Field kRbResolveSystemFlagBufferPitch_ArrayPitch{11, 18};
inline constexpr uint32_t kRbResolveSystemFlagBufferPitch_ArrayPitchShr = 7;
inline constexpr uint32_t kRbResolveClearColorDw0 = 0x088df;   // RB_RESOLVE_CLEAR_COLOR_DW0, usage resolve
inline constexpr uint32_t kRbResolveClearColorDw1 = 0x088e0;   // RB_RESOLVE_CLEAR_COLOR_DW1, usage resolve
inline constexpr uint32_t kRbResolveClearColorDw2 = 0x088e1;   // RB_RESOLVE_CLEAR_COLOR_DW2, usage resolve
inline constexpr uint32_t kRbResolveClearColorDw3 = 0x088e2;   // RB_RESOLVE_CLEAR_COLOR_DW3, usage resolve
inline constexpr uint32_t kRbResolveOperation = 0x088e3;   // RB_RESOLVE_OPERATION, usage resolve
inline constexpr Field kRbResolveOperation_Type{0, 2};
inline constexpr Field kRbResolveOperation_Sample0{2, 1};
inline constexpr Field kRbResolveOperation_Depth{3, 1};
inline constexpr Field kRbResolveOperation_ClearMask{4, 4};
inline constexpr Field kRbResolveOperation_Last{8, 2};
inline constexpr Field kRbResolveOperation_BufferId{12, 4};
inline constexpr uint32_t kRbUnknown88f0 = 0x088f0;   // RB_UNKNOWN_88F0, usage resolve
inline constexpr Field kRbUnknown88f0_Value{0, 12};
inline constexpr uint32_t kRbUnkFlagBufferBase = 0x088f1;   // RB_UNK_FLAG_BUFFER_BASE, 64-bit
inline constexpr uint32_t kRbUnkFlagBufferPitch = 0x088f3;   // RB_UNK_FLAG_BUFFER_PITCH
inline constexpr Field kRbUnkFlagBufferPitch_Pitch{0, 11};
inline constexpr uint32_t kRbUnkFlagBufferPitch_PitchShr = 6;
inline constexpr Field kRbUnkFlagBufferPitch_ArrayPitch{11, 18};
inline constexpr uint32_t kRbUnkFlagBufferPitch_ArrayPitchShr = 7;
inline constexpr uint32_t kRbVrsConfig = 0x088f4;   // RB_VRS_CONFIG, usage draw
inline constexpr Field kRbVrsConfig_Unk2{2, 1};
inline constexpr Field kRbVrsConfig_PipelineFsrEnable{4, 1};
inline constexpr Field kRbVrsConfig_AttachmentFsrEnable{5, 1};
inline constexpr Field kRbVrsConfig_PrimitiveFsrEnable{18, 1};
inline constexpr uint32_t kRbDepthFlagBufferBase = 0x08900;   // RB_DEPTH_FLAG_BUFFER_BASE, 64-bit, usage draw
inline constexpr uint32_t kRbDepthFlagBufferPitch = 0x08902;   // RB_DEPTH_FLAG_BUFFER_PITCH, usage draw
inline constexpr Field kRbDepthFlagBufferPitch_Pitch{0, 7};
inline constexpr uint32_t kRbDepthFlagBufferPitch_PitchShr = 6;
inline constexpr Field kRbDepthFlagBufferPitch_Unk8{8, 3};
inline constexpr Field kRbDepthFlagBufferPitch_ArrayPitch{11, 17};
inline constexpr uint32_t kRbDepthFlagBufferPitch_ArrayPitchShr = 7;
inline constexpr uint32_t kRbColorFlagBufferAddr = 0x08903;   // RB_COLOR_FLAG_BUFFER[i].ADDR, 64-bit, usage draw
inline constexpr uint32_t kRbColorFlagBufferAddrCount = 8, kRbColorFlagBufferAddrStride = 3;
inline constexpr uint32_t kRbColorFlagBufferPitch = 0x08905;   // RB_COLOR_FLAG_BUFFER[i].PITCH, usage draw
inline constexpr uint32_t kRbColorFlagBufferPitchCount = 8, kRbColorFlagBufferPitchStride = 3;
inline constexpr Field kRbColorFlagBufferPitch_Pitch{0, 11};
inline constexpr uint32_t kRbColorFlagBufferPitch_PitchShr = 6;
inline constexpr Field kRbColorFlagBufferPitch_ArrayPitch{11, 18};
inline constexpr uint32_t kRbColorFlagBufferPitch_ArrayPitchShr = 7;
inline constexpr uint32_t kRbSampleCounterBase = 0x08927;   // RB_SAMPLE_COUNTER_BASE, 64-bit, usage cmd
inline constexpr uint32_t kRbUnknown8a00 = 0x08a00;   // RB_UNKNOWN_8A00, usage draw
inline constexpr uint32_t kRbUnknown8a10 = 0x08a10;   // RB_UNKNOWN_8A10, usage draw
inline constexpr uint32_t kRbUnknown8a20 = 0x08a20;   // RB_UNKNOWN_8A20, usage draw
inline constexpr uint32_t kRbUnknown8a30 = 0x08a30;   // RB_UNKNOWN_8A30, usage draw
inline constexpr uint32_t kRbA2dBltCntl = 0x08c00;   // RB_A2D_BLT_CNTL, usage blit
inline constexpr Field kRbA2dBltCntl_Rotate{0, 3};
inline constexpr Field kRbA2dBltCntl_Overwriteen{3, 1};
inline constexpr Field kRbA2dBltCntl_Unk4{4, 3};
inline constexpr Field kRbA2dBltCntl_SolidColor{7, 1};
inline constexpr Field kRbA2dBltCntl_ColorFormat{8, 8};
inline constexpr Field kRbA2dBltCntl_Scissor{16, 1};
inline constexpr Field kRbA2dBltCntl_Unk17{17, 2};
inline constexpr Field kRbA2dBltCntl_IsSrcYuv{19, 1};
inline constexpr Field kRbA2dBltCntl_Mask{20, 4};
inline constexpr Field kRbA2dBltCntl_Ifmt{24, 3};
inline constexpr Field kRbA2dBltCntl_FullRangeYuv{27, 1};
inline constexpr Field kRbA2dBltCntl_LinearYuv{28, 1};
inline constexpr Field kRbA2dBltCntl_RasterMode{29, 1};
inline constexpr uint32_t kRbA2dPixelCntl = 0x08c01;   // RB_A2D_PIXEL_CNTL, usage blit
inline constexpr Field kRbA2dPixelCntl_Value{0, 32};
inline constexpr Field kRbA2dPixelCntl_PixelOp{0, 2};
inline constexpr Field kRbA2dPixelCntl_ColorSrcFactor{6, 5};
inline constexpr Field kRbA2dPixelCntl_ColorBlendOp{11, 3};
inline constexpr Field kRbA2dPixelCntl_ColorDstFactor{14, 5};
inline constexpr Field kRbA2dPixelCntl_AlphaSrcFactor{19, 5};
inline constexpr Field kRbA2dPixelCntl_AlphaBlendOp{24, 3};
inline constexpr Field kRbA2dPixelCntl_AlphaDstFactor{27, 5};
inline constexpr uint32_t kRbA2dDestBufferInfo = 0x08c17;   // RB_A2D_DEST_BUFFER_INFO, usage blit
inline constexpr Field kRbA2dDestBufferInfo_ColorFormat{0, 8};
inline constexpr Field kRbA2dDestBufferInfo_TileMode{8, 2};
inline constexpr Field kRbA2dDestBufferInfo_ColorSwap{10, 2};
inline constexpr Field kRbA2dDestBufferInfo_Flags{12, 1};
inline constexpr Field kRbA2dDestBufferInfo_Srgb{13, 1};
inline constexpr Field kRbA2dDestBufferInfo_Samples{14, 2};
inline constexpr uint32_t kRbA2dDestBufferBase = 0x08c18;   // RB_A2D_DEST_BUFFER_BASE, 64-bit, usage blit
inline constexpr uint32_t kRbA2dDestBufferPitch = 0x08c1a;   // RB_A2D_DEST_BUFFER_PITCH, usage blit
inline constexpr Field kRbA2dDestBufferPitch_Value{0, 16};
inline constexpr uint32_t kRbA2dDestBufferPitch_ValueShr = 6;
inline constexpr uint32_t kRbA2dDestBufferBase1 = 0x08c1b;   // RB_A2D_DEST_BUFFER_BASE_1, 64-bit, usage blit
inline constexpr uint32_t kRbA2dDestBufferPitch1 = 0x08c1d;   // RB_A2D_DEST_BUFFER_PITCH_1, usage blit
inline constexpr Field kRbA2dDestBufferPitch1_Value{0, 16};
inline constexpr uint32_t kRbA2dDestBufferPitch1_ValueShr = 6;
inline constexpr uint32_t kRbA2dDestBufferBase2 = 0x08c1e;   // RB_A2D_DEST_BUFFER_BASE_2, 64-bit, usage blit
inline constexpr uint32_t kRbA2dDestFlagBufferBase = 0x08c20;   // RB_A2D_DEST_FLAG_BUFFER_BASE, 64-bit, usage blit
inline constexpr uint32_t kRbA2dDestFlagBufferPitch = 0x08c22;   // RB_A2D_DEST_FLAG_BUFFER_PITCH, usage blit
inline constexpr Field kRbA2dDestFlagBufferPitch_Pitch{0, 11};
inline constexpr uint32_t kRbA2dDestFlagBufferPitch_PitchShr = 6;
inline constexpr Field kRbA2dDestFlagBufferPitch_ArrayPitch{11, 18};
inline constexpr uint32_t kRbA2dDestFlagBufferPitch_ArrayPitchShr = 7;
inline constexpr uint32_t kRbA2dDestFlagBufferBase1 = 0x08c23;   // RB_A2D_DEST_FLAG_BUFFER_BASE_1, 64-bit, usage blit
inline constexpr uint32_t kRbA2dDestFlagBufferPitch1 = 0x08c25;   // RB_A2D_DEST_FLAG_BUFFER_PITCH_1, usage blit
inline constexpr Field kRbA2dDestFlagBufferPitch1_Value{0, 8};
inline constexpr uint32_t kRbA2dDestFlagBufferPitch1_ValueShr = 6;
inline constexpr uint32_t kRbA2dClearColorDw0 = 0x08c2c;   // RB_A2D_CLEAR_COLOR_DW0, usage blit
inline constexpr uint32_t kRbA2dClearColorDw1 = 0x08c2d;   // RB_A2D_CLEAR_COLOR_DW1, usage blit
inline constexpr uint32_t kRbA2dClearColorDw2 = 0x08c2e;   // RB_A2D_CLEAR_COLOR_DW2, usage blit
inline constexpr uint32_t kRbA2dClearColorDw3 = 0x08c2f;   // RB_A2D_CLEAR_COLOR_DW3, usage blit
inline constexpr uint32_t kRbRbpCntl = 0x08e01;   // RB_RBP_CNTL, usage cmd
inline constexpr uint32_t kRbDbgEcoCntl = 0x08e04;   // RB_DBG_ECO_CNTL, usage cmd
inline constexpr uint32_t kRbAddrModeCntl = 0x08e05;   // RB_ADDR_MODE_CNTL
inline constexpr Field kRbAddrModeCntl_Value{0, 1};
inline constexpr uint32_t kRbCcuCntl = 0x08e07;   // RB_CCU_CNTL, usage cmd
inline constexpr Field kRbCcuCntl_GmemFastClearDisable{0, 1};
inline constexpr Field kRbCcuCntl_ConcurrentResolve{2, 1};
inline constexpr Field kRbCcuCntl_DepthOffsetHi{7, 1};
inline constexpr Field kRbCcuCntl_ColorOffsetHi{9, 1};
inline constexpr Field kRbCcuCntl_DepthCacheSize{10, 2};
inline constexpr Field kRbCcuCntl_DepthOffset{12, 9};
inline constexpr uint32_t kRbCcuCntl_DepthOffsetShr = 12;
inline constexpr Field kRbCcuCntl_ColorCacheSize{21, 2};
inline constexpr Field kRbCcuCntl_ColorOffset{23, 9};
inline constexpr uint32_t kRbCcuCntl_ColorOffsetShr = 12;
inline constexpr uint32_t kRbNcModeCntl = 0x08e08;   // RB_NC_MODE_CNTL
inline constexpr Field kRbNcModeCntl_Mode{0, 1};
inline constexpr Field kRbNcModeCntl_LowerBit{1, 2};
inline constexpr Field kRbNcModeCntl_MinAccessLength{3, 1};
inline constexpr Field kRbNcModeCntl_Amsbc{4, 1};
inline constexpr Field kRbNcModeCntl_UpperBit{10, 1};
inline constexpr Field kRbNcModeCntl_Rgb565Predicator{11, 1};
inline constexpr Field kRbNcModeCntl_Unk12{12, 2};
inline constexpr uint32_t kRbPerfctrRbSel = 0x08e10;   // RB_PERFCTR_RB_SEL[8] (stride 0x1)
inline constexpr uint32_t kRbPerfctrRbSelCount = 8, kRbPerfctrRbSelStride = 1;
inline constexpr uint32_t kRbPerfctrCcuSel = 0x08e18;   // RB_PERFCTR_CCU_SEL[5] (stride 0x1)
inline constexpr uint32_t kRbPerfctrCcuSelCount = 5, kRbPerfctrCcuSelStride = 1;
inline constexpr uint32_t kRbCmpDbgEcoCntl = 0x08e28;   // RB_CMP_DBG_ECO_CNTL
inline constexpr uint32_t kRbPerfctrCmpSel = 0x08e2c;   // RB_PERFCTR_CMP_SEL[4] (stride 0x1)
inline constexpr uint32_t kRbPerfctrCmpSelCount = 4, kRbPerfctrCmpSelStride = 1;
inline constexpr uint32_t kRbSubBlockSelCntlHost = 0x08e3b;   // RB_SUB_BLOCK_SEL_CNTL_HOST
inline constexpr uint32_t kRbSubBlockSelCntlCd = 0x08e3d;   // RB_SUB_BLOCK_SEL_CNTL_CD
inline constexpr uint32_t kRbContextSwitchGmemSaveRestoreEnable = 0x08e50;   // RB_CONTEXT_SWITCH_GMEM_SAVE_RESTORE_ENABLE
inline constexpr Field kRbContextSwitchGmemSaveRestoreEnable_Value{0, 1};
inline constexpr uint32_t kRbContextSwitchGmemSaveRestoreAddr = 0x08e51;   // RB_CONTEXT_SWITCH_GMEM_SAVE_RESTORE_ADDR
inline constexpr uint32_t kVpcGsParam = 0x09100;   // VPC_GS_PARAM, usage draw
inline constexpr Field kVpcGsParam_Linelengthloc{0, 8};
inline constexpr uint32_t kVpcVsClipCullCntl = 0x09101;   // VPC_VS_CLIP_CULL_CNTL, usage draw
inline constexpr Field kVpcVsClipCullCntl_ClipMask{0, 8};
inline constexpr Field kVpcVsClipCullCntl_ClipDist03Loc{8, 8};
inline constexpr Field kVpcVsClipCullCntl_ClipDist47Loc{16, 8};
inline constexpr uint32_t kVpcGsClipCullCntl = 0x09102;   // VPC_GS_CLIP_CULL_CNTL, usage draw
inline constexpr Field kVpcGsClipCullCntl_ClipMask{0, 8};
inline constexpr Field kVpcGsClipCullCntl_ClipDist03Loc{8, 8};
inline constexpr Field kVpcGsClipCullCntl_ClipDist47Loc{16, 8};
inline constexpr uint32_t kVpcDsClipCullCntl = 0x09103;   // VPC_DS_CLIP_CULL_CNTL, usage draw
inline constexpr Field kVpcDsClipCullCntl_ClipMask{0, 8};
inline constexpr Field kVpcDsClipCullCntl_ClipDist03Loc{8, 8};
inline constexpr Field kVpcDsClipCullCntl_ClipDist47Loc{16, 8};
inline constexpr uint32_t kVpcVsSivCntl = 0x09104;   // VPC_VS_SIV_CNTL, usage draw
inline constexpr Field kVpcVsSivCntl_Layerloc{0, 8};
inline constexpr Field kVpcVsSivCntl_Viewloc{8, 8};
inline constexpr uint32_t kVpcGsSivCntl = 0x09105;   // VPC_GS_SIV_CNTL, usage draw
inline constexpr Field kVpcGsSivCntl_Layerloc{0, 8};
inline constexpr Field kVpcGsSivCntl_Viewloc{8, 8};
inline constexpr uint32_t kVpcDsSivCntl = 0x09106;   // VPC_DS_SIV_CNTL, usage draw
inline constexpr Field kVpcDsSivCntl_Layerloc{0, 8};
inline constexpr Field kVpcDsSivCntl_Viewloc{8, 8};
inline constexpr uint32_t kVpcRastStreamCntl = 0x09107;   // VPC_RAST_STREAM_CNTL, usage draw
inline constexpr Field kVpcRastStreamCntl_Stream{0, 2};
inline constexpr Field kVpcRastStreamCntl_Discard{2, 1};
inline constexpr uint32_t kVpcRastCntl = 0x09108;   // VPC_RAST_CNTL, usage draw
inline constexpr Field kVpcRastCntl_Mode{0, 2};
inline constexpr uint32_t kVpcVaryingInterpModeMode = 0x09200;   // VPC_VARYING_INTERP_MODE[i].MODE, usage draw
inline constexpr uint32_t kVpcVaryingInterpModeModeCount = 8, kVpcVaryingInterpModeModeStride = 1;
inline constexpr uint32_t kVpcVaryingReplaceModeMode = 0x09208;   // VPC_VARYING_REPLACE_MODE[i].MODE, usage draw
inline constexpr uint32_t kVpcVaryingReplaceModeModeCount = 8, kVpcVaryingReplaceModeModeStride = 1;
inline constexpr uint32_t kVpcUnknown9210 = 0x09210;   // VPC_UNKNOWN_9210, usage cmd
inline constexpr Field kVpcUnknown9210_Value{0, 32};
inline constexpr uint32_t kVpcUnknown9211 = 0x09211;   // VPC_UNKNOWN_9211, usage cmd
inline constexpr Field kVpcUnknown9211_Value{0, 32};
inline constexpr uint32_t kVpcVaryingLmTransferCntlDisable = 0x09212;   // VPC_VARYING_LM_TRANSFER_CNTL[i].DISABLE, usage draw
inline constexpr uint32_t kVpcVaryingLmTransferCntlDisableCount = 4, kVpcVaryingLmTransferCntlDisableStride = 1;
inline constexpr uint32_t kVpcSoMappingWptr = 0x09216;   // VPC_SO_MAPPING_WPTR, usage draw
inline constexpr Field kVpcSoMappingWptr_Addr{0, 8};
inline constexpr Field kVpcSoMappingWptr_Reset{16, 1};
inline constexpr uint32_t kVpcSoMappingPort = 0x09217;   // VPC_SO_MAPPING_PORT, usage draw
inline constexpr Field kVpcSoMappingPort_ABuf{0, 2};
inline constexpr Field kVpcSoMappingPort_AOff{2, 9};
inline constexpr uint32_t kVpcSoMappingPort_AOffShr = 2;
inline constexpr Field kVpcSoMappingPort_AEn{11, 1};
inline constexpr Field kVpcSoMappingPort_BBuf{12, 2};
inline constexpr Field kVpcSoMappingPort_BOff{14, 9};
inline constexpr uint32_t kVpcSoMappingPort_BOffShr = 2;
inline constexpr Field kVpcSoMappingPort_BEn{23, 1};
inline constexpr uint32_t kVpcSoQueryBase = 0x09218;   // VPC_SO_QUERY_BASE, 64-bit, usage cmd
inline constexpr uint32_t kVpcSoBufferBase = 0x0921a;   // VPC_SO[i].BUFFER_BASE, 64-bit, usage cmd
inline constexpr uint32_t kVpcSoBufferBaseCount = 4, kVpcSoBufferBaseStride = 7;
inline constexpr uint32_t kVpcSoBufferSize = 0x0921c;   // VPC_SO[i].BUFFER_SIZE, usage cmd
inline constexpr uint32_t kVpcSoBufferSizeCount = 4, kVpcSoBufferSizeStride = 7;
inline constexpr Field kVpcSoBufferSize_Value{2, 30};
inline constexpr uint32_t kVpcSoBufferSize_ValueShr = 2;
inline constexpr uint32_t kVpcSoBufferStride = 0x0921d;   // VPC_SO[i].BUFFER_STRIDE, usage cmd
inline constexpr uint32_t kVpcSoBufferStrideCount = 4, kVpcSoBufferStrideStride = 7;
inline constexpr Field kVpcSoBufferStride_Value{0, 10};
inline constexpr uint32_t kVpcSoBufferStride_ValueShr = 2;
inline constexpr uint32_t kVpcSoBufferOffset = 0x0921e;   // VPC_SO[i].BUFFER_OFFSET, usage cmd
inline constexpr uint32_t kVpcSoBufferOffsetCount = 4, kVpcSoBufferOffsetStride = 7;
inline constexpr Field kVpcSoBufferOffset_Value{2, 30};
inline constexpr uint32_t kVpcSoBufferOffset_ValueShr = 2;
inline constexpr uint32_t kVpcSoFlushBase = 0x0921f;   // VPC_SO[i].FLUSH_BASE, 64-bit, usage cmd
inline constexpr uint32_t kVpcSoFlushBaseCount = 4, kVpcSoFlushBaseStride = 7;
inline constexpr uint32_t kVpcReplaceModeCntl = 0x09236;   // VPC_REPLACE_MODE_CNTL, usage cmd
inline constexpr Field kVpcReplaceModeCntl_Invert{0, 1};
inline constexpr uint32_t kVpcRotationCntl = 0x09300;   // VPC_ROTATION_CNTL, usage cmd
inline constexpr Field kVpcRotationCntl_Value{0, 3};
inline constexpr uint32_t kVpcVsCntl = 0x09301;   // VPC_VS_CNTL, usage draw
inline constexpr Field kVpcVsCntl_StrideInVpc{0, 8};
inline constexpr Field kVpcVsCntl_Positionloc{8, 8};
inline constexpr Field kVpcVsCntl_Psizeloc{16, 8};
inline constexpr Field kVpcVsCntl_Extrapos{24, 4};
inline constexpr uint32_t kVpcGsCntl = 0x09302;   // VPC_GS_CNTL, usage draw
inline constexpr Field kVpcGsCntl_StrideInVpc{0, 8};
inline constexpr Field kVpcGsCntl_Positionloc{8, 8};
inline constexpr Field kVpcGsCntl_Psizeloc{16, 8};
inline constexpr Field kVpcGsCntl_Extrapos{24, 4};
inline constexpr uint32_t kVpcDsCntl = 0x09303;   // VPC_DS_CNTL, usage draw
inline constexpr Field kVpcDsCntl_StrideInVpc{0, 8};
inline constexpr Field kVpcDsCntl_Positionloc{8, 8};
inline constexpr Field kVpcDsCntl_Psizeloc{16, 8};
inline constexpr Field kVpcDsCntl_Extrapos{24, 4};
inline constexpr uint32_t kVpcPsCntl = 0x09304;   // VPC_PS_CNTL, usage draw
inline constexpr Field kVpcPsCntl_Numnonposvar{0, 8};
inline constexpr Field kVpcPsCntl_Primidloc{8, 8};
inline constexpr Field kVpcPsCntl_Varying{16, 1};
inline constexpr Field kVpcPsCntl_Viewidloc{24, 8};
inline constexpr uint32_t kVpcSoCntl = 0x09305;   // VPC_SO_CNTL, usage draw
inline constexpr Field kVpcSoCntl_Buf0Stream{0, 3};
inline constexpr Field kVpcSoCntl_Buf1Stream{3, 3};
inline constexpr Field kVpcSoCntl_Buf2Stream{6, 3};
inline constexpr Field kVpcSoCntl_Buf3Stream{9, 3};
inline constexpr Field kVpcSoCntl_StreamEnable{15, 4};
inline constexpr uint32_t kVpcSoOverride = 0x09306;   // VPC_SO_OVERRIDE, usage draw
inline constexpr Field kVpcSoOverride_Disable{0, 1};
inline constexpr uint32_t kVpcPsRastCntl = 0x09307;   // VPC_PS_RAST_CNTL, usage draw
inline constexpr Field kVpcPsRastCntl_Mode{0, 2};
inline constexpr uint32_t kVpcVsClipCullCntlV2 = 0x09311;   // VPC_VS_CLIP_CULL_CNTL_V2, usage draw
inline constexpr Field kVpcVsClipCullCntlV2_ClipMask{0, 8};
inline constexpr Field kVpcVsClipCullCntlV2_ClipDist03Loc{8, 8};
inline constexpr Field kVpcVsClipCullCntlV2_ClipDist47Loc{16, 8};
inline constexpr uint32_t kVpcGsClipCullCntlV2 = 0x09312;   // VPC_GS_CLIP_CULL_CNTL_V2, usage draw
inline constexpr Field kVpcGsClipCullCntlV2_ClipMask{0, 8};
inline constexpr Field kVpcGsClipCullCntlV2_ClipDist03Loc{8, 8};
inline constexpr Field kVpcGsClipCullCntlV2_ClipDist47Loc{16, 8};
inline constexpr uint32_t kVpcDsClipCullCntlV2 = 0x09313;   // VPC_DS_CLIP_CULL_CNTL_V2, usage draw
inline constexpr Field kVpcDsClipCullCntlV2_ClipMask{0, 8};
inline constexpr Field kVpcDsClipCullCntlV2_ClipDist03Loc{8, 8};
inline constexpr Field kVpcDsClipCullCntlV2_ClipDist47Loc{16, 8};
inline constexpr uint32_t kVpcVsSivCntlV2 = 0x09314;   // VPC_VS_SIV_CNTL_V2, usage draw
inline constexpr Field kVpcVsSivCntlV2_Layerloc{0, 8};
inline constexpr Field kVpcVsSivCntlV2_Viewloc{8, 8};
inline constexpr uint32_t kVpcGsSivCntlV2 = 0x09315;   // VPC_GS_SIV_CNTL_V2, usage draw
inline constexpr Field kVpcGsSivCntlV2_Layerloc{0, 8};
inline constexpr Field kVpcGsSivCntlV2_Viewloc{8, 8};
inline constexpr uint32_t kVpcDsSivCntlV2 = 0x09316;   // VPC_DS_SIV_CNTL_V2, usage draw
inline constexpr Field kVpcDsSivCntlV2_Layerloc{0, 8};
inline constexpr Field kVpcDsSivCntlV2_Viewloc{8, 8};
inline constexpr uint32_t kVpcDbgEcoCntl = 0x09600;   // VPC_DBG_ECO_CNTL, usage cmd
inline constexpr uint32_t kVpcAddrModeCntl = 0x09601;   // VPC_ADDR_MODE_CNTL, usage cmd
inline constexpr Field kVpcAddrModeCntl_Value{0, 1};
inline constexpr uint32_t kVpcLbModeCntl = 0x09602;   // VPC_LB_MODE_CNTL, usage init
inline constexpr Field kVpcLbModeCntl_Value{0, 1};
inline constexpr uint32_t kVpcStatus = 0x09603;   // VPC_STATUS
inline constexpr Field kVpcStatus_Value{0, 27};
inline constexpr uint32_t kVpcPerfctrVpcSel = 0x09604;   // VPC_PERFCTR_VPC_SEL[6] (stride 0x1)
inline constexpr uint32_t kVpcPerfctrVpcSelCount = 6, kVpcPerfctrVpcSelStride = 1;
inline constexpr uint32_t kVpcContextSwitchSoSaveAddr = 0x09634;   // VPC_CONTEXT_SWITCH_SO_SAVE_ADDR, 64-bit
inline constexpr uint32_t kPcHsParam0 = 0x09800;   // PC_HS_PARAM_0, usage draw
inline constexpr Field kPcHsParam0_Value{0, 6};
inline constexpr uint32_t kPcHsParam1 = 0x09801;   // PC_HS_PARAM_1, usage draw
inline constexpr Field kPcHsParam1_Size{0, 11};
inline constexpr Field kPcHsParam1_Unk13{13, 1};
inline constexpr uint32_t kPcDsParam = 0x09802;   // PC_DS_PARAM, usage draw
inline constexpr Field kPcDsParam_Spacing{0, 2};
inline constexpr Field kPcDsParam_Output{2, 2};
inline constexpr uint32_t kPcRestartIndex = 0x09803;   // PC_RESTART_INDEX, usage draw
inline constexpr Field kPcRestartIndex_Value{0, 32};
inline constexpr uint32_t kPcModeCntl = 0x09804;   // PC_MODE_CNTL, usage draw
inline constexpr Field kPcModeCntl_Value{0, 8};
inline constexpr Field kPcModeCntl_Count1{0, 5};
inline constexpr Field kPcModeCntl_Unk5{5, 1};
inline constexpr Field kPcModeCntl_Unk6{6, 1};
inline constexpr Field kPcModeCntl_Unk7{7, 1};
inline constexpr uint32_t kPcPowerCntl = 0x09805;   // PC_POWER_CNTL, usage draw
inline constexpr Field kPcPowerCntl_Value{0, 3};
inline constexpr uint32_t kPcPsCntl = 0x09806;   // PC_PS_CNTL, usage draw
inline constexpr Field kPcPsCntl_Primitiveiden{0, 1};
inline constexpr uint32_t kPcDgenSoCntl = 0x09808;   // PC_DGEN_SO_CNTL, usage draw
inline constexpr Field kPcDgenSoCntl_StreamEnable{15, 4};
inline constexpr uint32_t kPcDgenSuConservativeRasCntl = 0x0980a;   // PC_DGEN_SU_CONSERVATIVE_RAS_CNTL
inline constexpr Field kPcDgenSuConservativeRasCntl_Conservativerasen{0, 1};
inline constexpr uint32_t kPcDrawInitiator = 0x09840;   // PC_DRAW_INITIATOR
inline constexpr Field kPcDrawInitiator_StateId{0, 8};
inline constexpr uint32_t kPcKernelInitiator = 0x09841;   // PC_KERNEL_INITIATOR
inline constexpr Field kPcKernelInitiator_StateId{0, 8};
inline constexpr uint32_t kPcEventInitiator = 0x09842;   // PC_EVENT_INITIATOR
inline constexpr Field kPcEventInitiator_StateId{16, 8};
inline constexpr Field kPcEventInitiator_Event{0, 7};
inline constexpr uint32_t kPcMarker = 0x09880;   // PC_MARKER
inline constexpr uint32_t kPcRastStreamCntl = 0x09980;   // PC_RAST_STREAM_CNTL, usage draw
inline constexpr Field kPcRastStreamCntl_Stream{0, 2};
inline constexpr Field kPcRastStreamCntl_Discard{2, 1};
inline constexpr uint32_t kPcDgenRastCntl = 0x09981;   // PC_DGEN_RAST_CNTL, usage draw
inline constexpr Field kPcDgenRastCntl_Mode{0, 2};
inline constexpr uint32_t kPcCntl = 0x09b00;   // PC_CNTL, usage draw
inline constexpr Field kPcCntl_PrimitiveRestart{0, 1};
inline constexpr Field kPcCntl_ProvokingVtxLast{1, 1};
inline constexpr Field kPcCntl_D3dVertexOrdering{2, 1};
inline constexpr Field kPcCntl_Unk3{3, 1};
inline constexpr uint32_t kPcVsCntl = 0x09b01;   // PC_VS_CNTL, usage draw
inline constexpr Field kPcVsCntl_StrideInVpc{0, 8};
inline constexpr Field kPcVsCntl_Psize{8, 1};
inline constexpr Field kPcVsCntl_Layer{9, 1};
inline constexpr Field kPcVsCntl_View{10, 1};
inline constexpr Field kPcVsCntl_PrimitiveId{11, 1};
inline constexpr Field kPcVsCntl_ClipMask{16, 8};
inline constexpr uint32_t kPcGsCntl = 0x09b02;   // PC_GS_CNTL, usage draw
inline constexpr Field kPcGsCntl_StrideInVpc{0, 8};
inline constexpr Field kPcGsCntl_Psize{8, 1};
inline constexpr Field kPcGsCntl_Layer{9, 1};
inline constexpr Field kPcGsCntl_View{10, 1};
inline constexpr Field kPcGsCntl_PrimitiveId{11, 1};
inline constexpr Field kPcGsCntl_ClipMask{16, 8};
inline constexpr uint32_t kPcHsCntl = 0x09b03;   // PC_HS_CNTL, usage draw
inline constexpr Field kPcHsCntl_StrideInVpc{0, 8};
inline constexpr Field kPcHsCntl_Psize{8, 1};
inline constexpr Field kPcHsCntl_Layer{9, 1};
inline constexpr Field kPcHsCntl_View{10, 1};
inline constexpr Field kPcHsCntl_PrimitiveId{11, 1};
inline constexpr Field kPcHsCntl_ClipMask{16, 8};
inline constexpr uint32_t kPcDsCntl = 0x09b04;   // PC_DS_CNTL, usage draw
inline constexpr Field kPcDsCntl_StrideInVpc{0, 8};
inline constexpr Field kPcDsCntl_Psize{8, 1};
inline constexpr Field kPcDsCntl_Layer{9, 1};
inline constexpr Field kPcDsCntl_View{10, 1};
inline constexpr Field kPcDsCntl_PrimitiveId{11, 1};
inline constexpr Field kPcDsCntl_ClipMask{16, 8};
inline constexpr uint32_t kPcGsParam0 = 0x09b05;   // PC_GS_PARAM_0, usage draw
inline constexpr Field kPcGsParam0_GsVerticesOut{0, 8};
inline constexpr Field kPcGsParam0_GsInvocations{10, 5};
inline constexpr Field kPcGsParam0_Linelengthen{15, 1};
inline constexpr Field kPcGsParam0_GsOutput{16, 2};
inline constexpr Field kPcGsParam0_Unk18{18, 1};
inline constexpr uint32_t kPcPrimitiveCntl6 = 0x09b06;   // PC_PRIMITIVE_CNTL_6, usage draw
inline constexpr Field kPcPrimitiveCntl6_StrideInVpc{0, 11};
inline constexpr uint32_t kPcStereoRenderingCntl = 0x09b07;   // PC_STEREO_RENDERING_CNTL, usage draw
inline constexpr Field kPcStereoRenderingCntl_Enable{0, 1};
inline constexpr Field kPcStereoRenderingCntl_Disablemultipos{1, 1};
inline constexpr Field kPcStereoRenderingCntl_Views{2, 5};
inline constexpr uint32_t kPcStereoRenderingViewmask = 0x09b08;   // PC_STEREO_RENDERING_VIEWMASK, usage draw
inline constexpr Field kPcStereoRenderingViewmask_Value{0, 16};
inline constexpr uint32_t kPc2dEventCmd = 0x09c00;   // PC_2D_EVENT_CMD
inline constexpr Field kPc2dEventCmd_Event{0, 7};
inline constexpr Field kPc2dEventCmd_StateId{8, 8};
inline constexpr uint32_t kPcDbgEcoCntl = 0x09e00;   // PC_DBG_ECO_CNTL
inline constexpr uint32_t kPcAddrModeCntl = 0x09e01;   // PC_ADDR_MODE_CNTL
inline constexpr uint32_t kPcDmaBase = 0x09e04;   // PC_DMA_BASE, 64-bit
inline constexpr uint32_t kPcDmaOffset = 0x09e06;   // PC_DMA_OFFSET
inline constexpr uint32_t kPcDmaSize = 0x09e07;   // PC_DMA_SIZE
inline constexpr uint32_t kPcTessBase = 0x09e08;   // PC_TESS_BASE, 64-bit, usage cmd
inline constexpr uint32_t kPcAutoVertexStride = 0x09e0a;   // PC_AUTO_VERTEX_STRIDE
inline constexpr Field kPcAutoVertexStride_Value{0, 10};
inline constexpr uint32_t kPcDrawcallCntl = 0x09e0b;   // PC_DRAWCALL_CNTL
inline constexpr Field kPcDrawcallCntl_PrimType{0, 6};
inline constexpr Field kPcDrawcallCntl_SourceSelect{6, 2};
inline constexpr Field kPcDrawcallCntl_VisCull{8, 2};
inline constexpr Field kPcDrawcallCntl_IndexSize{10, 2};
inline constexpr Field kPcDrawcallCntl_PatchType{12, 2};
inline constexpr Field kPcDrawcallCntl_GsEnable{16, 1};
inline constexpr Field kPcDrawcallCntl_TessEnable{17, 1};
inline constexpr uint32_t kPcDrawcallInstanceNum = 0x09e0c;   // PC_DRAWCALL_INSTANCE_NUM
inline constexpr uint32_t kPcDrawcallSize = 0x09e0d;   // PC_DRAWCALL_SIZE
inline constexpr uint32_t kPcVisStreamCntl = 0x09e11;   // PC_VIS_STREAM_CNTL
inline constexpr Field kPcVisStreamCntl_Unk0{0, 16};
inline constexpr Field kPcVisStreamCntl_VscSize{16, 6};
inline constexpr Field kPcVisStreamCntl_VscN{22, 5};
inline constexpr uint32_t kPcPvisStreamBinBase = 0x09e12;   // PC_PVIS_STREAM_BIN_BASE, 64-bit
inline constexpr uint32_t kPcDvisStreamBinBase = 0x09e14;   // PC_DVIS_STREAM_BIN_BASE, 64-bit
inline constexpr uint32_t kPcDrawcallCntlOverride = 0x09e1c;   // PC_DRAWCALL_CNTL_OVERRIDE
inline constexpr Field kPcDrawcallCntlOverride_Override{0, 1};
inline constexpr uint32_t kPcPerfctrPcSel = 0x09e34;   // PC_PERFCTR_PC_SEL[8] (stride 0x1)
inline constexpr uint32_t kPcPerfctrPcSelCount = 8, kPcPerfctrPcSelStride = 1;
inline constexpr uint32_t kPcContextSwitchGfxPreemptionMode = 0x09e72;   // PC_CONTEXT_SWITCH_GFX_PREEMPTION_MODE, usage init
inline constexpr uint32_t kVfdCntl0 = 0x0a000;   // VFD_CNTL_0, usage draw
inline constexpr Field kVfdCntl0_FetchCnt{0, 6};
inline constexpr Field kVfdCntl0_DecodeCnt{8, 6};
inline constexpr uint32_t kVfdCntl1 = 0x0a001;   // VFD_CNTL_1, usage draw
inline constexpr Field kVfdCntl1_Regid4vtx{0, 8};
inline constexpr Field kVfdCntl1_Regid4inst{8, 8};
inline constexpr Field kVfdCntl1_Regid4primid{16, 8};
inline constexpr Field kVfdCntl1_Regid4viewid{24, 8};
inline constexpr uint32_t kVfdCntl2 = 0x0a002;   // VFD_CNTL_2, usage draw
inline constexpr Field kVfdCntl2_RegidHsrelpatchid{0, 8};
inline constexpr Field kVfdCntl2_RegidInvocationid{8, 8};
inline constexpr uint32_t kVfdCntl3 = 0x0a003;   // VFD_CNTL_3, usage draw
inline constexpr Field kVfdCntl3_RegidDsprimid{0, 8};
inline constexpr Field kVfdCntl3_RegidDsrelpatchid{8, 8};
inline constexpr Field kVfdCntl3_RegidTessx{16, 8};
inline constexpr Field kVfdCntl3_RegidTessy{24, 8};
inline constexpr uint32_t kVfdCntl4 = 0x0a004;   // VFD_CNTL_4, usage draw
inline constexpr Field kVfdCntl4_RegidDsviewid{0, 8};
inline constexpr uint32_t kVfdCntl5 = 0x0a005;   // VFD_CNTL_5, usage draw
inline constexpr Field kVfdCntl5_RegidGsheader{0, 8};
inline constexpr Field kVfdCntl5_RegidGsviewid{8, 8};
inline constexpr uint32_t kVfdCntl6 = 0x0a006;   // VFD_CNTL_6, usage draw
inline constexpr Field kVfdCntl6_Primid4psen{0, 1};
inline constexpr uint32_t kVfdRenderMode = 0x0a007;   // VFD_RENDER_MODE, usage cmd
inline constexpr Field kVfdRenderMode_RenderMode{0, 3};
inline constexpr uint32_t kVfdStereoRenderingCntl = 0x0a008;   // VFD_STEREO_RENDERING_CNTL, usage draw
inline constexpr Field kVfdStereoRenderingCntl_Enable{0, 1};
inline constexpr Field kVfdStereoRenderingCntl_Disablemultipos{1, 1};
inline constexpr Field kVfdStereoRenderingCntl_Views{2, 5};
inline constexpr uint32_t kVfdModeCntl = 0x0a009;   // VFD_MODE_CNTL, usage cmd
inline constexpr Field kVfdModeCntl_Vertex{0, 1};
inline constexpr Field kVfdModeCntl_Instance{1, 1};
inline constexpr uint32_t kVfdIndexOffset = 0x0a00e;   // VFD_INDEX_OFFSET, usage draw
inline constexpr uint32_t kVfdInstanceStartOffset = 0x0a00f;   // VFD_INSTANCE_START_OFFSET, usage draw
inline constexpr uint32_t kVfdVertexBufferBase = 0x0a010;   // VFD_VERTEX_BUFFER[i].BASE, 64-bit, usage draw
inline constexpr uint32_t kVfdVertexBufferBaseCount = 32, kVfdVertexBufferBaseStride = 4;
inline constexpr uint32_t kVfdVertexBufferSize = 0x0a012;   // VFD_VERTEX_BUFFER[i].SIZE, usage draw
inline constexpr uint32_t kVfdVertexBufferSizeCount = 32, kVfdVertexBufferSizeStride = 4;
inline constexpr uint32_t kVfdVertexBufferStride = 0x0a013;   // VFD_VERTEX_BUFFER[i].STRIDE, usage draw
inline constexpr uint32_t kVfdVertexBufferStrideCount = 32, kVfdVertexBufferStrideStride = 4;
inline constexpr Field kVfdVertexBufferStride_Value{0, 12};
inline constexpr uint32_t kVfdFetchInstrInstr = 0x0a090;   // VFD_FETCH_INSTR[i].INSTR, usage draw
inline constexpr uint32_t kVfdFetchInstrInstrCount = 32, kVfdFetchInstrInstrStride = 2;
inline constexpr Field kVfdFetchInstrInstr_Idx{0, 5};
inline constexpr Field kVfdFetchInstrInstr_Offset{5, 12};
inline constexpr Field kVfdFetchInstrInstr_Instanced{17, 1};
inline constexpr Field kVfdFetchInstrInstr_Format{20, 8};
inline constexpr Field kVfdFetchInstrInstr_Swap{28, 2};
inline constexpr Field kVfdFetchInstrInstr_Unk30{30, 1};
inline constexpr Field kVfdFetchInstrInstr_Float{31, 1};
inline constexpr uint32_t kVfdFetchInstrStepRate = 0x0a091;   // VFD_FETCH_INSTR[i].STEP_RATE, usage draw
inline constexpr uint32_t kVfdFetchInstrStepRateCount = 32, kVfdFetchInstrStepRateStride = 2;
inline constexpr uint32_t kVfdDestCntlInstr = 0x0a0d0;   // VFD_DEST_CNTL[i].INSTR, usage draw
inline constexpr uint32_t kVfdDestCntlInstrCount = 32, kVfdDestCntlInstrStride = 1;
inline constexpr Field kVfdDestCntlInstr_Writemask{0, 4};
inline constexpr Field kVfdDestCntlInstr_Regid{4, 8};
inline constexpr uint32_t kVfdPowerCntl = 0x0a0f8;   // VFD_POWER_CNTL, usage draw
inline constexpr Field kVfdPowerCntl_Value{0, 3};
inline constexpr uint32_t kVfdAddrModeCntl = 0x0a601;   // VFD_ADDR_MODE_CNTL
inline constexpr uint32_t kVfdPerfctrVfdSel = 0x0a610;   // VFD_PERFCTR_VFD_SEL[8] (stride 0x1)
inline constexpr uint32_t kVfdPerfctrVfdSelCount = 8, kVfdPerfctrVfdSelStride = 1;
inline constexpr uint32_t kSpVsCntl0 = 0x0a800;   // SP_VS_CNTL_0, usage draw
inline constexpr Field kSpVsCntl0_Threadmode{0, 1};
inline constexpr Field kSpVsCntl0_Halfregfootprint{1, 6};
inline constexpr Field kSpVsCntl0_Fullregfootprint{7, 6};
inline constexpr Field kSpVsCntl0_Branchstack{13, 7};
inline constexpr Field kSpVsCntl0_Mergedregs{20, 1};
inline constexpr Field kSpVsCntl0_Earlypreamble{21, 1};
inline constexpr uint32_t kSpVsBooleanCfMask = 0x0a801;   // SP_VS_BOOLEAN_CF_MASK
inline constexpr uint32_t kSpVsOutputCntl = 0x0a802;   // SP_VS_OUTPUT_CNTL, usage draw
inline constexpr Field kSpVsOutputCntl_Out{0, 6};
inline constexpr uint32_t kSpVsOutput = 0x0a803;   // SP_VS_OUTPUT[i].REG, usage draw
inline constexpr uint32_t kSpVsOutputCount = 16, kSpVsOutputStride = 1;
inline constexpr Field kSpVsOutput_ARegid{0, 8};
inline constexpr Field kSpVsOutput_ACompmask{8, 4};
inline constexpr Field kSpVsOutput_BRegid{16, 8};
inline constexpr Field kSpVsOutput_BCompmask{24, 4};
inline constexpr uint32_t kSpVsVpcDest = 0x0a813;   // SP_VS_VPC_DEST[i].REG, usage draw
inline constexpr uint32_t kSpVsVpcDestCount = 8, kSpVsVpcDestStride = 1;
inline constexpr Field kSpVsVpcDest_Outloc0{0, 8};
inline constexpr Field kSpVsVpcDest_Outloc1{8, 8};
inline constexpr Field kSpVsVpcDest_Outloc2{16, 8};
inline constexpr Field kSpVsVpcDest_Outloc3{24, 8};
inline constexpr uint32_t kSpVsProgramCounterOffset = 0x0a81b;   // SP_VS_PROGRAM_COUNTER_OFFSET, usage draw
inline constexpr uint32_t kSpVsBase = 0x0a81c;   // SP_VS_BASE, 64-bit, usage draw
inline constexpr uint32_t kSpVsPvtMemParam = 0x0a81e;   // SP_VS_PVT_MEM_PARAM, usage draw
inline constexpr Field kSpVsPvtMemParam_Memsizeperitem{0, 8};
inline constexpr uint32_t kSpVsPvtMemParam_MemsizeperitemShr = 9;
inline constexpr Field kSpVsPvtMemParam_Hwstacksizeperthread{24, 8};
inline constexpr uint32_t kSpVsPvtMemBase = 0x0a81f;   // SP_VS_PVT_MEM_BASE, 64-bit, usage draw
inline constexpr uint32_t kSpVsPvtMemSize = 0x0a821;   // SP_VS_PVT_MEM_SIZE, usage draw
inline constexpr Field kSpVsPvtMemSize_Totalpvtmemsize{0, 18};
inline constexpr uint32_t kSpVsPvtMemSize_TotalpvtmemsizeShr = 12;
inline constexpr Field kSpVsPvtMemSize_Perwavememlayout{31, 1};
inline constexpr uint32_t kSpVsTsize = 0x0a822;   // SP_VS_TSIZE, usage draw
inline constexpr Field kSpVsTsize_Value{0, 8};
inline constexpr uint32_t kSpVsConfig = 0x0a823;   // SP_VS_CONFIG, usage draw
inline constexpr Field kSpVsConfig_BindlessTex{0, 1};
inline constexpr Field kSpVsConfig_BindlessSamp{1, 1};
inline constexpr Field kSpVsConfig_BindlessUav{2, 1};
inline constexpr Field kSpVsConfig_BindlessUbo{3, 1};
inline constexpr Field kSpVsConfig_Enabled{8, 1};
inline constexpr Field kSpVsConfig_Ntex{9, 8};
inline constexpr Field kSpVsConfig_Nsamp{17, 5};
inline constexpr Field kSpVsConfig_Nuav{22, 7};
inline constexpr uint32_t kSpVsInstrSize = 0x0a824;   // SP_VS_INSTR_SIZE, usage draw
inline constexpr Field kSpVsInstrSize_Value{0, 28};
inline constexpr uint32_t kSpVsPvtMemStackOffset = 0x0a825;   // SP_VS_PVT_MEM_STACK_OFFSET, usage draw
inline constexpr Field kSpVsPvtMemStackOffset_Offset{0, 19};
inline constexpr uint32_t kSpVsPvtMemStackOffset_OffsetShr = 11;
inline constexpr uint32_t kSpVsHysteresis = 0x0a826;   // SP_VS_HYSTERESIS
inline constexpr uint32_t kSpHsCntl0 = 0x0a830;   // SP_HS_CNTL_0, usage draw
inline constexpr Field kSpHsCntl0_Threadmode{0, 1};
inline constexpr Field kSpHsCntl0_Halfregfootprint{1, 6};
inline constexpr Field kSpHsCntl0_Fullregfootprint{7, 6};
inline constexpr Field kSpHsCntl0_Branchstack{13, 7};
inline constexpr Field kSpHsCntl0_Earlypreamble{20, 1};
inline constexpr uint32_t kSpHsCntl1 = 0x0a831;   // SP_HS_CNTL_1, usage draw
inline constexpr Field kSpHsCntl1_Value{0, 8};
inline constexpr uint32_t kSpHsBooleanCfMask = 0x0a832;   // SP_HS_BOOLEAN_CF_MASK, usage draw
inline constexpr uint32_t kSpHsProgramCounterOffset = 0x0a833;   // SP_HS_PROGRAM_COUNTER_OFFSET, usage draw
inline constexpr uint32_t kSpHsBase = 0x0a834;   // SP_HS_BASE, 64-bit, usage draw
inline constexpr uint32_t kSpHsPvtMemParam = 0x0a836;   // SP_HS_PVT_MEM_PARAM, usage draw
inline constexpr Field kSpHsPvtMemParam_Memsizeperitem{0, 8};
inline constexpr uint32_t kSpHsPvtMemParam_MemsizeperitemShr = 9;
inline constexpr Field kSpHsPvtMemParam_Hwstacksizeperthread{24, 8};
inline constexpr uint32_t kSpHsPvtMemBase = 0x0a837;   // SP_HS_PVT_MEM_BASE, 64-bit, usage draw
inline constexpr uint32_t kSpHsPvtMemSize = 0x0a839;   // SP_HS_PVT_MEM_SIZE, usage draw
inline constexpr Field kSpHsPvtMemSize_Totalpvtmemsize{0, 18};
inline constexpr uint32_t kSpHsPvtMemSize_TotalpvtmemsizeShr = 12;
inline constexpr Field kSpHsPvtMemSize_Perwavememlayout{31, 1};
inline constexpr uint32_t kSpHsTsize = 0x0a83a;   // SP_HS_TSIZE, usage draw
inline constexpr Field kSpHsTsize_Value{0, 8};
inline constexpr uint32_t kSpHsConfig = 0x0a83b;   // SP_HS_CONFIG, usage draw
inline constexpr Field kSpHsConfig_BindlessTex{0, 1};
inline constexpr Field kSpHsConfig_BindlessSamp{1, 1};
inline constexpr Field kSpHsConfig_BindlessUav{2, 1};
inline constexpr Field kSpHsConfig_BindlessUbo{3, 1};
inline constexpr Field kSpHsConfig_Enabled{8, 1};
inline constexpr Field kSpHsConfig_Ntex{9, 8};
inline constexpr Field kSpHsConfig_Nsamp{17, 5};
inline constexpr Field kSpHsConfig_Nuav{22, 7};
inline constexpr uint32_t kSpHsInstrSize = 0x0a83c;   // SP_HS_INSTR_SIZE, usage draw
inline constexpr Field kSpHsInstrSize_Value{0, 28};
inline constexpr uint32_t kSpHsPvtMemStackOffset = 0x0a83d;   // SP_HS_PVT_MEM_STACK_OFFSET, usage draw
inline constexpr Field kSpHsPvtMemStackOffset_Offset{0, 19};
inline constexpr uint32_t kSpHsPvtMemStackOffset_OffsetShr = 11;
inline constexpr uint32_t kSpHsHysteresis = 0x0a83e;   // SP_HS_HYSTERESIS
inline constexpr uint32_t kSpDsCntl0 = 0x0a840;   // SP_DS_CNTL_0, usage draw
inline constexpr Field kSpDsCntl0_Threadmode{0, 1};
inline constexpr Field kSpDsCntl0_Halfregfootprint{1, 6};
inline constexpr Field kSpDsCntl0_Fullregfootprint{7, 6};
inline constexpr Field kSpDsCntl0_Branchstack{13, 7};
inline constexpr Field kSpDsCntl0_Earlypreamble{20, 1};
inline constexpr uint32_t kSpDsBooleanCfMask = 0x0a841;   // SP_DS_BOOLEAN_CF_MASK
inline constexpr uint32_t kSpDsOutputCntl = 0x0a842;   // SP_DS_OUTPUT_CNTL, usage draw
inline constexpr Field kSpDsOutputCntl_Out{0, 6};
inline constexpr uint32_t kSpDsOutput = 0x0a843;   // SP_DS_OUTPUT[i].REG, usage draw
inline constexpr uint32_t kSpDsOutputCount = 16, kSpDsOutputStride = 1;
inline constexpr Field kSpDsOutput_ARegid{0, 8};
inline constexpr Field kSpDsOutput_ACompmask{8, 4};
inline constexpr Field kSpDsOutput_BRegid{16, 8};
inline constexpr Field kSpDsOutput_BCompmask{24, 4};
inline constexpr uint32_t kSpDsVpcDest = 0x0a853;   // SP_DS_VPC_DEST[i].REG, usage draw
inline constexpr uint32_t kSpDsVpcDestCount = 8, kSpDsVpcDestStride = 1;
inline constexpr Field kSpDsVpcDest_Outloc0{0, 8};
inline constexpr Field kSpDsVpcDest_Outloc1{8, 8};
inline constexpr Field kSpDsVpcDest_Outloc2{16, 8};
inline constexpr Field kSpDsVpcDest_Outloc3{24, 8};
inline constexpr uint32_t kSpDsProgramCounterOffset = 0x0a85b;   // SP_DS_PROGRAM_COUNTER_OFFSET, usage draw
inline constexpr uint32_t kSpDsBase = 0x0a85c;   // SP_DS_BASE, 64-bit, usage draw
inline constexpr uint32_t kSpDsPvtMemParam = 0x0a85e;   // SP_DS_PVT_MEM_PARAM, usage draw
inline constexpr Field kSpDsPvtMemParam_Memsizeperitem{0, 8};
inline constexpr uint32_t kSpDsPvtMemParam_MemsizeperitemShr = 9;
inline constexpr Field kSpDsPvtMemParam_Hwstacksizeperthread{24, 8};
inline constexpr uint32_t kSpDsPvtMemBase = 0x0a85f;   // SP_DS_PVT_MEM_BASE, 64-bit, usage draw
inline constexpr uint32_t kSpDsPvtMemSize = 0x0a861;   // SP_DS_PVT_MEM_SIZE, usage draw
inline constexpr Field kSpDsPvtMemSize_Totalpvtmemsize{0, 18};
inline constexpr uint32_t kSpDsPvtMemSize_TotalpvtmemsizeShr = 12;
inline constexpr Field kSpDsPvtMemSize_Perwavememlayout{31, 1};
inline constexpr uint32_t kSpDsTsize = 0x0a862;   // SP_DS_TSIZE, usage draw
inline constexpr Field kSpDsTsize_Value{0, 8};
inline constexpr uint32_t kSpDsConfig = 0x0a863;   // SP_DS_CONFIG, usage draw
inline constexpr Field kSpDsConfig_BindlessTex{0, 1};
inline constexpr Field kSpDsConfig_BindlessSamp{1, 1};
inline constexpr Field kSpDsConfig_BindlessUav{2, 1};
inline constexpr Field kSpDsConfig_BindlessUbo{3, 1};
inline constexpr Field kSpDsConfig_Enabled{8, 1};
inline constexpr Field kSpDsConfig_Ntex{9, 8};
inline constexpr Field kSpDsConfig_Nsamp{17, 5};
inline constexpr Field kSpDsConfig_Nuav{22, 7};
inline constexpr uint32_t kSpDsInstrSize = 0x0a864;   // SP_DS_INSTR_SIZE, usage draw
inline constexpr Field kSpDsInstrSize_Value{0, 28};
inline constexpr uint32_t kSpDsPvtMemStackOffset = 0x0a865;   // SP_DS_PVT_MEM_STACK_OFFSET, usage draw
inline constexpr Field kSpDsPvtMemStackOffset_Offset{0, 19};
inline constexpr uint32_t kSpDsPvtMemStackOffset_OffsetShr = 11;
inline constexpr uint32_t kSpDsHysteresis = 0x0a866;   // SP_DS_HYSTERESIS
inline constexpr uint32_t kSpGsCntl0 = 0x0a870;   // SP_GS_CNTL_0, usage draw
inline constexpr Field kSpGsCntl0_Threadmode{0, 1};
inline constexpr Field kSpGsCntl0_Halfregfootprint{1, 6};
inline constexpr Field kSpGsCntl0_Fullregfootprint{7, 6};
inline constexpr Field kSpGsCntl0_Branchstack{13, 7};
inline constexpr Field kSpGsCntl0_Earlypreamble{20, 1};
inline constexpr uint32_t kSpGsCntl1 = 0x0a871;   // SP_GS_CNTL_1, usage draw
inline constexpr Field kSpGsCntl1_Value{0, 8};
inline constexpr uint32_t kSpGsBooleanCfMask = 0x0a872;   // SP_GS_BOOLEAN_CF_MASK, usage draw
inline constexpr uint32_t kSpGsOutputCntl = 0x0a873;   // SP_GS_OUTPUT_CNTL, usage draw
inline constexpr Field kSpGsOutputCntl_Out{0, 6};
inline constexpr Field kSpGsOutputCntl_FlagsRegid{6, 8};
inline constexpr uint32_t kSpGsOutput = 0x0a874;   // SP_GS_OUTPUT[i].REG, usage draw
inline constexpr uint32_t kSpGsOutputCount = 16, kSpGsOutputStride = 1;
inline constexpr Field kSpGsOutput_ARegid{0, 8};
inline constexpr Field kSpGsOutput_ACompmask{8, 4};
inline constexpr Field kSpGsOutput_BRegid{16, 8};
inline constexpr Field kSpGsOutput_BCompmask{24, 4};
inline constexpr uint32_t kSpGsVpcDest = 0x0a884;   // SP_GS_VPC_DEST[i].REG, usage draw
inline constexpr uint32_t kSpGsVpcDestCount = 8, kSpGsVpcDestStride = 1;
inline constexpr Field kSpGsVpcDest_Outloc0{0, 8};
inline constexpr Field kSpGsVpcDest_Outloc1{8, 8};
inline constexpr Field kSpGsVpcDest_Outloc2{16, 8};
inline constexpr Field kSpGsVpcDest_Outloc3{24, 8};
inline constexpr uint32_t kSpGsProgramCounterOffset = 0x0a88c;   // SP_GS_PROGRAM_COUNTER_OFFSET, usage draw
inline constexpr uint32_t kSpGsBase = 0x0a88d;   // SP_GS_BASE, 64-bit, usage draw
inline constexpr uint32_t kSpGsPvtMemParam = 0x0a88f;   // SP_GS_PVT_MEM_PARAM, usage draw
inline constexpr Field kSpGsPvtMemParam_Memsizeperitem{0, 8};
inline constexpr uint32_t kSpGsPvtMemParam_MemsizeperitemShr = 9;
inline constexpr Field kSpGsPvtMemParam_Hwstacksizeperthread{24, 8};
inline constexpr uint32_t kSpGsPvtMemBase = 0x0a890;   // SP_GS_PVT_MEM_BASE, 64-bit, usage draw
inline constexpr uint32_t kSpGsPvtMemSize = 0x0a892;   // SP_GS_PVT_MEM_SIZE, usage draw
inline constexpr Field kSpGsPvtMemSize_Totalpvtmemsize{0, 18};
inline constexpr uint32_t kSpGsPvtMemSize_TotalpvtmemsizeShr = 12;
inline constexpr Field kSpGsPvtMemSize_Perwavememlayout{31, 1};
inline constexpr uint32_t kSpGsTsize = 0x0a893;   // SP_GS_TSIZE, usage draw
inline constexpr Field kSpGsTsize_Value{0, 8};
inline constexpr uint32_t kSpGsConfig = 0x0a894;   // SP_GS_CONFIG, usage draw
inline constexpr Field kSpGsConfig_BindlessTex{0, 1};
inline constexpr Field kSpGsConfig_BindlessSamp{1, 1};
inline constexpr Field kSpGsConfig_BindlessUav{2, 1};
inline constexpr Field kSpGsConfig_BindlessUbo{3, 1};
inline constexpr Field kSpGsConfig_Enabled{8, 1};
inline constexpr Field kSpGsConfig_Ntex{9, 8};
inline constexpr Field kSpGsConfig_Nsamp{17, 5};
inline constexpr Field kSpGsConfig_Nuav{22, 7};
inline constexpr uint32_t kSpGsInstrSize = 0x0a895;   // SP_GS_INSTR_SIZE, usage draw
inline constexpr Field kSpGsInstrSize_Value{0, 28};
inline constexpr uint32_t kSpGsPvtMemStackOffset = 0x0a896;   // SP_GS_PVT_MEM_STACK_OFFSET, usage draw
inline constexpr Field kSpGsPvtMemStackOffset_Offset{0, 19};
inline constexpr uint32_t kSpGsPvtMemStackOffset_OffsetShr = 11;
inline constexpr uint32_t kSpGsHysteresis = 0x0a897;   // SP_GS_HYSTERESIS
inline constexpr uint32_t kSpVsSamplerBase = 0x0a8a0;   // SP_VS_SAMPLER_BASE, 64-bit, usage cmd
inline constexpr uint32_t kSpHsSamplerBase = 0x0a8a2;   // SP_HS_SAMPLER_BASE, 64-bit, usage cmd
inline constexpr uint32_t kSpDsSamplerBase = 0x0a8a4;   // SP_DS_SAMPLER_BASE, 64-bit, usage cmd
inline constexpr uint32_t kSpGsSamplerBase = 0x0a8a6;   // SP_GS_SAMPLER_BASE, 64-bit, usage cmd
inline constexpr uint32_t kSpVsTexmemobjBase = 0x0a8a8;   // SP_VS_TEXMEMOBJ_BASE, 64-bit, usage cmd
inline constexpr uint32_t kSpHsTexmemobjBase = 0x0a8aa;   // SP_HS_TEXMEMOBJ_BASE, 64-bit, usage cmd
inline constexpr uint32_t kSpDsTexmemobjBase = 0x0a8ac;   // SP_DS_TEXMEMOBJ_BASE, 64-bit, usage cmd
inline constexpr uint32_t kSpGsTexmemobjBase = 0x0a8ae;   // SP_GS_TEXMEMOBJ_BASE, 64-bit, usage cmd
inline constexpr uint32_t kSpPsCntl0 = 0x0a980;   // SP_PS_CNTL_0, usage draw
inline constexpr Field kSpPsCntl0_Threadmode{0, 1};
inline constexpr Field kSpPsCntl0_Halfregfootprint{1, 6};
inline constexpr Field kSpPsCntl0_Fullregfootprint{7, 6};
inline constexpr Field kSpPsCntl0_Branchstack{13, 7};
inline constexpr Field kSpPsCntl0_Threadsize{20, 1};
inline constexpr Field kSpPsCntl0_Unk21{21, 1};
inline constexpr Field kSpPsCntl0_Varying{22, 1};
inline constexpr Field kSpPsCntl0_Lodpixmask{23, 1};
inline constexpr Field kSpPsCntl0_Inoutregoverlap{24, 1};
inline constexpr Field kSpPsCntl0_Unk25{25, 1};
inline constexpr Field kSpPsCntl0_Pixlodenable{26, 1};
inline constexpr Field kSpPsCntl0_Earlypreamble{28, 1};
inline constexpr Field kSpPsCntl0_Mergedregs{31, 1};
inline constexpr uint32_t kSpPsBooleanCfMask = 0x0a981;   // SP_PS_BOOLEAN_CF_MASK
inline constexpr uint32_t kSpPsProgramCounterOffset = 0x0a982;   // SP_PS_PROGRAM_COUNTER_OFFSET, usage draw
inline constexpr uint32_t kSpPsBase = 0x0a983;   // SP_PS_BASE, 64-bit, usage draw
inline constexpr uint32_t kSpPsPvtMemParam = 0x0a985;   // SP_PS_PVT_MEM_PARAM, usage draw
inline constexpr Field kSpPsPvtMemParam_Memsizeperitem{0, 8};
inline constexpr uint32_t kSpPsPvtMemParam_MemsizeperitemShr = 9;
inline constexpr Field kSpPsPvtMemParam_Hwstacksizeperthread{24, 8};
inline constexpr uint32_t kSpPsPvtMemBase = 0x0a986;   // SP_PS_PVT_MEM_BASE, 64-bit, usage draw
inline constexpr uint32_t kSpPsPvtMemSize = 0x0a988;   // SP_PS_PVT_MEM_SIZE, usage draw
inline constexpr Field kSpPsPvtMemSize_Totalpvtmemsize{0, 18};
inline constexpr uint32_t kSpPsPvtMemSize_TotalpvtmemsizeShr = 12;
inline constexpr Field kSpPsPvtMemSize_Perwavememlayout{31, 1};
inline constexpr uint32_t kSpBlendCntl = 0x0a989;   // SP_BLEND_CNTL, usage draw
inline constexpr Field kSpBlendCntl_EnableBlend{0, 8};
inline constexpr Field kSpBlendCntl_IndependentBlendEn{8, 1};
inline constexpr Field kSpBlendCntl_DualColorInEnable{9, 1};
inline constexpr Field kSpBlendCntl_AlphaToCoverage{10, 1};
inline constexpr uint32_t kSpSrgbCntl = 0x0a98a;   // SP_SRGB_CNTL, usage draw
inline constexpr Field kSpSrgbCntl_SrgbMrt0{0, 1};
inline constexpr Field kSpSrgbCntl_SrgbMrt1{1, 1};
inline constexpr Field kSpSrgbCntl_SrgbMrt2{2, 1};
inline constexpr Field kSpSrgbCntl_SrgbMrt3{3, 1};
inline constexpr Field kSpSrgbCntl_SrgbMrt4{4, 1};
inline constexpr Field kSpSrgbCntl_SrgbMrt5{5, 1};
inline constexpr Field kSpSrgbCntl_SrgbMrt6{6, 1};
inline constexpr Field kSpSrgbCntl_SrgbMrt7{7, 1};
inline constexpr uint32_t kSpPsOutputMask = 0x0a98b;   // SP_PS_OUTPUT_MASK, usage draw
inline constexpr Field kSpPsOutputMask_Rt0{0, 4};
inline constexpr Field kSpPsOutputMask_Rt1{4, 4};
inline constexpr Field kSpPsOutputMask_Rt2{8, 4};
inline constexpr Field kSpPsOutputMask_Rt3{12, 4};
inline constexpr Field kSpPsOutputMask_Rt4{16, 4};
inline constexpr Field kSpPsOutputMask_Rt5{20, 4};
inline constexpr Field kSpPsOutputMask_Rt6{24, 4};
inline constexpr Field kSpPsOutputMask_Rt7{28, 4};
inline constexpr uint32_t kSpPsOutputCntl = 0x0a98c;   // SP_PS_OUTPUT_CNTL, usage draw
inline constexpr Field kSpPsOutputCntl_DualColorInEnable{0, 1};
inline constexpr Field kSpPsOutputCntl_DepthRegid{8, 8};
inline constexpr Field kSpPsOutputCntl_SampmaskRegid{16, 8};
inline constexpr Field kSpPsOutputCntl_StencilrefRegid{24, 8};
inline constexpr uint32_t kSpPsMrtCntl = 0x0a98d;   // SP_PS_MRT_CNTL, usage draw
inline constexpr Field kSpPsMrtCntl_Mrt{0, 4};
inline constexpr uint32_t kSpPsOutput = 0x0a98e;   // SP_PS_OUTPUT[i].REG, usage draw
inline constexpr uint32_t kSpPsOutputCount = 8, kSpPsOutputStride = 1;
inline constexpr Field kSpPsOutput_Regid{0, 8};
inline constexpr Field kSpPsOutput_HalfPrecision{8, 1};
inline constexpr uint32_t kSpPsMrt = 0x0a996;   // SP_PS_MRT[i].REG, usage draw
inline constexpr uint32_t kSpPsMrtCount = 8, kSpPsMrtStride = 1;
inline constexpr Field kSpPsMrt_ColorFormat{0, 8};
inline constexpr Field kSpPsMrt_ColorSint{8, 1};
inline constexpr Field kSpPsMrt_ColorUint{9, 1};
inline constexpr Field kSpPsMrt_Unk10{10, 1};
inline constexpr uint32_t kSpPsInitialTexLoadCntl = 0x0a99e;   // SP_PS_INITIAL_TEX_LOAD_CNTL, usage draw
inline constexpr Field kSpPsInitialTexLoadCntl_Count{0, 3};
inline constexpr Field kSpPsInitialTexLoadCntl_IjWriteDisable{3, 1};
inline constexpr Field kSpPsInitialTexLoadCntl_Endofquad{4, 1};
inline constexpr Field kSpPsInitialTexLoadCntl_WriteColorToOutput{5, 1};
inline constexpr Field kSpPsInitialTexLoadCntl_Constslotid{6, 9};
inline constexpr uint32_t kSpPsInitialTexLoadCmd = 0x0a99f;   // SP_PS_INITIAL_TEX_LOAD[i].CMD, usage draw
inline constexpr uint32_t kSpPsInitialTexLoadCmdCount = 4, kSpPsInitialTexLoadCmdStride = 1;
inline constexpr Field kSpPsInitialTexLoadCmd_Src{0, 7};
inline constexpr Field kSpPsInitialTexLoadCmd_SampId{7, 4};
inline constexpr Field kSpPsInitialTexLoadCmd_TexId{11, 5};
inline constexpr Field kSpPsInitialTexLoadCmd_Dst{16, 6};
inline constexpr Field kSpPsInitialTexLoadCmd_Wrmask{22, 4};
inline constexpr Field kSpPsInitialTexLoadCmd_Half{26, 1};
inline constexpr Field kSpPsInitialTexLoadCmd_Unk27{27, 1};
inline constexpr Field kSpPsInitialTexLoadCmd_Bindless{28, 1};
inline constexpr Field kSpPsInitialTexLoadCmd_Cmd{29, 3};
inline constexpr uint32_t kSpPsInitialTexIndexCmd = 0x0a9a3;   // SP_PS_INITIAL_TEX_INDEX[i].CMD, usage draw
inline constexpr uint32_t kSpPsInitialTexIndexCmdCount = 4, kSpPsInitialTexIndexCmdStride = 1;
inline constexpr Field kSpPsInitialTexIndexCmd_SampId{0, 16};
inline constexpr Field kSpPsInitialTexIndexCmd_TexId{16, 16};
inline constexpr uint32_t kSpPsTsize = 0x0a9a7;   // SP_PS_TSIZE, usage draw
inline constexpr Field kSpPsTsize_Value{0, 8};
inline constexpr uint32_t kSpUnknownA9a8 = 0x0a9a8;   // SP_UNKNOWN_A9A8, usage cmd
inline constexpr Field kSpUnknownA9a8_Value{0, 17};
inline constexpr uint32_t kSpPsPvtMemStackOffset = 0x0a9a9;   // SP_PS_PVT_MEM_STACK_OFFSET, usage draw
inline constexpr Field kSpPsPvtMemStackOffset_Offset{0, 19};
inline constexpr uint32_t kSpPsPvtMemStackOffset_OffsetShr = 11;
inline constexpr uint32_t kSpPsHysteresis = 0x0a9ab;   // SP_PS_HYSTERESIS
inline constexpr uint32_t kSpCsCntl0 = 0x0a9b0;   // SP_CS_CNTL_0, usage compute
inline constexpr Field kSpCsCntl0_Threadmode{0, 1};
inline constexpr Field kSpCsCntl0_Halfregfootprint{1, 6};
inline constexpr Field kSpCsCntl0_Fullregfootprint{7, 6};
inline constexpr Field kSpCsCntl0_Branchstack{13, 7};
inline constexpr Field kSpCsCntl0_Threadsize{20, 1};
inline constexpr Field kSpCsCntl0_Unk21{21, 1};
inline constexpr Field kSpCsCntl0_Computerrmodeen{22, 1};
inline constexpr Field kSpCsCntl0_Earlypreamble{23, 1};
inline constexpr Field kSpCsCntl0_Mergedregs{31, 1};
inline constexpr uint32_t kSpCsCntl1 = 0x0a9b1;   // SP_CS_CNTL_1, usage compute
inline constexpr Field kSpCsCntl1_SharedSize{0, 5};
inline constexpr Field kSpCsCntl1_Constantrammode{5, 2};
inline constexpr Field kSpCsCntl1_AltLmEncode{26, 1};
inline constexpr uint32_t kSpCsBooleanCfMask = 0x0a9b2;   // SP_CS_BOOLEAN_CF_MASK, usage compute
inline constexpr uint32_t kSpCsProgramCounterOffset = 0x0a9b3;   // SP_CS_PROGRAM_COUNTER_OFFSET, usage compute
inline constexpr uint32_t kSpCsBase = 0x0a9b4;   // SP_CS_BASE, 64-bit, usage compute
inline constexpr uint32_t kSpCsPvtMemParam = 0x0a9b6;   // SP_CS_PVT_MEM_PARAM, usage compute
inline constexpr Field kSpCsPvtMemParam_Memsizeperitem{0, 8};
inline constexpr uint32_t kSpCsPvtMemParam_MemsizeperitemShr = 9;
inline constexpr Field kSpCsPvtMemParam_Hwstacksizeperthread{24, 8};
inline constexpr uint32_t kSpCsPvtMemBase = 0x0a9b7;   // SP_CS_PVT_MEM_BASE, 64-bit, usage compute
inline constexpr uint32_t kSpCsPvtMemSize = 0x0a9b9;   // SP_CS_PVT_MEM_SIZE, usage compute
inline constexpr Field kSpCsPvtMemSize_Totalpvtmemsize{0, 18};
inline constexpr uint32_t kSpCsPvtMemSize_TotalpvtmemsizeShr = 12;
inline constexpr Field kSpCsPvtMemSize_Perwavememlayout{31, 1};
inline constexpr uint32_t kSpCsTsize = 0x0a9ba;   // SP_CS_TSIZE, usage compute
inline constexpr Field kSpCsTsize_Value{0, 8};
inline constexpr uint32_t kSpCsConfig = 0x0a9bb;   // SP_CS_CONFIG, usage compute
inline constexpr Field kSpCsConfig_BindlessTex{0, 1};
inline constexpr Field kSpCsConfig_BindlessSamp{1, 1};
inline constexpr Field kSpCsConfig_BindlessUav{2, 1};
inline constexpr Field kSpCsConfig_BindlessUbo{3, 1};
inline constexpr Field kSpCsConfig_Enabled{8, 1};
inline constexpr Field kSpCsConfig_Ntex{9, 8};
inline constexpr Field kSpCsConfig_Nsamp{17, 5};
inline constexpr Field kSpCsConfig_Nuav{22, 7};
inline constexpr uint32_t kSpCsInstrSize = 0x0a9bc;   // SP_CS_INSTR_SIZE, usage compute
inline constexpr Field kSpCsInstrSize_Value{0, 28};
inline constexpr uint32_t kSpCsPvtMemStackOffset = 0x0a9bd;   // SP_CS_PVT_MEM_STACK_OFFSET, usage compute
inline constexpr Field kSpCsPvtMemStackOffset_Offset{0, 19};
inline constexpr uint32_t kSpCsPvtMemStackOffset_OffsetShr = 11;
inline constexpr uint32_t kSpCsHysteresis = 0x0a9be;   // SP_CS_HYSTERESIS, usage compute
inline constexpr uint32_t kSpCsBindlessInvalidate = 0x0a9c0;   // SP_CS_BINDLESS_INVALIDATE, usage compute
inline constexpr uint32_t kSpCsWieCntl0 = 0x0a9c2;   // SP_CS_WIE_CNTL_0, usage compute
inline constexpr Field kSpCsWieCntl0_Wgidconstid{0, 8};
inline constexpr Field kSpCsWieCntl0_Wgsizeconstid{8, 8};
inline constexpr Field kSpCsWieCntl0_Wgoffsetconstid{16, 8};
inline constexpr Field kSpCsWieCntl0_Localidregid{24, 8};
inline constexpr uint32_t kSpCsWieCntl1 = 0x0a9c3;   // SP_CS_WIE_CNTL_1, usage compute
inline constexpr Field kSpCsWieCntl1_Linearlocalidregid{0, 8};
inline constexpr Field kSpCsWieCntl1_SingleSpCore{8, 1};
inline constexpr Field kSpCsWieCntl1_Threadsize{9, 1};
inline constexpr Field kSpCsWieCntl1_ThreadsizeScalar{10, 1};
inline constexpr uint32_t kSpPsSamplerBase = 0x0a9e0;   // SP_PS_SAMPLER_BASE, 64-bit, usage draw
inline constexpr uint32_t kSpCsSamplerBase = 0x0a9e2;   // SP_CS_SAMPLER_BASE, 64-bit, usage compute
inline constexpr uint32_t kSpPsTexmemobjBase = 0x0a9e4;   // SP_PS_TEXMEMOBJ_BASE, 64-bit, usage draw
inline constexpr uint32_t kSpCsTexmemobjBase = 0x0a9e6;   // SP_CS_TEXMEMOBJ_BASE, 64-bit, usage compute
inline constexpr uint32_t kSpCsBindlessBaseDescriptor = 0x0a9e8;   // SP_CS_BINDLESS_BASE[i].DESCRIPTOR, 64-bit, usage compute
inline constexpr uint32_t kSpCsBindlessBaseDescriptorCount = 5, kSpCsBindlessBaseDescriptorStride = 2;
inline constexpr Field kSpCsBindlessBaseDescriptor_DescSize{0, 2};
inline constexpr uint32_t kSpCsUavBase = 0x0a9f2;   // SP_CS_UAV_BASE, 64-bit, usage compute
inline constexpr uint32_t kSpCsUsize = 0x0aa00;   // SP_CS_USIZE, usage compute
inline constexpr Field kSpCsUsize_Value{0, 7};
inline constexpr uint32_t kSpUnknownAaf2 = 0x0aaf2;   // SP_UNKNOWN_AAF2, usage cmd
inline constexpr uint32_t kSpModeCntl = 0x0ab00;   // SP_MODE_CNTL, usage draw
inline constexpr Field kSpModeCntl_ConstantDemotionEnable{0, 1};
inline constexpr Field kSpModeCntl_Isammode{1, 2};
inline constexpr Field kSpModeCntl_SharedConstsEnable{3, 1};
inline constexpr uint32_t kSpPsConfig = 0x0ab04;   // SP_PS_CONFIG, usage draw
inline constexpr Field kSpPsConfig_BindlessTex{0, 1};
inline constexpr Field kSpPsConfig_BindlessSamp{1, 1};
inline constexpr Field kSpPsConfig_BindlessUav{2, 1};
inline constexpr Field kSpPsConfig_BindlessUbo{3, 1};
inline constexpr Field kSpPsConfig_Enabled{8, 1};
inline constexpr Field kSpPsConfig_Ntex{9, 8};
inline constexpr Field kSpPsConfig_Nsamp{17, 5};
inline constexpr Field kSpPsConfig_Nuav{22, 7};
inline constexpr uint32_t kSpPsInstrSize = 0x0ab05;   // SP_PS_INSTR_SIZE, usage draw
inline constexpr Field kSpPsInstrSize_Value{0, 28};
inline constexpr uint32_t kSpGfxBindlessInvalidate = 0x0ab08;   // SP_GFX_BINDLESS_INVALIDATE, usage draw
inline constexpr uint32_t kSpGfxBindlessBaseDescriptor = 0x0ab10;   // SP_GFX_BINDLESS_BASE[i].DESCRIPTOR, 64-bit, usage draw
inline constexpr uint32_t kSpGfxBindlessBaseDescriptorCount = 5, kSpGfxBindlessBaseDescriptorStride = 2;
inline constexpr Field kSpGfxBindlessBaseDescriptor_DescSize{0, 2};
inline constexpr uint32_t kSpGfxUavBase = 0x0ab1a;   // SP_GFX_UAV_BASE, 64-bit, usage cmd
inline constexpr uint32_t kSpGfxUsize = 0x0ab20;   // SP_GFX_USIZE, usage cmd
inline constexpr Field kSpGfxUsize_Value{0, 7};
inline constexpr uint32_t kSpA2dOutputInfo = 0x0acc0;   // SP_A2D_OUTPUT_INFO, usage blit
inline constexpr Field kSpA2dOutputInfo_HalfPrecision{0, 1};
inline constexpr Field kSpA2dOutputInfo_IfmtType{1, 2};
inline constexpr Field kSpA2dOutputInfo_ColorFormat{3, 8};
inline constexpr Field kSpA2dOutputInfo_Srgb{11, 1};
inline constexpr Field kSpA2dOutputInfo_Mask{12, 4};
inline constexpr uint32_t kSpDbgEcoCntl = 0x0ae00;   // SP_DBG_ECO_CNTL, usage init
inline constexpr uint32_t kSpAddrModeCntl = 0x0ae01;   // SP_ADDR_MODE_CNTL
inline constexpr Field kSpAddrModeCntl_Value{0, 1};
inline constexpr uint32_t kSpNcModeCntl = 0x0ae02;   // SP_NC_MODE_CNTL
inline constexpr uint32_t kSpChickenBits = 0x0ae03;   // SP_CHICKEN_BITS, usage init
inline constexpr Field kSpChickenBits_EolmEnable{1, 1};
inline constexpr uint32_t kSpNcModeCntl2 = 0x0ae04;   // SP_NC_MODE_CNTL_2, usage init
inline constexpr Field kSpNcModeCntl2_F16NoInf{3, 1};
inline constexpr uint32_t kSpPerfctrCntl = 0x0ae07;   // SP_PERFCTR_CNTL
inline constexpr uint32_t kSpStatus = 0x0ae0c;   // SP_STATUS
inline constexpr uint32_t kSpPerfctrShaderMask = 0x0ae0f;   // SP_PERFCTR_SHADER_MASK, usage init
inline constexpr Field kSpPerfctrShaderMask_Vs{0, 1};
inline constexpr Field kSpPerfctrShaderMask_Hs{1, 1};
inline constexpr Field kSpPerfctrShaderMask_Ds{2, 1};
inline constexpr Field kSpPerfctrShaderMask_Gs{3, 1};
inline constexpr Field kSpPerfctrShaderMask_Fs{4, 1};
inline constexpr Field kSpPerfctrShaderMask_Cs{5, 1};
inline constexpr uint32_t kSpPerfctrSpSel = 0x0ae10;   // SP_PERFCTR_SP_SEL[24] (stride 0x1)
inline constexpr uint32_t kSpPerfctrSpSelCount = 24, kSpPerfctrSpSelStride = 1;
inline constexpr uint32_t kSpContextSwitchGfxPreemptionSafeMode = 0x0ae52;   // SP_CONTEXT_SWITCH_GFX_PREEMPTION_SAFE_MODE
inline constexpr uint32_t kTpl1CsBorderColorBase = 0x0b180;   // TPL1_CS_BORDER_COLOR_BASE, 64-bit, usage cmd
inline constexpr uint32_t kTpl1PsRotationCntl = 0x0b182;   // TPL1_PS_ROTATION_CNTL, usage cmd
inline constexpr Field kTpl1PsRotationCntl_Value{0, 3};
inline constexpr uint32_t kTpl1PsSwizzleCntl = 0x0b183;   // TPL1_PS_SWIZZLE_CNTL, usage cmd
inline constexpr Field kTpl1PsSwizzleCntl_Value{0, 24};
inline constexpr uint32_t kSpUnknownB190 = 0x0b190;   // SP_UNKNOWN_B190
inline constexpr uint32_t kSpUnknownB191 = 0x0b191;   // SP_UNKNOWN_B191
inline constexpr uint32_t kTpl1RasMsaaCntl = 0x0b300;   // TPL1_RAS_MSAA_CNTL, usage draw
inline constexpr Field kTpl1RasMsaaCntl_Samples{0, 2};
inline constexpr Field kTpl1RasMsaaCntl_Unk2{2, 2};
inline constexpr uint32_t kTpl1DestMsaaCntl = 0x0b301;   // TPL1_DEST_MSAA_CNTL, usage draw
inline constexpr Field kTpl1DestMsaaCntl_Samples{0, 2};
inline constexpr Field kTpl1DestMsaaCntl_MsaaDisable{2, 1};
inline constexpr uint32_t kTpl1GfxBorderColorBase = 0x0b302;   // TPL1_GFX_BORDER_COLOR_BASE, 64-bit, usage cmd
inline constexpr uint32_t kTpl1MsaaSamplePosCntl = 0x0b304;   // TPL1_MSAA_SAMPLE_POS_CNTL, usage draw
inline constexpr Field kTpl1MsaaSamplePosCntl_Unk0{0, 1};
inline constexpr Field kTpl1MsaaSamplePosCntl_LocationEnable{1, 1};
inline constexpr uint32_t kTpl1ProgrammableMsaaPos0 = 0x0b305;   // TPL1_PROGRAMMABLE_MSAA_POS_0, usage draw
inline constexpr Field kTpl1ProgrammableMsaaPos0_Sample0X{0, 4};
inline constexpr Field kTpl1ProgrammableMsaaPos0_Sample0Y{4, 4};
inline constexpr Field kTpl1ProgrammableMsaaPos0_Sample1X{8, 4};
inline constexpr Field kTpl1ProgrammableMsaaPos0_Sample1Y{12, 4};
inline constexpr Field kTpl1ProgrammableMsaaPos0_Sample2X{16, 4};
inline constexpr Field kTpl1ProgrammableMsaaPos0_Sample2Y{20, 4};
inline constexpr Field kTpl1ProgrammableMsaaPos0_Sample3X{24, 4};
inline constexpr Field kTpl1ProgrammableMsaaPos0_Sample3Y{28, 4};
inline constexpr uint32_t kTpl1ProgrammableMsaaPos1 = 0x0b306;   // TPL1_PROGRAMMABLE_MSAA_POS_1, usage draw
inline constexpr Field kTpl1ProgrammableMsaaPos1_Sample0X{0, 4};
inline constexpr Field kTpl1ProgrammableMsaaPos1_Sample0Y{4, 4};
inline constexpr Field kTpl1ProgrammableMsaaPos1_Sample1X{8, 4};
inline constexpr Field kTpl1ProgrammableMsaaPos1_Sample1Y{12, 4};
inline constexpr Field kTpl1ProgrammableMsaaPos1_Sample2X{16, 4};
inline constexpr Field kTpl1ProgrammableMsaaPos1_Sample2Y{20, 4};
inline constexpr Field kTpl1ProgrammableMsaaPos1_Sample3X{24, 4};
inline constexpr Field kTpl1ProgrammableMsaaPos1_Sample3Y{28, 4};
inline constexpr uint32_t kTpl1WindowOffset = 0x0b307;   // TPL1_WINDOW_OFFSET, usage cmd
inline constexpr Field kTpl1WindowOffset_X{0, 14};
inline constexpr Field kTpl1WindowOffset_Y{16, 14};
inline constexpr uint32_t kTpl1ModeCntl = 0x0b309;   // TPL1_MODE_CNTL, usage cmd
inline constexpr Field kTpl1ModeCntl_Isammode{0, 2};
inline constexpr Field kTpl1ModeCntl_Texcoordroundmode{2, 1};
inline constexpr Field kTpl1ModeCntl_Arraycoordroundmode{3, 2};
inline constexpr Field kTpl1ModeCntl_Nearestmipsnap{5, 1};
inline constexpr Field kTpl1ModeCntl_Samplereplicate{6, 1};
inline constexpr Field kTpl1ModeCntl_Destdatatypeoverride{7, 1};
inline constexpr Field kTpl1ModeCntl_PackSampReducedPrecision{8, 1};
inline constexpr uint32_t kTpl1A2dSrcTextureInfo = 0x0b4c0;   // TPL1_A2D_SRC_TEXTURE_INFO, usage blit
inline constexpr Field kTpl1A2dSrcTextureInfo_ColorFormat{0, 8};
inline constexpr Field kTpl1A2dSrcTextureInfo_TileMode{8, 2};
inline constexpr Field kTpl1A2dSrcTextureInfo_ColorSwap{10, 2};
inline constexpr Field kTpl1A2dSrcTextureInfo_Flags{12, 1};
inline constexpr Field kTpl1A2dSrcTextureInfo_Srgb{13, 1};
inline constexpr Field kTpl1A2dSrcTextureInfo_Samples{14, 2};
inline constexpr Field kTpl1A2dSrcTextureInfo_Filter{16, 1};
inline constexpr Field kTpl1A2dSrcTextureInfo_Unk17{17, 1};
inline constexpr Field kTpl1A2dSrcTextureInfo_SamplesAverage{18, 1};
inline constexpr Field kTpl1A2dSrcTextureInfo_Unk19{19, 1};
inline constexpr Field kTpl1A2dSrcTextureInfo_Unk20{20, 1};
inline constexpr Field kTpl1A2dSrcTextureInfo_Unk21{21, 1};
inline constexpr Field kTpl1A2dSrcTextureInfo_Unk22{22, 1};
inline constexpr Field kTpl1A2dSrcTextureInfo_Unk23{23, 4};
inline constexpr Field kTpl1A2dSrcTextureInfo_Unk28{28, 1};
inline constexpr uint32_t kTpl1A2dSrcTextureSize = 0x0b4c1;   // TPL1_A2D_SRC_TEXTURE_SIZE, usage blit
inline constexpr Field kTpl1A2dSrcTextureSize_Width{0, 15};
inline constexpr Field kTpl1A2dSrcTextureSize_Height{15, 15};
inline constexpr uint32_t kTpl1A2dSrcTextureBase = 0x0b4c2;   // TPL1_A2D_SRC_TEXTURE_BASE, 64-bit, usage blit
inline constexpr uint32_t kTpl1A2dSrcTexturePitch = 0x0b4c4;   // TPL1_A2D_SRC_TEXTURE_PITCH, usage blit
inline constexpr Field kTpl1A2dSrcTexturePitch_Unk0{0, 9};
inline constexpr Field kTpl1A2dSrcTexturePitch_Pitch{9, 15};
inline constexpr uint32_t kTpl1A2dSrcTexturePitch_PitchShr = 6;
inline constexpr uint32_t kTpl1A2dSrcTextureBase1 = 0x0b4c5;   // TPL1_A2D_SRC_TEXTURE_BASE_1, 64-bit, usage blit
inline constexpr uint32_t kTpl1A2dSrcTexturePitch1 = 0x0b4c7;   // TPL1_A2D_SRC_TEXTURE_PITCH_1, usage blit
inline constexpr Field kTpl1A2dSrcTexturePitch1_Value{0, 12};
inline constexpr uint32_t kTpl1A2dSrcTexturePitch1_ValueShr = 6;
inline constexpr uint32_t kTpl1A2dSrcTextureBase2 = 0x0b4c8;   // TPL1_A2D_SRC_TEXTURE_BASE_2, 64-bit, usage blit
inline constexpr uint32_t kTpl1A2dSrcTextureFlagBase = 0x0b4ca;   // TPL1_A2D_SRC_TEXTURE_FLAG_BASE, 64-bit, usage blit
inline constexpr uint32_t kTpl1A2dSrcTextureFlagPitch = 0x0b4cc;   // TPL1_A2D_SRC_TEXTURE_FLAG_PITCH, usage blit
inline constexpr Field kTpl1A2dSrcTextureFlagPitch_Value{0, 8};
inline constexpr uint32_t kTpl1A2dSrcTextureFlagPitch_ValueShr = 6;
inline constexpr uint32_t kSpPsUnknownB4cd = 0x0b4cd;   // SP_PS_UNKNOWN_B4CD, usage blit
inline constexpr Field kSpPsUnknownB4cd_Value{6, 26};
inline constexpr uint32_t kSpPsUnknownB4ce = 0x0b4ce;   // SP_PS_UNKNOWN_B4CE, usage blit
inline constexpr Field kSpPsUnknownB4ce_Value{0, 32};
inline constexpr uint32_t kSpPsUnknownB4cf = 0x0b4cf;   // SP_PS_UNKNOWN_B4CF, usage blit
inline constexpr Field kSpPsUnknownB4cf_Value{0, 31};
inline constexpr uint32_t kSpPsUnknownB4d0 = 0x0b4d0;   // SP_PS_UNKNOWN_B4D0, usage blit
inline constexpr Field kSpPsUnknownB4d0_Value{0, 30};
inline constexpr uint32_t kSpWindowOffset = 0x0b4d1;   // SP_WINDOW_OFFSET, usage cmd
inline constexpr Field kSpWindowOffset_X{0, 14};
inline constexpr Field kSpWindowOffset_Y{16, 14};
inline constexpr uint32_t kTpl1DbgEcoCntl = 0x0b600;   // TPL1_DBG_ECO_CNTL, usage init
inline constexpr Field kTpl1DbgEcoCntl_LinearMipmapFallbackInBlocks{25, 1};
inline constexpr uint32_t kTpl1AddrModeCntl = 0x0b601;   // TPL1_ADDR_MODE_CNTL
inline constexpr uint32_t kTpl1DbgEcoCntl1 = 0x0b602;   // TPL1_DBG_ECO_CNTL1, usage init
inline constexpr Field kTpl1DbgEcoCntl1_TpUbwcFlagHint{18, 1};
inline constexpr uint32_t kTpl1NcModeCntl = 0x0b604;   // TPL1_NC_MODE_CNTL
inline constexpr Field kTpl1NcModeCntl_Mode{0, 1};
inline constexpr Field kTpl1NcModeCntl_LowerBit{1, 2};
inline constexpr Field kTpl1NcModeCntl_MinAccessLength{3, 1};
inline constexpr Field kTpl1NcModeCntl_UpperBit{4, 1};
inline constexpr Field kTpl1NcModeCntl_Unk6{6, 2};
inline constexpr uint32_t kTpl1UnknownB605 = 0x0b605;   // TPL1_UNKNOWN_B605, usage init
inline constexpr Field kTpl1UnknownB605_Value{0, 8};
inline constexpr uint32_t kTpl1BicubicWeightsTable = 0x0b608;   // TPL1_BICUBIC_WEIGHTS_TABLE[i].REG
inline constexpr uint32_t kTpl1BicubicWeightsTableCount = 5, kTpl1BicubicWeightsTableStride = 1;
inline constexpr Field kTpl1BicubicWeightsTable_Value{0, 30};
inline constexpr uint32_t kTpl1PerfctrTpSel = 0x0b610;   // TPL1_PERFCTR_TP_SEL[12] (stride 0x1)
inline constexpr uint32_t kTpl1PerfctrTpSelCount = 12, kTpl1PerfctrTpSelStride = 1;
inline constexpr uint32_t kSpVsConstConfig = 0x0b800;   // SP_VS_CONST_CONFIG, usage draw
inline constexpr Field kSpVsConstConfig_Constlen{0, 8};
inline constexpr uint32_t kSpVsConstConfig_ConstlenShr = 2;
inline constexpr Field kSpVsConstConfig_Enabled{8, 1};
inline constexpr uint32_t kSpHsConstConfig = 0x0b801;   // SP_HS_CONST_CONFIG, usage draw
inline constexpr Field kSpHsConstConfig_Constlen{0, 8};
inline constexpr uint32_t kSpHsConstConfig_ConstlenShr = 2;
inline constexpr Field kSpHsConstConfig_Enabled{8, 1};
inline constexpr uint32_t kSpDsConstConfig = 0x0b802;   // SP_DS_CONST_CONFIG, usage draw
inline constexpr Field kSpDsConstConfig_Constlen{0, 8};
inline constexpr uint32_t kSpDsConstConfig_ConstlenShr = 2;
inline constexpr Field kSpDsConstConfig_Enabled{8, 1};
inline constexpr uint32_t kSpGsConstConfig = 0x0b803;   // SP_GS_CONST_CONFIG, usage draw
inline constexpr Field kSpGsConstConfig_Constlen{0, 8};
inline constexpr uint32_t kSpGsConstConfig_ConstlenShr = 2;
inline constexpr Field kSpGsConstConfig_Enabled{8, 1};
inline constexpr uint32_t kHlsqLoadStateGeomCmd = 0x0b820;   // HLSQ_LOAD_STATE_GEOM_CMD
inline constexpr uint32_t kHlsqLoadStateGeomExtSrcAddr = 0x0b821;   // HLSQ_LOAD_STATE_GEOM_EXT_SRC_ADDR, 64-bit
inline constexpr uint32_t kHlsqLoadStateGeomData = 0x0b823;   // HLSQ_LOAD_STATE_GEOM_DATA
inline constexpr uint32_t kSpPsWaveCntl = 0x0b980;   // SP_PS_WAVE_CNTL, usage draw
inline constexpr Field kSpPsWaveCntl_Threadsize{0, 1};
inline constexpr Field kSpPsWaveCntl_Varyings{1, 1};
inline constexpr Field kSpPsWaveCntl_Unk2{2, 10};
inline constexpr uint32_t kHlsqUnknownB981 = 0x0b981;   // HLSQ_UNKNOWN_B981, usage draw
inline constexpr Field kHlsqUnknownB981_Value{0, 1};
inline constexpr uint32_t kSpLbParamLimit = 0x0b982;   // SP_LB_PARAM_LIMIT, usage draw
inline constexpr Field kSpLbParamLimit_Value{0, 3};
inline constexpr Field kSpLbParamLimit_Primallocthreshold{0, 3};
inline constexpr uint32_t kSpRegProgId0 = 0x0b983;   // SP_REG_PROG_ID_0, usage draw
inline constexpr Field kSpRegProgId0_Faceregid{0, 8};
inline constexpr Field kSpRegProgId0_Sampleid{8, 8};
inline constexpr Field kSpRegProgId0_Samplemask{16, 8};
inline constexpr Field kSpRegProgId0_Centerrhw{24, 8};
inline constexpr uint32_t kSpRegProgId1 = 0x0b984;   // SP_REG_PROG_ID_1, usage draw
inline constexpr Field kSpRegProgId1_IjPerspPixel{0, 8};
inline constexpr Field kSpRegProgId1_IjLinearPixel{8, 8};
inline constexpr Field kSpRegProgId1_IjPerspCentroid{16, 8};
inline constexpr Field kSpRegProgId1_IjLinearCentroid{24, 8};
inline constexpr uint32_t kSpRegProgId2 = 0x0b985;   // SP_REG_PROG_ID_2, usage draw
inline constexpr Field kSpRegProgId2_IjPerspSample{0, 8};
inline constexpr Field kSpRegProgId2_IjLinearSample{8, 8};
inline constexpr Field kSpRegProgId2_Xycoordregid{16, 8};
inline constexpr Field kSpRegProgId2_Zwcoordregid{24, 8};
inline constexpr uint32_t kSpRegProgId3 = 0x0b986;   // SP_REG_PROG_ID_3, usage draw
inline constexpr Field kSpRegProgId3_Linelengthregid{0, 8};
inline constexpr Field kSpRegProgId3_Foveationqualityregid{8, 8};
inline constexpr uint32_t kSpCsConstConfig = 0x0b987;   // SP_CS_CONST_CONFIG, usage compute
inline constexpr Field kSpCsConstConfig_Constlen{0, 8};
inline constexpr uint32_t kSpCsConstConfig_ConstlenShr = 2;
inline constexpr Field kSpCsConstConfig_Enabled{8, 1};
inline constexpr uint32_t kSpCsNdrange0 = 0x0b990;   // SP_CS_NDRANGE_0, usage compute
inline constexpr Field kSpCsNdrange0_Kerneldim{0, 2};
inline constexpr Field kSpCsNdrange0_Localsizex{2, 10};
inline constexpr Field kSpCsNdrange0_Localsizey{12, 10};
inline constexpr Field kSpCsNdrange0_Localsizez{22, 10};
inline constexpr uint32_t kSpCsNdrange1 = 0x0b991;   // SP_CS_NDRANGE_1, usage compute
inline constexpr Field kSpCsNdrange1_GlobalsizeX{0, 32};
inline constexpr uint32_t kSpCsNdrange2 = 0x0b992;   // SP_CS_NDRANGE_2, usage compute
inline constexpr Field kSpCsNdrange2_GlobaloffX{0, 32};
inline constexpr uint32_t kSpCsNdrange3 = 0x0b993;   // SP_CS_NDRANGE_3, usage compute
inline constexpr Field kSpCsNdrange3_GlobalsizeY{0, 32};
inline constexpr uint32_t kSpCsNdrange4 = 0x0b994;   // SP_CS_NDRANGE_4, usage compute
inline constexpr Field kSpCsNdrange4_GlobaloffY{0, 32};
inline constexpr uint32_t kSpCsNdrange5 = 0x0b995;   // SP_CS_NDRANGE_5, usage compute
inline constexpr Field kSpCsNdrange5_GlobalsizeZ{0, 32};
inline constexpr uint32_t kSpCsNdrange6 = 0x0b996;   // SP_CS_NDRANGE_6, usage compute
inline constexpr Field kSpCsNdrange6_GlobaloffZ{0, 32};
inline constexpr uint32_t kSpCsConstConfig0 = 0x0b997;   // SP_CS_CONST_CONFIG_0, usage compute
inline constexpr Field kSpCsConstConfig0_Wgidconstid{0, 8};
inline constexpr Field kSpCsConstConfig0_Wgsizeconstid{8, 8};
inline constexpr Field kSpCsConstConfig0_Wgoffsetconstid{16, 8};
inline constexpr Field kSpCsConstConfig0_Localidregid{24, 8};
inline constexpr uint32_t kSpCsWgeCntl = 0x0b998;   // SP_CS_WGE_CNTL, usage compute
inline constexpr Field kSpCsWgeCntl_Linearlocalidregid{0, 8};
inline constexpr Field kSpCsWgeCntl_SingleSpCore{8, 1};
inline constexpr Field kSpCsWgeCntl_Threadsize{9, 1};
inline constexpr Field kSpCsWgeCntl_ThreadsizeScalar{10, 1};
inline constexpr uint32_t kSpCsKernelGroupX = 0x0b999;   // SP_CS_KERNEL_GROUP_X, usage compute
inline constexpr uint32_t kSpCsKernelGroupY = 0x0b99a;   // SP_CS_KERNEL_GROUP_Y, usage compute
inline constexpr uint32_t kSpCsKernelGroupZ = 0x0b99b;   // SP_CS_KERNEL_GROUP_Z, usage compute
inline constexpr uint32_t kHlsqLoadStateFragCmd = 0x0b9a0;   // HLSQ_LOAD_STATE_FRAG_CMD
inline constexpr uint32_t kHlsqLoadStateFragExtSrcAddr = 0x0b9a1;   // HLSQ_LOAD_STATE_FRAG_EXT_SRC_ADDR, 64-bit
inline constexpr uint32_t kHlsqLoadStateFragData = 0x0b9a3;   // HLSQ_LOAD_STATE_FRAG_DATA
inline constexpr uint32_t kHlsqCsBindlessBaseDescriptor = 0x0b9c0;   // HLSQ_CS_BINDLESS_BASE[i].DESCRIPTOR, 64-bit, usage compute
inline constexpr uint32_t kHlsqCsBindlessBaseDescriptorCount = 5, kHlsqCsBindlessBaseDescriptorStride = 2;
inline constexpr Field kHlsqCsBindlessBaseDescriptor_DescSize{0, 2};
inline constexpr uint32_t kHlsqCsCtrlReg1 = 0x0b9d0;   // HLSQ_CS_CTRL_REG1, usage compute
inline constexpr Field kHlsqCsCtrlReg1_SharedSize{0, 5};
inline constexpr Field kHlsqCsCtrlReg1_Constantrammode{5, 2};
inline constexpr uint32_t kSpDrawInitiator = 0x0bb00;   // SP_DRAW_INITIATOR
inline constexpr Field kSpDrawInitiator_StateId{0, 8};
inline constexpr uint32_t kSpKernelInitiator = 0x0bb01;   // SP_KERNEL_INITIATOR
inline constexpr Field kSpKernelInitiator_StateId{0, 8};
inline constexpr uint32_t kSpEventInitiator = 0x0bb02;   // SP_EVENT_INITIATOR
inline constexpr Field kSpEventInitiator_StateId{16, 8};
inline constexpr Field kSpEventInitiator_Event{0, 7};
inline constexpr uint32_t kSpUpdateCntl = 0x0bb08;   // SP_UPDATE_CNTL, usage cmd,compute
inline constexpr Field kSpUpdateCntl_VsState{0, 1};
inline constexpr Field kSpUpdateCntl_HsState{1, 1};
inline constexpr Field kSpUpdateCntl_DsState{2, 1};
inline constexpr Field kSpUpdateCntl_GsState{3, 1};
inline constexpr Field kSpUpdateCntl_FsState{4, 1};
inline constexpr Field kSpUpdateCntl_CsState{5, 1};
inline constexpr Field kSpUpdateCntl_CsUav{6, 1};
inline constexpr Field kSpUpdateCntl_GfxUav{7, 1};
inline constexpr Field kSpUpdateCntl_CsSharedConst{19, 1};
inline constexpr Field kSpUpdateCntl_GfxSharedConst{8, 1};
inline constexpr Field kSpUpdateCntl_CsBindless{9, 5};
inline constexpr Field kSpUpdateCntl_GfxBindless{14, 5};
inline constexpr uint32_t kSpPsConstConfig = 0x0bb10;   // SP_PS_CONST_CONFIG, usage draw
inline constexpr Field kSpPsConstConfig_Constlen{0, 8};
inline constexpr uint32_t kSpPsConstConfig_ConstlenShr = 2;
inline constexpr Field kSpPsConstConfig_Enabled{8, 1};
inline constexpr uint32_t kHlsqSharedConsts = 0x0bb11;   // HLSQ_SHARED_CONSTS, usage cmd,compute
inline constexpr Field kHlsqSharedConsts_Enable{0, 1};
inline constexpr uint32_t kHlsqBindlessBaseDescriptor = 0x0bb20;   // HLSQ_BINDLESS_BASE[i].DESCRIPTOR, 64-bit, usage cmd
inline constexpr uint32_t kHlsqBindlessBaseDescriptorCount = 5, kHlsqBindlessBaseDescriptorStride = 2;
inline constexpr Field kHlsqBindlessBaseDescriptor_DescSize{0, 2};
inline constexpr uint32_t kHlsq2dEventCmd = 0x0bd80;   // HLSQ_2D_EVENT_CMD
inline constexpr Field kHlsq2dEventCmd_StateId{8, 8};
inline constexpr Field kHlsq2dEventCmd_Event{0, 7};
inline constexpr uint32_t kHlsqUnknownBe00 = 0x0be00;   // HLSQ_UNKNOWN_BE00, usage init
inline constexpr uint32_t kHlsqUnknownBe01 = 0x0be01;   // HLSQ_UNKNOWN_BE01, usage init
inline constexpr Field kHlsqUnknownBe01_Value{4, 3};
inline constexpr uint32_t kHlsqDbgEcoCntl = 0x0be04;   // HLSQ_DBG_ECO_CNTL, usage init
inline constexpr uint32_t kHlsqAddrModeCntl = 0x0be05;   // HLSQ_ADDR_MODE_CNTL
inline constexpr uint32_t kHlsqUnknownBe08 = 0x0be08;   // HLSQ_UNKNOWN_BE08
inline constexpr Field kHlsqUnknownBe08_Value{0, 16};
inline constexpr uint32_t kHlsqPerfctrHlsqSel = 0x0be10;   // HLSQ_PERFCTR_HLSQ_SEL[6] (stride 0x1)
inline constexpr uint32_t kHlsqPerfctrHlsqSelCount = 6, kHlsqPerfctrHlsqSelStride = 1;
inline constexpr uint32_t kHlsqContextSwitchGfxPreemptionSafeMode = 0x0be22;   // HLSQ_CONTEXT_SWITCH_GFX_PREEMPTION_SAFE_MODE
inline constexpr uint32_t kHlsqDbgAhbReadAperture = 0x0c800;   // HLSQ_DBG_AHB_READ_APERTURE
inline constexpr uint32_t kHlsqDbgReadSel = 0x0d000;   // HLSQ_DBG_READ_SEL
inline constexpr uint32_t kCpEventStart = 0x0d600;   // CP_EVENT_START
inline constexpr Field kCpEventStart_StateId{0, 8};
inline constexpr uint32_t kCpEventEnd = 0x0d601;   // CP_EVENT_END
inline constexpr Field kCpEventEnd_StateId{0, 8};
inline constexpr uint32_t kCp2dEventStart = 0x0d700;   // CP_2D_EVENT_START
inline constexpr Field kCp2dEventStart_StateId{0, 8};
inline constexpr uint32_t kCp2dEventEnd = 0x0d701;   // CP_2D_EVENT_END
inline constexpr Field kCp2dEventEnd_StateId{0, 8};
inline constexpr uint32_t kRbbmSecvidTrustCntl = 0x0f400;   // RBBM_SECVID_TRUST_CNTL
inline constexpr uint32_t kRbbmSecvidTsbTrustedBase = 0x0f800;   // RBBM_SECVID_TSB_TRUSTED_BASE, 64-bit
inline constexpr uint32_t kRbbmSecvidTsbTrustedSize = 0x0f802;   // RBBM_SECVID_TSB_TRUSTED_SIZE
inline constexpr uint32_t kRbbmSecvidTsbCntl = 0x0f803;   // RBBM_SECVID_TSB_CNTL
inline constexpr uint32_t kRbbmSecvidTsbAddrModeCntl = 0x0f810;   // RBBM_SECVID_TSB_ADDR_MODE_CNTL
inline constexpr uint32_t kRegisterRows = 952;
}  // namespace gpu

namespace cx_misc {
inline constexpr uint32_t kSystemCacheCntl0 = 0x00001;   // SYSTEM_CACHE_CNTL_0
inline constexpr uint32_t kSystemCacheCntl1 = 0x00002;   // SYSTEM_CACHE_CNTL_1
inline constexpr uint32_t kRegisterRows = 2;
}  // namespace cx_misc

namespace cx_dbgc {
inline constexpr uint32_t kCfgDbgbusSelA = 0x00000;   // CFG_DBGBUS_SEL_A
inline constexpr Field kCfgDbgbusSelA_PingIndex{0, 8};
inline constexpr Field kCfgDbgbusSelA_PingBlkSel{8, 8};
inline constexpr uint32_t kCfgDbgbusSelB = 0x00001;   // CFG_DBGBUS_SEL_B
inline constexpr uint32_t kCfgDbgbusSelC = 0x00002;   // CFG_DBGBUS_SEL_C
inline constexpr uint32_t kCfgDbgbusSelD = 0x00003;   // CFG_DBGBUS_SEL_D
inline constexpr uint32_t kCfgDbgbusCntlt = 0x00004;   // CFG_DBGBUS_CNTLT
inline constexpr Field kCfgDbgbusCntlt_Traceen{0, 6};
inline constexpr Field kCfgDbgbusCntlt_Granu{12, 3};
inline constexpr Field kCfgDbgbusCntlt_Segt{28, 4};
inline constexpr uint32_t kCfgDbgbusCntlm = 0x00005;   // CFG_DBGBUS_CNTLM
inline constexpr Field kCfgDbgbusCntlm_Enable{24, 4};
inline constexpr uint32_t kCfgDbgbusOpl = 0x00006;   // CFG_DBGBUS_OPL
inline constexpr uint32_t kCfgDbgbusIvtl0 = 0x00008;   // CFG_DBGBUS_IVTL_0
inline constexpr uint32_t kCfgDbgbusIvtl1 = 0x00009;   // CFG_DBGBUS_IVTL_1
inline constexpr uint32_t kCfgDbgbusIvtl2 = 0x0000a;   // CFG_DBGBUS_IVTL_2
inline constexpr uint32_t kCfgDbgbusIvtl3 = 0x0000b;   // CFG_DBGBUS_IVTL_3
inline constexpr uint32_t kCfgDbgbusMaskl0 = 0x0000c;   // CFG_DBGBUS_MASKL_0
inline constexpr uint32_t kCfgDbgbusMaskl1 = 0x0000d;   // CFG_DBGBUS_MASKL_1
inline constexpr uint32_t kCfgDbgbusMaskl2 = 0x0000e;   // CFG_DBGBUS_MASKL_2
inline constexpr uint32_t kCfgDbgbusMaskl3 = 0x0000f;   // CFG_DBGBUS_MASKL_3
inline constexpr uint32_t kCfgDbgbusBytel0 = 0x00010;   // CFG_DBGBUS_BYTEL_0
inline constexpr Field kCfgDbgbusBytel0_Bytel0{0, 4};
inline constexpr Field kCfgDbgbusBytel0_Bytel1{4, 4};
inline constexpr Field kCfgDbgbusBytel0_Bytel2{8, 4};
inline constexpr Field kCfgDbgbusBytel0_Bytel3{12, 4};
inline constexpr Field kCfgDbgbusBytel0_Bytel4{16, 4};
inline constexpr Field kCfgDbgbusBytel0_Bytel5{20, 4};
inline constexpr Field kCfgDbgbusBytel0_Bytel6{24, 4};
inline constexpr Field kCfgDbgbusBytel0_Bytel7{28, 4};
inline constexpr uint32_t kCfgDbgbusBytel1 = 0x00011;   // CFG_DBGBUS_BYTEL_1
inline constexpr Field kCfgDbgbusBytel1_Bytel8{0, 4};
inline constexpr Field kCfgDbgbusBytel1_Bytel9{4, 4};
inline constexpr Field kCfgDbgbusBytel1_Bytel10{8, 4};
inline constexpr Field kCfgDbgbusBytel1_Bytel11{12, 4};
inline constexpr Field kCfgDbgbusBytel1_Bytel12{16, 4};
inline constexpr Field kCfgDbgbusBytel1_Bytel13{20, 4};
inline constexpr Field kCfgDbgbusBytel1_Bytel14{24, 4};
inline constexpr Field kCfgDbgbusBytel1_Bytel15{28, 4};
inline constexpr uint32_t kCfgDbgbusIdx = 0x0001e;   // CFG_DBGBUS_IDX
inline constexpr uint32_t kCfgDbgbusOver = 0x00026;   // CFG_DBGBUS_OVER
inline constexpr uint32_t kCfgDbgbusTraceBuf1 = 0x0002f;   // CFG_DBGBUS_TRACE_BUF1
inline constexpr uint32_t kCfgDbgbusTraceBuf2 = 0x00030;   // CFG_DBGBUS_TRACE_BUF2
inline constexpr uint32_t kCfgDbgbusTraceBuf3 = 0x00031;   // CFG_DBGBUS_TRACE_BUF3
inline constexpr uint32_t kRegisterRows = 22;
}  // namespace cx_dbgc

namespace pdc {
inline constexpr uint32_t kGpuEnablePdc = 0x01140;   // GPU_ENABLE_PDC
inline constexpr uint32_t kGpuSeqStartAddr = 0x01148;   // GPU_SEQ_START_ADDR
inline constexpr uint32_t kGpuTcs0Control = 0x01540;   // GPU_TCS0_CONTROL
inline constexpr uint32_t kGpuTcs0CmdEnableBank = 0x01541;   // GPU_TCS0_CMD_ENABLE_BANK
inline constexpr uint32_t kGpuTcs0CmdWaitForCmplBank = 0x01542;   // GPU_TCS0_CMD_WAIT_FOR_CMPL_BANK
inline constexpr uint32_t kGpuTcs0Cmd0Msgid = 0x01543;   // GPU_TCS0_CMD0_MSGID
inline constexpr uint32_t kGpuTcs0Cmd0Addr = 0x01544;   // GPU_TCS0_CMD0_ADDR
inline constexpr uint32_t kGpuTcs0Cmd0Data = 0x01545;   // GPU_TCS0_CMD0_DATA
inline constexpr uint32_t kGpuTcs1Control = 0x01572;   // GPU_TCS1_CONTROL
inline constexpr uint32_t kGpuTcs1CmdEnableBank = 0x01573;   // GPU_TCS1_CMD_ENABLE_BANK
inline constexpr uint32_t kGpuTcs1CmdWaitForCmplBank = 0x01574;   // GPU_TCS1_CMD_WAIT_FOR_CMPL_BANK
inline constexpr uint32_t kGpuTcs1Cmd0Msgid = 0x01575;   // GPU_TCS1_CMD0_MSGID
inline constexpr uint32_t kGpuTcs1Cmd0Addr = 0x01576;   // GPU_TCS1_CMD0_ADDR
inline constexpr uint32_t kGpuTcs1Cmd0Data = 0x01577;   // GPU_TCS1_CMD0_DATA
inline constexpr uint32_t kGpuTcs2Control = 0x015a4;   // GPU_TCS2_CONTROL
inline constexpr uint32_t kGpuTcs2CmdEnableBank = 0x015a5;   // GPU_TCS2_CMD_ENABLE_BANK
inline constexpr uint32_t kGpuTcs2CmdWaitForCmplBank = 0x015a6;   // GPU_TCS2_CMD_WAIT_FOR_CMPL_BANK
inline constexpr uint32_t kGpuTcs2Cmd0Msgid = 0x015a7;   // GPU_TCS2_CMD0_MSGID
inline constexpr uint32_t kGpuTcs2Cmd0Addr = 0x015a8;   // GPU_TCS2_CMD0_ADDR
inline constexpr uint32_t kGpuTcs2Cmd0Data = 0x015a9;   // GPU_TCS2_CMD0_DATA
inline constexpr uint32_t kGpuTcs3Control = 0x015d6;   // GPU_TCS3_CONTROL
inline constexpr uint32_t kGpuTcs3CmdEnableBank = 0x015d7;   // GPU_TCS3_CMD_ENABLE_BANK
inline constexpr uint32_t kGpuTcs3CmdWaitForCmplBank = 0x015d8;   // GPU_TCS3_CMD_WAIT_FOR_CMPL_BANK
inline constexpr uint32_t kGpuTcs3Cmd0Msgid = 0x015d9;   // GPU_TCS3_CMD0_MSGID
inline constexpr uint32_t kGpuTcs3Cmd0Addr = 0x015da;   // GPU_TCS3_CMD0_ADDR
inline constexpr uint32_t kGpuTcs3Cmd0Data = 0x015db;   // GPU_TCS3_CMD0_DATA
inline constexpr uint32_t kRegisterRows = 26;
}  // namespace pdc

namespace pdc_seq {
inline constexpr uint32_t kMem0 = 0x00000;   // MEM_0
inline constexpr uint32_t kRegisterRows = 1;
}  // namespace pdc_seq

// Registers AdrenoA6xx.md uses that its Registers companion does not list, from AdrenoA7xx.Registers.md (the same CP block).
namespace gpu {
inline constexpr uint32_t kCpLpacProgFifoSize = 0x00b34;   // CP_LPAC_PROG_FIFO_SIZE (AdrenoA7xx.Registers.md)
}  // namespace gpu

}  // namespace hardware::adreno_a6xx::reg
