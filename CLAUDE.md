# TheoryCraftOS

## Goal
The goal of this project is to produce a Computer Operating system with the following key features.
- High stability
- High performance
- High Concurrency
- Mega Kernel (Most common feature built into kernel instead of userland)
- Simple desktop user experience
- Run applications from Linux or Windows by emulating SYSCALL interface and any needed usermode libraries.
- Run applications compiled for different architectures by using a binary recompiler.
- Support a wide range of x86, ARM, and RISC-V hardware.
- Support Hardware accerlators and special instructions whenever possible.

## Navigating the code with graphify

The repository is large, so find code through the graphify knowledge graph (`graphify-out/graph.json`, kept current by the git hooks;
it is not committed) before reading or grepping raw files:

- Start every question about where something lives, how a subsystem works, or what touches what with `graphify query "<question>"`
  (or the graphify MCP tools). Use `graphify explain "<symbol or concept>"` for one node and its neighbours, `graphify path "<A>" "<B>"`
  for how two pieces connect, and `graphify section "<heading>"` to read a section of a doc in `docs/` without opening it.
- Before changing a shared class, interface or syscall, use the graph to find its callers, implementers and tests, so a change to one
  layer is carried through every layer that depends on it (kernel service, user-mode DLL or library, tests).
- Read raw files only for the lines the graph pointed to. Use grep for literal text the graph does not model: string constants,
  error messages, syscall numbers, `.def` ordinals, CMake options, generated files.
- Use `graphify-out/GRAPH_REPORT.md` only for broad architecture questions that query/explain/path do not answer.
- If `graphify-out/` is missing or a result is clearly stale, run `graphify update .` (AST only, no API cost) and query again. Run it
  after a large change too, so the next query sees the new code.
- Put these rules in the prompt of every subagent that explores code.
- Skip the graph when the target is already known: a file and line from a compiler error, a test failure or an earlier read.

## Running the OS in QEMU

Start every unattended boot with `scripts/qemu-run.py`, never with `qemu-system-x86_64`, `cmake --build ... --target run` or `timeout`
piped into grep. The run targets open a window, read the terminal and never end by themselves, so a raw run hangs or misses its output.

