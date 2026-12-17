# The compiler for AMD's XDNA 2 NPU

The NPU of the Ryzen AI 300 and Ryzen AI Max (XDNA 2, PCI 1022:17F0) is an array of small processors, 8 columns of 4 compute tiles, each with its own
memory, program and streams. Its firmware sets tiles up and starts transfers, but it has no operation "multiply these matrices": a driver must bring
machine code for the tiles and a description of the streams between them. `src/Hardware/NeuralProcessingUnit/AMD/Compiler` makes both, in the kernel, when
the NPU starts. Nothing compiled elsewhere is used or shipped.

**State: never run on a real NPU.** It is checked with a simulated array and against the output of AMD's open source tools (below).

## What it computes

Products of 8-bit matrices with 32-bit sums, which is what a language model spends its time on. `NpuTensorDevice` (see [Assistant.md](Assistant.md)) brings
the weights and the vectors into 8 bits; the CPU does the rest of the model. Two programs exist, for up to 8 and up to 64 vectors at a time (answering, and
reading the question). A matrix is cut into strips of 256 columns whose sums come back separately, since each strip has its own scale.

The array works as 16 lanes, two per column: a stream from memory to one compute tile and one back. Half the tiles are idle: reading the matrix from memory is
the limit for this work, and 16 streams are all there are. A tile needs about 720 cycles for 4 KiB of matrix and the stream about 1024 (simulated).

## Parts

| File | What it does |
| --- | --- |
| `Aie2pIsa` | The tile processor's instructions used here: encoding into 128-bit bundles, and the pipeline's timing, which the hardware does not enforce |
| `AieCodeBuilder` | Puts instructions into bundles: blocks by earliest possible cycle, loops overlapped (modulo scheduling) and checked afterwards |
| `AieMatmulKernel` | The program of one tile |
| `AieConfiguration` | Writes the configuration file the firmware loads (PDI) and the instructions of a run (transactions) |
| `AieMatmulArray` | Streams, buffers and locks of the whole array; packs matrices into the tiles' order |
| `../AmdXdnaExecutor` | A firmware context on all 8 columns: heap, programs, runs |
| `../AmdXdnaAccelerator` | The neural unit the rest of the system sees; keeps matrices in NPU order |

When it starts, the accelerator multiplies test matrices with both programs and compares them with the CPU. Only if every sum is right does it say that it computes in
hardware. If a run fails or does not end later, the context is closed and the CPU takes over, until the next boot.

## Trying it on a Ryzen AI 300 or Max

**First under Linux** (kernel 6.14 or later with `amdxdna`, and linux-firmware). This needs only a C++ compiler and tries the compiler without this OS:

```
scripts/amd-npu-check.sh
```

It prints the PCI ID, the NPU firmware's version, and one line per multiplication with the number of wrong sums, the time and the rate, then `PASSED` or `FAILED`.

- `/dev/accel/accel0: Permission denied`: the user must be in the `render` group.
- A buffer is refused: raise the memlock limit (`ulimit -l unlimited`, or `memlock` in `/etc/security/limits.conf`).
- "the command failed" or "no answer": `sudo dmesg | grep -i xdna` says more. The first two multiplications use one tile, so that the output tells a basic
  error from one that needs the whole array.

**Then this OS:**

1. Build as usual: `TCOS_AMD_NPU` is on by default.
2. The firmware comes with the system (`firmware/amdnpu`, on the boot volume). To use another version, put it, unpacked (`unzstd` or `unxz`), on the primary
   partition: `/Linux/lib/firmware/amdnpu/17f0_11/npu_7.sbin` or `npu.sbin` for a Ryzen AI Max (Strix Halo); `17f0_10` for Strix Point and Krackan Point.
3. The boot log should have an `NPU` line that names the firmware file and ends with "test programs right, matrices are multiplied on the NPU". Otherwise it says
   which step failed ("not used: map heap, ..."), with the firmware's status if it gave one.
4. In the Assistant's settings, choose the neural processor; without a choice it takes the first that is there, in the order in [Assistant.md](Assistant.md).

## How it is checked

- `AieCompilerTest`: the programs run on a simulated tile that follows the pipeline cycle by cycle and refuses what the hardware leaves undefined, then whole
  multiplications on a simulated array that reads the same PDI and transaction bytes the firmware gets. The simulator has its own decoder, but was written from
  the same sources as the compiler: a misreading of them could be in both.
- Against AMD's tools (not part of the repository): with `TCOS_AIE_CLANG=<clang of llvm-aie>` the test compares 1107 bundles with AMD's assembler.
  `scripts/aie-reference-check.py` compares all 1400 registers the PDI sets with those AMD's `aiecc` sets for the same array. Both agree. The test holds a hash of the registers.
- `AmdXdnaExecutorTest`: the driver with pretend firmware and the simulated array, and each way it can fail.

## Not done

- XDNA (Phoenix, Hawk Point) has other tiles and needs another program; AIE4 parts too. Intel's NPUs have nothing in common with this: see [IntelNpu.md](IntelNpu.md).
- Only 8-bit products. Activations, normalization and floating point stay on the CPU.
- One context, polled, without PASIDs of its own ([Iommu.md](Iommu.md)), and no power management while idle.
