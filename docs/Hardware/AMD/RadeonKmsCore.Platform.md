# Radeon KMS core: AGP, ACPI, HDMI audio, connector detection, backlight and the Mesa winsys

Companion to [RadeonKmsCore.md](RadeonKmsCore.md). It covers the parts of the radeon driver that sit between the display hardware
and the platform: AGP set-up and its quirk list, the AMD ACPI methods (ATIF, ATCS, ATPX, ATRM), how the radeon driver drives HDMI and
DisplayPort audio on DCE2 to DCE8, how each connector type decides "connected", backlight control, and what Mesa's radeon winsys asks
of the kernel.

Sources (Linux 7.4-rc7 `drivers/gpu/drm/radeon/`): `radeon_agp.c`, `radeon_acpi.c`, `radeon_acpi.h`, `radeon_atpx_handler.c`,
`radeon_audio.c`, `dce3_1_afmt.c`, `dce6_afmt.c`, `evergreen_hdmi.c`, `r600_hdmi.c`, `radeon_connectors.c`, `radeon_encoders.c`,
`radeon_legacy_encoders.c`, `atombios_encoders.c`, `radeon_device.c`. Mesa (`src/gallium/winsys/radeon/drm/radeon_drm_winsys.c`,
`radeon_drm_cs.c`, `radeon_drm_bo.c`). The ACPI method layouts are AMD's; the driver headers (`radeon_acpi.h`, and the same layouts in amdgpu) are the only description in the trees
searched.

## 1. AGP

AGP boards are R100 to RV380/R420-class chips (later AGP boards carry a PCIe chip behind an AGP bridge chip, which has no AGP_STATUS
register).