- It boots a build's machine (`--build-dir`, `--target run-std|run|run-gl|run-virgl`) headless and ends it when the run is decided: a
  line matching `--until` (passed) or `--fail` (failed), a kernel panic or a reset (crashed), a silent debug console for `--idle` seconds
  (hung: every CPU's registers go to `<build>/qemu-hang-dump.txt`), or `--timeout`. Exit status: 0 passed, 1 failed, 2 timed out, 3 hung,
  4 crashed, 5 not started.
- An autorun build (`TCOS_AUTORUN`), the App Manager and winget selftests, and a Wine test build end the machine themselves when their
  program ends (`hardware::QemuTestExit`, through an orderly shutdown that flushes the disks), so they need no `--until`.
- It prints one summary line, then the lines `--grep` picks and the last `--tail` lines. Read `<build>/debugcon.log` for the rest.
- One run per build directory at a time (it takes a lock). For parallel runs use another worktree or build directory.
- A run longer than about 90 seconds goes in the background (`run_in_background`), not in a foreground command with a short timeout.
- Example: `scripts/qemu-run.py --make --until 'autorun: ended' --grep '^forktest'`.

## Running the OS on real hardware

`scripts/hil-run.py run` boots a build on the real test machine through a KVM over IP (GLKVM or PiKVM), with the options, the summary and
the exit statuses of `scripts/qemu-run.py`. See [docs/HardwareTesting.md](docs/HardwareTesting.md).

- It restarts that machine, so try the change under QEMU first, and run it only when the user wants a run on the hardware.
- Never pass `--internal-disks` unless the user asks for it: it lets the OS write to the machine's own disks.
- The login is the user's: if the session has ended, ask them to run `scripts/hil-run.py login` in a terminal.
- A run takes minutes (a 2 GB upload first), so start it in the background.

## Compatibility layers are implemented to completion

The Windows and Linux userlands (ntdll, kernel32, user32, gdi32, the other system DLLs, Linux syscalls, the vDSO, glibc-facing
behaviour), and the other compatibility surfaces (Direct3D, Vulkan, OpenGL, X11, Wayland, PipeWire, D-Bus, file formats and
protocols), exist so that real programs run unchanged. A half-implemented API is worse than a missing one: the program takes a path its
authors never tested and fails far from the cause.

- Implement each function, syscall, flag, message, interface method or structure field the work touches to its full documented
  behaviour, matching the reference implementation (Windows, Linux, the specification), including its error codes, edge cases,
  out-parameters, `GetLastError`/`errno` values, alignment and structure sizes, and the 32-bit and 64-bit variants.
- Do not leave stubs, `TODO`s, `return STATUS_NOT_IMPLEMENTED`/`-ENOSYS`, or "succeed and do nothing" bodies on purpose to finish
  sooner. A stub that reports success is the worst case: never fake success for something that did not happen.
- If a feature needs a layer below it that does not exist yet (a kernel service, a driver, a syscall), build that layer as part of the
  same task rather than stopping at the boundary.
- When the whole of an API family is too large for one change, finish a coherent part of it completely (every function in it, every
  flag of those functions) instead of touching many functions shallowly.
- Only when something truly cannot be done in this environment (it needs hardware, firmware or a licence that is not available)
  return the real error code that Windows or Linux returns for an unsupported request, add a comment saying why, and list it in the
  final report and in the relevant memory/notes as an open gap. Never hide it.
- Verify against the reference: Wine's conformance tests, the Linux behaviour (LTP, real binaries), or a host test comparing with the
  real implementation, and real programs run under QEMU. "It compiles" or "the program got further" is not done.

## Memory safety

Write new code so that memory errors cannot happen, not so that they are unlikely:

- Own memory with containers and smart pointers: `UniquePointer`/`SharedPointer`, `ByteBuffer`, `String`, and the `ObjectContainer` types, all allocator-backed. Never write `new`, `delete`, `malloc` or `free` in application code. Reuse an existing class before adding one.
- Pass memory around as `ArrayView`/`ConstByteView`, `StringView`, `ByteReader` and `ByteWriter`, not as a pointer plus a length. A raw pointer is acceptable only as a non-owning, non-null reference to a single object, or at a hardware or ABI boundary (MMIO, DMA descriptors, the JS cell layout).
- Use the bounds-checked accessors (`operator[]`, `subview()`, `first()`). Use `try_get()`, `try_subview()` or `ByteReader` where the input is untrusted, and handle failure.
- Prefer range-based `for` loops. Use an index loop only when the index itself is needed (parallel arrays, offsets, reverse or strided walks).
- Check arithmetic on sizes and offsets that come from input before using it (`n > limit - size` instead of `size + n > limit`). Growth loops must not be able to wrap.
- Do not use `const_cast` to write into a buffer you own. Add a writable accessor instead, such as `ByteBuffer::writable_view()`. Do not use C string or memory functions (`strcpy`, `sprintf`, raw `memcpy`); use the view `copy_from`/`fill` methods.
- Keep every `reinterpret_cast` in one small helper with a comment saying why it is safe (alignment, lifetime), and don't scatter casts through logic code.
- New decoders and parsers need truncation and bit-flip cases in their host tests. Run them with `tests/run_host_tests.sh <TestName>`, which builds with ASan and UBSan, and fix any sanitizer report.

## Error handling

Report errors through return values, not exceptions, wherever the requirements allow it:

- Return a `bool`, a status or error enum, an `Optional<T>` (`Utility/Optional.hpp`) or a small result struct, and have the caller
  check it. Mark such functions `[[nodiscard]]` so an ignored failure is a compiler warning.
- Kernel-mode code must never throw. The kernel is built with `-fno-exceptions` and has no unwinder, so `throw`, `try`/`catch` and
  anything that relies on them (library calls that throw, a throwing `operator new`) are not allowed there. Handle the failure, pass it
  up, or, if the state is unrecoverable, panic.
- Use exceptions only in user-mode code where a requirement demands them, such as an emulated ABI or third-party code whose contract is
  defined in terms of them. Keep them inside that boundary and turn them into return values before they reach kernel code.
- Mark error-path branches with the C++20 `[[unlikely]]` attribute, so the compiler lays out the success path as the straight-line,
  fall-through code and moves the failure handling out of the way. This applies to any branch that tests a condition and then returns
  an error code, an empty `Optional`, `false` or `nullptr`, or panics: failed allocations, bad arguments, bounds and overflow checks,
  truncated input, a failed call being passed up.

  ```cpp
  if (!buffer.try_resize(size)) [[unlikely]] {
      return Status::OutOfMemory;
  }
  ```

  Use the attribute itself, not `__builtin_expect` or a new macro. Put it only on branches that really are rare: an outcome that is
  part of normal operation (end of file in a read loop, a cache or lookup miss, would-block on a non-blocking handle, a timeout that
  is polled for) is not an error path and gets no hint. Do not use `[[likely]]` to say the same thing from the other side.

## Branchless code

Prefer branch-free code where a condition only chooses between values, above all in hot paths and inner loops (codecs, pixels and
audio, hashing, parsing, schedulers, allocators, emulators). A branch the CPU cannot predict costs 10 to 20 cycles and stops the
compiler from vectorizing the loop.

- Write selections so the compiler can emit a conditional move (`cmov`, `csel`): compute both values, then pick one with a simple
  ternary (`x = a < b ? a : b;`). Both sides must be cheap, free of side effects and safe to evaluate: no calls, and no load that is
  only valid on one side.
- Use arithmetic in place of small branches: `count += value == wanted;`, `mask = 0 - uint32_t(condition)` then
  `(a & mask) | (b & ~mask)`, `(n + align - 1) & ~(align - 1)` for a power-of-two alignment. Use unsigned types where the
  arithmetic may wrap.
- Merge range checks on unsigned values (`uint32_t(c - '0') < 10`), and join cheap conditions with `&` and `|` on `bool` values when the
  right side is safe to evaluate whatever the left side is. Keep `&&` and `||` when the left side guards the right (null, bounds).
- Replace `if`/`switch` chains that map a value to a value with a `constexpr` lookup table, indexed within its bounds.
- Use compiler builtins for bit work instead of loops: `__builtin_ctzll`, `__builtin_clzll`, `__builtin_popcountll`, `__builtin_bswap32`,
  `__builtin_add_overflow`. `ctz` and `clz` are undefined for zero, and popcount can become a library call without the target's
  instruction enabled.
- Move conditions out of loops: test what does not change once, before the loop, and handle edges and tails separately, so that the
  body is straight-line code.
- Use SIMD compares and blends, min/max and saturating instructions for data-parallel work. Keep intrinsics in one small helper per
  operation, with a portable version for the other architectures. Anything above the architecture's baseline needs a run-time CPU
  feature check, made once outside the loop, and a context where the kernel saves those registers.

Where a branch is the better choice:

- Error paths, bounds checks and other well-predicted branches stay branches, with `[[unlikely]]` as described under Error handling.
  Never drop a check to make code branchless.
- Keep a branch that skips expensive work (a cache miss, a division, a call, a lock).
- Keep code readable: outside hot paths, a plain `if` is better than a bit trick. Comment any trick that is not obvious.
- The compiler decides in the end, and may turn a ternary into a branch or a branch into a conditional move. In hot code, check the
  generated assembly and measure before and after, at the optimization level the file is built with. Keep the version that is faster.
- Comparisons of secrets (keys, MACs, padding) must be constant-time whatever their speed: use `crypto::equal_constant_time`.

## Concurrent data structures

Shared state touched by more than one core, thread or interrupt handler goes in one of these, not in a bare container, a hand-rolled
atomic dance, or a raw `SpinLock` wrapped around ad-hoc fields. Pick the lightest one that fits:

- `Hive<T>` (`ObjectContainer/Hive.hpp`): the container for objects that other code holds pointers to (tasks, connections, buffers,
  descriptors). O(1) insert and erase, and elements never move, so a pointer stays valid until that element is erased. Prefer it over
  `List`/`Array` plus indices whenever references must survive other insertions and removals.
- `Concurrent*` containers (`ObjectContainer/Concurrent/`: queue, stack, list, dictionary, priority queue, ...): the default for shared
  collections with short operations. They are `Synchronized` wrappers, so every access takes a `SpinLock`: never call back into the same
  container from inside `with()`/`for_each()`, and copy values out instead of keeping references past the lock.
- `Synchronized<T>` / `AtomicSharedPointer<T>` (`Synchronization/`): a single shared value or a swappable `SharedPointer` that readers load
  a private copy of. Use these before writing a new lock-protected class.
- RCU (`Kernel/Rcu.hpp`, shaped after C++26 `<rcu>`): read-mostly data that is read far more often than it changes (routing and lookup
  tables, registries, configuration). Readers use `RcuReader` and never block or write; the writer publishes a new version with
  `rcu_assign_pointer`, retires the old one (`RcuObjectBase`, `rcu_retire`) and it is freed after a grace period. Readers must not sleep
  inside the section. Use `rcu_dereference` on the published pointer.
- Hazard pointers (`Kernel/HazardPointer.hpp`): safe reclamation for lock-free structures where readers follow pointers to nodes that
  another core may unlink (`HazardDomain`, `HazardGuard::protect`, `HazardDomain::retire`). Use them when readers must hold a few
  individual nodes for a short time, or when a reader may stall (preemption, interrupt) and must not hold back all reclamation, which RCU
  would. Keep guards short-lived: slots are fixed in number.

Guidance:

- Do not free (or reuse) an object that a lock-free reader might still see. Retire it through RCU or a hazard domain; never `delete`
  it right after unlinking.
- Both RCU and hazard pointers work from threads, interrupt handlers and early boot, with no allocation and no interrupt masking, so use
  them on paths that must not take a `SpinLock`.
- Do not reach for lock-free code when a `Concurrent*` container is fast enough. Add a lock-free structure only where profiling or a
  context (interrupt handler, hot read path) demands it, and keep the memory-safety rules above.
- New concurrent code needs a host test that exercises several threads (see `tests/HiveTest.cpp`, `tests/RcuTest.cpp`,
  `tests/HazardPointerTest.cpp`; `src/ConcurrentDemo.cpp` shows the containers in use). Run it with `tests/run_host_tests.sh <TestName>`.

## Cache-friendly code

A miss to main memory costs 100 to 300 cycles, far more than the work most loops do per element. Lay out data and order accesses so
that each cache line fetched is used fully, and so that cores do not take lines away from each other. These rules matter most in hot
paths (schedulers, allocators, interrupt and syscall paths, page tables, network and storage queues, codecs, emulators, the binary
recompiler, rendering); elsewhere, keep the simpler layout.

Lines are 64 bytes on current x86 and most ARM and RISC-V cores, but 128 bytes on some ARM cores (Apple M-series, some Neoverse
parts), and the adjacent-line prefetcher on x86 effectively pairs lines. Take the size from `Utility/CacheLine.hpp`, never a literal
`64` or `128`: `kCacheLineBytes` (64) to keep data used together in one line and for `static_assert`s that a hot structure fits,
`kCacheLineSeparation` (128) to keep data written by different cores apart, and `cache_line_round_up`/`cache_line_round_down`.
Do not use `std::hardware_*_interference_size`: its value differs between compilers and is not ABI stable. An object aligned to
`kCacheLineSeparation` must live in static storage or in memory allocated with that alignment, since allocator metadata is only
64-byte aligned.

### Layout

- **Cache-line alignment.** Align structures that are read or written as a unit (per-CPU data, queue heads, lock words, descriptor
  rings, hot lookup-table entries) to the line size with `alignas`, so that one object never straddles two lines and costs two misses.
  Allocators must honour that alignment for such types (see allocation below). DMA buffers also need line alignment so that cache
  maintenance on one buffer never touches a neighbour.
- **False sharing prevention.** Data written by different cores must not share a line, or every write bounces the line between
  them even though the cores touch different bytes. Give each per-CPU or per-thread counter, statistic, queue head/tail and lock its
  own line (`alignas` plus padding), split producer-owned and consumer-owned fields of a queue onto separate lines, and keep a lock
  off the line holding the data that readers access without it. Keep read-mostly fields away from frequently written ones.
- **Cache-line sized structures.** Size hot objects to fit one line (or an exact multiple), and add a `static_assert` on `sizeof` and
  `alignof` so that a later field cannot silently push them over. A 72-byte object costs two lines on every access; trimming it to 64
  halves the traffic.
- **Data structure packing.** Order fields from largest to smallest alignment to remove padding holes, use the narrowest type that
  holds the range (`uint32_t` indices instead of pointers, `uint8_t`/`uint16_t` enums and flags, bit fields for packed flags that are
  not written concurrently), and check the result with `static_assert(sizeof(T) == ...)` or `pahole`. Do not pack with
  `__attribute__((packed))` except at a hardware or ABI boundary: misaligned fields are slow, are not atomic, and fault on some
  targets.
- **Hot/cold data separation.** Put the fields that every operation touches together at the front of the structure, in the first
  line, and move rarely used ones (debug names, statistics, error state, configuration read once) into a separate cold structure
  reached through a pointer or a parallel array. The same applies to code: mark error and setup paths `[[unlikely]]` (see Error
  handling) and rarely called functions `[[gnu::cold]]` so they leave the hot instruction lines.
- **Structure of arrays.** When a loop reads one or two fields of many objects, store each field in its own array (SoA) instead of an
  array of structures (AoS), so that every byte fetched is used and the loop vectorizes. Keep AoS, or a hybrid of small fixed blocks
  (AoSoA), when each operation uses most fields of one object. Pixel planes, particle and audio channels, emulator register files and
  scheduler run-queue keys are typical SoA candidates.
- **Reduce working-set size.** Keep the data a hot loop touches small enough to stay in L1 or L2: use indices and compact handles
  instead of pointers, smaller element types, bitmaps instead of `bool` arrays, and deduplicated or compressed tables. Avoid
  per-object headers and indirection where a flat array will do. Watch instruction-cache footprint too: do not inline or unroll large
  bodies into many call sites without measuring.

### Access patterns

- **Sequential memory access.** Walk memory in address order with unit stride, so that the hardware prefetcher can stream it. Iterate
  multi-dimensional arrays in their storage order (row by row for row-major data), and prefer contiguous containers (`Array`,
  `ByteBuffer`, `ArrayView`) to node-based ones for data that is scanned. Large strides that are a multiple of 4 KiB alias in the
  cache sets: pad row pitches to avoid it.
- **Cache blocking/tiling.** When an algorithm reuses data in more than one pass (matrix and image operations, transposes,
  convolutions, blits, compressors), split the work into tiles that fit in L1 or L2 and finish all work on a tile before moving on.
  Size tiles from the cache sizes reported at run time (CPUID, the device tree, `/sys` on Linux hosts), not from constants tuned on
  one machine.
- **Cache-friendly linked structures.** Prefer flat arrays, open-addressing hash tables and B-trees (wide nodes of one or a few lines)
  to linked lists and binary trees, whose every step is a dependent miss. When a linked structure is needed, allocate its nodes from a
  pool or `Hive<T>` so that neighbours sit close together, keep the key and next pointer in the node's first line, and store small
  payloads inline. For lists that are walked often, use unrolled lists holding several elements per node.
- **Software prefetching.** Issue `__builtin_prefetch(address, rw, locality)` only where the hardware prefetcher cannot predict the
  address (pointer chasing, hash-table probes, gathered indices, walking a list of objects whose next address is already known), and
  far enough ahead to cover the latency, typically a few iterations or a few hundred cycles. Never prefetch for sequential access
  (the hardware already does), never prefetch inside a loop that already fits in cache, and measure: a wrong prefetch evicts useful
  lines and wastes bandwidth. Prefetching an invalid address is harmless, so no bounds check is needed for the hint itself.
- **Avoid unnecessary writes.** A write makes a line dirty, forces a write-back, and on shared data invalidates every other core's
  copy. Do not store a value that is already there on shared lines (test then set: `if (flag != value) flag = value;`), keep
  statistics per CPU and sum them on read, do not clear memory that will be overwritten anyway, and do not spin with atomic
  read-modify-write operations: spin on a plain load and try the atomic only when it is likely to succeed.
- **Non-temporal stores.** For large writes that will not be read again soon (clearing or copying whole pages, framebuffer and DMA
  fills, bulk copies larger than the last-level cache), use non-temporal stores (`movnti`, `movntdq`/`_mm_stream_si128`, `vmovntdq`,
  ARM `stnp`, `dc zva` for zeroing) so they do not evict the working set. Issue a store fence (`sfence` on x86) before publishing the
  data to another core or device, since these stores are weakly ordered. Keep normal stores for small buffers and data that is used
  right after it is written. Put the intrinsics in one helper per operation with a portable fallback, as for SIMD under Branchless code.

### Allocation

- **Cache-conscious memory allocation.** Allocate objects that are used together from the same pool or arena so they share lines
  and pages, and allocate per-CPU objects from per-CPU pools so that they never share a line with another core's. Use size classes
  that are multiples of the line size for hot, separately written objects, and request alignment explicitly for `alignas` types. Free
  objects back to the CPU that allocated them where possible, and reuse recently freed (still cached) memory first (LIFO free lists).
  Colour slab or page allocations (offset successive slabs by a line) so that objects at the same offset do not all map to the same
  cache set.

### Verifying

- Add `static_assert`s for the size, alignment and field offsets that a layout depends on, so a later edit cannot undo it.
- Measure before and after with hardware counters (`perf stat -e cache-misses,L1-dcache-load-misses,LLC-load-misses` on a Linux
  host, the kernel's PMU support on target), `perf c2c` for false sharing, and `pahole` for padding holes. Keep a change only if it
  measurably helps at the optimization level the file is built with; a layout trick that does not show up in the numbers is not worth
  its complexity.
- Never trade correctness for locality: the memory-safety, bounds-checking and concurrency rules above still apply to padded,
  packed and SoA layouts.

## Filesystem layout

The system filesystem has a fixed layout: `/` is the primary partition, `/EFI` the EFI partition, `/Desktop` (with `Downloads`, `Documents`,
`Pictures`, `Video` and `Audio`) the user's files, `/Windows` and `/Linux` the roots of Windows and Linux processes, and `/AppStore/<App>` the
files each application keeps. See [docs/FileSystemLayout.md](docs/FileSystemLayout.md) and `src/FileSystem/SystemLayout.hpp`.

- Use the constants and helpers in `filesystem::layout` for these places; do not spell the paths out.
- Browser downloads go to `/Desktop/Downloads`, documents to `/Desktop/Documents`, and so on. An application keeps its own files (cache,
  settings, state) under `/AppStore/<Application>/` and nowhere else.
- Do not add top-level folders to `/`. If something does not fit, extend the layout doc and `SystemLayout.hpp` in the same change.

## User interfaces

Every user interface (the desktop shell, the built-in applications, dialogs, new toolkit controls) follows
[docs/UserInterfaceGuidelines.md](docs/UserInterfaceGuidelines.md). Read the sections that apply before writing or changing interface code.

- Everything works from the keyboard alone, and every basic task with single clicks. Standard shortcuts keep their standard meanings.
- Reuse the controls and dialogs in `src/Gui` and `src/Desktop` before adding one. Colours come from `gui::Theme`, sizes follow the font and the display scale.
- Disable what does not apply, make actions undoable or confirm them, and never make a destructive action the default button.
- Run the review checklist at the end of that document before calling an interface change finished.

## Generating images and audio

Use ComfyUI (the `mcp__comfyui__*` tools, e.g. `generate_image`, or `create_workflow` and `enqueue_workflow` for audio) to generate any images or audio the work needs, such as test assets, sample media, and icons.

ComfyUI output defaults to `/mnt/shared`. Look there for generated files, and copy only the ones the project needs into the repository (for example under `tests/data`). Generation is asynchronous, so poll the queue or history until the job finishes before using the result.

## Autonomous Implementation Policy

- For substantial tasks, own the implementation from investigation through verification.
- Do not stop after producing a plan. Start implementing immediately after sufficient investigation.
- Do not ask for approval between routine steps.
- Break large tasks into internal milestones and continue through them autonomously.
- Use subagents when they can independently investigate or review separate parts of the task.
- Build and test after meaningful changes and fix failures before proceeding.
- If a test fails, investigate the underlying cause rather than merely reporting the failure.
- Keep a short progress checklist and update it as milestones are completed.
- Make reasonable, reversible decisions without asking me to choose between minor implementation details.
- Do not stop at a partial implementation of a compatibility API (see "Compatibility layers are implemented to completion").
- Ask questions only for genuinely blocking ambiguity, destructive operations, or decisions with significant architectural consequences.
- Never claim success without verifying the result.
- Before stopping, review the diff, run relevant tests, and list any incomplete work and its cause.
- Once completed, automatically commit the changes to the main branch.

## Completion Criteria

A task is complete only when the requested functionality is implemented, integrated, and validated to the extent possible in the current environment.
