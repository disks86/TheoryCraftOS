# Driver architecture: the contract for driver units

Every document in `docs/Hardware/` gets a complete driver. The work is cut into **units**, one per document, written by many agents at
the same time in the same checkout. This document is the contract between them: where a unit lives, what it may touch, what the shared
layer gives it, what it must implement and test, and how it reaches the kernel build without anyone editing a shared file.

Read all of it before starting a unit. Then read the reference unit (section 11), which follows every rule here.

Contents: 1 Waves and ownership, 2 Layout, 3 The shared layer, 4 Upper interfaces, 5 The manifest, 6 The check and integration scripts,
7 Tests, 8 What "complete" means, 9 Integration requests, 10 The status file, 11 The reference unit, 12 Known limits of the foundation.

## 1. Waves and ownership

| Step | What | Units |
|------|------|-------|
| Foundation | The shared layer (`src/Hardware/Driver/`), the scripts, the manifest mechanism, the reference unit (Rockchip RKNN) | done |
| Wave 1 | Subsystems shared inside a vendor: firmware loaders, display engines, video BIOS, shader instruction sets, memory and submission cores | 25 |
| Wave 2 | Device families, built on the wave 1 units of their vendor | 49 (48 to write: the RKNN reference unit is one of them and is done) |
| Integration | Per vendor: list the units in `Units.list`, apply the integration requests, wire the upper layers, build every image, boot | per vendor |

All units of a wave run in parallel. That only works if nobody edits what somebody else reads, so ownership is strict:

A unit agent **creates and edits only**

- files in its own unit folder (section 2),
- its tests `tests/<Prefix>*Test.cpp`, its fakes and device models `tests/Fake<Prefix>*.hpp`, its test data `tests/data/<Prefix>/`,
- its status file `docs/Hardware/Status/<Vendor>/<Unit>.md`.

A unit agent **never edits**

- `CMakeLists.txt`, anything in `cmake/`, `tests/run_host_tests.sh`, anything in `scripts/`,
- `src/Hardware/Driver/` (the shared layer, `Units.list` included) and any other shared header,
- another unit's folder, tests or status file,
- driver files that were in the tree before the units (`Intel/IntelGtt.*`, `AMD/AtomBios.*`, `Nvkm/*`, ...): include them, do not change them,
- `src/main.cpp`, `src/Arch/`, `src/Kernel/`.

Whatever a unit needs outside its own files is written down as an **integration request** in its status file (section 9) and applied
by the integrator. A unit must compile and pass its tests without its requests being applied.

Shared test helpers (`tests/RegisterModel.hpp`, `tests/DmaArena.hpp`, `tests/KernelStubs.cpp`, ...) are shared files too: read-only.

## 2. Layout

### 2.1 Rules

- One unit per document. The unit folder is named after the document, except shader instruction sets (`GcnIsa`, `EuIsa`, `Ir3`,
  `MaliIsa`; NVIDIA keeps `ShaderIsa`) and the reference unit (`Rknn`). GPU families, display engines and shader ISAs:
  `src/Hardware/GraphicsProcessingUnit/<Vendor>/<Unit>/` (existing vendor spellings `AMD`, `Intel`, `NVIDIA`, `Broadcom`, `Virtio`,
  `VMware`; new `Qualcomm`, `Arm`, `Vivante`, `Imagination`, `Apple`). NPUs: `src/Hardware/NeuralProcessingUnit/<Vendor>/<Unit>/`. Video
  engines: `src/Hardware/VideoCodec/<Vendor>/<Unit>/`.
- Namespace: `hardware::<tag>_<unit>` in lower snake case, where the tag is the vendor's short name (`intel`, `amd`, `nv`,
  `adreno`/`qcom`, `mali`, `vc4`/`vc6`, `viv`, `pvr`, `vmw`) and is dropped where the unit's name is already the product's (`agx`,
  `rknn`, `ethos_u`, `virtio_gpu`). Existing namespaces (`gcn`, `rdna3`, `nv`, `intel_gt`, `intel_display`, `hardware::v3d_shader`,
  `hardware::vpu`) stay as they are and are used, not extended.
- Prefix: every file and every class of a unit starts with the unit's prefix (`AdrenoA6xxDevice.hpp`, `class AdrenoA6xxDevice`). The
  prefixes below were checked against every file name in `src/` and `tests/`: none is the start of an existing name or of another
  prefix. That is why some differ from the document's name (`AmdGfx9` for Vega: `AmdVega*` is the Vega M; `AmdPolaris`, not `AmdVi`:
  AMD-Vi is the IOMMU; `IntelSkl`/`IntelIcl`/`IntelXeLp`: `tests/IntelGen9SetupTest.cpp`, `IntelGen11DriverTest.cpp`,
  `IntelGen12DriverTest.cpp` exist; `AmdDisplay`, not `AmdDc`: `AmdDce11`, `AmdDcn1`; `NvVbios`, `NvEvo`, `NvMemFifo`: `NvBios*`,
  `NvDisplay*`, `NvMemory*`; `Vgpu`: `VirtioGpu*`; `VmwSvga`: `VmwareSvgaGpu`, `SvgaDevice`; `Vc6V3d`: `V3d*`).
- Tests: `tests/<Prefix>*Test.cpp`; fakes and register models `tests/Fake<Prefix>*.hpp`; test data `tests/data/<Prefix>/`. Status file:
  `docs/Hardware/Status/<Vendor>/<Unit>.md` with the document's vendor folder and the unit folder's name
  (`docs/Hardware/Status/Nvidia/GspRm.md`, `docs/Hardware/Status/Rockchip/Rknn.md`).
- "Depends on" names units whose headers the unit includes. A wave 2 unit may include any wave 1 unit of its row. A dependency inside
  the same wave (two wave 1 units, or a family marked "(doc)") is written against the other unit's document while both are in progress:
  "(doc)" means the unit's document describes itself as differences from that sibling, so read the sibling's document, take nothing from
  its folder, and put anything both need into an integration request. In `layout.tsv` these carry the suffix `:doc`.
- "Reuses" names code that is in the tree today, relative to `src/Hardware/GraphicsProcessingUnit/` unless a longer path is given. It
  stays where it is; the unit includes it and adds only what the document has beyond it. Rows marked EXISTING (DRIVER) already have a
  working implementation of part of the document: the unit's first step is a gap list against it (in the status file), not a rewrite;
  changes the existing files need are integration requests.
- Wave 1 (25 units): vendor-shared subsystems. Wave 2 (49 units): device families. `Vivante/GCSeries` is in wave 1 although it is a
  family, because `VipNpu` is built on its command stream, MMU and events.

### 2.2 Units

All 74 unit folders exist (empty until their unit is written). Document links are relative to `docs/Hardware/`.

#### Intel