1. Acquire the AGP bridge and read its information. The aperture must be at least 32 MiB, otherwise AGP is not used (the board falls
   back to the GPU's own PCI GART).
2. Mode bits supported: on RV350 and older chips, (AGP_STATUS (0x0f5c) | AGPv3_MODE (0x8)) & bridge mode; on later chips the bridge
   mode alone.
3. AGP 3.0 (bit 0x8 set): default 8x when bit 0x2 (AGPv3 8x) is set, else 4x. AGP 2.0: 4x if bit 0x4, else 2x if bit 0x2, else 1x.
4. Apply the quirk list (section 1.1): every entry whose host bridge, GPU and subsystem ids all match replaces the default; the last
   matching entry wins.
5. A user-forced rate must be a power of two within 4 to 8 (AGP 3.0) or 1 to 4 (AGP 2.0); otherwise the default is used. A forced
   value of -1 turns AGP off entirely (the PCI GART is used instead).
6. Mode word: clear bits 0x17 (the rate bits and fast writes); set the rate (AGP 3.0: 8x 0x2, any other rate, a 1x or 2x quirk
   included, 4x 0x1; AGP 2.0: 4x 0x4, 2x 0x2, anything else 1x 0x1). Fast writes (0x10) stay off. Enable the bridge with it.
7. The GTT is the aperture: start = aperture base, size = aperture size.
8. Chips before R200: AGP_CNTL (0x0174) |= 0x000e0000 (a hardware workaround in the driver;
   xf86-video-ati 6.14.6 `radeon_dri.c` does the same. No source names bits 19:17, and a driver only has to write them; it never
   reads or interprets them).
9. On resume the bridge is enabled again with the same mode.

The R300-class MC registers that point the GPU at the aperture (AGP_BASE, MC_AGP_LOCATION) are in [R300.md](R300.md).

### 1.1 AGP mode quirks

Generated from `radeon_agp.c` by the scratch script `extract_tables.py`; vendor 0x8086 is Intel, 0x1106 VIA, 0x1849 ASRock (VIA
chipset), 0x1002 ATI.

| Host bridge (vendor:device) | GPU (vendor:device) | Subsystem | AGP mode |
|---|---|---|---|
| 0x8086:0x2550 | 0x1002:0x4152 | 0x1458:0x4038 | 4x |
| 0x8086:0x2570 | 0x1002:0x4a4e | 0x1028:0x5106 | 4x |
| 0x8086:0x2570 | 0x1002:0x5964 | 0x148c:0x2073 | 4x |
| 0x8086:0x3340 | 0x1002:0x4c59 | 0x1014:0x052f | 1x |
| 0x8086:0x3340 | 0x1002:0x4e50 | 0x1014:0x0550 | 1x |
| 0x8086:0x3340 | 0x1002:0x4c66 | 0x1014:0x054d | 1x |
| 0x8086:0x3340 | 0x1002:0x4c57 | 0x1014:0x0530 | 1x |
| 0x8086:0x3340 | 0x1002:0x4e54 | 0x1014:0x054f | 2x |
| 0x8086:0x3340 | 0x1002:0x5c61 | 0x104d:0x816b | 2x |
| 0x8086:0x3340 | 0x1002:0x5c61 | 0x104d:0x8195 | 8x |
| 0x8086:0x3575 | 0x1002:0x4c59 | 0x1028:0x00e3 | 2x |
| 0x8086:0x3580 | 0x1002:0x4c66 | 0x1028:0x0149 | 1x |
| 0x8086:0x3340 | 0x1002:0x4c66 | 0x1014:0x0531 | 1x |
| 0x8086:0x3580 | 0x1002:0x4e50 | 0x1025:0x0061 | 1x |
| 0x8086:0x3580 | 0x1002:0x4e50 | 0x1025:0x0064 | 1x |
| 0x8086:0x3580 | 0x1002:0x4e50 | 0x1043:0x1942 | 1x |
| 0x8086:0x3580 | 0x1002:0x4e50 | 0x10cf:0x127f | 1x |
| 0x1849:0x3189 | 0x1002:0x5960 | 0x1787:0x5960 | 4x |
| 0x1106:0x0204 | 0x1002:0x5960 | 0x17af:0x2020 | 4x |
| 0x1106:0x0269 | 0x1002:0x4153 | 0x1043:0x003c | 4x |
| 0x1106:0x0305 | 0x1002:0x514c | 0x1002:0x013a | 2x |
| 0x1106:0x0691 | 0x1002:0x5960 | 0x1043:0x004c | 2x |
| 0x1106:0x0691 | 0x1002:0x5960 | 0x1043:0x0054 | 2x |
| 0x1106:0x3189 | 0x1002:0x514d | 0x174b:0x7149 | 4x |
| 0x1106:0x3189 | 0x1002:0x5960 | 0x1462:0x0380 | 4x |
| 0x1106:0x3189 | 0x1002:0x5964 | 0x148c:0x2073 | 4x |
| 0x1002:0xcbb2 | 0x1002:0x5c61 | 0x104d:0x8175 | 1x |

## 2. ACPI methods

Every method takes a function code (ATIF, ATCS, ATPX) and a buffer argument; ATRM instead takes an offset and a length. Inputs and
outputs are packed little-endian structures that start with a 16-bit size field; the driver checks the size returned before reading
a field, and treats a shorter structure as "field absent".

### 2.1 ATIF (under the graphics device)

| Code | Function | Input | Output |
|---|---|---|---|
| 0x00 | VERIFY_INTERFACE | - | size (word), version (word), supported notifications (dword), supported functions (dword) |
| 0x01 | GET_SYSTEM_PARAMETERS | - | size (word, at least 10), valid flags mask (dword), flags (dword), notify command code (byte, needs size 11) |
| 0x02 | GET_SYSTEM_BIOS_REQUESTS | - | size, pending requests (dword), panel expansion mode (byte), thermal state graphics id (byte), thermal state (byte), forced power graphics id (byte), forced power state (byte), system power source (byte), backlight level 0 to 255 (byte) |
| 0x03 | SELECT_ACTIVE_DISPLAYS | size, selected displays (word), connected displays (word) | size, selected displays (word) |
| 0x04 | GET_LID_STATE | - | size, lid state (byte: 0 open, 1 closed) |
| 0x05 / 0x06 | GET / SET_TV_STANDARD | (set) size, standard byte | (get) size, standard byte |
| 0x07 / 0x08 | GET / SET_PANEL_EXPANSION_MODE | (set) size, mode byte | (get) size, mode byte |
| 0x0d | TEMPERATURE_CHANGE_NOTIFICATION | size, graphics device id (word), temperature in °C (word) | - |
| 0x0f | GET_GRAPHICS_DEVICE_TYPES | - | count (word), entry size (word), entries: flags (dword), bus (word), device (word) |
| 0x15 | GET_EXTERNAL_GPU_INFORMATION | - | count (word), entry size (word), entries: flags (word, bit 0 external port), bus (word) |

Function vector bits (the supported-functions dword of VERIFY_INTERFACE): 0 GET_SYSTEM_PARAMETERS, 1 GET_SYSTEM_BIOS_REQUESTS, 2
SELECT_ACTIVE_DISPLAYS, 3 GET_LID_STATE, 4 GET_TV_STANDARD, 5 SET_TV_STANDARD, 6 GET_PANEL_EXPANSION_MODE, 7 SET_PANEL_EXPANSION_MODE,
12 TEMPERATURE_CHANGE_NOTIFICATION, 14 GET_GRAPHICS_DEVICE_TYPES, 20 GET_EXTERNAL_GPU_INFORMATION.

Notification and pending-request bits (same layout in VERIFY_INTERFACE and GET_SYSTEM_BIOS_REQUESTS): 0 display switch, 1 panel
expansion change, 2 thermal state, 3 forced power state, 4 system power source, 5 display configuration change, 6 PowerXpress
graphics switch, 7 panel brightness, 8 discrete-GPU display event.

GET_SYSTEM_PARAMETERS flags bits 1:0 say how the firmware notifies the driver: 0 not at all, 1 Notify(VGA device, 0x81), 2 Notify(VGA
device, n) with n the command code byte (0xd0 to 0xd9); bit 2 set means lid changes are not reported through int 10h.

Display bits (SELECT_ACTIVE_DISPLAYS): 0 LCD 1, 1 CRT 1, 2 TV, 3 DFP 1, 4 CRT 2, 5 LCD 2, 7 DFP 2, 8 component video, 9 DFP 3, 10 DFP 4,
11 DFP 5, 12 DFP 6.

TV standards: 0 NTSC, 1 PAL, 2 PAL-M, 3 PAL-60, 4 NTSC-J, 5 PAL-CN, 6 PAL-N, 9 SCART-RGB. Panel expansion: 0 off, 1 full, 2 aspect.

Graphics device type flags: bit 0 PowerXpress removable, bit 1 XGP, bit 2 VGA enabled, bit 3 XGP in dock.

How the radeon driver uses ATIF:

1. At start-up, only on AVIVO and later chips with a video BIOS and an ACPI handle: VERIFY_INTERFACE, then GET_SYSTEM_PARAMETERS when
   it is supported. If GET_SYSTEM_BIOS_REQUESTS is supported but GET_SYSTEM_PARAMETERS is not, the driver still calls
   GET_SYSTEM_PARAMETERS (firmware that forgets to advertise it exists). The notify code is 0x81 for flag value 1 and the returned
   code for value 2.
2. On an ACPI video-class event whose type equals that code: call GET_SYSTEM_BIOS_REQUESTS.
   - Panel brightness pending: set the returned level on the encoder that owns the backlight (section 4).
   - Discrete-GPU display event pending (on PowerXpress systems where the discrete GPU must stay powered for its displays): wake the
     device and run a hot-plug event.
   The event is consumed (it does not reach user space).
3. An AC-adapter event updates the power profile (section 15 of the main document).

### 2.2 ATCS (under the PCIe root port or the graphics device's ACPI parent)

| Code | Function | Input | Output |
|---|---|---|---|
| 0x00 | VERIFY_INTERFACE | - | size, version, supported functions (dword: 0 GET_EXTERNAL_STATE, 1 PCIE_PERFORMANCE_REQUEST, 2 PCIE_DEVICE_READY_NOTIFICATION, 3 SET_PCIE_BUS_WIDTH) |
| 0x01 | GET_EXTERNAL_STATE | - | size, valid flags (dword), flags (dword; bit 0 docked) |
| 0x02 | PCIE_PERFORMANCE_REQUEST | size, client id (word: bits 2:0 function, 7:3 device, 15:8 bus), valid flags (word; 0x3), flags (word: bit 0 advertise capabilities, bit 1 wait for completion), request type (byte; 1 = link speed), performance request (byte: 0 remove, 1 force low power, 2 Gen 1, 3 Gen 2, 4 Gen 3) | size (at least 3), return (byte: 1 request refused, 2 complete, 3 pending) |
| 0x03 | PCIE_DEVICE_READY_NOTIFICATION | - | - |
| 0x04 | SET_PCIE_BUS_WIDTH | size, client id, number of lanes (byte) | size, number of lanes (byte) |

The radeon driver uses PCIE_PERFORMANCE_REQUEST to ask the platform for a PCIe link speed change, always with "wait for
completion" and with "advertise capabilities" when the caller asks for it. A returned size below 3 is an error; "refused" (or any
unknown value) is an error; "complete" is success; "pending" waits 10 µs and asks again, at most 3 calls in all, after which the driver
reports success. Callers: Evergreen (Cypress) and Northern Islands DPM request Gen 1 or Gen 2 and remove the request later (NI sends
DEVICE_READY before its first request; Cypress sends DEVICE_READY when it advertises Gen 2 capability); Southern and Sea Islands DPM
request Gen 3, falling back to Gen 2, and request the target speed after a state change.

