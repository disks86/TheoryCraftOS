# OpenCL for Windows and Linux programs (OpenCL.dll, libOpenCL)

TheoryCraftOS has one OpenCL 1.2 implementation, in `src/OpenCL/`: an OpenCL C compiler that emits SPIR-V and a runtime that computes on Vulkan compute pipelines. It is reached two ways:

| | Windows | Linux |
|---|---|---|
| Front door | `OpenCL.dll` (`src/Windows/opencl/opencl.c`) | `src/Linux/libopencl/libopencl.c` and `libopencl.a` |
| Built by | the Windows DLL build (`windows_dlls`, CMake + mingw; `opencl` is in `WINDOWS_STUB_LIBRARIES` and imports `vulkan-1.dll`) | `src/Linux/libopencl/build.sh <out> [x86_64 aarch64 riscv64]`: `<out>/<cpu>/libOpenCL.a` (freestanding with `libvulkan.a`) and `<out>/libOpenCL.so.1` (shared, needs `libvulkan.so.1`); CMake target `linux_opencl` |
| Vulkan path | `vkGetInstanceProcAddr` of `vulkan-1.dll` | `vkGetInstanceProcAddr` of the Vulkan driver (`libvulkan.a` or `libvulkan.so.1`) |
| Memory hooks | process heap (`HeapAlloc` / `HeapFree`), weak/compiler helpers from `src/Windows/tcos_memory.h` | `mmap` per allocation (raw Linux system calls on x86-64, AArch64, RISC-V 64, LoongArch 64); weak `memcpy`/`memset` in the static build, the C library's in the shared one |
| Log | `OutputDebugStringA` | standard error |

`src/OpenCL/opencl_platform.h` is the small platform interface (`tcos_cl_alloc`, `tcos_cl_free`, `tcos_cl_vk_proc`, `tcos_cl_time_ns`, `tcos_cl_log`); each front door provides those hooks and includes the runtime (`opencl_core.c`) and compiler (`clc.c`, `clc_emit.c`).

## Hardware acceleration

The runtime creates a Vulkan device from the first physical device with a compute queue family and dispatches every kernel on that device's compute queue. On TheoryCraftOS the Vulkan driver is `vulkan-1.dll` / `libvulkan`, which replays compute dispatch packets through the kernel-mode Direct3D layer (`src/Kernel/Dxgkrnl`, [Direct3DKernelMode.md](Direct3DKernelMode.md)). Every adapter the kernel layer drives is therefore an OpenCL compute device on the same hardware path: the CPU software rasterizer, virgl, SVGA3D, Intel Gen9, Raspberry Pi V3D, Radeon Vega, and the host GPU through Venus. `clGetDeviceInfo(CL_DEVICE_NAME)` returns the adapter's name (`software rasterizer` only when the adapter itself is the CPU renderer). No CPU fallback interpreter exists in the OpenCL runtime: kernels execute as shaders on the Vulkan device.

The compiler and runtime were exercised on the host's real Vulkan drivers (radv and lavapipe) by `tests/OpenCLHostTest.cpp`, and on the OS's Vulkan driver through the kernel emulator by `tests/linux_opencl.sh` (the software rasterizer adapter behind `/dev/dxg`, on x86-64, AArch64 and RISC-V).

## Files