| Document | Unit folder | Namespace | Prefix | Depends on (units) | Reuses (existing code) | Wave |
|---|---|---|---|---|---|---|
| [Gen3](Intel/Gen3.md) | `src/Hardware/GraphicsProcessingUnit/Intel/Gen3/` | `hardware::intel_gen3` | `IntelGen3` | MemoryAndSubmission, DisplayLegacy | Intel/IntelGpuGenerations, IntelRegisterBank (the fragment program encoding is in this document: no EuIsa) | 2 |
| [Gen4Gen5](Intel/Gen4Gen5.md) | `src/Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/` | `hardware::intel_gen4` | `IntelGen4` | MemoryAndSubmission, DisplayLegacy, ExecutionUnitIsa | Intel/IntelGpuGenerations, IntelRegisterBank, IntelRenderCommands | 2 |
| [Gen6SandyBridge](Intel/Gen6SandyBridge.md) | `src/Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/` | `hardware::intel_gen6` | `IntelGen6` | MemoryAndSubmission, DisplayLegacy, ExecutionUnitIsa | Intel/IntelForcewake, IntelRenderCommands; VideoCodec/Intel/IntelMfxCommands (MFX starts here) | 2 |
| [Gen7IvyBridgeHaswell](Intel/Gen7IvyBridgeHaswell.md) | `src/Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/` | `hardware::intel_gen7` | `IntelGen7` | MemoryAndSubmission, DisplayLegacy, ExecutionUnitIsa, Gen6SandyBridge (doc) | Intel/IntelForcewake, IntelGtt, IntelRenderCommands; VideoCodec/Intel | 2 |
| [Gen8Broadwell](Intel/Gen8Broadwell.md) | `src/Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/` | `hardware::intel_gen8` | `IntelGen8` | MemoryAndSubmission, DisplayLegacy, ExecutionUnitIsa, GuCHuC, Gen7IvyBridgeHaswell (doc) | Intel/IntelExeclist, IntelLrc, IntelGtt (execlists and 48-bit PPGTT exist for Gen9: generalise by including); VideoCodec/Intel | 2 |
| [Gen9Skylake](Intel/Gen9Skylake.md) | `src/Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/` | `hardware::intel_skl` | `IntelSkl` | MemoryAndSubmission, DisplaySkylakeAndLater, ExecutionUnitIsa, GuCHuC | EXISTING DRIVER: Intel/IntelGen9Setup, IntelExeclist, IntelLrc, IntelGtt, IntelForcewake, IntelRenderBatch, IntelRenderCommands, IntelVcsDriver, IntelGpu; Graphics/Graphics3D/IntelGen9 (Gen9GraphicsDevice, IntelRenderStack); VideoCodec/Intel/*. The unit adds what the document has beyond them | 2 |
| [Gen11IceLake](Intel/Gen11IceLake.md) | `src/Hardware/GraphicsProcessingUnit/Intel/Gen11IceLake/` | `hardware::intel_icl` | `IntelIcl` | MemoryAndSubmission, DisplaySkylakeAndLater, ExecutionUnitIsa, GuCHuC, Gen9Skylake (doc) | Intel/IntelGen9Setup (has Gen11 paths: tests/IntelGen11DriverTest), IntelExeclist, IntelLrc; VideoCodec/Intel | 2 |
| [Gen12XeLP](Intel/Gen12XeLP.md) | `src/Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/` | `hardware::intel_xelp` | `IntelXeLp` | MemoryAndSubmission, DisplaySkylakeAndLater, ExecutionUnitIsa, GuCHuC, Gen11IceLake (doc) | Intel/IntelGen9Setup (Gen12 paths: tests/IntelGen12DriverTest), IntelExeclist, IntelLrc; VideoCodec/Intel (AV1/HEVC sessions) | 2 |
| [XeHPG](Intel/XeHPG.md) | `src/Hardware/GraphicsProcessingUnit/Intel/XeHPG/` | `hardware::intel_xehpg` | `IntelXeHpg` | MemoryAndSubmission, DisplaySkylakeAndLater, ExecutionUnitIsa, GuCHuC, Gen12XeLP (doc) | Intel/IntelDg2Display, IntelDg2Registers, IntelSnpsPhy, IntelSecondaryGpu (DG2 display exists), IntelRegisterBank (OffsetRegisterBank for the media tile) | 2 |
| [Xe2Xe3](Intel/Xe2Xe3.md) | `src/Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/` | `hardware::intel_xe2` | `IntelXe2` | MemoryAndSubmission, DisplaySkylakeAndLater, ExecutionUnitIsa, GuCHuC, XeHPG (doc) | Intel/IntelGpuGenerations, IntelRegisterBank | 2 |
| [MemoryAndSubmission](Intel/MemoryAndSubmission.md) | `src/Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/` | `hardware::intel_mem` | `IntelMem` | GuCHuC | Intel/IntelGtt, IntelExeclist, IntelLrc, IntelForcewake, IntelRegisterBank (Gen9 forms exist: the unit covers the other generations and the ring-buffer path) | 1 |
| [GuCHuC](Intel/GuCHuC.md) | `src/Hardware/GraphicsProcessingUnit/Intel/GuCHuC/` | `hardware::intel_uc` | `IntelUc` | MemoryAndSubmission | none in the tree (firmware through hardware::driver firmware source) | 1 |
| [DisplayLegacy](Intel/DisplayLegacy.md) | `src/Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/` | `hardware::intel_display_legacy` | `IntelDisplayLegacy` | - | Intel/IntelDisplay, IntelScanout (Gen9 pipe/plane code); AMD/DpLinkTrain, AMD/Dpcd, AMD/HdmiInfoframe, AMD/I2cEdid (vendor-neutral helpers); Hardware/Monitor/Edid | 1 |
| [DisplaySkylakeAndLater](Intel/DisplaySkylakeAndLater.md) | `src/Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/` | `hardware::intel_display_skl` | `IntelDisplaySkl` | DisplayLegacy | EXISTING: Intel/IntelDisplay, IntelScanout, IntelDg2Display, IntelDg2Registers, IntelSnpsPhy, IntelSecondaryGpu; AMD/DpLinkTrain, AMD/Dpcd, AMD/HdmiInfoframe | 1 |
| [ExecutionUnitIsa](Intel/ExecutionUnitIsa.md) | `src/Hardware/GraphicsProcessingUnit/Intel/EuIsa/` | `hardware::intel_eu` | `IntelEu` | - | Graphics/Graphics3D/IntelGen9 (EuProgram built-in programs only: no TGSI compiler exists for EU); AMD/Gcn/TgsiParse (the parsed IR) | 1 |

#### AMD

| Document | Unit folder | Namespace | Prefix | Depends on (units) | Reuses (existing code) | Wave |
|---|---|---|---|---|---|---|
| [R300](AMD/R300.md) | `src/Hardware/GraphicsProcessingUnit/AMD/R300/` | `hardware::amd_r300` | `AmdR300` | RadeonKmsCore, AtomBios | AMD/AmdGpuGenerations (vertex/fragment program encodings are in this document) | 2 |
| [R600R700](AMD/R600R700.md) | `src/Hardware/GraphicsProcessingUnit/AMD/R600R700/` | `hardware::amd_r600` | `AmdR600` | RadeonKmsCore, AtomBios, VideoCodecs | AMD/AmdGpuGenerations (the R600 shader bytecode is in this document: not GcnIsa) | 2 |
| [EvergreenNorthernIslands](AMD/EvergreenNorthernIslands.md) | `src/Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/` | `hardware::amd_evergreen` | `AmdEvergreen` | RadeonKmsCore, AtomBios, DisplayCore, VideoCodecs, R600R700 (doc) | AMD/AmdGpuGenerations | 2 |
| [RadeonKmsCore](AMD/RadeonKmsCore.md) | `src/Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/` | `hardware::amd_radeon` | `AmdRadeon` | AtomBios, DisplayCore | AMD/AtomBios, AtomConnectors, AtomI2c, AmdAux, AmdDdc, DpLinkTrain, Dpcd | 1 |
| [SouthernSeaIslands](AMD/SouthernSeaIslands.md) | `src/Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/` | `hardware::amd_si` | `AmdSi` | AmdgpuCore, FirmwarePspSmu, AtomBios, DisplayCore, GcnShaderIsa, VideoCodecs, RadeonKmsCore | AMD/Gcn (GcnIsa, GcnPm4, GcnState), AmdSdma3 (packet forms) | 2 |
| [VolcanicIslandsPolaris](AMD/VolcanicIslandsPolaris.md) | `src/Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/` | `hardware::amd_polaris` | `AmdPolaris` | AmdgpuCore, FirmwarePspSmu, AtomBios, DisplayCore, GcnShaderIsa, VideoCodecs | EXISTING DRIVER: AMD/AmdGfx8, AmdGfx8Compute, AmdGfx8Firmware, AmdGmc8, AmdIh3, AmdSdma3, AmdSmu7Ucode, AmdVegaM, AmdVegaDraw, AmdDce11, AmdSecondaryGpu, Gcn/*; Graphics/Graphics3D/Vega; VideoCodec/AMD/AmdUvd6*, AmdVce3* | 2 |
| [Vega](AMD/Vega.md) | `src/Hardware/GraphicsProcessingUnit/AMD/Vega/` | `hardware::amd_gfx9` | `AmdGfx9` | AmdgpuCore, FirmwarePspSmu, AtomBios, DisplayCore, GcnShaderIsa, VideoCodecs | AMD/AmdDce12, AmdDcn1 (Raven display), Gcn/*; VideoCodec/AMD/AmdVcn1*, AmdRavenMemory. (Prefix is AmdGfx9: AmdVega* is taken by the Vega M, a Polaris-class part) | 2 |
| [Navi1x](AMD/Navi1x.md) | `src/Hardware/GraphicsProcessingUnit/AMD/Navi1x/` | `hardware::amd_navi1x` | `AmdNavi1x` | AmdgpuCore, FirmwarePspSmu, AtomBios, DisplayCore, GcnShaderIsa, VideoCodecs | AMD/Gcn/GcnPm4, Soc21/AmdGpuVm, AmdVmHub; VideoCodec/AMD/AmdVcn* | 2 |
| [Navi2x](AMD/Navi2x.md) | `src/Hardware/GraphicsProcessingUnit/AMD/Navi2x/` | `hardware::amd_navi2x` | `AmdNavi2x` | AmdgpuCore, FirmwarePspSmu, AtomBios, DisplayCore, GcnShaderIsa, VideoCodecs, Navi1x (doc) | as Navi1x; VideoCodec/AMD/AmdVcnAv1Decoder | 2 |
| [Navi3x](AMD/Navi3x.md) | `src/Hardware/GraphicsProcessingUnit/AMD/Navi3x/` | `hardware::amd_navi3x` | `AmdNavi3x` | AmdgpuCore, FirmwarePspSmu, AtomBios, DisplayCore, GcnShaderIsa, VideoCodecs, Navi1x (doc) | EXISTING DRIVER (Strix Halo): AMD/Soc21/* (AmdGfx11Device, Rings, Draw, ClearState, Firmware, AmdPsp13, AmdGpuVm, AmdVmHub, AmdImageHeap, AmdCarveOut), AMD/Rdna3/*; Graphics/Graphics3D/Gfx11; VideoCodec/AMD/AmdVcn* | 2 |
| [Navi4x](AMD/Navi4x.md) | `src/Hardware/GraphicsProcessingUnit/AMD/Navi4x/` | `hardware::amd_navi4x` | `AmdNavi4x` | AmdgpuCore, FirmwarePspSmu, AtomBios, DisplayCore, GcnShaderIsa, VideoCodecs, Navi3x (doc) | AMD/Soc21/* (MES rings, PSP 13 as far as they carry over), AMD/Rdna3 | 2 |
| [AmdgpuCore](AMD/AmdgpuCore.md) | `src/Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/` | `hardware::amd_core` | `AmdCore` | FirmwarePspSmu, AtomBios | AMD/AmdGmc8, AmdIh3, AmdSdma3, AmdIrq, AmdAsicReset, Gcn/GcnPm4, Soc21/AmdGpuVm, AmdVmHub, AmdGfx11Rings; VideoCodec/AMD/AmdIpDiscovery | 1 |
| [FirmwarePspSmu](AMD/FirmwarePspSmu.md) | `src/Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/` | `hardware::amd_fw` | `AmdFw` | AmdgpuCore | AMD/AmdGfx8Firmware, AmdSmu7Ucode, Soc21/AmdPsp13, Soc21/AmdGfx11Firmware; VideoCodec/AMD/AmdSmu7, AmdVcnFirmware | 1 |
| [AtomBios](AMD/AtomBios.md) | `src/Hardware/GraphicsProcessingUnit/AMD/AtomBios/` | `hardware::amd_atom` | `AmdAtom` | - | EXISTING: AMD/AtomBios (interpreter), AtomConnectors, AtomI2c, AmdVbios (tests AtomBiosTest, AtomConnectorsTest, AtomI2cTest). The unit adds the missing opcodes, data tables and atomfirmware v2 | 1 |
| [DisplayCore](AMD/DisplayCore.md) | `src/Hardware/GraphicsProcessingUnit/AMD/DisplayCore/` | `hardware::amd_display` | `AmdDisplay` | AtomBios, FirmwarePspSmu | EXISTING: AMD/AmdDce11, AmdDce12, AmdDcn1, AmdModeSet, AmdScanout, AmdAux, AmdDdc, AmdDpSource, DpLinkTrain, Dpcd, HdmiInfoframe, EdidAudio, I2cEdid, AmdPanelPower, AmdMonitor, AmdSecondaryGpu | 1 |
| [VideoCodecs](AMD/VideoCodecs.md) | `src/Hardware/VideoCodec/AMD/VideoCodecs/` | `hardware::amd_video` | `AmdVideo` | AmdgpuCore, FirmwarePspSmu | EXISTING: VideoCodec/AMD/* (UVD 6, VCE 3, VCN 1 to 4 decoders, rings, messages, firmware); VideoCodec/Dxva | 1 |
| [GcnShaderIsa](AMD/GcnShaderIsa.md) | `src/Hardware/GraphicsProcessingUnit/AMD/GcnIsa/` | `hardware::amd_isa` | `AmdIsa` | - | EXISTING: AMD/Gcn/GcnIsa, GcnCompiler, GcnEmu, TgsiParse (GFX8), AMD/Rdna3/Rdna3Isa, Rdna3Compiler, Rdna3Emu (GFX11). The unit adds the other generations behind Common/ShaderBackend.hpp | 1 |

#### Nvidia

| Document | Unit folder | Namespace | Prefix | Depends on (units) | Reuses (existing code) | Wave |
|---|---|---|---|---|---|---|
| [NV30NV40](Nvidia/NV30NV40.md) | `src/Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/` | `hardware::nv_nv30` | `Nv30` | VideoBios, DisplayEvo, MemoryAndFifo | NVIDIA/Nvkm/NvChip, NvRegisters, NvBios (vertex/fragment program encodings are in this document) | 2 |
| [NV50Tesla](Nvidia/NV50Tesla.md) | `src/Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/` | `hardware::nv_nv50` | `Nv50` | VideoBios, DisplayEvo, MemoryAndFifo, ShaderIsa, Falcon | NVIDIA/Nvkm/NvChip, NvFb, NvMmu, NvFifo, NvClk, NvTherm; NVIDIA/NvidiaNative | 2 |
| [NVC0Fermi](Nvidia/NVC0Fermi.md) | `src/Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/` | `hardware::nv_fermi` | `NvFermi` | VideoBios, DisplayEvo, MemoryAndFifo, ShaderIsa, Falcon, NV50Tesla (doc) | NVIDIA/Nvkm/NvChip, NvFb, NvMmu, NvFifo, NvCe, NvClk, NvTherm | 2 |
| [NVE0Kepler](Nvidia/NVE0Kepler.md) | `src/Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/` | `hardware::nv_kepler` | `NvKepler` | VideoBios, DisplayEvo, MemoryAndFifo, ShaderIsa, Falcon, NVC0Fermi (doc) | NVIDIA/Nvkm/NvChip, NvFb, NvMmu, NvFifo, NvCe, NvClk, NvTherm | 2 |
| [MaxwellPascal](Nvidia/MaxwellPascal.md) | `src/Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/` | `hardware::nv_maxwell` | `NvMaxwell` | VideoBios, DisplayEvo, MemoryAndFifo, ShaderIsa, Falcon, NVE0Kepler (doc) | NVIDIA/Nvkm/NvChip, NvFb, NvMmu, NvFifo, NvCe; VideoCodec/NVIDIA | 2 |
| [TuringAndLater](Nvidia/TuringAndLater.md) | `src/Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/` | `hardware::nv_turing` | `NvTuring` | VideoBios, DisplayEvo, MemoryAndFifo, ShaderIsa, GspRm, Falcon | NVIDIA/Nvkm/NvChip (needs_gsp), NvDisplay (Volta/Turing paths), NvMmu; VideoCodec/NVIDIA | 2 |
| [GspRm](Nvidia/GspRm.md) | `src/Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/` | `hardware::nv_gsp` | `NvGsp` | Falcon, VideoBios, MemoryAndFifo | none in the tree (docs/Nvidia.md step 5); NVIDIA/Nvkm/NvRegisters, NvBios | 1 |
| [Falcon](Nvidia/Falcon.md) | `src/Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/` | `hardware::nv_falcon` | `NvFalcon` | VideoBios | none in the tree; NVIDIA/Nvkm/NvRegisters | 1 |
| [VideoBios](Nvidia/VideoBios.md) | `src/Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/` | `hardware::nv_vbios` | `NvVbios` | - | EXISTING: NVIDIA/Nvkm/NvBios, NvBiosTables, NvBiosDp, NvInitScript, NvDevinit, NvPll, NvBoardInitHooks, NvGpio (tests NvBiosTest, NvInitScriptTest, NvPllTest) | 1 |
| [DisplayEvo](Nvidia/DisplayEvo.md) | `src/Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/` | `hardware::nv_evo` | `NvEvo` | VideoBios | EXISTING: NVIDIA/Nvkm/NvDisplay, NvDisplayHw, NvDisplayMode, NvAux, NvI2c, NvI2cEdid, NvPanelPower; NVIDIA/NvidiaSecondaryGpu, NvidiaNative; AMD/DpLinkTrain, Dpcd (tests NvDisplayTest with tests/NvDisplayModel.hpp) | 1 |
| [MemoryAndFifo](Nvidia/MemoryAndFifo.md) | `src/Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/` | `hardware::nv_memfifo` | `NvMemFifo` | - | EXISTING: NVIDIA/Nvkm/NvFb, NvInstmem, NvMmu, NvMemory, NvBar, NvFifo, NvCe; Utility/RangeAllocator | 1 |
| [ShaderIsa](Nvidia/ShaderIsa.md) | `src/Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/` | `hardware::nv_isa` | `NvIsa` | - | none in the tree; AMD/Gcn/TgsiParse (the parsed IR), Common/ShaderBackend.hpp | 1 |
| [Tegra](Nvidia/Tegra.md) | `src/Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/` | `hardware::nv_tegra` | `NvTegra` | MemoryAndFifo, ShaderIsa, Falcon, NVE0Kepler (doc), MaxwellPascal (doc) | NVIDIA/Nvkm/NvChip (tegra flag); hardware::driver platform device and resource control (host1x is a platform device) | 2 |

#### Qualcomm

| Document | Unit folder | Namespace | Prefix | Depends on (units) | Reuses (existing code) | Wave |
|---|---|---|---|---|---|---|
| [AdrenoA2xx](Qualcomm/AdrenoA2xx.md) | `src/Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx/` | `hardware::adreno_a2xx` | `AdrenoA2xx` | AdrenoCommandStream | none (the ir2 instruction set is in this document) | 2 |
| [AdrenoA3xx](Qualcomm/AdrenoA3xx.md) | `src/Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA3xx/` | `hardware::adreno_a3xx` | `AdrenoA3xx` | AdrenoCommandStream, Ir3ShaderIsa | none | 2 |
| [AdrenoA4xx](Qualcomm/AdrenoA4xx.md) | `src/Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA4xx/` | `hardware::adreno_a4xx` | `AdrenoA4xx` | AdrenoCommandStream, Ir3ShaderIsa, AdrenoA3xx (doc) | none | 2 |
| [AdrenoA5xx](Qualcomm/AdrenoA5xx.md) | `src/Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/` | `hardware::adreno_a5xx` | `AdrenoA5xx` | AdrenoCommandStream, Ir3ShaderIsa, AdrenoA4xx (doc) | none (GPMU and zap shader are in this document) | 2 |
| [AdrenoA6xx](Qualcomm/AdrenoA6xx.md) | `src/Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/` | `hardware::adreno_a6xx` | `AdrenoA6xx` | AdrenoCommandStream, Ir3ShaderIsa, AdrenoGmu | none | 2 |
| [AdrenoA7xx](Qualcomm/AdrenoA7xx.md) | `src/Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/` | `hardware::adreno_a7xx` | `AdrenoA7xx` | AdrenoCommandStream, Ir3ShaderIsa, AdrenoGmu, AdrenoA6xx (doc) | none | 2 |
| [AdrenoA8xx](Qualcomm/AdrenoA8xx.md) | `src/Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/` | `hardware::adreno_a8xx` | `AdrenoA8xx` | AdrenoCommandStream, Ir3ShaderIsa, AdrenoGmu, AdrenoA7xx (doc), AdrenoA6xx (doc) | none | 2 |
| [AdrenoGmu](Qualcomm/AdrenoGmu.md) | `src/Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/` | `hardware::adreno_gmu` | `AdrenoGmu` | AdrenoCommandStream | none | 1 |
| [AdrenoCommandStream](Qualcomm/AdrenoCommandStream.md) | `src/Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/` | `hardware::adreno_cs` | `AdrenoCs` | - | none; Utility/RangeAllocator, hardware::driver page-table builder (per-process tables) | 1 |
| [Ir3ShaderIsa](Qualcomm/Ir3ShaderIsa.md) | `src/Hardware/GraphicsProcessingUnit/Qualcomm/Ir3/` | `hardware::adreno_ir3` | `AdrenoIr3` | - | AMD/Gcn/TgsiParse (the parsed IR), Common/ShaderBackend.hpp | 1 |
| [DisplayMdpDpu](Qualcomm/DisplayMdpDpu.md) | `src/Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/` | `hardware::qcom_display` | `QcomDisplay` | - | AMD/DpLinkTrain, Dpcd, HdmiInfoframe; Hardware/Monitor/Edid | 1 |
| [CloudAi100](Qualcomm/CloudAi100.md) | `src/Hardware/NeuralProcessingUnit/Qualcomm/CloudAi100/` | `hardware::qcom_aic` | `QcomAic` | - | none (PCI device; MHI is in this document) | 2 |

#### Arm

| Document | Unit folder | Namespace | Prefix | Depends on (units) | Reuses (existing code) | Wave |
|---|---|---|---|---|---|---|
| [MaliUtgard](Arm/MaliUtgard.md) | `src/Hardware/GraphicsProcessingUnit/Arm/MaliUtgard/` | `hardware::mali_utgard` | `MaliUtgard` | - | none (the GP and PP instruction sets are in this document) | 2 |
| [MaliMidgard](Arm/MaliMidgard.md) | `src/Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/` | `hardware::mali_midgard` | `MaliMidgard` | MaliShaderIsa | none | 2 |
| [MaliBifrost](Arm/MaliBifrost.md) | `src/Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/` | `hardware::mali_bifrost` | `MaliBifrost` | MaliShaderIsa, MaliMidgard (doc) | none | 2 |
| [MaliValhallJm](Arm/MaliValhallJm.md) | `src/Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/` | `hardware::mali_valhall_jm` | `MaliValhallJm` | MaliShaderIsa, MaliBifrost (doc) | none | 2 |
| [MaliValhallCsf](Arm/MaliValhallCsf.md) | `src/Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/` | `hardware::mali_csf` | `MaliCsf` | MaliShaderIsa, MaliValhallJm (doc) | none | 2 |
| [MaliShaderIsa](Arm/MaliShaderIsa.md) | `src/Hardware/GraphicsProcessingUnit/Arm/MaliIsa/` | `hardware::mali_isa` | `MaliIsa` | - | AMD/Gcn/TgsiParse (the parsed IR), Common/ShaderBackend.hpp | 1 |
| [EthosU](Arm/EthosU.md) | `src/Hardware/NeuralProcessingUnit/Arm/EthosU/` | `hardware::ethos_u` | `EthosU` | - | NeuralProcessingUnit/INeuralProcessingUnit (quantized convolution), the Rknn unit as the model | 2 |

#### Broadcom

| Document | Unit folder | Namespace | Prefix | Depends on (units) | Reuses (existing code) | Wave |
|---|---|---|---|---|---|---|
| [VideoCoreIV](Broadcom/VideoCoreIV.md) | `src/Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreIV/` | `hardware::vc4_v3d` | `Vc4V3d` | Vc4Display | Hardware/Platform/RaspberryPi (VcMailbox, VideoCoreFirmware, RaspberryPiBoard); Broadcom/RaspberryPiGpu. The VC4 QPU set differs from V3dQpu (V3D 4.x) | 2 |
| [VideoCoreVIandVII](Broadcom/VideoCoreVIandVII.md) | `src/Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreVIandVII/` | `hardware::vc6_v3d` | `Vc6V3d` | Vc4Display | EXISTING DRIVER (V3D 4.2): Broadcom/V3dGpu, V3dRegisters, V3dPageTable, V3dControlList, V3dFrame, V3dDraw, V3dRenderer, V3dQpu, V3dShaders, V3dTgsiCompiler, V3dGpuMemory, V3dSelfTest; Graphics/Graphics3D/V3d; Hardware/Platform/RaspberryPi. The unit adds 3.3, 4.1, 7.1, TFU, CSD and the full TGSI coverage | 2 |
| [Vc4Display](Broadcom/Vc4Display.md) | `src/Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/` | `hardware::vc4_display` | `Vc4Display` | - | Broadcom/RaspberryPiGpu; Hardware/Platform/RaspberryPi; AMD/HdmiInfoframe; Hardware/Monitor/Edid | 1 |

#### Vivante

| Document | Unit folder | Namespace | Prefix | Depends on (units) | Reuses (existing code) | Wave |
|---|---|---|---|---|---|---|
| [GCSeries](Vivante/GCSeries.md) | `src/Hardware/GraphicsProcessingUnit/Vivante/GCSeries/` | `hardware::viv_gc` | `VivGc` | - | none. Wave 1 although a device family: VipNpu is built on its command stream, MMU and events | 1 |
| [VipNpu](Vivante/VipNpu.md) | `src/Hardware/NeuralProcessingUnit/Vivante/VipNpu/` | `hardware::viv_vip` | `VivVip` | GCSeries | NeuralProcessingUnit/INeuralProcessingUnit (quantized convolution), the Rknn unit as the model | 2 |

#### Imagination

| Document | Unit folder | Namespace | Prefix | Depends on (units) | Reuses (existing code) | Wave |
|---|---|---|---|---|---|---|
| [PowerVrRogue](Imagination/PowerVrRogue.md) | `src/Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/` | `hardware::pvr_rogue` | `PvrRogue` | - | none (firmware, MMU and the shader set are all in this document) | 2 |

#### Apple

| Document | Unit folder | Namespace | Prefix | Depends on (units) | Reuses (existing code) | Wave |
|---|---|---|---|---|---|---|
| [Agx](Apple/Agx.md) | `src/Hardware/GraphicsProcessingUnit/Apple/Agx/` | `hardware::agx` | `Agx` | - | none (the shader set is in this document; display is the firmware framebuffer) | 2 |

#### Virtual

| Document | Unit folder | Namespace | Prefix | Depends on (units) | Reuses (existing code) | Wave |
|---|---|---|---|---|---|---|
| [VirtioGpu](Virtual/VirtioGpu.md) | `src/Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/` | `hardware::virtio_gpu` | `Vgpu` | - | EXISTING DRIVER: Virtio/VirtioGpu, VirtioGpuProtocol; Hardware/Bus/Virtio; Graphics/VirtGpu; Graphics/Graphics3D/Virgl, Venus. The unit adds what the document has beyond them (blob, context init, capsets, cross-domain, native context) | 2 |

#### VMware

| Document | Unit folder | Namespace | Prefix | Depends on (units) | Reuses (existing code) | Wave |
|---|---|---|---|---|---|---|
| [Svga](VMware/Svga.md) | `src/Hardware/GraphicsProcessingUnit/VMware/Svga/` | `hardware::vmw_svga` | `VmwSvga` | - | EXISTING DRIVER: VMware/VmwareSvgaGpu; Graphics/Graphics3D/Svga/SvgaDevice. The unit adds guest-backed objects, DX commands, MOBs/OTables, screen targets | 2 |

#### Rockchip

| Document | Unit folder | Namespace | Prefix | Depends on (units) | Reuses (existing code) | Wave |
|---|---|---|---|---|---|---|
| [RknnNpu](Rockchip/RknnNpu.md) | `src/Hardware/NeuralProcessingUnit/Rockchip/Rknn/` | `hardware::rknn` | `Rknn` | - | REFERENCE UNIT, DONE (section 11). NeuralProcessingUnit/INeuralProcessingUnit; hardware::driver (platform device, resource control, register space) | 2 |

## 3. The shared layer

Everything here is in `src/Hardware/Driver/`, namespace `hardware::driver`, built into every kernel image, and covered by host tests
(`DriverFdtTest`, `DriverPlatformBusTest`, `DriverAcpiPlatformBusTest`, `DriverRegisterTest`, `DriverMemoryTest`, `DriverRegistryTest`,
`DriverDeferredPumpTest`, `GpuShaderBackendTest`). A unit includes these headers and never edits them. Where the tree already had what a
driver needs, this section names the existing class instead of a new one.

A unit takes every service through an interface handed to it (`DriverServices`, section 3.14), never through a global, so that a host
test can put a fake in its place.

### 3.1 Registers: `RegisterSpace.hpp`, `KernelTimeSource.hpp`

`IRegisterSpace` is what every unit is written against: `read(offset, bytes)` / `write(offset, bytes, value)` / `length()`, with the
helpers `read8..read64`, `write8..write64`, `read64_split` / `write64_split` (two 32-bit halves, low first), `update8..update64`
(masked read-modify-write, returns the old value), `set_bits32`, `clear_bits32`, `write_masked16` (Rockchip-style write-mask
registers), and the poll loops `poll32`, `poll64` and the static `poll(time, timeout_us, interval_us, ready)`.

| Class | Use |
|-------|-----|
| `MmioRegisterSpace` | Over a mapped `hardware::MmioRegion` (from `IRegisterMapper::map_registers`). An access outside the window stops the OS. |
| `RegisterWindow` | A part of another space at a fixed offset (one block of a device, a second instance of an IP). |
| `IndexedRegisters` | An index/data register pair (`read(index)`, `write(index, value)`, `update(index, mask, value)`). |
| `RegisterField` | `{shift, bits}` with `mask()`, `place(value)`, `take(reg)`, for tables of field constants. |
| `ITimeSource` | `now_us()` and `delay_us(us)`. The kernel's is `KernelTimeSource` (spins below 50 us or before the scheduler runs, sleeps otherwise); tests use `tests/FakeDriverTime.hpp`. |

Rules:

- Offsets are bytes from the start of the space; accesses are naturally aligned and have exactly the width asked for.
- A space is not synchronized. A read-modify-write or an index/data pair is serialized by its owner.
- Every wait and every timeout goes through the `ITimeSource` the unit was given. Never call `hardware::delay_us` or read a clock
  directly: the test could not make the timeout happen.
- `poll32` reads at once, then every `interval_us` until `timeout_us` has passed, then once more. A timeout returns false; handle it.
- `delay_us` may sleep: never under a spin lock or in an interrupt routine.

```cpp
#include "Hardware/Driver/RegisterSpace.hpp"
using namespace hardware::driver;

inline constexpr uint32_t kControl = 0x00, kStatus = 0x04;
inline constexpr RegisterField kControlMode{4, 3};

[[nodiscard]] bool start_engine(IRegisterSpace& registers, ITimeSource& time) {
  registers.update32(kControl, kControlMode.mask(), kControlMode.place(5));
  registers.set_bits32(kControl, 1u << 0);
  uint32_t last = 0;
  if (!registers.poll32(kStatus, 1u << 0, 1u << 0, time, 10'000, 100, &last)) [[unlikely]] return false;   // 10 ms, every 100 us
  return true;
}
```

In the kernel the space is built from the device's range with the register mapper the unit was lent:

```cpp
hardware::MmioRegion region;
if (!services.registers->map_registers(range->base, range->bytes, &region)) [[unlikely]] return false;
pc_ = driver::MmioRegisterSpace(region);          // keep the space as a member; hand IRegisterSpace& to the logic
```

### 3.2 Existing register styles: `RegisterAdapters.hpp`

The tree had four register styles before the units: `MmioRegion` used directly, `intel_gt::IRegisterBank`, `nv::INvRegisters` and
`INpuRegisters`. Their users were **not changed**. A unit that reuses existing vendor code bridges in whichever direction it needs:

| Have | Need | Adapter |
|------|------|---------|
| `IRegisterSpace&` | `intel_gt::IRegisterBank` | `IntelRegisterBankOver(space)` |
| `IRegisterSpace&` | `nv::INvRegisters` | `NvRegistersOver(space, ITimeSource*)` |
| `IRegisterSpace&` | `INpuRegisters` | `NpuRegistersOver(space)` |
| `intel_gt::IRegisterBank&` | `IRegisterSpace` | `RegisterSpaceOverIntelBank(bank, length)` |
| `nv::INvRegisters&` | `IRegisterSpace` | `RegisterSpaceOverNv(registers, length)` |
| `INpuRegisters&` | `IRegisterSpace` | `RegisterSpaceOverNpu(registers, length)` |

The reverse adapters do 32-bit accesses only (other widths read all-ones and are dropped). The point: one `tests/RegisterModel.hpp`
serves the new code and the reused code in the same test.

```cpp
#include "Hardware/Driver/RegisterAdapters.hpp"
driver::IntelRegisterBankOver bank(space);        // `space` is the unit's IRegisterSpace (a RegisterModel in a test)
existing_intel_code(bank);                        // anything that takes an intel_gt::IRegisterBank&
```

### 3.3 Platform devices: `PlatformDevice.hpp`, `Fdt.hpp`, `FdtPlatformBus.hpp`, `AcpiPlatformBus.hpp`

A device that is not on PCI is described to the unit as a `PlatformDevice`: fixed-size, copied out of the firmware's tables once.

| Field | Meaning |
|-------|---------|
| `name` | Node name with unit address (`npu@fdab0000`), or the ACPI path |
| `compatible[]`, `compatible_count`, `is_compatible(text)` | Devicetree `compatible`, most specific first |
| `hid`, `uid` | ACPI `_HID` and `_UID` |
| `compatible_index` | Position among all nodes with the same first compatible, in tree order (the RKNN core number) |
| `enabled` | `status = "okay"`; a disabled device is listed and must not be touched (the host skips it) |
| `ranges[]`, `range(name)` | Register windows: CPU physical base and size, named by `reg-names` |
| `interrupts[]`, `interrupt(name)` | Interrupt number as the controller numbers it (GIC INTID on ARM), trigger and polarity |
| `references[]`, `reference(kind, name)` | Clocks, resets, power domains, IOMMUs, supplies, interconnects, PHYs: provider phandle and cells |

`IPlatformBus` lists them: `device_count()`, `device(i)`, `by_phandle(phandle)`, `property(device, name, &bytes)` (raw property as the
firmware stores it), `find_compatible(text, nth)`, `find_hid(text, nth)`. A unit normally never searches the bus: the host matches its
description and hands it the device (section 3.14). It uses `services.platform` only to look at a node its device refers to.

Where the bus comes from:

- `FdtPlatformBus` (AArch64 and RISC-V images): built from the devicetree UEFI publishes (`uefi_device_tree(system_table)`), read with
  `FdtReader` (`Fdt.hpp`: bounds-checked, validates the whole blob once in `open()`). Limits: an interrupt behind an `interrupt-map`
  nexus and a PCI three-cell address are not decoded; such items are left out and counted in `truncated()`.
- `AcpiPlatformBus` (x86-64 image): one device per ACPI `Device` object with a `_HID`. `compatible[]` holds the `_HID`, then every
  `_CID`. Ranges and interrupts come from `_CRS`, without names. There are **no references** (clocks and power are the firmware's
  business on ACPI), `by_phandle()` finds nothing, and `property()` is always false: `_DSD` is not read.
- `tests/FakePlatformBus.hpp` in tests, or a real blob made with `tests/FdtBuilder.hpp` (`tests/FdtRk3588Npu.hpp` is an example).

```cpp
const driver::PlatformDevice& device = *context.platform_device;
const driver::PlatformRange* pc = device.range("pc");
const driver::PlatformReference* iommu = device.reference(driver::PlatformReferenceKind::Iommu, "");
if (!pc || device.interrupt_count == 0 || !iommu) [[unlikely]] return nullptr;      // not a node this unit can drive
const driver::PlatformDevice* mmu = context.services.platform->by_phandle(iommu->provider);
const uint32_t line = device.interrupts[0].number;
```

### 3.4 Clocks, resets, supplies, power domains: `ResourceControl.hpp`

`IResourceControl` switches what a SoC device needs before its registers answer. Every call takes the device and the resource's name
**as the firmware's binding names it** (`"aclk"`, `"srst_a"`, the empty name for a device's only power domain):
`clock_enable` / `clock_disable` / `clock_set_rate` / `clock_rate`, `reset_assert` / `reset_release`, `supply_enable` /
`supply_disable` / `supply_set_voltage`, `power_on` / `power_off`, `set_bandwidth`, `set_operating_point`. All but `clock_rate` return
a `ResourceStatus` (`Ok`, `NotFound`, `Timeout`, `Unsupported`, `Failed`; `resource_status_name()`), are `[[nodiscard]]`, may sleep,
and count: a shared resource stays on until its last user disables it.

Who implements it:

- A **Support** unit for the SoC's clock/power controllers (`DriverKind::Support`): the host starts Support units first and lends the
  last one's `resource_control()` to every unit started after it as `services.resources`.
- Or the unit itself, when no platform unit exists: the RKNN unit carries `Rk3588NpuPower` (CRU gates and resets, PMU power-domain
  sequence, QoS save/restore, SIP call) and uses it when `services.resources` is null.
- `tests/FakeResourceControl.hpp` in tests: records `clock_enable npu@fdab0000 aclk` lines in an `EventLog`, can fail any call.

A resource the OS cannot switch answers `Unsupported`, and the unit decides what that means. Example: the RK3588 `npu` clock belongs
to the firmware (SCMI, for which this OS has no transport), so `Rk3588NpuPower` answers `Unsupported` and the RKNN unit treats that
one clock as "left as the firmware set it", saying so in its status. Never treat `Unsupported` as success silently.

```cpp
[[nodiscard]] driver::ResourceStatus power_up(driver::IResourceControl& resources, const driver::PlatformDevice& device) {
  driver::ResourceStatus status = resources.power_on(device, "");
  if (status != driver::ResourceStatus::Ok) [[unlikely]] return status;
  status = resources.clock_enable(device, "aclk");
  if (status != driver::ResourceStatus::Ok) [[unlikely]] {
    (void)resources.power_off(device, "");            // undo in reverse order: enables are counted
    return status;
  }
  return resources.reset_release(device, "srst_a");
}
```

### 3.5 Firmware images: `FirmwareSource.hpp`

`IFirmwareSource::read(name, ByteBuffer& out)` gives a whole image by the relative name **linux-firmware uses**
(`"amdgpu/navi10_smc.bin"`, `"qcom/a660_sqe.fw"`); `read_first(names, out, &used)` tries a list, newest name first. The kernel's is
`SystemFirmwareSource` (the existing Wi-Fi `FileSystemFirmwareSource` behind this interface: name validation, the system volume's
firmware folder then the boot volume's, a 16 MiB limit); tests use `MemoryFirmwareSource`. Units never open files themselves.

- `services.firmware` is null on images without a file system (AArch64, RISC-V today), and on x86-64 it has no files until the file
  system is mounted (section 12). A unit that needs an image and cannot get it fails `start()` with the image's name in `status()`.
- An image is untrusted input. Parse it with `ByteReader` (`src/Utility/ByteStream.hpp`) and `firmware_slice(image, offset, bytes,
  &out)` (false when the part does not lie inside, with no wrap-around). Every parser needs truncation and bit-flip tests (section 7).

```cpp
static constexpr StringView kNames[] = {"vendor/chip_v2.bin", "vendor/chip.bin"};
ByteBuffer image(allocator);
if (!firmware || !firmware->read_first(kNames, image)) return Status::NoFirmware;        // ordinary on a machine without it
ByteReader header(image.view());
const uint32_t magic = header.le32(), code_offset = header.le32(), code_bytes = header.le32();
if (!header.ok() || magic != kMagic) [[unlikely]] return Status::BadImage;               // ok() is false once a read ran past the end
ConstByteView code;
if (!driver::firmware_slice(image.view(), code_offset, code_bytes, &code)) [[unlikely]] return Status::BadImage;
```

### 3.6 Calls into platform firmware: `FirmwareCall.hpp`

`IFirmwareCall`: `available()` and `call(function, a1, a2, a3, a4 = 0)` (Arm SMCCC fast call: function id in w0, result x0). The
kernel's is `SmcccFirmwareCall`, whose conduit (`smc` or `hvc`) is read from the devicetree's `/psci` `method`; on other architectures
`available()` is false. A unit gets it as `services.firmware_call` (null where there is none) and must work without it where the
hardware document says the call is optional. Tests use `tests/FakeFirmwareCall.hpp`.

```cpp
if (firmware_call && firmware_call->available()) (void)firmware_call->call(0x82000003, 0xFF, 0x14C, power_bit, 1);
```

### 3.7 DMA memory: `DmaMemory.hpp`

Memory a device reads or writes by itself comes only from `IAllocator::allocate_dma` (below 4 GiB) or `allocate_device` (anywhere a
device may reach). RAM is mapped 1:1, so the pointer's value is the bus address. `DmaBuffer` owns one zeroed block:
`allocate(allocator, bytes, alignment = 4096, DmaZone::Anywhere | DmaZone::Below4G)`, `view()`, `size()`, `bus()`, `clean()`,
`invalidate()`, `release()`; movable, freed by its destructor.

- `clean()` (or `dma_clean(view)`) after the CPU wrote what the device will read; `invalidate()` before the CPU reads what the device
  wrote. Needed for every device that does not see the CPU's caches (all SoC devices). Implemented for x86-64, AArch64 and RISC-V
  (Zicbom, when the platform set `g_riscv_cache_block_bytes`); a no-op on LoongArch.
- `dma_bus_address(pointer)` and `dma_pointer(address)` are the only two places a pointer becomes an address and back. Do not write
  that cast in a unit.
- Never give a device an address from `allocate()`.
- Tests allocate from `tests/DmaArena.hpp`, whose device memory lies below 4 GiB and is poisoned while free.

```cpp
driver::DmaBuffer commands;
if (!commands.allocate(allocator, bytes, 4096, driver::DmaZone::Below4G)) [[unlikely]] return Status::OutOfMemory;
commands.view().first(list_bytes.size()).copy_from(list_bytes);
commands.clean();                                             // the CPU wrote, the device will read
registers.write32(kListAddress, static_cast<uint32_t>(commands.bus()));
// ... the device runs ...
results.invalidate();                                         // the device wrote, the CPU will read
```

### 3.8 GPU virtual address ranges: `src/Utility/RangeAllocator.hpp` (existing)

`RangeAllocator<Capacity>` is already the VRAM and GPU-VA allocator of the NVIDIA and virtio-gpu drivers; use it, do not write another.
First fit, fixed record count, not locked: `reset(start, bytes)`, `reserve(start, bytes)`, `allocate(bytes, alignment)` returning
`Optional<uint64_t>`, `release(start, &bytes)`. All are `[[nodiscard]]`.

```cpp
RangeAllocator<1024> space;
if (!space.reset(0x1000, 0xFFFFE000)) [[unlikely]] return false;      // never hand out address 0
const Optional<uint64_t> address = space.allocate(buffer.size(), 4096);
if (!address.has_value()) return false;                               // full: an ordinary outcome
const uint64_t gpu_address = address.value();
```

### 3.9 Device page tables: `PageTableBuilder.hpp`

`PageTableBuilder` builds the tables of a device's own MMU, whatever their shape. The unit gives a `PageTableShape` (`levels`,
`index_bits[]` root first, `page_shift`, `entry_bytes` 4 or 8, `big_endian`) and an `IPageTableFormat` (pure functions:
`table_entry`, `leaf_entry`, `present`, `is_block`, `table_address`, `leaf_address`, optional `empty_entry`, and the callback
`entries_written(bytes, fresh)`). The builder allocates tables as device memory, and offers `initialize(shape, below_4g)`, `root()`,
`map(address, physical, bytes, flags, leaf_level)` returning `Result` (`Done`, `OutOfMemory`, `BadRange`, `AlreadyMapped`,
`NotReady`), `unmap(address, bytes)`, `translate(address)`, `entry_for(address, &entry, &level)`, `table_count()`, `shutdown()`.

- `entries_written` is where the unit cleans the entries to memory (`dma_clean`) if the device's walker does not see CPU caches. TLB
  flushes are the unit's job after `map`/`unmap` returns (the builder does not know the device's flush register).
- A failed `map` changes nothing: `AlreadyMapped` is checked first, and `OutOfMemory` takes the partial mapping out again.
- `unmap` that would cut a block fails and changes nothing. Emptied tables are kept until `shutdown()`.
- Not synchronized; `map` allocates, so not under a spin lock or in an interrupt routine.
- `map` checks the range page by page before changing anything. Mapping a huge range with small pages (most of a 64-bit space with
  4 KiB pages) takes very long: map blocks (`leaf_level`) or map on demand.
- CPU-side IOMMU tables are not built with this: they stay with `Hardware/Iommu/IommuPageTable`.

```cpp
struct MyFormat final : driver::IPageTableFormat {            // two levels of 32-bit entries, valid bit 0
  uint64_t table_entry(uint64_t table, uint32_t) const override { return table | 1; }
  uint64_t leaf_entry(uint64_t physical, uint64_t flags, uint32_t) const override { return physical | flags | 1; }
  bool present(uint64_t entry, uint32_t) const override { return (entry & 1) != 0; }
  bool is_block(uint64_t, uint32_t) const override { return false; }
  uint64_t table_address(uint64_t entry, uint32_t) const override { return entry & ~uint64_t{0xFFF}; }
  uint64_t leaf_address(uint64_t entry, uint32_t) const override { return entry & ~uint64_t{0xFFF}; }
  void entries_written(ConstByteView entries, bool) const override { driver::dma_clean(entries); }
};
driver::PageTableShape shape;
shape.levels = 2; shape.index_bits[0] = 10; shape.index_bits[1] = 10; shape.page_shift = 12; shape.entry_bytes = 4;
driver::PageTableBuilder tables(allocator, format);
if (!tables.initialize(shape, true)) [[unlikely]] return false;
if (tables.map(iova, buffer.bus(), buffer.size(), kReadWrite) != driver::PageTableBuilder::Result::Done) [[unlikely]] return false;
```

`RknnIommu.hpp` (`RknnPageFormat`, `RknnAddressSpace`) is the worked example, with the IOVA allocator and the zap calls around it.

### 3.10 The CPU-side IOMMU

For PCI devices the kernel already confines DMA (`docs/Iommu.md`): a device reaches only memory from `allocate_dma` /
`allocate_device`. A driver that did not take its PCI function with `detach_firmware_drivers()` calls
`hardware::claim_device_dma(PciAddress)` (`src/Hardware/Iommu/DmaOwnership.hpp`) before it gives the device its first address, and
`release_device_dma(PciAddress)` when it lets go. A unit does not program VT-d, AMD-Vi, the SMMU or the RISC-V IOMMU.

A SoC device with **its own** IOMMU in front of it (Rockchip, the GPU MMUs) drives that IOMMU inside the unit, with
`PageTableBuilder` for the tables: `RknnIommu` is the example (enable/disable sequences, zap, fault handling on the shared line).

### 3.11 Interrupts: `InterruptLines.hpp`, `KernelInterruptLines.hpp`

`IInterruptLines` (from `services.interrupts`): `attach(number, level, active_high, routine, context, name)`, `detach(number, routine,
context)`, `allocate_message_line()`. The routine is `bool (*)(void* context)` and answers whether the interrupt was its device's.

Rules for the fast routine (it runs in interrupt context, on any core, possibly in the middle of the unit's own register sequence):

- Only read and write the device's registers and touch atomics. No allocation, no sleeping, no `kernel::Mutex`, no `ITimeSource::delay_us`.
- Read the status first and return false if it is not this device's: lines are shared (the RK3588 NPU core and its IOMMU use one),
  and every routine on a line is called.
- Mask or acknowledge the cause, then hand the rest to a thread with `DeferredWork::signal()`.
- `detach` returns only when no core is still inside the routine; never call it from the routine.

`DeferredWork` is the thread half: `start(name, routine, context)` (false: no thread could be started; the routine then runs only
from `pump()`), `signal()` (from any context; signals while the routine runs fold into one more run), `pump()`, `stop()`. A unit must
work in both modes: call `pump()` from its wait loops, so that it also runs before the scheduler does and in single-threaded tests.
A binary that uses `DeferredWork` links `src/Kernel/Sync.cpp` (with `tests/KernelStubs.cpp`) or `tests/HostThreads.cpp`.

What each architecture delivers (`KernelInterruptLines`):

| Image | Line number | Notes |
|-------|-------------|-------|
| AArch64 | GIC INTID (`PlatformInterrupt::number`) | Trigger and polarity are left as the firmware configured them. No message lines (no ITS driver). |
| x86-64 | Index into the 32 vectors from `kernel::kVectorDriverUnitFirst` (0xC0) | Only message-signalled interrupts: `allocate_message_line()` gives `{number, vector}`; the unit programs `vector` into its device with `PciMsi` / `PciMsix`, then `attach(number, ...)`. No unit needs a vector constant of its own. |
| RISC-V, LoongArch | none | `attach()` answers false: no external interrupt controller is driven yet. |

`attach()` returning false is an ordinary outcome: **every unit must be able to poll** (call its own fast routine from its wait loop).
Tests use `tests/FakeInterruptLines.hpp` (`raise(number)`, `refuse_attach`, `message_lines_left`).

```cpp
static bool on_interrupt(void* context) {                    // fast routine
  Core* core = static_cast<Core*>(context);
  const uint32_t status = core->registers().read32(kInterruptRawStatus);
  if ((status & kDone) == 0) return false;                   // not ours (the IOMMU shares the line)
  core->registers().write32(kInterruptMask, 0);
  core->work().signal();
  return true;
}
// start():
irq_attached_ = interrupts && interrupts->attach(line, true, true, &on_interrupt, this, "rknn");
(void)work_.start("rknn", &Core::on_work, this);             // false: pumped from wait loops
// wait loop: if (!irq_attached_) (void)on_interrupt(this);  (void)work_.pump();  time.delay_us(100);
```

### 3.12 Fences: `Fence.hpp`

`FenceTimeline` is "job n has finished": `create()` gives the next number (never 0), the completion path calls
`signal(fence, failed = false)` in order, any number of threads call `wait(fence, timeout_us)` and get `FenceStatus::Done`, `Failed`
or `TimedOut`; `finished(fence)` is a lock-free look. One timeline per independent hardware queue (engine, ring, NPU core).

- `signal()` runs in a thread (the deferred work), not in the fast interrupt routine.
- A job that is abandoned (hang recovery, device lost) **must** be signalled as failed, so waiters never block forever.
- The last 32 failures are remembered; an older failed fence answers `Done`. Report failure through the job's own state as well.
- A spurious wake restarts the timeout inside `wait()`; bound waits by the unit's own job timeout.

```cpp
const uint64_t fence = timeline_.create();
queue_job(job, fence);
// completion thread:   timeline_.signal(fence);            hang recovery:   timeline_.signal(fence, true);
if (timeline_.wait(fence, 500'000) != driver::FenceStatus::Done) [[unlikely]] return false;
```

### 3.13 Threads and locks: `src/Kernel/Thread.hpp`, `src/Kernel/Sync.hpp` (existing)

`kernel::spawn`, `kernel::join`, `kernel::Mutex` / `ScopedMutex`, `Semaphore`, `Event`, `ConditionVariable`. Use `DeferredWork` for
an interrupt's thread half before spawning a thread of your own. `RawSpinLock` masks interrupts and cannot run in host tests: do not
use it in unit code. Shared state follows the "Concurrent data structures" rules of `CLAUDE.md`.

### 3.14 Registration and the host: `DriverRegistry.hpp`

A unit is known to the system through one function in its own `<Prefix>Registration.cpp`, named by its manifest:

```cpp
namespace hardware::amd_navi3x {
namespace {
UniquePointer<driver::IDriverInstance> create(const driver::DriverBindContext& context) {
  if (!context.services.allocator || !context.services.registers || !context.services.time) [[unlikely]] return nullptr;
  return UniquePointer<driver::IDriverInstance>::make_as<AmdNavi3xInstance>(*context.services.allocator, context);
}
}  // namespace

void register_amd_navi3x(driver::DriverRegistry& registry) {
  static constexpr driver::PciMatch kDevices[] = {{0x1002, 0x7440, 0xFFF0, 0x03}};     // vendor, device, device mask, class
  driver::DriverDescription description;
  description.name = "amd-navi3x";
  description.kind = driver::DriverKind::Gpu;
  description.pci = kDevices;
  description.create = &create;
  (void)registry.add(description);
}
}  // namespace hardware::amd_navi3x
```

The pieces:

- `DriverDescription`: `name`, `kind` (`Gpu`, `NeuralProcessingUnit`, `VideoCodec`, `Display`, `Support`), `pci` (array of
  `PciMatch {vendor, device, device_mask, class_code, subclass}`), `compatible` (devicetree strings), `hid` (ACPI `_HID`/`_CID`),
  `create`, `priority`. The arrays must have static storage: the registry keeps the views. A description needs a factory and at least
  one pattern.
- `DriverServices`: `allocator`, `registers` (`IRegisterMapper`), `register_spaces` (`IRegisterSpaceSource`, below), `time`,
  `interrupts`, `resources`, `firmware`, `firmware_call` (`IFirmwareCall`, section 3.6), `platform`, `pci`, `system_table`.
  **Any of them may be null.** The factory checks what the unit needs and returns null otherwise.
- `IRegisterSpaceSource` and `driver_register_space()`: how a unit gets a register window so that the same code runs in the kernel
  and in a host test. `IRegisterSpaceSource::open(physical, bytes)` returns a ready `IRegisterSpace*` for a physical range, or null.
  In the kernel `services.register_spaces` is null and the range is mapped through `services.registers`; in a host test the harness
  lends its device models through it (`tests/FakeRknnBoard.hpp`), so the unit is driven through the registry exactly as on the
  machine. A unit never calls either service directly; it makes the one call that covers both, and keeps the `MmioRegisterSpace`
  storage as a member for as long as it uses the window:

  ```cpp
  driver::MmioRegisterSpace pc_storage_;                                         // member of the instance
  const driver::PlatformRange* range = device.range("pc");
  driver::IRegisterSpace* pc = range ? driver::driver_register_space(services_, range->base, range->bytes, pc_storage_) : nullptr;
  if (!pc) [[unlikely]] return false;                                           // neither lent nor mappable
  ```
- `DriverBindContext`: a **copy** of the services, `platform_device` (or null) or `pci_device`, `match_index` (which pattern
  matched), `is_pci()`. The services are copied when the instance is bound: an instance does not see a service that appears later
  (firmware on x86-64 is the exception, through a forwarding source: section 12).
- `IDriverInstance`: `name()`, `status()`, `start()`, `stop()`, `suspend()`, `resume()`, and what it offers upward, each null unless
  overridden: `display()`, `panel()`, `probe()`, `graphics_device()`, `shader_backend()`, `video_codec()`,
  `neural_processing_unit()`, and for Support units `resource_control()`. Valid from a successful `start()` until `stop()`.
  - `start()` returning false must leave the device untouched (powered down again, interrupts detached, nothing leaked): the
    instance is destroyed and the device is offered to the next matching unit.
  - `status()` is a short static text for the boot log (`"running"`, `"no firmware: qcom/a660_sqe.fw"`).
  - The destructor of `IDriverInstance` is **protected and not virtual** (the kernel has no `operator delete`; a public virtual
    destructor does not link). Do not write `~X() override`. The factory must use `make_as<Concrete>`, which remembers how to destroy
    the concrete class.
- `DriverRegistry`: `add`, `count`, `at`, `by_name`, `match_pci(info, skip)`, `match_platform(device, skip)`. The best match is the
  highest `priority`, then the first registered; `skip` walks down the candidates. At most 160 descriptions. Lookups are lock-free.
- `DriverHost`: `start_platform_devices(bus)` (Support units first, then the rest in bus order; disabled devices skipped; a device
  whose best unit fails is offered to the next), `bind_pci(info)`, `count()`, `instance(i)`, `neural_processing_unit(nth)`,
  `video_codec(nth)`, `suspend_all()` (reverse start order), `resume_all()` (stops and drops instances that do not come back),
  `stop_all()`. At most 64 instances.
- `register_all_units(registry)` is generated by the build from `Units.list` and the manifests (section 5). No unit edits it.

Who calls the host:

- **x86-64** (`src/main.cpp`): the registry and host are created before the GPU pool. `GpuPool::set_unit_drivers(host)` makes
  `bind_native_drivers()` offer every adapter its own driver table left without a driver to `DriverHost::bind_pci`; the instance's
  `display()` / `panel()` become the node's driver, else its `probe()` the node's probe, and `GpuNode::unit` keeps the instance. After
  the file system is mounted, `GpuPool::bind_unit_drivers()` offers the still-unbound adapters again (so a unit whose `start()` needs
  firmware gets a second chance), and, when the build has `TCOS_ACPI_EVENTS`, an `AcpiPlatformBus` is built and
  `start_platform_devices` runs. The boot log prints `Driver units: N registered, M platform devices matched, K started`.
- **AArch64 and RISC-V** (`src/Arch/PlatformDriverUnits.hpp`, `arch::driver_units_bringup`): registry, `KernelInterruptLines`,
  `KernelTimeSource`, an identity register mapper, the `FdtPlatformBus`, on AArch64 the SMCCC conduit, then
  `start_platform_devices`, the same log line and one line per instance with its `status()`. No firmware source (no file system).
- **LoongArch**: the shared sources are in the image; nothing calls the host yet.

## 4. Upper interfaces a unit implements

These are the interfaces through which the rest of the OS uses a driver. They existed before the units; a unit implements them as they
are and offers the object through its `IDriverInstance`. An extension beyond what is listed here is an integration request.

| What | Interface and header | Offered through | Verdict |
|------|----------------------|-----------------|---------|
| Identification, sensors | `hardware::IGpuProbe`, `src/Hardware/GraphicsProcessingUnit/Multi/GpuProbe.hpp` | `probe()` | Enough as it is |
| Display | `hardware::IGraphicsProcessingUnit`, `.../IGraphicsProcessingUnit.hpp` (normally by deriving from `FramebufferGpu`), `IMonitorSource` (`src/Hardware/Monitor/IMonitorSource.hpp`), `IPanelOutput` (`Multi/GpuMuxPanel.hpp`) | `display()`, `panel()` | Enough; the bind context adds the platform device that `GpuContext` cannot carry |
| 3D and compute | `graphics::IGraphicsDevice` and `IBuffer`, `IImage`, `IShaderModule`, `IPipeline`, `ICommandBuffer`, `src/Graphics/Graphics3D/IGraphicsDevice.hpp` | `graphics_device()` | Enough; not wired yet (below) |
| Shader compiler | `hardware::gpu::IShaderBackend`, `src/Hardware/GraphicsProcessingUnit/Common/ShaderBackend.hpp` (new) | `shader_backend()` | New common interface; input IR too narrow for some hardware (below) |
| Video | `hardware::IVideoCodecDevice`, `IVideoDecoder`, `IVideoEncoder`, `src/Hardware/VideoCodec/` | `video_codec()` | Enough; not wired yet |
| NPU | `hardware::INeuralProcessingUnit`, `src/Hardware/NeuralProcessingUnit/INeuralProcessingUnit.hpp` | `neural_processing_unit()` | Extended with quantized convolution and addition; wired on x86-64 (4.6) |

### 4.1 Probe

`IGpuProbe`: `name`, `status`, `start`, `resume`, `vram_bytes`, `temperature_millicelsius`, and optionally `connected_outputs`,
`reads_outputs`, `refresh_outputs`. For a GPU that is identified and watched but not driven. A unit that offers `probe()` and no
`display()` becomes the node's probe; the pool neither frees nor replaces it.

### 4.2 Display

A driver that ends with a linear framebuffer derives from `hardware::FramebufferGpu` and only describes the buffer, as every native
display driver in the tree does (`AmdSecondaryGpu`, `IntelSecondaryGpu`, `NvidiaSecondaryGpu`); connectors and EDID go through
`IMonitorSource`. `docs/NativeModeSetting.md` describes the existing native paths.

Reuse, do not copy, the display helpers that are vendor-neutral despite living under `AMD/`: `AMD/DpLinkTrain.hpp`, `AMD/Dpcd.hpp`,
`AMD/HdmiInfoframe.hpp`, `AMD/EdidAudio.hpp`, `AMD/I2cEdid.hpp`, and `src/Hardware/Monitor/Edid.hpp`.

Wired: a PCI display unit reaches the screen through `GpuPool` (section 3.14). Not wired: the **boot** display is still chosen by
`SystemGpu`'s fixed vendor list, which does not ask the registry; and a platform (non-PCI) display instance is started by the host but
nothing hands its `display()` to the desktop. Both are integrator work.

### 4.3 3D and compute

A backend derives from `graphics::IGraphicsDevice`, implements the mandatory methods, and announces everything optional through
`DeviceInfo` feature bits: implement a feature completely and set its bit, or leave the bit clear. Devices need not be thread-safe
(`ScheduledDevice` serializes calls), except `interrupt_clock()` and what `hardware_queues()` returns. Keep the device in the unit
folder (`<Prefix>GraphicsDevice.*`), not in `src/Graphics/Graphics3D/`. Existing backends to read: `V3d/V3dGraphicsDevice` (smallest),
`Vega/VegaGraphicsDevice`, `IntelGen9/Gen9GraphicsDevice`.

Not wired: `graphics::RenderNode::build_accelerated` takes one pointer per existing vendor driver and does not look at
`GpuNode::unit`. `GpuNode::unit->graphics_device()` is the only path from the pool to a unit's 3D device; the integrator adds one
branch to `RenderNode` for it. Until then a unit proves its device with host tests against its device model.

### 4.4 Shader compiler

Input is TGSI text (`graphics::ShaderModuleDesc::tgsi`) or its parsed form `gcn::TgsiShader`
(`src/Hardware/GraphicsProcessingUnit/AMD/Gcn/TgsiParse.hpp`). A shader ISA unit implements one `IShaderBackend` per generation:
`name()`, `supports(stage)`, and `[[nodiscard]] ShaderError compile(const ShaderSource&, const ShaderOptions&, ShaderBinary& out) const`
(reentrant). `ShaderBinary` carries `code`, `uniforms`, `metadata` (linkage, samplers and attributes used, and 32 `target` words whose
meaning the ISA unit's header names), `message`, `line`. Helpers: `shader_parsed_source(...)` (use the parsed form or parse the text,
check the stage) and `shader_append_words(code, words)`. A family unit calls the backend from `create_shader_module` and never
encodes instructions itself.

The parsed form has no loops, no geometry, tessellation or compute declarations, no storage or image opcodes, and fixed limits. For a
program that needs them: return `ShaderError::Unsupported` with a message, leave the matching device feature bit clear, and write an
integration request against `TgsiParse` (do not edit it).

```cpp
gpu::ShaderError MyBackend::compile(const gpu::ShaderSource& source, const gpu::ShaderOptions&, gpu::ShaderBinary& out) const {
  gcn::TgsiShader storage(allocator_);
  gpu::ShaderError error;
  const gcn::TgsiShader* program = gpu::shader_parsed_source(allocator_, source, storage, out, &error);
  if (!program) [[unlikely]] return error;
  List<uint32_t> words(allocator_);
  if (!encode(*program, words, &out.message)) return gpu::ShaderError::Unsupported;
  if (!gpu::shader_append_words(out.code, words.view())) [[unlikely]] return gpu::ShaderError::OutOfMemory;
  return gpu::ShaderError::None;
}
```

### 4.5 Video

A video engine implements `IVideoCodecDevice` (`info()`, `create_decoder`, `create_encoder`, optional `load_firmware`,
`plan_engine`, `start_hardware`, ...), its decoders `IVideoDecoder`, its encoders `IVideoEncoder`. DXVA sits on top of `IVideoDecoder`,
so an engine gets it for nothing. Not wired: `SystemVideoCodecs::add_device(UniquePointer<IVideoCodecDevice>)` exists and takes
ownership, while a unit's `video_codec()` is a pointer the instance owns; the integrator decides how the two meet (an adapter or a
non-owning add). `DriverHost::video_codec(nth)` finds the offered devices.

### 4.6 NPU

`INeuralProcessingUnit` had matrix multiplication with exact 32-bit sums (`matmul_i8`, and the kept matrices `keep_matrix` /
`multiply_matrix` / `matrix_sums`), which fits NPUs that return sums (Intel, AMD). Convolution engines that return requantized 8-bit
tensors (RKNN, Ethos-U, VIP, Cloud AI 100) cannot implement those exactly, so the interface was **extended compatibly** (new virtuals
whose defaults say "cannot"):

- `NpuQuantization {scale_bits, zero_point}`: the scale is the **bit pattern** of an IEEE-754 single. No `float` crosses the interface,
  because the AArch64 kernel is built without floating-point registers (section 8).
- `NpuConvolution`: `kind` (`Standard`, `Depthwise`, `AveragePool`), NHWC uint8 shapes, kernel, strides, four pads, the quantization
  of `input`, `weights_quantization`, `output`, `weights` and `bias` views.
- `keep_convolution(description)` returns a `ConvolutionId` (0: refused), `run_convolution(id, input, output)`,
  `drop_convolution(id)`, `add_quantized(a, qa, b, qb, out, qout)`, `quantized_in_hardware()`.
- The reference is `hardware::quantized` in `src/Hardware/NeuralProcessingUnit/QuantizedOps.hpp` (integer only): `convolution_valid`,
  `convolve`, `add`, and scale helpers (`split_scale`, `scale_usable`, `multiplier_of_product_ratio`, `float32_bits_of_ratio`,
  `average_pool_weight_scale_bits`). **Contract: a hardware result equals the reference or is one output step away** (hardware
  multipliers are narrower). A unit's test compares against `quantized::convolve`.
- `SoftwareNeuralProcessingUnit` implements the new calls through the reference; `SystemNeuralProcessingUnit` forwards them.

- `set_fallback(INeuralProcessingUnit*)` (default: ignored): for a unit that does only part of the interface in hardware. The system
  gives it the CPU's unit once, before use; the unit passes on what it does not do (`RknnNpu` passes the matrix calls, `activate`,
  `softmax`, and computes refused or failed convolutions there).
- `SystemNeuralProcessingUnit::set_allocator(allocator)`: gives the CPU unit the allocator its kept convolutions copy weights into;
  `src/main.cpp` calls it. Without it the CPU unit's `keep_convolution` returns 0.

A convolution-only NPU reports `computes_in_hardware() == false` (that flag is about the matrix paths) and
`quantized_in_hardware() == true`.

Wiring. `SystemNeuralProcessingUnit` itself only looks at PCI (Intel, AMD), but it takes a unit's NPU:
`set_unit_device(INeuralProcessingUnit*)` makes it `npu()` unless a vendor device was started (that one stays), sets the CPU unit as
its fallback, and returns whether it was taken; `unit_device()` reads it back; `set_unit_device(nullptr)` or `stop_devices()` gives
the work back to the CPU. On x86-64 `src/main.cpp` does this with `DriverHost::neural_processing_unit()` right after the
`Driver units:` log line and logs `NPU offered: <name> (now the system NPU)`. Two limits: this runs late in boot, and whatever took a
pointer to the NPU before that point (the assistant does) keeps the CPU's unit; and the AArch64 and RISC-V kernels have no
`SystemNeuralProcessingUnit`, so there a unit's NPU is reachable only through `DriverHost::neural_processing_unit()`. No caller in
`src/Ai` runs convolutions on the NPU yet.

## 5. The manifest: `Driver.unit`

Each unit folder has one `Driver.unit`. `scripts/driver_units.py` is its only reader and is authoritative; CMake, the host tests and
the scripts all go through it. Lines are `key: value`; `#` starts a comment.

| Key | Count | Value |
|-----|-------|-------|
| `name` | once, required | The unit's prefix (PascalCase). Also the name of its work folder `build/hosttmp/<name>/`. Unique among listed units. |
| `register` | at most once | The qualified registration function, `hardware::rknn::register_rknn`: a `void f(hardware::driver::DriverRegistry&)`. A library unit that only other units use has none. Needs at least one `source`. |
| `arch` | once, required | Which kernel images get the unit: `all`, or some of `x86_64 aarch64 riscv64 loongarch64`. |
| `needs` | any | A unit folder (repository-relative) whose sources this unit links against. Resolved recursively; a cycle is an error; a needed unit must be listed and built for the same architectures. |
| `source` | any | One source file, relative to the unit folder, inside it. Headers are not listed. |
| `test` | any | A host test: the test name (PascalCase ending in `Test`, unique), then its sources and flags. |

Tokens of a `test` line after the name: a repository-relative source path; `@unit` (this unit's sources); `@needs` (the sources of
the needed units); `@driver` (the host-buildable shared sources: `Fdt.cpp`, `FdtPlatformBus.cpp`, `PageTableBuilder.cpp`,
`DriverRegistry.cpp`); anything starting with `-` is an extra compiler flag (`-pthread`). Sources outside those groups that the test
needs (`tests/KernelStubs.cpp` or `tests/HostThreads.cpp`, `src/Kernel/Sync.cpp`, `src/Emulation/SoftFloat.cpp`,
`src/Hardware/NeuralProcessingUnit/QuantizedOps.cpp`, ...) are named explicitly. Unknown keys, missing files, duplicates and paths
that leave the repository are errors with file and line.

The reference unit's manifest, `src/Hardware/NeuralProcessingUnit/Rockchip/Rknn/Driver.unit` (the first four `test` lines are
shortened here: `U/` stands for the unit folder's full repository-relative path, which the file spells out):

```
# The RKNN NPU of the Rockchip RK3588 (docs/Hardware/Rockchip/RknnNpu.md; state: docs/Hardware/Status/Rockchip/Rknn.md).
name: Rknn
register: hardware::rknn::register_rknn
arch: aarch64

source: Rk3588Power.cpp
source: RknnIommu.cpp
source: RknnQuant.cpp
source: RknnLayout.cpp
source: RknnRegcmd.cpp
source: RknnCompiler.cpp
source: RknnCore.cpp
source: RknnDevice.cpp
source: RknnNpu.cpp
source: RknnRegistration.cpp

test: RknnPowerTest tests/RknnPowerTest.cpp tests/HostThreads.cpp U/Rk3588Power.cpp -pthread
test: RknnIommuTest tests/RknnIommuTest.cpp tests/HostThreads.cpp U/RknnIommu.cpp src/Hardware/Driver/PageTableBuilder.cpp -pthread
test: RknnCompilerTest tests/RknnCompilerTest.cpp tests/KernelStubs.cpp U/RknnQuant.cpp U/RknnLayout.cpp U/RknnRegcmd.cpp U/RknnCompiler.cpp src/Hardware/NeuralProcessingUnit/QuantizedOps.cpp src/Emulation/SoftFloat.cpp
test: RknnCoreModelTest tests/RknnCoreModelTest.cpp tests/HostThreads.cpp -pthread
test: RknnDeviceTest tests/RknnDeviceTest.cpp tests/HostThreads.cpp @unit @driver src/Hardware/NeuralProcessingUnit/QuantizedOps.cpp src/Emulation/SoftFloat.cpp -pthread
test: RknnDevicePumpTest tests/RknnDevicePumpTest.cpp tests/KernelStubs.cpp src/Kernel/Sync.cpp @unit @driver src/Hardware/NeuralProcessingUnit/QuantizedOps.cpp src/Emulation/SoftFloat.cpp
test: RknnRegistrationTest tests/RknnRegistrationTest.cpp tests/HostThreads.cpp @unit @driver src/Hardware/NeuralProcessingUnit/QuantizedOps.cpp src/Emulation/SoftFloat.cpp -pthread
```

It shows the three forms of a `test` line: a test of one part that links exactly the sources it names (the first three), a test
that links no unit source at all (the model's self-test), and tests of the whole unit with `@unit @driver`, once with real threads
and once with `KernelStubs.cpp` plus `src/Kernel/Sync.cpp`. `U/` is not a manifest feature: a real line names full paths.

How a unit reaches the build: the integrator adds its folder to `src/Hardware/Driver/Units.list` (one folder per line, after the units
it needs). That is the only shared file touched. From then on

- `cmake/driver-units.cmake` runs `driver_units.py cmake` at configure time: the sources of every listed unit whose `arch` names the
  image go into `TCOS_DRIVER_UNIT_SOURCES`, and `<build>/generated/driver-units/DriverUnitList.cpp` is generated with
  `register_all_units()` calling each of those units' `register` function. The list and every manifest are configure dependencies.
- `tests/run_host_tests.sh` with no arguments also runs every `test` of every listed unit, and `tests/run_host_tests.sh <TestName>`
  finds a manifest test by name. A unit adds no case to that file.

Before a unit is listed, only `scripts/driver-unit-check.sh` builds it.

`Units.list` currently holds one line, `src/Hardware/NeuralProcessingUnit/Rockchip/Rknn`, and `python3 -I scripts/driver_units.py
tests` prints the tests the host run picks up from it: `RknnPowerTest`, `RknnIommuTest`, `RknnCompilerTest`, `RknnCoreModelTest`,
`RknnDeviceTest`, `RknnDevicePumpTest`, `RknnRegistrationTest`, one per line. The x86-64 image gets none of the unit's sources (`arch: aarch64`), so its
boot log says `Driver units: 0 registered`.

## 6. The check script and the integration script

```
scripts/driver-unit-check.sh <unit folder> [--arch x86_64|aarch64|riscv64|loongarch64]... [--no-compile] [--no-tests]
                                           [--test Name]... [--clean] [--jobs N]
```

1. **compile**: every `source` of the manifest is compiled to an object with the flags the kernel image of each architecture is really
   built with (taken from the compile command of `src/Kernel/Sync.cpp` in that build's `compile_commands.json`: `build/` for x86-64,
   `build-<arch>/` for the others, configured by the script when missing). Only the architectures the manifest names. An architecture
   whose compiler is not installed is skipped and says so.
2. **tests**: every `test` of the manifest is built and run with exactly the flags of `tests/run_host_tests.sh` (ASan and UBSan).

- Everything is written under `build/hosttmp/<unit name>/` (`obj-<arch>/`, `tests/`, `tmp/`; `TMPDIR` points there). Nothing else is
  touched, so checks of different units run at the same time; two checks of the same unit queue on a lock.
- `--clean` empties those folders first. `--test Name` runs one test. `--no-tests` / `--no-compile` run one stage.
- One summary line per stage (`compile aarch64: ok (10 sources, 0 warnings)`, `test RknnPowerTest: passed`), then
  `driver-unit-check: <Name> passed` or `FAILED`. Exit status 0 only if every stage that ran passed. Warnings are counted, not fatal:
  a finished unit has none.

Run it from a clean state (`--clean`) before calling a unit finished, and put its output in the status file.

Useful queries: `python3 -I scripts/driver_units.py show <unit folder>` (what the manifest resolves to),
`... test-command <TestName> --unit <unit folder>` (sources and flags of one test), `... kernel-flags build-aarch64`.

**Never write to `/tmp`**: it is a RAM disk shared with other sessions. For any compile or test you run by hand, use the unit's work
folder: `TMPDIR=$PWD/build/hosttmp/<Name>/tmp`, outputs under `build/hosttmp/<Name>/`.

The integrator's counterpart:

```
scripts/driver-unit-integrate.sh <unit folder>            # prints the CMake source entries, the register call and the test cases the unit adds
scripts/driver-unit-integrate.sh <unit folder> --apply    # adds the unit to Units.list (once, under a lock); refuses a clashing name
```

Unit agents do not run `--apply`.

## 7. Tests

Every unit is tested on the host against fakes of everything below it. `tests/run_host_tests.sh` flags: `-std=c++20 -O1 -g
-fsanitize=address,undefined -fno-sanitize-recover=undefined -I src -Wall -Wextra ...`. A test prints `<TestName>: all passed` and
returns 0, or prints each failure with its line and returns non-zero (see `tests/DriverPlatformBusTest.cpp` for the `CHECK` style).

### 7.1 What is available (namespace `drivertest`, all read-only for units)

| File | What it is |
|------|------------|
| `tests/RegisterModel.hpp` | An `IRegisterSpace` that behaves like registers: `define(offset)` with `reset_value`, `read_only`, `write_one_to_clear`, `clears(other)`, `self_clearing(mask, reads)`, `clear_on_read`, `script({...})`, `on_read`, `on_write`, `width`; `poke`, `poke_bits`, `peek`, `reset`, `set_dead` (all-ones, like a device that lost power); `writes()`, `writes_to(offset)`, `wrote_in_order`, `wrote_exactly`, `read_count`, `violations()`. Thread-safe. |
| `tests/FakeDriverTime.hpp` | An `ITimeSource` whose clock moves only when the driver waits: `advance`, `at(after_us, action)` (the device does something later), `total_delay_us`, `delay_count`. |
| `tests/DriverEventLog.hpp` | `EventLog`: ordered text lines shared by several fakes (`add`, `find`, `contains`, `in_order`, `dump`) to assert order **across** devices. |
| `tests/DmaArena.hpp` | The allocator: device memory below 4 GiB, poisoned while free, `fail_after(n, device_only)`, `live_device_allocations()`, `live_heap_allocations()`, `device_range_ok(address, size)`. |
| `tests/FakeInterruptLines.hpp` | `raise(number)` runs the attached routines in the caller; `refuse_attach`, `message_lines_left`, `attached(number)`, `unhandled(number)`. |
| `tests/FakePlatformBus.hpp` | Hand-built `PlatformDevice`s: `make`, `add_range`, `add_interrupt`, `add_reference`, `set_property`. |
| `tests/FdtBuilder.hpp`, `tests/FdtRk3588Npu.hpp` | A real devicetree blob built in the test, and the RK3588 NPU nodes as an example. |
| `tests/FakeResourceControl.hpp` | Records every call (`clock_enable npu@fdab0000 aclk`), counts enables, `fail(call, resource, status)`, `all_off()`. Thread-safe (it locks itself). `observer` is a `std::function<void(const char* call, const Device&, const std::string& resource)>` called after each successful call: a board harness uses it to tell its device models that power, a clock or a reset changed. |
| `tests/FakeFirmwareCall.hpp` | Records `smc 0x82000003 0xff 0x14c 0x8 0x1`, scriptable results, `is_available`. |
| `MemoryFirmwareSource` (`FirmwareSource.hpp`) | Firmware images from memory. |
| `tests/KernelStubs.cpp` / `tests/HostThreads.cpp` | The kernel under the test: single-threaded stubs (`spawn` returns null; add `src/Kernel/Sync.cpp`), or real threads (`-pthread`; provides the sync primitives itself). Link exactly one. |

```cpp
drivertest::EventLog log;
drivertest::RegisterModel pc("pc", 0x1000, &log);
drivertest::FakeDriverTime time(&log);
pc.define(0x08).self_clearing(1u << 0);                    // a "go" bit
pc.define(0x28).reset_value(0);                            // status: never becomes ready in this case
Core core(pc, time);

CHECK(!core.start_task(0x8000, 130));                      // the timeout path
CHECK(time.total_delay_us() >= 500'000);                   // it really waited the documented time (in no real time)
CHECK(pc.wrote_in_order({{0x10, 1}, {0x10, 0x8000}, {0x08, 1}}));
CHECK(pc.writes_to(0x20).back() == 0);                     // interrupts masked again after the failure
CHECK(pc.violations().empty());
```

### 7.2 Device models

A unit with more than registers (a command stream, a firmware protocol, a device MMU) writes a model of the device in
`tests/Fake<Prefix>*.hpp`: it consumes what the driver produces and behaves as the hardware document says. For a large unit, write
the model **from the hardware document, independently of the driver code** (ideally by a different agent that does not read the
driver), so that the integration test compares two readings of the document instead of the code with itself. `tests/FakeRknnCore.hpp`
was written that way: it executes register-command lists from register values only, checks the start sequence, and lists every
assumption it makes at the top of the file. Do the same: an "Assumptions of this model" block, switches for the unverified points.

A unit whose device has several parts wires its models together in one board harness. `tests/FakeRknnBoard.hpp` is the example:
three core models, their IOMMU models (a core reaches memory only through its IOMMU's `translate`), three shared interrupt lines, a
`FakeResourceControl` whose `observer` cuts a core model's power, stops its clocks or pulses its reset, a `DmaArena`, a
`FakeDriverTime` and a devicetree built in memory. A test then either hands the board's `services()` (with `register_spaces` lending
the models, section 3.14) to a `DriverHost`, so that the unit finds everything as on the machine, or builds the device class directly.

A rule learned there: **a device model must not hold its own lock while it calls out** (a memory callback, raising an interrupt
line, an observer). The routine it reaches may come back into the same model or into another one that is waiting for this one. In
the RKNN board an IOMMU fault found inside the core model's memory callback is therefore not raised from there: the PC window the
driver is given is a wrapper that delivers it after the register write has returned. Collect what happened under the lock, release
it, then raise.

A model validates the driver against the document, not against hardware. Say so in the status file.

### 7.3 What must be covered

- Every register sequence the hardware document gives, as an exact write order (`wrote_in_order` / `wrote_exactly`).
- Every timeout: each poll loop running out, with the resulting status and nothing left enabled (clocks, power, interrupts).
- Error interrupts and device errors; hang detection and recovery; a device that answers all-ones (`set_dead`).
- Allocation failure at **every** allocation index (`DmaArena::fail_after(n)` for n = 0, 1, 2, ... until the call succeeds), with
  `live_*_allocations()` back to the starting count afterwards.
- For every parser and decoder (firmware images, tables, command validators): every truncated prefix, and every single-bit flip of a
  valid input. It must never crash or read out of bounds; it must reject whatever breaks a rule it checks.
- No interrupt delivery (`refuse_attach = true`: the unit polls) and no thread (`KernelStubs.cpp`: `DeferredWork` is pumped).
- Concurrency: several threads using the unit at once with `tests/HostThreads.cpp`; run that test once with `-fsanitize=thread`
  instead of `address,undefined` and report the result.
- Suspend and resume, and `start()` failing at each step with everything undone.
- ASan and UBSan clean, no compiler warnings.

## 8. What "complete" means

A unit is complete when all of this holds:

1. Every section of its hardware document is either implemented and tested, or listed in the status file as an open gap with the
   cause (needs hardware, needs a firmware protocol this OS lacks, the document itself marks it unverified).
2. No stubs, no `TODO`, no "succeed and do nothing". Something that cannot be done returns a real error and is listed. Never report
   success for something that did not happen.
3. Identification, resources and power-up, register programming, memory and MMU, command submission, interrupts, error recovery,
   runtime power management, `suspend()` / `resume()`, and the upper interface(s) of section 4 as far as the hardware can serve them.
4. Every failure path returns a status that is checked by its caller (`[[nodiscard]]`, `[[unlikely]]` on the error branch) and leaves
   nothing enabled or allocated.
5. Registered through `<Prefix>Registration.cpp`; a `Driver.unit` that names every source and test.
6. `scripts/driver-unit-check.sh <unit> --clean` passes: compiles with the kernel flags of every architecture the manifest names,
   with no warnings, and every test passes. The threaded tests also pass under TSan.
7. The status file is written (section 10), integration requests included.
8. The diff touches only the unit's own files.

Kernel constraints that bite:

- **No exceptions, no RTTI** (`-fno-exceptions -fno-rtti`). Errors are return values.
- **No libm.** `__builtin_sqrt`, `floor`, `ceil` pass host tests and then break the kernel link. Use `fmath::` (`src/Math/`).
- **No floating point on AArch64.** That kernel is built with `-mgeneral-regs-only`: no `float` or `double` in unit code that is built
  for `aarch64`, not as parameters, not as locals. Carry values as IEEE bit patterns and compute with integers or with
  `emulation::softfloat` (`src/Emulation/SoftFloat.hpp`, in the AArch64 image), as `RknnQuant.cpp` does. Host test code may use floats.
- **No `operator delete`.** A class with a public virtual destructor emits a deleting destructor and the kernel does not link. Own
  objects with `UniquePointer<T>::make` / `make_as`; give interfaces protected non-virtual destructors.
- **No `new`, `delete`, `malloc`, raw `memcpy`**: allocator-backed containers and views (`CLAUDE.md`, "Memory safety").
- **Function-local statics are not initialised thread-safely** (`-fno-threadsafe-statics`): use `static constexpr` tables, or
  members of the instance. Avoid namespace-scope objects with constructors or destructors.
- **`RawSpinLock`** masks interrupts and cannot run in host tests; use `kernel::Mutex` in threads and atomics in the fast routine.
- **Licence header** on every file (copy it from any file in `src/Hardware/Driver/`).
- **Reference sources are read-only and never copied.** `docs/Hardware/` was written so that drivers need no other driver's source.
  Linux and Mesa are GPL/MIT; this OS is AGPL: write original code from the documented facts. If the document lacks a fact, record
  the gap; do not transcribe code.
- Navigation and build rules of `CLAUDE.md` apply (graphify first; QEMU only through `scripts/qemu-run.py`; no commits by unit agents
  unless told).

## 9. Integration requests

Anything a unit needs outside its own files. Write each one in the status file under "Integration requests":

```
### R1: <one line>
- File: src/Graphics/RenderNode.hpp (RenderNode::build_accelerated)
- Change: <the exact change: the declaration to add, the line to insert, the constant and its value>
- Why: <what the unit cannot do without it>
- Without it: <what works and what does not; which test covers the unit's side already>
```

Typical requests: a new method or field on a shared interface; a CMake option; a hook in `src/main.cpp` or `src/Arch/`; wiring into
`SystemGpu`, `RenderNode`, `SystemVideoCodecs` or `SystemNeuralProcessingUnit`; a construct `TgsiParse` lacks; a change in another
unit or in a pre-existing driver file; a new shared test helper; a new non-unit source in an image (as `QuantizedOps.cpp` was).
An x86 interrupt vector is **not** one: use `allocate_message_line()`.

Rules: the unit compiles, passes its tests and passes the check script **without** the request applied (code that depends on it sits
behind an interface the unit already has, with a test double). Requests are specific enough to apply without reading the unit.
Do not work around a missing shared piece by copying it into the unit: request it.

## 10. The status file

`docs/Hardware/Status/<Vendor>/<Unit>.md`, with the vendor folder of the hardware document and the unit folder's name. It is the
unit's hand-over: the integrator and the next agent read it instead of the code. The example is
[Status/Rockchip/Rknn.md](Status/Rockchip/Rknn.md); a status file has its parts, in its order:

1. **Title and state** (`# <Device>: state of the driver unit`, then one paragraph without a heading): the unit folder, its manifest
   and registered name, which kernel images it is in, what it offers upward, the hardware document it was written from, and against
   what it is complete (device model, QEMU, hardware). If it has never run on hardware, say so in bold here.
2. **`## Parts`**: a table with the columns *Section of the document*, *File*, *Host test*, *State*; one row per group of sections
   of the hardware document, plus rows for the upper interface, the registration, and the models and references the tests rely on.
   State is `complete`, `complete against the <model>`, or names the gap. Below the table, any structural decision a reader needs
   first (for RKNN: three devicetree nodes become one device).
3. **`## Never run on hardware`**: what only the models have seen, why (no board, no QEMU machine), and how the kernel of each
   architecture reaches the unit.
4. **`## Open gaps`**: a table *Gap* / *Cause*. Everything not done, not verifiable here, assumed from an unverified statement of
   the document, or decided where the document was ambiguous, each with its cause and what the unit does instead. The model's
   assumptions and unmeasured performance belong here too. Never hide one.
5. **`## Integration requests`**: in the format of section 9, or "None open" followed by what was added outside the unit for it and
   by whom.
6. **`## How to check`**: the `scripts/driver-unit-check.sh <unit folder> --clean` command, how to run one test by name, the list of
   tests (which run with threads, which were also run under `-fsanitize=thread`), and what to look at first on real hardware (the
   boot-log line and the status texts).

## 11. The reference unit: Rockchip RKNN

`src/Hardware/NeuralProcessingUnit/Rockchip/Rknn/`, namespace `hardware::rknn`, prefix `Rknn`, document
[Rockchip/RknnNpu.md](Rockchip/RknnNpu.md). It is a platform device with its own clocks, power domains, IOMMU, command stream,
compiler and upper interface, so it exercises every part of the shared layer except PCI and firmware images.

Read in this order:

| File | What it shows |
|------|---------------|
| `RknnRegisters.hpp`, `generate_registers.py` | Register and field constants **generated** from the document's register table, so the two cannot drift. Do this whenever a document has a register companion file. |
| `Rk3588Power.hpp/.cpp` | An `IResourceControl` inside a unit: write-masked CRU gates and resets with reference counts, the PMU power-domain sequence with every poll through `ITimeSource`, rollback on failure, QoS save and restore, the SIP call through `IFirmwareCall`, `Unsupported` for the firmware-owned clock. |
| `RknnIommu.hpp/.cpp` | A device MMU on `PageTableBuilder`: `RknnPageFormat`, `RknnAddressSpace` (tables plus a `RangeAllocator` for IOVAs, zap after every change), `RknnIommu` (enable/disable sequences, a lock-free fast routine for the shared interrupt line, fault records). |
| `RknnQuant.hpp/.cpp` | Arithmetic on float bit patterns with `emulation::softfloat`, no floating-point registers; every field width checked. |
| `RknnLayout.hpp/.cpp` | Memory formats as functions on views that return false on a short view. |
| `RknnRegcmd.hpp/.cpp` | The command encoding, a writer, and `check_regcmd_list`: the validator the driver runs on every list before the hardware sees it (the parser with truncation and bit-flip tests). |
| `RknnCompiler.hpp/.cpp` | From an operation to a plan (geometry, split into tasks, buffer sizes) and to the register-command list of each task; a precise `CompileError` for everything the hardware path cannot do. |
| `RknnCore.hpp/.cpp` | One NPU core: its three register windows, its IOMMU and power, and what the CPU does to it directly (version read, the task start sequence, the lock-free interrupt routine, stop, the reset pulse after a hang). It runs `check_regcmd_list` on a task's list before starting it. Read its locking comment. |
| `RknnDevice.hpp/.cpp` | The device over its cores: `create_buffer` / `submit` / `wait`, a job queue and a `FenceTimeline` per core, completion through `DeferredWork` or `poll()` when there is no thread or no interrupt line, the 500 ms job timeout with reset and a failed fence, power-down after 50 ms idle. Its header states the lock order: copy that habit. |
| `RknnNpu.hpp/.cpp` | The `INeuralProcessingUnit` adapter. Kept convolutions (standard, depthwise, average pooling) and additions run on the cores; the matrix calls go to the unit set with `set_fallback()`, and `computes_in_hardware()` is false with the reason in the header. A convolution the compiler refuses is kept all the same and computed on the CPU under the same id; a run whose job fails or times out is computed again on the CPU, and after `kBreakAfter` failures in a row the hardware path is given up (`quantized_in_hardware()` turns false). Its header says how `add_quantized()` maps flat views onto a cube, and its threading rule (runs of one convolution take turns: it owns one set of buffers). |
| `RknnRegistration.cpp` | `register_rknn()`: the `DriverDescription` for `rockchip,rk3588-rknn-core`, the factory and two `IDriverInstance` classes. Three core nodes become one device: the first enabled node gets the device instance, which claims every enabled core node through `services.platform` and finds each core's IOMMU node by phandle; each later node gets a light instance ("RKNN NPU core N") that touches nothing and starts only while the device runs. Every register window comes from `driver_register_space()`; the unit's own `Rk3588NpuPower` is built from `Rk3588NpuPower::ranges()` only when `services.resources` is null; `status()` names the step that failed. |
| `Driver.unit` | The manifest, quoted in section 5. |

Tests and fakes:

| File | What it shows |
|------|---------------|
| `tests/RknnPowerTest.cpp` | Exact write sequences against register models scripted like the PMU; every timeout; reference counts; threads. |
| `tests/FakeRknnIommu.hpp`, `tests/RknnIommuTest.cpp` | A device model with failure switches that walks the real page tables in `DmaArena` memory. |
| `tests/RknnCompilerTest.cpp` | Golden register values worked out by hand in the test; the validator on every truncated prefix and every bit flip; allocation failure at every index; the documented arithmetic against the CPU reference. |
| `tests/FakeRknnCore.hpp`, `tests/RknnCoreModelTest.cpp` | The independently written core model (section 7.2) and its self-test with hand-built lists. |
| `tests/FakeRknnBoard.hpp` | The board harness (section 7.2): three core models, their IOMMU models (core 0's with two instances), the shared interrupt lines, a `FakeResourceControl` tied to the models through its `observer` (it also counts reset mistakes, such as only one of the two resets pulsed), `DmaArena`, `FakeDriverTime`, the devicetree of `tests/FdtRk3588Npu.hpp`, `services()` for a `DriverHost` and `device_config()` for building an `RknnDevice` directly, plus the case helpers both device tests share. |
| `tests/RknnDeviceTest.cpp` | The unit as a whole with real threads: the life cycle through the registry, the exact register writes of a task start, convolutions and additions end to end within one step of `hardware::quantized`, three cores at once, polling without interrupts, and the failure paths (hang, timeout and reset, faults, error bits, power-on failures, allocation failures, queue full, stop with jobs queued). Every run expected to succeed must leave no violation in any model (`expect_clean()`). |
| `tests/RknnDevicePumpTest.cpp` | The same board where no thread can be started (`tests/KernelStubs.cpp`): completions, timeouts and the idle power-down happen in `RknnDevice::poll()`, which `wait()` calls while it waits on the virtual clock. Nothing sleeps. |
| `tests/RknnRegistrationTest.cpp`, `tests/FakeRk3588Pmu.hpp` | The unit's own power path (`Rk3588NpuPower`, used when the platform lends no resource control) through the registry, against a model of the RK3588 PMU and CRU (the model is shared with `RknnPowerTest`); also the three-nodes-one-device scheme, a second bus, and memory running out at every allocation of `start()`. |
| `docs/Hardware/Status/Rockchip/Rknn.md` | The status file, the example for section 10: state, parts table, what never ran on hardware, open gaps with causes, the shared-layer additions made for the unit, how to check. |

Things to copy from it: generated register constants; services taken by interface and checked in the factory; a unit-owned
`IResourceControl` used only when the platform lends none; the fast-routine / deferred-work / pump split; a validator in front of the
hardware; plan-then-emit compilation with addresses supplied late; a device model written from the document by someone else.

## 12. Known limits of the foundation

Unit agents will meet these. They are not the unit's to fix; work within them and say so in the status file where they matter.

| Limit | Effect on a unit |
|-------|------------------|
| Firmware timing on x86-64 | PCI units are bound before the file system is mounted, so the first `start()` finds no firmware. `GpuPool::bind_unit_drivers()` offers the adapter again after the mount. A unit that needs firmware must fail `start()` cleanly the first time. |
| Services are copied at bind time | An instance does not see a service set later. Only firmware is forwarded (x86-64). Resources rely on Support units starting first. |
| Upper layers not wired from `GpuNode::unit` | `RenderNode`, `SystemVideoCodecs` and the boot display choice in `SystemGpu` do not use unit instances yet (section 4): `graphics_device()`, `shader_backend()` and `video_codec()` are consumed by nothing. Consumed are `display()`, `panel()` and `probe()` of a non-boot PCI adapter, and `neural_processing_unit()` on x86-64 (next row). |
| A unit's NPU | On x86-64 it becomes the system NPU through `SystemNeuralProcessingUnit::set_unit_device()` unless a vendor NPU device was started, but late in boot: what took its NPU pointer earlier (the assistant) keeps the CPU's unit. The AArch64 and RISC-V kernels have no `SystemNeuralProcessingUnit`: the NPU is only reachable through `DriverHost::neural_processing_unit()` and named in the boot log. |
| One device over several firmware nodes | The host binds one instance per node. A device described by several nodes (RKNN's three cores) needs the unit's own scheme: one instance is the device and claims the other nodes, the rest are light instances (`RknnRegistration.cpp`). |
| A unit's own platform code is hard to reach in tests | Paths that run only when a service is missing (a unit-owned `IResourceControl` when `services.resources` is null) need a test that builds the services without it; the usual board harness supplies the fake and never takes them. `tests/RknnRegistrationTest.cpp` is the example of such a test. |
| Platform devices on x86-64 | Started only in builds with `TCOS_ACPI_EVENTS`, from ACPI; no `_DSD` properties, no references. There is no devicetree path on x86-64. |
| Devicetree limits | No `interrupt-map` nexus, no PCI three-cell addresses (counted in `truncated()`). |
| No interrupts on RISC-V and LoongArch | `attach()` is false; units poll. LoongArch has no host hook at all. |
| No message interrupts on AArch64 | No ITS driver: `allocate_message_line()` is empty there. |
| No SCMI | Firmware-owned clocks, resets and performance levels cannot be switched: `Unsupported`. A unit takes that as "left as the firmware set it" and says so in `status()`; if the firmware left the clock off, the device does not answer and `start()` must fail cleanly. |
| No I2C regulator drivers | A supply behind a PMIC cannot be switched; the rail is taken to be as the firmware left it, and the unit says so. |
| `FenceTimeline::wait` | A spurious wake restarts the timeout; only the last 32 failures are remembered. |
| `PageTableBuilder::map` | Pre-checks page by page: very slow for huge ranges of small pages. |
| QEMU | `scripts/qemu-run.py` runs the x86-64 machine, and `qemu-system-x86_64` is the only QEMU on the path: the AArch64, RISC-V and LoongArch images are built, not booted, in the unit workflow. A unit for another architecture shows `0 registered` in the x86-64 boot; that boot only proves the shared layer still starts. |
| Debug image size | The x86-64 debug `BOOTX64.EFI` is about 537 MB and QEMU gets it through a FAT folder drive (`fat:rw:`); the foundation work saw larger builds fail to boot there. Units do not add build options. |
| The device models | Everything is validated against the hardware documents, not hardware. Nothing in the reference unit has run on an RK3588. |