### 2.3 ATPX (PowerXpress / hybrid graphics, under the discrete GPU's ACPI node)

| Code | Function | Input | Output |
|---|---|---|---|
| 0x00 | VERIFY_INTERFACE | - | size, version, supported functions (dword) |
| 0x01 | GET_PX_PARAMETERS | - | size (at least 10), valid flags (dword), flags (dword) |
| 0x02 | POWER_CONTROL | size (3), discrete GPU state (byte: 0 off, 1 on) | - |
| 0x03 | DISPLAY_MUX_CONTROL | size, mux (word: 0 integrated, 1 discrete) | - |
| 0x04 | I2C_MUX_CONTROL | size, mux (word) | - |
| 0x05 | GRAPHICS_DEVICE_SWITCH_START_NOTIFICATION | size, target GPU (word) | - |
| 0x06 | GRAPHICS_DEVICE_SWITCH_END_NOTIFICATION | size, target GPU (word) | - |
| 0x08 | GET_DISPLAY_CONNECTORS_MAPPING | - | count (word), entry size (word), entries: flags (byte: bit 0 output, bit 1 HPD, bit 2 I2C by adapter), ATIF display bit (byte), adapter id (byte), ACPI id (word) |
| 0x09 | GET_DISPLAY_DETECTION_PORTS | - | count, entry size, entries: ATIF display bit (byte), HPD id (byte, 0 to 6), DDC id (byte, 0 to 8) |