| File | What it is |
|---|---|
| `src/OpenCL/CL/cl.h`, `CL/cl_platform.h` | OpenCL 1.2 API declarations and types. `CL_API_ENTRY` exports the API on Windows (`__declspec(dllexport)` with `CL_API_EXPORT`) and is visibility-default elsewhere. |
| `src/OpenCL/opencl_core.c` | Platform-neutral OpenCL 1.2 runtime: platform and device queries, contexts, in-order command queues, programs and kernels, buffers and sub-buffers, fill/read/write/copy/map/unmap, events, callbacks, `clCreateCommandQueueWithProperties` (`cl_khr_icd` style). Calls Vulkan through a `PFN_vk*` table from `tcos_cl_vk_proc`; one Vulkan device, queue, command pool, command buffer and descriptor pool; host-visible coherent mapped storage buffers; synchronous dispatch with a compute-to-host barrier; pipelines cached per kernel and local work size. |
| `src/OpenCL/clc.h`, `clc_internal.h` | Compiler interface and the AST/types shared by parser and emitter. |
| `src/OpenCL/clc.c` | Preprocessor, lexer and parser for OpenCL C (C99 subset plus OpenCL address spaces, vector types and built-ins). |
| `src/OpenCL/clc_emit.c` | SPIR-V 1.3 emitter: one Vulkan compute module per `__kernel`. |
| `src/OpenCL/opencl_platform.h` | The platform hooks listed above. |
| `src/Windows/opencl/opencl.c` | `OpenCL.dll` platform layer (kernel32 + `vkGetInstanceProcAddr` from `vulkan-1.dll`). |
| `src/Linux/libopencl/libopencl.c`, `build.sh` | `libOpenCL.a` / `libOpenCL.so.1` platform layer and build script. |
| `tests/OpenCLHostTest.cpp`, `tests/opencl_host.sh` | Host end-to-end tests through the development machine's Vulkan driver. `spirv-val` is used during development for the emitted modules. |
| `tests/linux/OpenCLTest.c`, `tests/linux_opencl.sh` | Freestanding Linux test over `libOpenCL.a` + `libvulkan.a` on the kernel's CPU emulator with `/dev/dxg`; one run per CPU. |
| `tests/windows/opencltest.c` | Windows test that loads `OpenCL.dll` by name, compiles and runs the same kernels, and checks the results. |

## Compiler and kernel ABI

`clc_compile` produces one SPIR-V 1.3 compute module per kernel. A kernel's module has:

* `LocalSize` at `ClcKernel::local_size_word_offset` (`1 1 1` in the module); `clEnqueueNDRangeKernel` patches it to the launch's local work size and caches the pipeline for that size. `reqd_work_group_size` is honored (`local_hint`).
* **Storage buffers**: descriptor set 0, binding `n` for the n-th `__global`/`__constant` pointer argument (up to 8 arguments: 4 writable and 4 read-only). The binding is a block `{ int data[]; }` with `ArrayStride` 4, and `NonWritable` for `__constant` and pointers to `const`. The kernel ABI addresses buffers by byte offset and loads/stores 32-bit words; char/short/bool values are extracted or packed with shifts.
* **Push constants**: the scalar and `__local` arguments (one 32-bit word each, vectors component by component), followed by 16 system `u32` words at `ClcKernel::system_offset` (`CLC_SYS_*`: global offset, global size, local size, group counts, work dimension, private-memory base and per-invocation stride, reserved). The block is padded to a multiple of 16 bytes because the OS Vulkan driver's command stream takes push constants as whole 16-byte blocks. `__local` pointer arguments are the byte offset into the workgroup pool.
* **Workgroup memory**: one 32 KiB pool declared as a `[2][4096]` array of `i32`. The two 16 KiB halves keep every array length at or below 4096, the limit of the Vulkan driver's SPIR-V translator, while still providing OpenCL's 32 KiB minimum local memory. Static `__local` variables start at offset 0, `__local` pointer arguments follow, and per-invocation private memory is laid out at `priv_base + LocalInvocationIndex * priv_stride` in the same pool.
* A wrapper loop with a completion flag implements early returns and out-of-range work items. The body is guarded by `get_global_id < global_size` on each axis, so non-uniform work groups (`global_work_size` not a multiple of `local_work_size`) skip the trailing items correctly.
* Helper functions are inlined into the kernel with the same wrapper/flag mechanism. Control flow: `if`/`else`, `for`, `while`, `do`/`while`, `break`, `continue`, `return`. `switch`, `goto` and labels are rejected at parse time with a build log message.

