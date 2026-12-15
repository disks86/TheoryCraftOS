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

// THE register and method table of the native NVIDIA display code (NvDisplay.cpp, NvDisplayMode.cpp). Everything the display code writes to the
// GPU or into a push buffer is named here and nowhere else.
//
// Reference: the nouveau module of Linux 7.2, read as machine code (its register writes, read-only tables and channel pushes), not from memory.
// "Checked: <function>" names the nouveau function (or table) an entry or a group of entries was compared with. An entry still marked
//   [S] sure, [R] remembered from one place, [?] uncertain
// was written from memory and has not been compared yet. None of it has met real hardware.
#pragma once
#include <stdint.h>

namespace hardware {
namespace nv {
namespace disp_hw {

// ---------------------------------------------------------------------------------------------------------------------------------------
// Display engine registers (BAR0)
// ---------------------------------------------------------------------------------------------------------------------------------------
// Taking the display from the VBIOS.                                         Checked: nv50_disp_init, gf119_disp_init, gv100_disp_init, tu102_disp_init
constexpr uint32_t kNv50VbiosOwner = 0x610024;      // bit 8 set: the VBIOS (its EVO "core channel") owns the display; written 0x100 to take it
constexpr uint32_t kGf119VbiosOwner = 0x6100ac;     // the same bit on GF119..Pascal (the register is also the supervisor status, bits 2:0)
constexpr uint32_t kVbiosOwnerBit = 0x00000100;
constexpr uint32_t kVbiosHandshake = 0x6194e8;      // NV50..Pascal: bit 0 cleared by the driver, bit 1 drops when the VBIOS lets go
constexpr uint32_t kGv100Handshake = 0x6254e8;      // Volta and later: the same handshake, entered when bit 1 is set
constexpr uint32_t kHandshakeRequest = 0x00000001, kHandshakeBusy = 0x00000002;

// Instance memory: where the display engine finds its RAMHT and context DMA objects.       Checked: the same four functions
constexpr uint32_t kInstance = 0x610010;            // NV50..Pascal: (address >> 8) | 9.  Volta and later: 0x8 | target (1 VRAM, 2 ncoh, 3 coh)
constexpr uint32_t kInstanceEnableNv50 = 0x9;
constexpr uint32_t kGv100InstanceAddress = 0x610014;   // Volta and later: address >> 16 (64 KiB aligned)
constexpr uint32_t kGv100InstanceEnable = 0x8;

// Interrupt enables. Everything is left off here: nothing in the kernel takes the GPU's interrupt yet, so the supervisor is polled (NvDisplayMode).
constexpr uint32_t kNv50IntrEnable0 = 0x610028, kNv50IntrEnable1 = 0x61002c;           // Checked: nv50_disp_init (0, 0x370 there)
constexpr uint32_t kGf119IntrEnable0 = 0x610090, kGf119IntrEnableErr = 0x6100a0, kGf119IntrEnableSuper = 0x6100b0;   // Checked: gf119_disp_init (0, 0, 0x307 there)
// Volta and later have two sets: which events are recorded (what nouveau calls MSK) and which of those interrupt (EN). The first set is
// programmed as nouveau does, the second is all zero.                          Checked: gv100_disp_init, tu102_disp_init
constexpr uint32_t kGv100CtrlDispMask = 0x611cf0, kGv100CtrlDispEnable = 0x611db0;     // AWAKEN, ERROR, SUPERVISOR 1..3: 0x187
constexpr uint32_t kGv100CtrlDispEvents = 0x00000187;
constexpr uint32_t kGv100ExcOtherMask = 0x611cec, kGv100ExcOtherEnable = 0x611dac;     // heads (cursors) << 16 | core
constexpr uint32_t kGv100ExcWimmMask = 0x611ce8, kGv100ExcWimmEnable = 0x611da8;       // a bit per window immediate channel
constexpr uint32_t kGv100ExcWindowMask = 0x611ce4, kGv100ExcWindowEnable = 0x611da4;   // a bit per window channel
constexpr uint32_t kGv100HeadTimingMask = 0x611cc0, kGv100HeadTimingEnable = 0x611d80; // + head * 4, 4 (vblank)
constexpr uint32_t kGv100HeadTimingEvents = 0x00000004;
constexpr uint32_t kGv100OrMask = 0x611cf4, kGv100OrEnable = 0x611db4;                 // 0

// Capability mirrors (the "copy what the display can do into EVO" loops).      Checked: nv50_disp_init, gf119_disp_init
constexpr uint32_t kNv50Caps = 0x614004, kNv50CapsMirror = 0x610184;
constexpr uint32_t kNv50HeadCaps = 0x616100, kNv50HeadCapsMirror = 0x610190;           // 4 words, head stride 0x800 / 0x10
constexpr uint32_t kNv50DacCaps = 0x61a000, kNv50DacCapsMirror = 0x6101d0;             // stride 0x800 / 4
constexpr uint32_t kNv50SorCaps = 0x61c000, kNv50SorCapsMirror = 0x6101e0;             // stride 0x800 / 4
constexpr uint32_t kNv50PiorCaps = 0x61e000, kNv50PiorCapsMirror = 0x6101f0;           // stride 0x800 / 4
constexpr uint32_t kGf119HeadCaps = 0x616104, kGf119HeadCapsMirror = 0x6101b4;         // 3 words, head stride 0x800 both
constexpr uint32_t kGf119DacCaps = 0x61a000, kGf119DacCapsMirror = 0x6101c0;           // stride 0x800 both
constexpr uint32_t kGf119SorCaps = 0x61c000, kGf119SorCapsMirror = 0x6301c4;           // stride 0x800 both (0x6301c4, not 0x6101c4)
constexpr uint32_t kGf119UnderflowReport = 0x616308;                                   // masked 0x111 -> 0x10 per head
// Checked: gv100_disp_init, tu102_disp_init (which GA102 uses too)
constexpr uint32_t kGv100LockPins = 0x610068, kGv100LockPinsMirror = 0x640008;         // Turing writes 0x21 instead of the copy
constexpr uint32_t kGv100CapsEnable = 0x640000;                                        // bit 8+i: SOR i caps valid
constexpr uint32_t kGv100SorCapsMirror = 0x640144;                                     // stride 8
constexpr uint32_t kGv100HeadRgCaps = 0x616300, kGv100HeadRgMirror = 0x640048;         // head stride 0x800 / 0x20
constexpr uint32_t kGv100WindowCapsEnable = 0x640004;                                  // bit per window
constexpr uint32_t kGv100Misc = 0x610078;                                              // bit 0 set after the caps
constexpr uint32_t kGv100HeadPostcomp = 0x616100, kGv100HeadPostcompMirror = 0x640030, kGv100PostcompWords = 6;   // head stride 0x800 / 0x20
constexpr uint32_t kTu102HeadPostcomp = 0x616140, kTu102HeadPostcompMirror = 0x640680, kTu102PostcompWords = 5;
constexpr uint32_t kGv100WindowCaps = 0x630050, kGv100WindowCapsMirror = 0x6401e4;     // 6 words, window stride 0x800 / 0x20
constexpr uint32_t kTu102WindowCaps = 0x630100, kTu102WindowCapsMirror = 0x640780;     // 6 words, copied whole
constexpr uint32_t kTu102WindowCapsValid = 0x64000c, kTu102WindowCapsValidBit = 0x100;
constexpr uint32_t kTu102LockPinsValue = 0x00000021;
constexpr uint32_t kGv100Ihub = 0x62e000, kGv100IhubMirror = 0x640010;                 // gv100 4 words, tu102 3

// What the display has.   Checked: gf119_head_cnt, gf119_sor_cnt, gf119_dac_cnt, gv100_head_cnt, gv100_sor_cnt, gv100_disp_wndw_cnt, nv50_*_cnt, g94_sor_cnt
constexpr uint32_t kGf119HeadCount = 0x022448;      // number of heads
constexpr uint32_t kGf119Present = 0x612004;        // bits 3:0 heads, 7:4 DACs, 15:8 SORs present
constexpr uint32_t kGv100Present = 0x610060;        // bits 7:0 heads, 15:8 SORs
constexpr uint32_t kGv100WindowsPresent = 0x610064; // bit per window
constexpr uint32_t kGv100Counts = 0x610074;         // bits 3:0 heads, 11:8 SORs, 25:20 windows
constexpr uint32_t kNv50Heads = 2;
constexpr uint32_t kNv50SorPresent = 0x610184;      // (the caps mirror) bits 25:24 the SORs before G94 and on GT200, 27:24 after; 22:20 DACs, 30:28 PIORs
constexpr uint32_t kNv50Dacs = 3, kNv50Piors = 3;

// Where a head's raster is now: lines in bits 15:0 (the column is at +4).      Checked: nv50_head_rgpos (NV50..Pascal), gv100_head_rgpos
constexpr uint32_t kNv50HeadRgLine = 0x616340, kGv100HeadRgLine = 0x616330, kHeadRgStride = 0x800;

// CPU access to VRAM around every BAR: the PRAMIN window.                      Checked: nv50_instobj_rd32_slow, nv50_instmem_set_bar0_window_addr
constexpr uint32_t kPraminBase = 0x001700, kPramin = 0x700000;   // base: VRAM address >> 16 (1 MiB aligned)
constexpr uint32_t kPraminBytes = 1u << 20;
// Flush of CPU writes through a BAR into VRAM, done before PUT is moved when the push buffer is in VRAM: 1 written, bit 1 reads 1 while it
// runs.                                                                        Checked: nv50_dmac_kick
constexpr uint32_t kVramFlush = 0x070000, kVramFlushBusy = 0x00000002;

// The core channel.   Checked: nv50_disp_core_init/_fini, gf119_disp_core_init/_fini, gp102_disp_core_init
constexpr uint32_t kNv50CoreCtrl = 0x610200, kNv50CorePush = 0x610204, kNv50CorePush1 = 0x610208, kNv50CorePush2 = 0x61020c;
constexpr uint32_t kGf119CoreCtrl = 0x610490, kGf119CorePush = 0x610494, kGf119CorePush1 = 0x610498, kGf119CorePush2 = 0x61049c;
// GP102..GP108 (not GP100): the push buffer registers moved up by 0x1000, the control register did not.
constexpr uint32_t kGp102CorePush = 0x611494, kGp102CorePush1 = 0x611498, kGp102CorePush2 = 0x61149c;
constexpr uint32_t kCorePush1Value = 0x00010000;
constexpr uint32_t kNv50CorePush2Value = 0x00000000, kGf119CorePush2Value = 0x00000001;
constexpr uint32_t kCtrlPutEnable = 0x00000010;     // set before PUT is written
constexpr uint32_t kCtrlStartCore = 0x01000013;
constexpr uint32_t kCtrlBusy = 0x80000000;          // cleared once the channel is up
constexpr uint32_t kCtrlEnableBits = 0x00000003;    // cleared to stop the channel (fini)
constexpr uint32_t kCtrlStopBusyMask = 0x001e0000;  // fini waits for these to clear
// Volta and later: the push buffer registers are 0x10 apart per channel, the control words 4 apart, the status words 4 apart.
// Checked: gv100_disp_core_init/_fini/_idle, gv100_disp_dmac_init/_fini/_idle
constexpr uint32_t kGv100PushHigh = 0x610b20, kGv100PushLow = 0x610b24, kGv100Push2 = 0x610b28, kGv100Push3 = 0x610b2c;   // + channel * 0x10
constexpr uint32_t kGv100ChannelStride = 0x10;
constexpr uint32_t kGv100Push2Value = 0x00000001, kGv100Push3Value = 0x00000040;
constexpr uint32_t kGv100ChannelCtrl = 0x6104e0;    // + channel * 4 (0 the core, 1 + w window w, 33 + w its immediate channel)
constexpr uint32_t kGv100CtrlStart = 0x00000013;
constexpr uint32_t kGv100CtrlStopBit = 0x00000002;  // cleared to stop, after PUT was disabled and the channel became idle
constexpr uint32_t kGv100CoreStatus = 0x610630, kGv100CoreStatusMask = 0x001f0000, kGv100CoreStatusIdle = 0x000b0000;
constexpr uint32_t kGv100WindowIdle = 0x610664;     // + (channel - 1) * 4: (& 0xf0000) == 0x40000 when idle
constexpr uint32_t kGv100WindowIdleMask = 0x000f0000, kGv100WindowIdleValue = 0x00040000;
// The window immediate channels (c37b): channel 33 + window for the control, status, push and user registers alike.   Checked: gv100_disp_wimm
constexpr uint32_t kGv100WimmChid = 33;
// Push buffer address as written to the channel: target in bits 1:0, address >> 8 above.   Checked: nv50_disp_dmac_push
constexpr uint32_t kPushTargetVram = 1, kPushTargetNoncoherent = 2, kPushTargetCoherent = 3;

// The channels' user areas: PUT at +0, GET at +4, both in bytes, bits 11:2.
// Checked: nv50_disp_chan_user, gv100_disp_core_user, gv100_disp_chan_user, nv50_dmac_wait, nv50_dmac_kick
constexpr uint32_t kCoreUserPre = 0x640000;         // NV50..Pascal core channel (chid 0)
constexpr uint32_t kCoreUserGv100 = 0x680000;
constexpr uint32_t kWindowUserGv100 = 0x690000;     // + window * 0x1000
constexpr uint32_t kUserPut = 0x0, kUserGet = 0x4, kWindowUserStride = 0x1000;
constexpr uint32_t kUserPointerMask = 0x00000ffc;

// The method state the hardware lets be read back: the assembly copy (what the next UPDATE will apply) and the armed copy (what is shown).
// Checked: gf119_head_state, gv100_head_state, nv50_disp_chan_mthd with the tables gf119_disp_core_mthd, gv100_disp_core_mthd, gv100_disp_wndw_mthd
constexpr uint32_t kGf119Armed = 0x640000;          // + method
constexpr uint32_t kGf119Assembly = 0x660000;       // + method
constexpr uint32_t kGv100Assembly = 0x680000;       // + method
constexpr uint32_t kGv100Armed = 0x688000;          // + method
constexpr uint32_t kGv100WindowAssembly = 0x690000; // + window * 0x1000 + method
constexpr uint32_t kGv100WindowArmed = 0x690800;    // + window * 0x1000 + method
// NV50 has no linear mirror: each method has its own register pair (assembly, armed = +4), head stride 0x540.
// Checked: nv50_head_state and the tables nv50_disp_core_mthd_head, g84_disp_core_mthd_head, nv50/g94_disp_core_mthd_sor, nv50_disp_core_mthd_dac
constexpr uint32_t kNv50ArmedDelta = 4, kNv50HeadStateStride = 0x540;
constexpr uint32_t kNv50StateRasterSize = 0x610af8, kNv50StateSyncEnd = 0x610b00, kNv50StateBlankEnd = 0x610ae8, kNv50StateBlankStart = 0x610af0;
constexpr uint32_t kNv50StateVertBlank2 = 0x610b08, kNv50StatePixelClock = 0x610ad0;
constexpr uint32_t kNv50StateOffset = 0x610a84, kNv50StateSize = 0x610b18, kNv50StateStorage = 0x610b20, kNv50StateParams = 0x610ac8, kNv50StateIso = 0x610a38;
constexpr uint32_t kNv50StatePointIn = 0x610b28;    // (method 0x08c0)
constexpr uint32_t kNv50StateSizeIn = 0x610b40, kNv50StateSizeOut = 0x610b48, kNv50StateSizeOutMin = 0x610b50;   // methods 0x08c8, 0x08d8, 0x08dc
constexpr uint32_t kNv50StateLut = 0x610a24, kNv50StateCursor = 0x610a58;   // methods 0x0840 and 0x0880, bit 31 the enable
constexpr uint32_t kNv50StateSor = 0x610b70, kG94StateSor = 0x610794, kNv50StateDac = 0x610b58, kNv50StatePior = 0x610b80, kNv50StateOrStride = 8;

// Supervisor (polled). GF119: status 0x6100ac bits 2:0, written back to clear; per-head "what changed" masks; the final handshake.
// Checked: gf119_disp_intr, gf119_disp_super
constexpr uint32_t kGf119SuperStatus = 0x6100ac;
constexpr uint32_t kGf119SuperHeadMask = 0x6101d4;  // + head * 0x800
constexpr uint32_t kGf119SuperAck = 0x6101d0;       // written 0x80000000 when a stage is done
constexpr uint32_t kSuperAckValue = 0x80000000;
constexpr uint32_t kSuperHeadModeset = 0x00001000;  // the head's mask bit nouveau keys 1.0 / 2.x / 3.0 on
constexpr uint32_t kGv100SuperStatus = 0x611c30, kGv100SuperClear = 0x611860, kGv100SuperHeadMask = 0x6107ac, kGv100SuperAck = 0x6107a8;   // head mask stride 4
// (Checked: gv100_disp_intr_ctrl_disp: 0x611c30 bits 2:0 pending, cleared by writing them to 0x611860; gv100_disp_super: the head masks at 0x6107ac + head
// * 4 with the same 0x1000 / 0x10000 bits as GF119, cleared to 0, then 0x6107a8 = 0x80000000. GA102 uses the same (ga102_disp: gv100_disp_super).)

// Head and SOR registers touched in supervisor 2.x and DP training. All of this block is checked against nouveau in Linux 7.2; the function is named.
constexpr uint32_t kGf119HeadRgClk = 0x612200;      // + head * 0x800, bits 3:0 the RG divider (0)                    gf119_head_rgclk
constexpr uint32_t kGf119SorClock = 0x612300;       // + sor * 0x800: bits 22:18 the link speed (the DP bandwidth code, 0x0a for TMDS), 10:8 div2,
                                                    // 2:0 div1                                                       gf119_sor_clock, gf119_sor_dp_links
constexpr uint32_t kSorClockSpeedMask = 0x007c0000, kSorClockSpeedShift = 18, kSorClockDivMask = 0x00000707;
constexpr uint32_t kSorStride = 0x800, kSorLinkBStride = 0x80;   // the link registers of link B are +0x80
constexpr uint32_t kSorPower = 0x61c004;            // + sor: bit 31 pending, bit 0 on (normal state)                 nv50_sor_power, nv50_sor_power_wait
constexpr uint32_t kSorPowerPending = 0x80000000, kSorPowerOn = 0x00000001;
constexpr uint32_t kSorSequencer = 0x61c030, kSorSequencerBusy = 0x10000000;   // + sor: waited for after a power change   nv50_sor_power
constexpr uint32_t kSorDpCtrl = 0x61c10c;           // + link: bits 20:16 lane mask, 14 enhanced framing, 30 MST      gf119_sor_dp_links
constexpr uint32_t kSorDpCtrlMask = 0x401f4000, kSorDpEnhancedFraming = 0x00004000;
// The training pattern, a byte per lane (0x10 off, 0x01..0x03 TPS1..3, 0x1b TPS4). GF119 and Kepler have one register whatever the link
// (gf119_sor_dp_pattern); from GM107 on link B has its own (gm107_sor_dp_pattern, which every later SOR uses). Both are + sor, not + link.
constexpr uint32_t kSorDpPatternA = 0x61c110, kSorDpPatternB = 0x61c12c;
constexpr uint32_t kSorDpPatternMask = 0x1f1f1f1f;
constexpr uint32_t kSorDpDriveCurrent = 0x61c118, kSorDpPreEmphasis = 0x61c120, kSorDpLaneEnable = 0x61c130, kSorDpPostCursor = 0x61c13c;   // + link   gf119_sor_dp_drive
constexpr uint32_t kSorDpPower = 0x61c034;          // + sor: bit 31 set, then waited for until it clears              g94_sor_dp_power
constexpr uint32_t kSorDpPowerLaneMask = 0x0000000f;   // in kSorDpLaneEnable: a bit per powered lane                  g94_sor_dp_power
constexpr uint32_t kSorDpPowerPending = 0x80000000;
constexpr uint8_t kGf119DpLaneMap[4] = {2, 1, 0, 3};   // lane n's byte: gf119_sor_dp.lanes (GF119, Kepler)
constexpr uint8_t kGm107DpLaneMap[4] = {0, 1, 2, 3};   // gm107/gm200/gv100/tu102/ga102_sor_dp.lanes
constexpr uint32_t kGf119DpTxPuMask = 0x0000ff00;      // in kSorDpLaneEnable: gf119_sor_dp_drive (GF119 .. GM107)
constexpr uint32_t kGm200DpTxPuMask = 0x00000f00;      // gm200_sor_dp_drive (GM200 and later): pu & 0x0f
constexpr uint32_t kSuperHeadClock = 0x00010000;       // the head's mask bit for supervisor 2.1 (the VPLL)            gf119_disp_super, gv100_disp_super
// The symbols left for audio in the blanking and the watermark, per head (supervisor 2.2). There is no transfer unit and no active symbol
// count to program from GF119 on: gf119_sor_dp and its successors have no activesym function, and nv50_disp_super_2_2 takes 64 then.
constexpr uint32_t kGf119DpWatermark = 0x616610;       // + head * 0x800: mask 0x0800003f, 0x08000000 | watermark      gf119_sor_dp_watermark
constexpr uint32_t kGf119DpAudioH = 0x616620, kGf119DpAudioV = 0x616624;   // masks 0xffff / 0xffffff                gf119_sor_dp_audio_sym
constexpr uint32_t kGv100DpWatermark = 0x616550;       // mask 0x0c00003f, 0x08000000 | watermark                      gv100_sor_dp_watermark
constexpr uint32_t kGv100DpAudioH = 0x616568, kGv100DpAudioV = 0x61656c;   //                                        gv100_sor_dp_audio_sym
// The SOR crossbar of GM200 and later: the DCB entry's OR bit names an output macro, and this says which SOR (and sublink) drives each of
// its links: bits 3:0 the SOR + 1 (0: none), bit 4 the sublink. + macro * 0x100, link B + 0x80.       gm200_sor_route_set, gm200_sor_route_get
constexpr uint32_t kGm200SorRoute = 0x612308, kGm200SorRouteStride = 0x100, kGm200SorRouteLinkB = 0x80;
constexpr uint32_t kGm200SorRouteMask = 0x0000001f, kGm200SorRouteSor = 0x0000000f, kGm200SorRouteSublinkShift = 4;
constexpr uint32_t kGm200SorRouteMacros = 4;           // (the DCB entry's OR field is four bits)
// After the link rate: 40 ms, then 0x612300 bits 17:16 = 1 and 0x61c10c bits 1:0 = 1                               tu102/ga102_sor_dp_links
constexpr uint32_t kTu102SorClockEnableMask = 0x00030000, kTu102SorClockEnable = 0x00010000;
constexpr uint32_t kTu102SorDpEnableMask = 0x00000003, kTu102SorDpEnable = 0x00000001;
constexpr uint32_t kTu102DpLinkDelayUs = 40000;
// GA102: the link rate is an index in 0x612300 bits 22:18, not the bandwidth code: RBR 0, HBR 1, HBR2 2, HBR3 3, and the eDP rates
// 2.16 / 2.43 / 3.24 / 4.32 Gbit/s 4..7.                                                                            ga102_sor_dp_links
constexpr uint8_t kGa102DpRateCodes[8] = {0x06, 0x0a, 0x14, 0x1e, 0x08, 0x09, 0x0c, 0x10};
// The SOR's clock is not in 0x612300 any more: per SOR at 0x00ec00 + sor * 0x10, 0x08 written 0 before 0x04.        ga102_sor_clock
constexpr uint32_t kGa102SorClockDiv = 0x00ec04, kGa102SorClockUnk = 0x00ec08, kGa102SorClockStride = 0x10;
// DCB GPIO functions (nouveau include/nvkm/subdev/bios/gpio.h)
constexpr uint8_t kGpioPanelPower = 0x01;              // DCB_GPIO_PANEL_POWER. Checked: nvkm_dp_enable (function 0x01, parameter 0xff)

// ---------------------------------------------------------------------------------------------------------------------------------------
// Context DMA objects and the RAMHT.   Checked: nvkm_ramht_new/_insert/_update, nv50_disp_oneinit, nv50/gf119/gv100_disp_dmac_bind
// ---------------------------------------------------------------------------------------------------------------------------------------
constexpr uint32_t kRamhtBytes = 0x1000;            // at the start of the instance memory
constexpr uint32_t kRamhtBits = 9;
constexpr uint32_t kGv100RamhtBytes = 0x2000;       // gv100/tu102/ga102_disp.ramht_size
constexpr uint32_t kGv100RamhtBits = 10;
constexpr uint32_t kInstanceBytes = 0x10000;        // allocated with the same alignment
constexpr uint32_t kCtxDmaAlign = 32;               // (nouveau binds them 16-byte aligned; 32 holds one object)
// The context word of a RAMHT entry: (object offset in the instance memory << shift) | per-generation channel bits
constexpr uint32_t kNv50RamhtShift = 10;            // | chid << 28 | chid
constexpr uint32_t kGf119RamhtShift = 9;            // | chid << 27 | 1
constexpr uint32_t kGv100RamhtShift = 9;            // | chid << 25 | 0x40
// Context DMAs, word 0, for read/write access to VRAM: as nouveau makes the channel's notifier one (nv50_dmac_create: no options given) and a
// linear framebuffer's (nv50_wndw_prepare_fb).
// NV50..GT2xx and GF100..GF110: flags, limit, start, high bytes (limit 31:24, start 7:0), 0, flags5.   Checked: nv50/gf100_dmaobj_new and _bind
constexpr uint32_t kNv50CtxDmaVram = 0x0019003d;    // class 0x3d | VRAM 1 << 16 | read/write 2 << 18 | US 1 << 20
constexpr uint32_t kNv50CtxDmaScanout = 0x0009003d; // the same without US
constexpr uint32_t kNv50CtxDmaFlags5 = 0x00010000, kGf100CtxDmaFlags5 = 0x00020000, kGf100CtxDmaScanoutFlags5 = 0;
// GF119..Pascal: flags, start >> 8, limit >> 8, 0, 0, 0.                        Checked: gf119_dmaobj_new, gf119_dmaobj_bind
constexpr uint32_t kGf119CtxDmaVram = 0x00000049;   // VRAM 9 | small pages 1 << 6
constexpr uint32_t kGf119CtxDmaScanout = 0x00000009;   // large pages, pitch kind
// Volta and later: flags, start >> 8 (64 bits), limit >> 8 (64 bits).           Checked: gv100_dmaobj_new, gv100_dmaobj_bind
constexpr uint32_t kGv100CtxDmaVram = 0x00000045;   // VRAM 1 | 4 | small pages 1 << 6
constexpr uint32_t kGv100CtxDmaScanout = 0x00000005;   // large pages; bit 20 would say block linear
// GA102 (c67d/c67e) still names memory through these context DMAs (ga102_disp); the handle-less SET_SURFACE_ADDRESS methods came with
// Blackwell (ca7d), which this code does not drive.

// ---------------------------------------------------------------------------------------------------------------------------------------
// Push buffer words (EVO DMA)
// ---------------------------------------------------------------------------------------------------------------------------------------
// Checked: the headers of core507d_update ... wndwc37e_image_set, nv50_dmac_create, nv50_dmac_wait (jump)
constexpr uint32_t kPushCountShift = 18;            // header: count << 18 | method (bytes)
constexpr uint32_t kPushCountMax = 0x7ff;           // [R] the 11-bit count field (the most nouveau ever sends is 12)
constexpr uint32_t kPushJumpToStart = 0x20000000;   // jump to offset 0
// Words of the 4 KiB push buffer that may be used, the jump included: before Volta the last 12 are unsafe ("EVO channels are affected by a
// HW bug where the last 12 DWORDs of the push buffer aren't able to be used safely").
constexpr uint32_t kPushUsableWordsEvo = 0x1000 / 4 - 1 - 12, kPushUsableWordsGv100 = 0x1000 / 4 - 1;

// Handles of the context DMAs this driver creates (nouveau's NV50_DISP_HANDLE_SYNCBUF / _VRAM)
// Checked: nv50_dmac_create
constexpr uint32_t kHandleNotifier = 0xf0000000;
constexpr uint32_t kHandleVram = 0xf0000001;

// ---------------------------------------------------------------------------------------------------------------------------------------
// Core channel methods
// ---------------------------------------------------------------------------------------------------------------------------------------
// NV50 (507d and the later Tesla 827d/837d/857d/887d, same layout for these). Head stride 0x400.
namespace m507d {
// Checked: core507d_init, core507d_update, core507d_ntfy_wait_done
constexpr uint32_t kUpdate = 0x0080, kNotifierControl = 0x0084, kContextDmaNotifier = 0x0088;
constexpr uint32_t kNotifierEnable = 0x80000000;    // NOTIFY 31:31, MODE 30:30 (WRITE 0), OFFSET 11:2 in words
constexpr uint32_t kSorControl = 0x0600, kSorStride = 0x40;   // [S]
constexpr uint32_t kHeadStride = 0x400;
constexpr uint32_t kHeadPixelClock = 0x0804;        // [S] 0x00800000 | kHz
constexpr uint32_t kHeadRasterSize = 0x0814, kHeadSyncEnd = 0x0818, kHeadBlankEnd = 0x081c, kHeadBlankStart = 0x0820, kHeadVertBlank2 = 0x0824;   // [S]
constexpr uint32_t kHeadOffset = 0x0860, kHeadSize = 0x0868, kHeadStorage = 0x086c, kHeadParams = 0x0870, kHeadIso = 0x0874;   // Checked: head507d_core_set, head827d_core_set
constexpr uint32_t kHeadPointIn = 0x08c0;           // Checked: the same
constexpr uint32_t kStorageLayoutPitch = 1u << 20;  // Checked: the same. MEMORY_LAYOUT 20:20, PITCH 17:8
}  // namespace m507d

// GF119 .. Pascal (907d, 917d, 927d, 947d, 957d, 977d, 987d). Head stride 0x300.
namespace m907d {
constexpr uint32_t kUpdate = 0x0080, kNotifierControl = 0x0084, kContextDmaNotifier = 0x0088;   // Checked: as 507d (core907d uses core507d_update)
constexpr uint32_t kNotifierEnable = 0x80000000;
constexpr uint32_t kSorControl = 0x0200, kSorStride = 0x20;   // Checked: sor907d_ctrl, nv50_sor_update. OWNER_MASK 3:0 (a bit per head), PROTOCOL 11:8
constexpr uint32_t kHeadStride = 0x300;
constexpr uint32_t kHeadOutputResource = 0x0404;    // Checked: head907d_or. CRC_MODE 1:0 (0), HSYNC_POLARITY 3, VSYNC_POLARITY 4, PIXEL_DEPTH 9:6
constexpr uint32_t kHeadControl = 0x0408;           // Checked: head907d_or. 0x31ec6000 | head << 25 | interlace
constexpr uint32_t kHeadControlBase = 0x31ec6000;
// Checked: head907d_mode, in this order
constexpr uint32_t kHeadPresentControl = 0x0410;    // written 0 before the raster
constexpr uint32_t kHeadRasterSize = 0x0414, kHeadSyncEnd = 0x0418, kHeadBlankEnd = 0x041c, kHeadBlankStart = 0x0420, kHeadVertBlank2 = 0x0424;
constexpr uint32_t kHeadDefaultBaseColor = 0x042c;  // written 0
constexpr uint32_t kHeadPixelClock = 0x0450, kHeadPixelClockConfig = 0x0454, kHeadPixelClockMax = 0x0458;   // Hz, 0x00200000, Hz
constexpr uint32_t kHeadPixelClockConfigValue = 0x00200000;
constexpr uint32_t kHeadOffset = 0x0460, kHeadSize = 0x0468, kHeadStorage = 0x046c, kHeadParams = 0x0470, kHeadIso = 0x0474;   // Checked: head907d_core_set
constexpr uint32_t kHeadViewportPointOut = 0x0494, kHeadPointIn = 0x04b0, kHeadViewportSizeIn = 0x04b8, kHeadViewportSizeOut = 0x04c0;   // Checked: head907d_view. Size out x3 (out, min, max)
constexpr uint32_t kHeadDither = 0x0490;            // Checked: head907d_dither (0: off)
constexpr uint32_t kHeadProcamp = 0x0498, kProcampDefault = 0x400u << 8;   // Checked: head907d_procamp. SAT_COS 19:8 (nouveau's default vibrance), SAT_SINE 31:20
constexpr uint32_t kHeadLutContextDma = 0x045c;     // Checked: head907d_olut_clr, which writes 0 to kHeadLut and to this
constexpr uint32_t kStorageLayoutPitch = 1u << 24;  // Checked: head907d_core_set. MEMORY_LAYOUT 24:24, PITCH 19:8
constexpr uint32_t kHeadLut = 0x0448, kHeadCursor = 0x0480, kLutCursorEnable = 0x80000000;   // Checked: head907d_olut_set, head907d_curs_set
constexpr uint32_t kDacControl = 0x0180, kDacStride = 0x20;   // Checked: the table gf119_disp_core_mthd_dac
// PIXEL_DEPTH: nouveau sends the depth for DisplayPort only, 0 (the default) for TMDS and LVDS.   Checked: nv50_sor_atomic_enable, gf119_head_state
constexpr uint32_t kDepthDefault = 0, kDepth18 = 2, kDepth24 = 5, kDepth30 = 6;
}  // namespace m907d

// SOR protocols (both 507d and 907d SOR_SET_CONTROL.PROTOCOL 11:8)
constexpr uint32_t kProtocolLvds = 0x0, kProtocolTmdsA = 0x1, kProtocolTmdsB = 0x2, kProtocolDualTmds = 0x5, kProtocolDpA = 0x8, kProtocolDpB = 0x9;
// Checked: nv50_sor_atomic_enable (which protocol), gf119_sor_state, gv100_sor_state

// Volta (c37d), Turing (c57d) and GA102 (c67d: nouveau drives it with corec57d). Head base 0x2000, stride 0x400.
namespace mc37d {
// Checked: corec37d_init, corec37d_update, corec37d_ntfy_wait_done (corec57d uses the same functions)
constexpr uint32_t kUpdate = 0x0200, kContextDmaNotifier = 0x0208, kNotifierControl = 0x020c;
constexpr uint32_t kInterlockFlags = 0x0218, kWindowInterlockFlags = 0x021c;
constexpr uint32_t kUpdateValue = 0x00000001;
constexpr uint32_t kNotifierEnable = 0x00001000;    // NOTIFY 12:12, MODE 0:0, OFFSET 11:4 in 16-byte units
constexpr uint32_t kSorControl = 0x0300, kSorStride = 0x20;   // Checked: sorc37d_ctrl
constexpr uint32_t kWindowControl = 0x1000, kWindowStride = 0x80;   // Checked: corec37d_wndw_owner. WINDOW_SET_CONTROL.OWNER 3:0 (the head)
constexpr uint32_t kWindowOwnerMask = 0xf, kWindowOwnerNone = 0xf;  // Checked: nouveau's clc37d.h (OWNER_NONE; no nouveau code sends it)
constexpr uint32_t kHeadBase = 0x2000, kHeadStride = 0x400;
constexpr uint32_t kHeadOutputResource = 0x2004, kHeadControl = 0x2008, kHeadPixelClock = 0x200c;   // Checked: headc37d_or, headc37d_mode
constexpr uint32_t kHeadRasterSize = 0x2064, kHeadSyncEnd = 0x2068, kHeadBlankEnd = 0x206c, kHeadBlankStart = 0x2070, kHeadVertBlank2 = 0x2074;   // Checked: headc37d_mode, headc57d_mode
// c37d: SAT_COS 15:4 (0x400 = nouveau's default vibrance), SAT_SINE 27:16, BLACK_LEVEL 31:30 (2, graphics).  c57d+: 0.   Checked: headc37d_procamp, headc57d_procamp
constexpr uint32_t kHeadProcamp = 0x2000, kProcampC37dDefault = 0x80004000;
constexpr uint32_t kHeadDither = 0x2018;            // Checked: headc37d_dither (0: off)
constexpr uint32_t kHeadPixelClockMax = 0x2028;     // Hz. Checked: headc37d_mode
constexpr uint32_t kHeadUsageBounds = 0x2030;       // cursor 256x256, output LUT, upscaling (c57d: + scaler taps).   Checked: headc37d_mode, headc57d_mode
constexpr uint32_t kHeadUsageBoundsC37d = 0x00000124, kHeadUsageBoundsC57d = 0x00001114;
constexpr uint32_t kHeadViewportSizeIn = 0x204c, kHeadViewportSizeOut = 0x2058;   // Checked: headc37d_view (which sends only these two)
constexpr uint32_t kHeadOlutC37d = 0x20ac, kHeadOlutC57d = 0x2288;   // the output LUT's context DMA. Checked: headc37d_olut_clr, headc57d_olut_clr
// HEAD_SET_CONTROL_OUTPUT_RESOURCE: CRC_MODE 1:0 (0 unless CRCs are read), HSYNC_POLARITY 2:2, VSYNC_POLARITY 3:3, PIXEL_DEPTH 7:4, and on c57d
// EXT_PACKET_WIN 31:26 (0x3f: none).                                              Checked: headc37d_or, headc57d_or
constexpr uint32_t kOrHsyncShift = 2, kOrVsyncShift = 3, kOrDepthShift = 4, kOrC57dNoExtendedPacket = 0xfc000000;
constexpr uint32_t kDepth18 = 1, kDepth24 = 4, kDepth30 = 5;   // Checked: headc37d_or (from nouveau's 2, 5 or the default 0, 6)
// The windows: format usage bounds (RGB packed 1/2/4/8 bpp), rotated 0, usage bounds (max pixels per line 0x7fff, input LUT, two taps);
// WINDOW_SET_CONTROL.OWNER = window >> 1 for eight windows.                      Checked: corec37d_init, corec57d_init, corec37d_wndw_owner
constexpr uint32_t kWindowFormatUsage = 0x1004, kWindowRotatedUsage = 0x1008, kWindowUsage = 0x1010;   // + window * 0x80
constexpr uint32_t kWindowFormatUsageC37d = 0x0000001f, kWindowFormatUsageC57d = 0x0000000f;
constexpr uint32_t kWindowUsageC37d = 0x00127fff, kWindowUsageC57d = 0x00117fff;
constexpr uint32_t kWindowsPerHead = 2, kWindowsAssigned = 8;
}  // namespace mc37d

// Volta/Turing/GA102 window channel (c37e, c57e, c67e).
namespace mc37e {
constexpr uint32_t kUpdate = 0x0200, kUpdateValue = 0x00000001;   // Checked: wndwc37e_update (bit 12 would interlock with the immediate channel)
constexpr uint32_t kInterlockFlags = 0x0370, kWindowInterlockFlags = 0x0374;   // Checked: wndwc37e_update, which sends both before every UPDATE
constexpr uint32_t kContextDmaNotifier = 0x021c, kNotifierControl = 0x0220;   // Checked: wndwc37e_ntfy_set (OFFSET 11:4, MODE 0:0 WRITE 0)
// Checked: wndwc37e_image_set, wndwc57e_image_set, wndwc67e_image_set
constexpr uint32_t kSize = 0x0224, kStorage = 0x0228, kParams = 0x022c, kPlanarStorage = 0x0230;
constexpr uint32_t kIso = 0x0240;                   // SET_CONTEXT_DMA_ISO(0)
constexpr uint32_t kOffset = 0x0260;                // SET_OFFSET(0), >> 8
constexpr uint32_t kPointIn = 0x0290, kSizeIn = 0x0298, kSizeOut = 0x02a4;
constexpr uint32_t kStorageLayoutPitch = 1u << 4;   // c37e and c57e: MEMORY_LAYOUT 4:4. c67e has no such bit: its context DMA says the layout
constexpr uint32_t kPlanarPitchMask = 0x1fff, kPlanarPitchUnit = 64;   // PITCH 12:0 in 64-byte units
constexpr uint32_t kFormatMask = 0xff;              // SET_PARAMS.FORMAT 7:0
// Context DMAs a firmware's window may name that this driver's RAMHT does not have.
constexpr uint32_t kContextDmaSemaphore = 0x0218;   // Checked: wndwc37e_sema_clr, wndwc37e_sema_set
constexpr uint32_t kContextDmaIlutC37e = 0x02b8, kContextDmaIlutC57e = 0x0444;   // Checked: wndwc37e_ilut_clr, wndwc57e_ilut_clr
// Mode setting from scratch also sends these: an opaque window at the bottom of the stack (depth 255, K1 = 0xff, source factor K1, destination
// factor NEG_K1: what nouveau computes for a plane without alpha), and every colour key wide open.
// Checked: wndwc37e_image_set, wndwc37e_blend_set (c57e and c67e use it too), nv50_wndw_atomic_check
constexpr uint32_t kPresentControl = 0x0308, kPresentInterval1 = 0x00000001;   // BEGIN_MODE 6:4 (0 non-tearing), MIN_PRESENT_INTERVAL 3:0
constexpr uint32_t kCompositionControl = 0x02ec, kCompositionConstantAlpha = 0x02f0, kCompositionFactorSelect = 0x02f4;
constexpr uint32_t kKeyAlpha = 0x02f8, kKeyRed = 0x02fc, kKeyGreen = 0x0300, kKeyBlue = 0x0304, kKeyOpen = 0xffff0000;   // MAX 31:16, MIN 15:0
constexpr uint32_t kCompositionDepthOpaque = 0xffu << 4, kCompositionK1Opaque = 0xff, kCompositionFactorsOpaque = 0x00004422;
// c57e and c67e: the colour matrix, three rows of four in 16.16, which nouveau sets to the identity when no plane asks for another.
constexpr uint32_t kCscC57e = 0x0400, kCscWords = 12, kCscOne = 0x00010000;   // Checked: wndwc57e_csc_clr
}  // namespace mc37e

// The window immediate channel (c37b, wimmc37b.c): where the window sits on the head.
namespace mc37b {
constexpr uint32_t kUpdate = 0x0200, kUpdateValue = 0x00000001;   // Checked: wimmc37b_update; INTERLOCK_WITH_WINDOW 1:1 left 0
constexpr uint32_t kPointOut = 0x0208;              // Checked: wimmc37b_point. SET_POINT_OUT(0): y << 16 | x
}  // namespace mc37b

// Notifiers. 507d/907d: word 0 bit 0 DONE.  c37d/c37e: word 0 bits 31:30 STATUS, 16 bytes: 0 not begun, 1 begun, 2 finished.
// A core channel's notifier goes to FINISHED when the UPDATE is done. A window's goes to BEGUN when its image is on the screen and to FINISHED
// only when a later image replaces it, so BEGUN is what an UPDATE is waited for with.
// Checked: core507d_ntfy_wait_done, corec37d_ntfy_wait_done, base507c_ntfy_wait_begun (used by the wndwc37e family)
constexpr uint32_t kNotifierDoneEvo = 0x00000001;
constexpr uint32_t kNotifierStatusShift = 30, kNotifierStatusMask = 0x3, kNotifierBegun = 1, kNotifierFinished = 2;

// Surface formats (the same codes in every class): A8R8G8B8, X8R8G8B8.
constexpr uint8_t kFormatA8R8G8B8 = 0xcf;           // Checked: nv50_wndw_atomic_check, which uses it for AR24 and for XR24
constexpr uint8_t kFormatX8R8G8B8 = 0xe6;           // [R] no nouveau code sends it (XR24 goes out as 0xcf); a firmware may have armed it

}  // namespace disp_hw
}  // namespace nv
}  // namespace hardware