Supported-function bits: 0 GET_PX_PARAMETERS, 1 POWER_CONTROL, 2 DISPLAY_MUX_CONTROL, 3 I2C_MUX_CONTROL, 4 switch start, 5 switch end,
7 connector mapping, 8 detection ports.

PX parameter flags: 0 LVDS I2C shared, 1 CRT 1 I2C shared, 2 DVI 1 I2C shared, 3 CRT 1 RGB muxed, 4 TV muxed, 5 DFP muxed, 6 separate
mux for I2C, 7 dynamic PX supported, 8 ACF not supported, 9 fixed PX not supported, 10 dynamic discrete-GPU power-off supported, 11
discrete GPU needs power for its displays, 12 discrete GPU can drive displays, 14 "MS hybrid" (Windows 8 style hybrid graphics).

The driver corrects the firmware's advertised functions from the flags: a separate I2C mux needs both mux controls; any muxed output
needs the display mux; dynamic PX or dynamic power-off imply power control. On an "MS hybrid" system the ATPX power control is used
only when the PCIe bridge above the discrete GPU cannot put it in D3 by itself; otherwise the bridge's own power management turns the
GPU off.

Switching sequence: switch-start notification (target), display mux, I2C mux, switch-end notification. Power-off of the discrete GPU:
POWER_CONTROL 0, then wait 200 ms. Requests to change the integrated GPU's power are ignored.

### 2.4 ATRM