The compiler accepts scalar/vector types up to 4 components (char, uchar, short, ushort, int, uint, float, bool), pointers to global/constant/local/private memory, arrays, structs, initializer lists, casts, the usual arithmetic/comparison/logical/bitwise operators, OpenCL vector constructors and swizzles, math functions (`sin`, `cos`, `sqrt`, `rsqrt`, `pow`, `exp`, `log`, `fabs`, `min`, `max`, `clamp`, `mix`, `floor`, `ceil`, `fma`, etc.) through `GLSL.std.450`, barriers (`barrier`, `mem_fence`), and `atomic_add`/`sub`/`and`/`or`/`xor`/`min`/`max`/`xchg`/`inc`/`dec`/`cmpxchg` on global and local memory. Preprocessor: object/function-like macros, conditionals, includes of the source string, the predefined OpenCL feature macros (`CLK_LOCAL_MEM_FENCE`, `CLK_GLOBAL_MEM_FENCE`, `CLK_IMAGE_MEM_FENCE`, etc.). `-D` and `-cl-std` build options are handled; other options are ignored.

`clBuildProgram` returns `CL_BUILD_PROGRAM_FAILURE` with the diagnostic in `CL_PROGRAM_BUILD_LOG` when parsing or emission fails. `CL_PROGRAM_NUM_KERNELS` and `CL_PROGRAM_KERNEL_NAMES` report the kernels of the program.

## Runtime behavior

* Buffers are backed by Vulkan `VkBuffer`s with `VK_BUFFER_USAGE_STORAGE_BUFFER_BIT` and host-visible, host-coherent `VkDeviceMemory` mapped for the buffer's lifetime. `CL_MEM_COPY_HOST_PTR`, `clEnqueueReadBuffer`, `clEnqueueWriteBuffer`, `clEnqueueCopyBuffer`, `clEnqueueFillBuffer` and `clEnqueueMapBuffer` work on that host mapping; a kernel dispatch is submitted and waited for before returning, so results are visible immediately after `clEnqueueNDRangeKernel` (and events are reported complete).
* Device queries report the adapter's name, vendor `TheoryCraftOS`, type `CL_DEVICE_TYPE_GPU` only when the Vulkan physical device reports a discrete/integrated GPU and `CL_DEVICE_TYPE_CPU` for a CPU adapter (the `CL_DEVICE_TYPE_ALL` query returns the device), max compute units, max work-group size (the Vulkan device limit capped at 256, which is also the kernel's barrier limit), local memory 32 KiB, global memory size, address bits 64, extensions (empty), and OpenCL C version 1.2. Images, samplers, SVM, device-side enqueue, IL, native kernels and program binaries are reported unsupported; their entry points return the documented OpenCL error (`CL_INVALID_OPERATION` / `CL_INVALID_VALUE`).
* `clEnqueueNDRangeKernel` validates dimensions, local sizes against the device limits, arguments, and local-memory footprint (static locals + `__local` arguments + private memory per invocation) against the 32 KiB pool. Out-of-order queues, profiling (`clGetEventProfilingInfo` returns `CL_PROFILING_INFO_NOT_AVAILABLE`), images, sub-buffer copy edge cases beyond bounds checks, and device-side queues are not implemented.

## Not done

* No images, samplers, SVM, device-side enqueue, IL, native kernels, or offline binary compilation (`clCreateProgramWithBinary` returns `CL_INVALID_OPERATION`; `CL_PROGRAM_BINARY_SIZES`/`CL_PROGRAM_BINARIES` return `CL_INVALID_OPERATION`).
* No 64-bit integers (`long`/`ulong`), `double`, `half`, or `cl_khr_fp64`; the compiler reports them as unsupported.
* `switch`, `goto` and labels are rejected; function pointers, variadic functions and recursion are rejected or fail to compile.
* Windows: only the 64-bit `OpenCL.dll` is built. The 32-bit WOW64 library set does not build `vulkan-1.dll` (its handles are 64-bit numbers, [Wow64.md](Wow64.md)), so `OpenCL.dll` is omitted there as well.
* Linux: the shared `libOpenCL.so.1` is built for the development machine's x86-64 C library when the host linker finds `libvulkan.so.1`; freestanding `libOpenCL.a` is built for x86-64, AArch64 and RISC-V.
* Tests: `tests/opencl_host.sh` (host, radv/lavapipe) and `tests/linux_opencl.sh` (emulator, software rasterizer on all three CPUs) pass end to end. `tests/windows/opencltest.c` builds with `tests/windows/build.sh`; it has not been run on a booted TheoryCraftOS in this change (the same runtime and Vulkan driver code it calls is covered by the Linux emulator test).
