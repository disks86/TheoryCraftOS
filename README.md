# TheoryCraftOS

A hobby x86_64 UEFI operating system written in C++20 with a little assembly. It boots under OVMF in QEMU, lists each piece
of hardware as it comes up, then opens a graphical desktop with a taskbar, a Start menu and a set of built-in programs
(file explorer, [web browser](docs/WebBrowser.md), media players, database query tool, [offline maps](docs/Maps.md), a [Bible study program](docs/Bible.md) that reads e-Sword modules, a [PDF viewer](docs/PdfViewer.md), an offline [knowledge base](docs/KnowledgeBase.md), [education](docs/Education.md) with offline courses,
and more).

## A Mega Kernel

TheoryCraftOS is deliberately a **Mega Kernel**: almost everything that other systems put in user space lives in the
kernel image and runs as kernel threads in one address space. That includes:

- hardware drivers (USB, storage, audio, video codecs, cameras, printers, network cards, GPU/virgl)
- file systems and the storage stack
- the network stack: IPv4, TCP, UDP, DHCP, DNS, TLS 1.3/1.2, HTTP/1.1, HTTP/3 over QUIC, WebSockets, SNMP, IPP
- the sound server and the media codecs
- the database layer, including a built-in SQL database and clients for PostgreSQL, MySQL/MariaDB, SQL Server, SQLite, MongoDB and Redis
- a JavaScript engine, an HTML/CSS/DOM web browser model (with a WebAssembly runtime, WebGL 1/2 and WebGPU drawn by the 3D hardware where there is an accelerated device (virgl) and by a software rasterizer for everything else, service workers and the Cache API) and a regular expression engine
- the GUI toolkit and the desktop itself

There is no system-call boundary or driver-model split. Services call each other directly through interfaces, which keeps
the system small to reason about and fast, at the cost of isolation. Memory safety is handled in the code instead: all
memory is owned by allocator-backed containers and smart pointers and passed around as bounds-checked views (see
[CLAUDE.md](CLAUDE.md)), and the decoders and parsers are tested with truncated and bit-flipped input under ASan/UBSan.

## Filesystem layout