ATRM(offset, length) returns up to 4 KiB of the discrete GPU's video ROM. The driver reserves 256 KiB and reads 4 KiB pieces from
offset 0 upwards until a piece comes back shorter than 4 KiB or 256 KiB have been read; the image must then start with 0x55 0xaa. It is used on PowerXpress laptops whose discrete GPU has no ROM BAR (section 7.2 of the main document).

## 3. HDMI and DisplayPort audio in the radeon driver

Audio exists on DCE2 and later display engines. The per-generation hardware blocks are documented elsewhere: DCE2 and DCE3 in
[R600R700.md](R600R700.md) section 12.3, DCE4 and DCE5 in [EvergreenNorthernIslands.md](EvergreenNorthernIslands.md) section 12.6,
the Azalia endpoint model in [DisplayCore.md](DisplayCore.md) section 12.11, the N and CTS tables in
[DisplayCore.Tables.md](DisplayCore.Tables.md) section 6. This section gives what the radeon driver does on top of them.

### 3.1 Which code drives which chip

| Display engine | Functions used | DP audio |
|---|---|---|
| DCE2 (R600, RV610, RV630, RV670, RS780, RS880) and DCE3.0 (RV620, RV635) | R600 set | no |
| DCE3.2 (RV710, RV730, RV740, RV770) | DCE3.2 set (`dce3_1_afmt.c`) | yes |
| DCE4 and DCE5 (Evergreen, Northern Islands) | DCE4 set | yes |
| DCE6 (Southern Islands, Trinity) and DCE8 (Sea Islands) | DCE6 set (`dce6_afmt.c`) | yes |

Audio pins (endpoints): DCE8.3 (Kabini, Mullins) 3; DCE8.1 (Kaveri) 7; DCE8 (Bonaire, Hawaii) 7; DCE6.4 (Oland) 2; DCE6.1
(Trinity, Richland) 6; DCE6 (Tahiti, Pitcairn, Verde) 6; earlier engines 1. Pin n's endpoint registers are reached through the
index/data pair at 0x5e00/0x5e04 plus pin offset 0x0, 0x18, 0x30, 0x48, 0x60, 0x78 or 0x90 (bytes) for pins 0 to 6.

### 3.2 DCE3.2

The sink's audio capabilities are written to direct registers: AZ_F0_CODEC_PIN0_CONTROL_CHANNEL_SPEAKER at 0x71bc and the 14 audio
descriptor registers at 0x71c8 to 0x71fc.

Audio DTO (clock for the audio sample timer): ratio = pixel clock (kHz) / 24000; with ratio of 8 or more: phase 192000, wall-clock
ratio 3; 4 or more: 96000, 2; 2 or more: 48000, 1; otherwise 24000, 0. The DTO block follows the digital encoder: encoder 0 uses DTO0
(DCCG_AUDIO_DTO0_CNTL 0x0520, PHASE 0x0514, MODULE 0x0518) and DCCG_AUDIO_DTO_SELECT (0x0534) = 0; encoder 1 uses DTO1 (0x0530,
0x0524, 0x0528) and select 1. In the chosen block: CNTL wall-clock ratio field = the ratio above (other bits kept), PHASE = the
phase above, MODULE = the pixel clock in kHz; PHASE / MODULE is then the ratio of the audio reference to the pixel clock. The field
layout of the CNTL register is in [R600R700.md](R600R700.md) section 12.3.

Packet set-up: HDMI0_ACR_PACKET_CONTROL (0x740c on DCE3.2) = ACR source and auto-send, plus the N and CTS values; HDMI0_AUDIO_PACKET_
CONTROL: audio delay enable 1, packets per line 3; AFMT_AUDIO_PACKET_CONTROL (0x7604): audio sample send and the IEC 60958 channel
status update; HDMI0_INFOFRAME_CONTROL0: audio info frame send and continuous; INFOFRAME_CONTROL1: audio info frame line 2. Mute is
the AVMUTE bit of HDMI0_GC.

### 3.3 DCE6 and DCE8

Endpoint registers (index in the 0x5e00 index register, bits 7:0, with WRITE_EN bit 8 for writes; data in 0x5e04; accesses are
serialised by a lock):

