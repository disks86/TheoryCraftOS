# The compiler for Intel's NPUs

The NPU of Intel's Core Ultra processors multiplies matrices with fixed hardware: each of its tiles has a DPU, an array of 2048 multipliers for 8-bit numbers, and
a fast memory of its own. There is nothing to program in them. But its firmware does not take "multiply these matrices" either: it takes a compiled network, lists
of descriptors for the DPUs and the copy engine, ordered by barriers, with every address and register worked out beforehand.
`src/Hardware/NeuralProcessingUnit/Intel/Compiler` writes such lists, in the kernel, for each multiplication. Nothing compiled elsewhere is used or shipped.

**State: never run on a real NPU.** It is checked with a pretend NPU and against the structures in Intel's published headers (below).

| Processor | PCI 8086: | Generation | |
|---|---|---|---|
| Meteor Lake, Arrow Lake | 7D1D, AD1D | 37xx, 2 tiles | compiler |
| Lunar Lake | 643E | 40xx, up to 6 tiles | compiler |
| Panther Lake, Nova Lake | B03E, FD3E, D71D | 50xx, 60xx | driver only |

## What it computes

Products of 8-bit matrices with 32-bit sums, which is what a language model spends its time on. `NpuTensorDevice` (see [Assistant.md](Assistant.md)) brings the
weights and the vectors into 8 bits; the CPU does the rest of the model. A matrix is cut into strips of 256 columns, whose sums come back separately since each strip
has its own scale, and into chunks of up to 1024 rows. One chunk of one strip times all the vectors (up to 64) is a step.

To the DPU a step is a 1x1 convolution: the vectors are the pixels of a picture 4 wide, with 256 channels, and each row of the matrix is a filter that makes one
output channel. Scale 1, no bias and 32-bit output give the plain sums.

Steps go round the tiles. Each tile has two sets of buffers (weights, vectors, sums, weight table), so that it computes a step while the next one's numbers are
copied in and the last one's out. Three barriers a step keep the order: *loaded*, *computed* and *stored*. The hardware has few barriers; they are used in turn, and
the firmware sets one up again when its last use is over. With one vector at a time the speed is that of memory, since every weight is read once; with 64 the DPUs
have 64 times the work for the same copies.

## Parts

| File | What it does |
|---|---|
| `Compiler/VpuMatmul` | the shape of a product, where its parts are in memory, the command buffer, the barriers, the weight table |
| `Compiler/VpuProgram.hpp` | what the generations share: the schedule, the buffers on a tile, the copies of a step |
| `Compiler/VpuProgram37xx` | Meteor and Arrow Lake: descriptors, registers, two copy engines |
| `Compiler/VpuProgram40xx` | Lunar Lake: the same for up to six tiles and one copy engine with two lists |
| `IntelNpuAccelerator` | keeps matrices, runs the programs, checks itself at the start |
| `IntelNpuExecutor`, `IntelNpuDevice` | jobs, memory the NPU keeps seeing, the firmware, the MMU |

Meteor Lake's address space has two parts that matter here: the firmware's processors read only below 4 GB, where 511 MB are for programs; the copy engines have
128 GB above, where the matrices are.

## How it is checked

- `tests/VpuCompilerTest.cpp` runs the programs on a pretend NPU (`tests/VpuSim.hpp`), which decodes the bytes by itself and refuses any bit it does not expect. Its
  engines go on in random order, so that a missing barrier shows. Both generations, one to six tiles, sizes around every limit, damaged and shortened programs.
- The same test fills in the structures by name with the firmware headers from Intel's Linux driver (MIT) and compares every byte, if a copy is in
  `build/npu-ref/intel/linux-npu-driver` (it is not part of this tree, and the test says when it is missing).
- `tests/IntelNpuAcceleratorTest.cpp` goes all the way: accelerator, executor, device, MMU tables, pretend firmware, pretend tiles; and what happens when
  the NPU computes wrongly, refuses, hangs or faults.
- At the start of the real thing `IntelNpuAccelerator::start()` multiplies a 3077 x 867 matrix by 1, 11 and 63 vectors and compares with the CPU. If a sum is wrong,
  or the firmware refuses the program, the NPU is not used, and the boot log says why.

**On real hardware, first under Linux** (with its `intel_vpu` driver and firmware loaded, and the user allowed to open `/dev/accel/accel0`, usually by the group `render`):

```
scripts/intel-npu-check.sh
```

It multiplies matrices of growing size through Linux's driver, compares every sum and prints the speed. `--simulate` tries the script itself without an NPU.

Then this system: a normal build (`TCOS_INTEL_NPU` is on by default), which brings Intel's firmware with it (`firmware/intel/vpu`, on the boot volume). A file in `/Linux/lib/firmware/intel/vpu` is used instead of it.

## What is not certain

- 32-bit integer output of the DPU is in the hardware's register description and in the compiler's, but no example among Intel's tests was found that uses it
  for a convolution on 8-bit numbers. If it does not work, the check shows wrong sums, and the next thing to try is output as 32-bit floating point, which holds sums of this size (up to 2^22) exactly.
- On Lunar Lake Intel's compiler today lets the hardware fetch its own descriptors ("workload management"). The programs here use the older way, in which the
  firmware does; its headers still have it, marked as older.
- The pretend NPU has its own decoder, but was written from the same sources as the compiler: a misreading of them could be in both.
- The clock hints are those of a network Intel's compiler has not measured.

## Not done

- Panther Lake and Nova Lake: their DPUs have other registers. The driver starts them; the assistant uses the GPU or the CPU.
- The SHAVE processors, which do everything that is not a convolution, are not used.
- Two jobs at once. Each multiplication waits for the last.