`/` is the primary partition and `/EFI` the EFI partition. User files live in `/Desktop` (`Downloads`, `Documents`, `Pictures`, `Video`,
`Audio`), `/Windows` is the root Windows processes see as `C:\`, `/Linux` is the root Linux processes see as `/`, and each application keeps
its files in `/AppStore/<Application>` (the browser's cache is `/AppStore/Browser/Cache`). Details and rules in
[docs/FileSystemLayout.md](docs/FileSystemLayout.md).

## Requirements

`cmake`, `ninja` (or make), `x86_64-w64-mingw32-gcc/g++` (mingw-w64), `qemu-system-x86_64`, OVMF/edk2 firmware, `gdb`.

mingw-w64 is used because it emits PE32+ directly with the UEFI-compatible calling convention - no gnu-efi or lld needed.
GCC 14 or later is enough, but the mingw-w64 headers must be version 13 or later (the Direct3D 12 video interfaces and bcrypt's HKDF): Debian and Devuan
stable ship 12, so take `mingw-w64-common`, `mingw-w64-x86-64-dev` and `mingw-w64-i686-dev` alone from unstable (they do not touch the compilers).
Wine's tests (`scripts/winetest.sh`) also need `widl` (`WIDL=x86_64-w64-mingw32-widl` with Debian's `mingw-w64-tools`), `i686-w64-mingw32-gcc` and `socat`.

## Build & run

```sh
cmake -S . -B build -G Ninja
cmake --build build              # produces build/BOOTX64.debug and build/esp/EFI/BOOT/BOOTX64.EFI (without debug symbols)
cmake --build build --target run # boot in QEMU (OS output on your terminal); the virtio-gpu 3D device when this QEMU has virtio-gpu-gl, else standard VGA
cmake --build build --target run-gl # always with a virtio-gpu 3D device: Venus (the host's Vulkan) when QEMU has it, else virgl (the host's OpenGL)
cmake --build build --target run-virgl # the 3D device without Venus: everything drawn through the host's OpenGL (virgl), to compare
cmake --build build --target run-std # always with the standard VGA card (software rendering)
```

The kernel is built at `-O2` (with `-g` and frame pointers, so backtraces work); `-DCMAKE_BUILD_TYPE=Debug` builds it at `-O1` for stepping
through it in gdb, and `-DTCOS_KERNEL_OPT=-O3` (or any level) chooses one outright.

`run-gl` needs QEMU built with virglrenderer and a host OpenGL stack; Venus (`venus=on,blob=on,hostmem=2G`, given whenever QEMU's
virtio-gpu-gl has the `venus` property; `-DTCOS_QEMU_VENUS=OFF` leaves it out, `-DTCOS_QEMU_HOSTMEM=` sizes it) also needs
virglrenderer built with Venus and a host Vulkan driver. The kernel's 3D device then draws through the host's Vulkan, with no
translation to OpenGL on the host. `scripts/qemu-debug.sh` and `scripts/gdb-proxy.py`
take `QEMU_GPU=gl` (Venus when QEMU has it, else virgl), `virgl` (virgl only), `virtio` (virtio-gpu, software rendering), `std` (Bochs VGA, software rendering) or the default
`auto`. Without a 3D engine everything falls back to the software renderers.

Every x86_64 launcher (the cmake targets, `scripts/qemu-debug.sh`, `scripts/gdb-proxy.py`, the test scripts) gives the guest this machine's
own CPU, `-accel kvm -cpu host`, whenever the user can open `/dev/kvm`: the guest sees every instruction set extension the hardware has and
runs at hardware speed. Without KVM they fall back to QEMU's software CPU, 10-30 times slower. `QEMU_ACCEL=tcg` forces that in the two
scripts (under KVM `scripts/gdb-proxy.py` can set at most four breakpoints at once, the CPU's debug registers).

The VM has an Intel HD Audio card (`ich9-intel-hda` with an `hda-duplex` codec) played through the host's sound server: PipeWire,
else PulseAudio, ALSA or SDL. `QEMU_AUDIO=<driver>` in the scripts (`-DQEMU_AUDIO_DRIVER=<driver>` for the cmake targets) picks
another `-audiodev` driver; `QEMU_AUDIO=wav` records to `audio.wav` in the build directory to check without speakers.

Host tests build with ASan and UBSan and run with `tests/run_host_tests.sh <TestName>`.

## AArch64 (work in progress)

Any ARM64 machine with UEFI firmware is the target. The first milestone is a bootable `BOOTAA64.EFI` holding the portable layers
(console, RAM, allocator, ACPI tables, the SPCR debug UART, the firmware framebuffer). Exception vectors, the GIC (v2 and v3, from the
ACPI MADT), the generic-timer tick and the preemptive thread scheduler run on the boot core, at EL1 or EL2 (checked in QEMU with
`-machine virt[,virtualization=on][,gic-version=3]`). The other cores start through PSCI `CPU_ON` (SMC or HVC as the FADT says) and copy the boot core's MMU setup (checked with `-smp 4`). With an IOMMU the PCIe bus (ECAM) is listed, and
an SMMUv3 keeps its devices in their own memory (tried in QEMU only: [docs/Iommu.md](docs/Iommu.md)). Floating-point state across switches and the drivers are still to port before the rest of the OS can join this image.

Needs `clang` (aarch64 target), `lld-link` (rustup's `rust-lld` works), mingw-w64's libstdc++ headers, `qemu-system-aarch64` and AAVMF:

```
cmake -S . -B build-aarch64 -DTCOS_ARCH=aarch64 -G Ninja
cmake --build build-aarch64 --target run   # QEMU "virt"; the log appears on the serial console in your terminal
```

### Raspberry Pi 400 (and Pi 4), BCM2711

The AArch64 image runs on a Pi 400 / Pi 4 with the Raspberry Pi UEFI firmware (ACPI mode, GICv2). When the ACPI tables say the machine is one, the boot checks the
board through the VideoCore mailbox, starts the V3D 4.2 core and the HEVC decoder block. Sources: `src/Hardware/Platform/RaspberryPi` (SoC map, board decoding,
mailbox and firmware services: clocks, temperature, GPU memory, EDID), `src/Hardware/GraphicsProcessingUnit/Broadcom` (V3D registers, page table, bring-up and
control-list job submission, `RaspberryPiGpu` telemetry), `src/Hardware/VideoCodec/Broadcom` (HEVC block registers, bring-up, `BroadcomVideoEngine`).
Tests: `tests/run_host_tests.sh RaspberryPiTest` (simulated firmware and register files). None of it has run on a real board yet.
V3D frames and draws: `V3dFrameBuilder`/`V3dRenderer` build the binner and renderer control lists (clear, load, store of a 32-bit color and optional float depth
target), `V3dDrawEmitter` the draw state, shader state record and draw packets, and `V3dQpu` + `V3dShaders` assemble the QPU programs of the built-in
coloured-vertex pipeline (coordinate, vertex and two fragment shaders). Packet layouts are generated by `scripts/gen_v3d_packets.py` from Mesa's `v3d_packet.xml`;
the host test checks the bytes against an independent packer, and `scripts/qpu_oracle/verify.sh` decodes every shader instruction with Mesa's own `qpu_pack` and packs it
again. The list, draw, shader and self-test code uses no floating point (floats are passed as bit patterns; `V3dFloat.hpp` converts for the host-side device and tests), so it is
in the AArch64 image: on a Raspberry Pi the boot renders a 128x96 frame on the V3D (clear plus one triangle through the built-in QPU programs), reads it back, counts the
pixels (`V3D self test: ...` in the boot log) and shows it in the top left corner of the screen. None of it has run on a V3D: the pipeline hazards, the VPM layout and the shader
record are taken from Mesa's v3d compiler and driver by reading, not by running.
`V3dGraphicsDevice` (`src/Graphics/Graphics3D/V3d`) is the `IGraphicsDevice` on top of them: buffers and images in GPU memory (`IV3dGpuMemory`; `V3dSystemMemory` takes it
from the OS allocator through the VideoCore bus alias), shader modules that name a QPU program (`ShaderModuleDesc::qpu_program`), one frame per render pass, and `present`
to the display. It runs only the built-in coloured-vertex pipeline; other pipelines are refused so a caller can fall back to the software device. It is not wired into the
AArch64 image or the desktop yet (it works with floats; the image does not).
Not done: QPU code for shaders other than the built-in ones (there is no compiler), the HEVC slice command stream (so HEVC still decodes on the CPU), H.264 on the VPU (needs the firmware's VCHIQ service), and the Pi 400's PCIe/xHCI keyboard, GENET Ethernet, Wi-Fi and SD (EMMC2) drivers.

## RISC-V (work in progress)

Any RV64 machine with UEFI firmware (and SBI, which every RISC-V UEFI platform has) is the target. LLVM cannot emit RISC-V PE/COFF, so
the image is linked as a position-independent ELF with `ld.lld` and `scripts/elf2efi.py` rewrites it as a PE32+ `BOOTRISCV64.EFI` (machine
`0x5064`, base relocations from the ELF's relative relocations), the way EDK2's GenFw does. The first milestone matches the AArch64 one: the
portable layers (console, RAM, allocator, ACPI tables, the firmware framebuffer), supervisor trap handling, the SBI timer tick, the preemptive
thread scheduler, and the other harts, which start through SBI `hart_start` (the boot hart comes from the firmware's `RISCV_EFI_BOOT_PROTOCOL`
and the harts from the ACPI MADT RINTC entries; the timebase from the RHCT). Console output through SBI is only enabled for a kernel panic,
because it usually reaches the same serial port as the UEFI text console. With an IOMMU the PCIe bus (ECAM) is listed, and the RISC-V
IOMMU keeps its devices in their own memory (tried in QEMU only: [docs/Iommu.md](docs/Iommu.md)). PLIC/APLIC/IMSIC interrupts and the drivers are still to port before the rest of the OS can join this image.

Needs `clang` (riscv64 target), `ld.lld` (rustup's `gcc-ld/ld.lld` works), Python 3, mingw-w64's libstdc++ headers, `qemu-system-riscv64` and
the edk2 `RISCV_VIRT_CODE.fd`/`RISCV_VIRT_VARS.fd`:

```
cmake -S . -B build-riscv64 -DTCOS_ARCH=riscv64 -G Ninja
cmake --build build-riscv64 --target run   # QEMU "virt"; the log appears on the serial console in your terminal
```

## LoongArch (work in progress)

Any LA64 machine with UEFI firmware is the target. Like RISC-V, LLVM cannot emit LoongArch PE/COFF, so the image is a position-independent ELF
linked with `ld.lld` (`scripts/loongarch64-uefi.ld`) and rewritten by `scripts/elf2efi.py` as a PE32+ `BOOTLOONGARCH64.EFI` (machine `0x6264`, base
relocations from the ELF's `R_LARCH_RELATIVE`). It is built for the soft-float LP64S ABI, and holds the same first milestone as the RISC-V image:
the portable layers (console, RAM, allocator, ACPI tables, the firmware framebuffer), exception handling (`src/Arch/LoongArch64/Trap.S`: one
page-aligned `CSR.EENTRY`, registers saved in a `kernel::Frame`, `BREAK` as the yield), the per-core timer tick (`CSR.TCFG`, frequency from CPUCFG 4/5),
inter-processor interrupts and the preemptive thread scheduler, and the other cores, which are started the way the firmware parks them: entry
address and context in the IOCSR mailbox, then an IPI (cores come from the ACPI MADT CORE_PIC entries). The debug UART for a kernel panic comes
from the ACPI SPCR table. The JIT has a LoongArch back end (`LoongArch64Backend`), and ELF / PE programs for LoongArch are recognised and bound to
the Linux system-call interface (generic numbering, `syscall 0`, number in a7).

Not done: UEFI hands over in direct address translation (no page permissions), so the JIT's W^X is not enforced and user mode (PLV3) is not set up;
no LoongArch guest emulator (`needs_emulation` programs for LoongArch cannot run on other hosts yet); no EIOINTC/PCH-PIC interrupt controllers, PCIe
or drivers. The image has been built and its exception, timer, IPI and second-core code run on QEMU without firmware (`tests/loongarch_boot.sh`), but it has
not been booted through a LoongArch UEFI firmware (none is installed here) or on real hardware.

Needs `clang` (loongarch64 target), `ld.lld` (rustup's `gcc-ld/ld.lld` works), Python 3, mingw-w64's libstdc++ headers, `qemu-system-loongarch64` and
the edk2 `QEMU_EFI.fd`/`QEMU_VARS.fd` (`/usr/share/edk2/loongarch64`):

```
cmake -S . -B build-loongarch64 -DTCOS_ARCH=loongarch64 -G Ninja
cmake --build build-loongarch64 --target run   # QEMU "virt"; the log appears on the serial console in your terminal
tests/loongarch_boot.sh                        # firmware-free check of the exception / timer / IPI / second-core code
tests/run_host_tests.sh LoongArch64JitTest     # the JIT back end, run under qemu-loongarch64
```

## Debugging in QEMU

The build splits the debug symbols into `<build>/BOOTX64.debug` and strips `<build>/BOOTX64.efi`, so the boot image fits QEMU's
folder-backed FAT drive. Load `BOOTX64.debug` in the debugger; the stripped image carries a GNU debug link to it.

`scripts/gdb-proxy.py` rebuilds `BOOTX64`, starts QEMU frozen at reset with a gdbstub on :2159 and bridges gdb to it. It
rewrites software breakpoints to hardware ones, so breakpoints set before OVMF has loaded the image still work. OS output
appears on gdb's stderr and in `<build>/debugcon.log`.

```sh
gdb -ex 'symbol-file build/BOOTX64.debug' -ex 'target remote | scripts/gdb-proxy.py' \
    -ex 'break kernel_main' -ex continue
```

## CLion

`.run/Debug TheoryCraftOS.run.xml` is a *GDB Remote Debug* configuration using the command above. Select **Debug
TheoryCraftOS** in the run dropdown (not the auto-generated `BOOTX64` entry, which tries to run the `.efi` natively) and
press Debug. QEMU opens and the debugger is paused at reset; press Resume. Use the **QEMU** configuration to just run the OS.
Set the debugger to GDB (the bundled one works). If the symbol path is wrong for your build directory, edit it in the
configuration.

## License

GNU Affero General Public License v3.0 or later - see [LICENSE](LICENSE). Every source file carries the standard notice.