| Index | Register | Fields the driver uses |
|---|---|---|
| 0x25 | AUDIO_CHANNEL_SPEAKER | speaker allocation bits 6:0 (default 5 when the sink gives none), HDMI_CONNECTION bit 16, DP_CONNECTION bit 17 |
| 0x28 to 0x35 | AUDIO_DESCRIPTOR0 to 13 | per format: max channels bits 2:0, supported frequencies bits 15:8, byte 2 bits 23:16, supported stereo frequencies bits 31:24 |
| 0x37 | RESPONSE_LIPSYNC | video latency bits 7:0, audio latency bits 15:8 |
| 0x38 | RESPONSE_HBR | - |
| 0x3a to 0x42 | SINK_INFO0 to 8 | - |
| 0x54 | HOT_PLUG_CONTROL | AUDIO_ENABLED bit 31 |
| 0x56 | CONFIGURATION_DEFAULT | port connectivity bits 31:30 (1 = no physical connection) |

Pin choice: the first pin whose connectivity is not 1 and which no other encoder uses. AFMT_AUDIO_SRC_CONTROL (0x713c + the encoder's
AFMT offset) bits 2:0 = the pin id.

Lip-sync: the progressive latency pair of the sink, or the interlaced pair for interlaced modes; 0 and 0 when the sink reports none.

HDMI audio DTO: DCCG_AUDIO_DTO_SOURCE (0x05ac) = CRTC id; DCCG_AUDIO_DTO0_PHASE (0x05b0) = 24000; DCCG_AUDIO_DTO0_MODULE (0x05b4) =
pixel clock (kHz). DisplayPort DTO: DTO_SOURCE = DTO_SEL (0x10) | CRTC id; DTO1 PHASE (0x05c0) = 24000; DTO1 MODULE (0x05c4) = the DP
reference clock. On DCE8 the DTO1 registers move to 0x05b8 (PHASE) and 0x05bc (MODULE) and the clock is scaled by 100 / divider, where the divider
comes from DENTIST_DISPCLK_CNTL (0x0490) bits 30:24 decoded as: 8 to 63 → (d - 8) * 25 + 200; 64 to 95 → (d - 64) * 50 + 1600; 96 to
127 → (d - 96) * 100 + 3200; other values 0.

### 3.4 Mode-set order (all generations)

HDMI with audio: mute; speaker allocation; audio descriptors; latency; DTO; VBI packet; colour depth (deep colour); ACR; audio packet;
select pin; AVI infoframe; unmute. HDMI without audio: colour depth and AVI infoframe only. DisplayPort: speaker allocation;
descriptors; latency; DTO with the DP VCO frequency * 10; audio packet; select pin; AVI infoframe.

### 3.5 ACR (N and CTS)

For the 10 standard pixel clocks the driver uses fixed N/CTS pairs (32 kHz, 44.1 kHz, 48 kHz):

| Pixel clock (kHz) | 32 kHz N / CTS | 44.1 kHz N / CTS | 48 kHz N / CTS |
|---|---|---|---|
| 25175 | 4096 / 25175 | 28224 / 125875 | 6144 / 25175 |
| 25200 | 4096 / 25200 | 6272 / 28000 | 6144 / 25200 |
| 27000 | 4096 / 27000 | 6272 / 30000 | 6144 / 27000 |
| 27027 | 4096 / 27027 | 6272 / 30030 | 6144 / 27027 |
| 54000 | 4096 / 54000 | 6272 / 60000 | 6144 / 54000 |
| 54054 | 4096 / 54054 | 6272 / 60060 | 6144 / 54054 |
| 74176 | 4096 / 74176 | 5733 / 75335 | 6144 / 74176 |
| 74250 | 4096 / 74250 | 6272 / 82500 | 6144 / 74250 |
| 148352 | 4096 / 148352 | 5733 / 150670 | 6144 / 148352 |
| 148500 | 4096 / 148500 | 6272 / 165000 | 6144 / 148500 |

Other clocks: n = 128 * f (f the sample rate in Hz), cts = pixel clock (kHz) * 1000; divide both by their greatest common divisor;
then multiply both by mul = ceil((128 * f / 1000) / n) so that n is at least 128 * f / 1000. The driver warns (but continues) when n
falls outside 128 * f / 1500 to 128 * f / 300.

### 3.6 Enabling

Audio is enabled for an encoder when hot-plug detection finds a sink whose EDID reports audio; the HDMI controller then sees the ELD
of the pin. A pin is released only when no other encoder still uses it. The radeon driver reports ELD changes per pin to the HDA
driver through the audio component interface.

## 4. Backlight

Native backlight control is registered only when the `backlight` option is 1, or by default (-1) on R600 and later chips and, on
kernels built for PowerPC Macs, on every chip. On those Mac kernels the legacy (COMBIOS) path further requires that the platform
reports an `ati` or `mnca` backlight type. When no native device results, the driver falls back to the ACPI video backlight. The Fujitsu Amilo Xi 2550 (device 0x9583, subsystem 1734:1107) is excluded; its backlight is not wired to the GPU.

Legacy chips: [RadeonKmsCore.LegacyDisplay.md](RadeonKmsCore.LegacyDisplay.md) section 5 (LVDS_GEN_CNTL bits 15:8, the polarity
rule). The maximum level is 255.

ATOM chips: only when the firmware info table sets "backlight controlled by GPU" ([AtomBios.md](AtomBios.md) section 12.13). The
level (0 to 255) is kept in BIOS scratch 2 bits 15:8 (BIOS_2_SCRATCH at 0x0018 before R600, 0x172c from R600 on). Level 0 at start-up is
treated as 255.

- LVDS and LVTM encoders (pre-DCE3): level 0 runs LCD1OutputControl with "backlight off"; otherwise "brightness control" and then
  "backlight on".
- UNIPHY and LVTMA encoders (DCE3 and later): the same three actions through the transmitter control table (BL_OFF,
  BL_BRIGHTNESS_CONTROL, BL_ON).
- Apple boards with device 0x6741 use the gmux controller for the backlight, except iMac12,1 and iMac12,2; no radeon backlight device
  is created on them.

## 5. Connector detection

General rules: the hot-plug pin is trusted only from R600 on. On those chips, for a connector with an HPD pin and a probe that is not
forced, the driver reads the pin and returns the cached status when it matches (connected/disconnected) without touching DDC; any
other case (older chips, no HPD pin, a forced probe, or a pin that disagrees with the cached status) runs the full detection below. On
COMBIOS boards with a hard-coded EDID (Combios companion section 12) a VGA or DVI connector that every other test found empty is
reported connected (DVI as digital), and any connector whose DDC read returns nothing uses that EDID.

| Connector | Decision |
|---|---|
| VGA, DVI-A | DDC probe (address 0x50); if it answers, read the EDID. An answer without a readable EDID still means connected. A digital EDID on a DDC line shared with a digital connector means this analogue port is empty. Without a DDC answer, and only on a forced probe: DAC load detection when enabled for the connector. Then the analogue conflict check. |
| DVI-I, DVI-D, HDMI | Use the HPD pin as in the general rule. DDC probe; if it fails on a non-forced probe while the connector is not already connected (HPD went high before the DDC pins made contact), schedule a forced re-probe 1 s later. RS690 and RS740 boards that return all-zero EDIDs are marked "DDC bus floating" and the DDC line is ignored. An analogue EDID on a DVI-I/DVI-D port shared with a VGA port means disconnected; when two digital connectors share one DDC line, HPD alone decides which is connected. DVI-D and HDMI stop here. DVI-I: on a forced probe with no digital sink, load detection on the DAC (primary or TV DAC) of the connector; a broken EDID is treated as digital unless load is found. Audio capability is read here. |
| LVDS, eDP (non-DP-bridged) | Connected when the panel's native mode is at least 320x240, or an EDID is found. On PowerXpress systems with runtime power management the panel of the discrete GPU reports disconnected. |
| DisplayPort, eDP | eDP: check the panel and power it on for the DPCD read. External bridges (TRAVIS DP-to-VGA, NUTMEG DP-to-VGA): DDC over AUX, or load detection. Otherwise: read the sink type; with HPD read the DPCD; without HPD use the DPCD for DP sinks or a plain DDC probe for passive adapters. |
| TV (S-video, composite, component) | Load detection only. |

Analogue conflict: when two connectors share the same encoder and both detect, the one with priority wins and the other is reported
disconnected; without priority, the probing connector reports disconnected.

DAC load detection is a connector property ("load detection"). Default on for VGA, DVI-A, DVI-I and TV connectors, except TV on RS400
and RS480 (false positives).

Polling: connectors without an HPD pin but with a DDC line are polled for connect and disconnect; connectors with HPD rely on HPD
interrupts.

Maximum bits per colour sent to an HDMI or DVI sink: the EDID value, deep colour only on DCE4 and later, at most 12. When the mode's
clock times the deep-colour factor exceeds the sink's maximum TMDS clock: 12 falls to 10 when 30-bit is supported and clock * 5 / 4
fits, else to 8. LVDS and eDP on DCE4.1 and DCE5 use the 6-bit or 8-bit flag of the ATOM LCD info table.

## 6. Mesa radeon winsys (r300, r600 and radeonsi gallium drivers on the radeon kernel driver)

Kernel requirement: radeon DRM 2.50 or later (Linux 4.12).

Queries at start-up (RADEON_INFO request codes are in [RadeonKmsCore.Uapi.md](RadeonKmsCore.Uapi.md)):

| Query | Use |
|---|---|
| DEVICE_ID, GEM_INFO (GART size, VRAM size, CPU-visible VRAM) | device identity and heap sizes; heaps are limited to 4 GiB |
| MAX_SCLK | peak engine clock (kHz, converted to MHz) |
| NUM_GB_PIPES, NUM_Z_PIPES (R300 class, required) | pipe counts |
| NUM_BACKENDS (R600 and later, required) | render backends |
| CLOCK_CRYSTAL_FREQ | timestamp frequency |
| TILING_CONFIG (R600 and later) | Evergreen and later: banks = 4 << bits 7:4, pipe interleave = 256 << bits 11:8; R600/R700: banks = 4 << bits 5:4, interleave = 256 << bits 7:6 (a failed query leaves the value 0, which decodes to 4 banks and 256 bytes; Mesa's fallback for a zero interleave, 512 or 256, can never trigger) |
| NUM_TILE_PIPES | a value of 12 on a Southern Islands chip (only Tahiti reports it) is corrected to 8, the pipe count in its GB_TILE_MODE table |
| BACKEND_MAP, SI_BACKEND_ENABLED_MASK (SI and later) | render backend layout |
| VA_START, IB_VM_MAX_SIZE | virtual memory present; on R600 to Cayman VM is used only when the RADEON_VA environment variable is set |
| VA_UNMAP_WORKING | whether unmapping VAs works |
| MAX_PIPES (default 2), ACTIVE_CU_COUNT, MAX_SE, MAX_SH_PER_SE | shader engine layout |
| ACCEL_WORKING2 | acceleration available; Hawaii needs a value of at least 2 |
| CIK_MACROTILE_MODE_ARRAY (Sea Islands), SI_TILE_MODE_ARRAY (SI and later) | tiling tables |
| RING_WORKING (UVD, VCE), VCE_FW_VERSION | video engines |
| WANT_HYPERZ, WANT_CMASK | exclusive access to HiZ and fast-clear on R300 class |
| GPU_RESET_COUNTER, TIMESTAMP, NUM_BYTES_MOVED, VRAM_USAGE, GTT_USAGE, CURRENT_GPU_TEMP, CURRENT_GPU_SCLK, CURRENT_GPU_MCLK | statistics |
| READ_REG | one register at a time, from the kernel's whitelist (section 17 of the main document) |

Command submission: one CS ioctl with three chunks: IB, RELOCS (the buffer list), FLAGS. FLAGS word 0: KEEP_TILING_FLAGS for graphics
and compute, USE_VM when VM is on, END_OF_FRAME at a frame end. FLAGS word 1: the ring: GFX, COMPUTE, DMA (with USE_VM when VM is on),
UVD or VCE. IB sizes are aligned to 4096 bytes.
