# GPU scheduling

Every graphics device that more than one user draws on has a GPU scheduler in front of it. It decides whose work the GPU gets next, so
that programs share the GPU fairly, a program that draws a little is not held up by one that never stops, and the desktop keeps its
frame rate under load. On a GPU that schedules by itself (hardware-accelerated GPU scheduling) the scheduler hands that job to the GPU
and only sets its policy.

| File | What it holds |
|---|---|
| `src/GpuScheduler/GpuTypes.hpp` | clients, classes, the configuration, the hardware-queue interface, the statistics |
| `src/GpuScheduler/GpuFairQueue.hpp` | which client goes next, in both modes (no locks; the owner locks) |
| `src/GpuScheduler/GpuScheduler.hpp` | `IScheduler`, the locked `Scheduler<Lock>`, the gate |
| `src/GpuScheduler/GpuThread.hpp` | the calling thread's client (`kernel::Thread::gpu_*`), `ActingFor`, the clock |
| `src/Graphics/Graphics3D/ScheduledDevice.hpp` | the device wrapper every thread goes through (`RenderNode` puts it on the GPU's device) |
| `src/Kernel/Dxgkrnl/Adapter.cpp` | Direct3D's contexts as the scheduler's entities (`pump_one`) |
| `src/Kernel/Dxgkrnl/SchedulerLock.hpp` | the Direct3D kernel's lock as a gate of the scheduler |
| `tests/GpuSchedulerTest.cpp` | host test: policy on simulated time, a model check, threads at the gate, a simulated GPU with queues (ASan+UBSan and TSan) |
| `tests/DxgkrnlTest.cpp` `test_gpu_scheduling`, `test_gpu_hardware_scheduling` | the Direct3D layer on the scheduler, in both modes |
| `tests/windows/gpuschedtest.c` | two processes sharing the GPU on the real kernel (`tests/d3d12_qemu.sh gpuschedtest`) |
| `DXGK_SLICES=1 DxgkrnlTest` | the whole Direct3D kernel suite again with every stream run in slices (`tests/run_host_tests.sh DxgkrnlTest` runs both) |

## Who is scheduled

- A **client** is who the GPU's time is shared between: a process (its id), or a kernel thread that draws on its own, such as the
  desktop's renderer or a browser canvas (`kThreadClient | thread id`). A process does not get more by having more threads, devices or
  queues.
- An **entity** is one queue of work that somebody else runs: a Direct3D context (Direct3D 8 to 12, Vulkan and the Linux libraries
  all reach the GPU through the Direct3D layer's contexts). The layer's worker thread asks the scheduler which entity goes next, runs
  one submission of it and reports what it cost.
- The **gate** is for threads that call the device themselves: the desktop's renderer and the Direct3D worker while it
  runs an entity's work. OpenGL (and WebGL) draws reach the device as a Dxgkrnl context's command stream, run by the worker. `ScheduledDevice` lets one thread into the device at a time, as the drivers need. When it leaves, the waiting
  thread of the client the scheduler picks goes next, not the one that came first.

Entities and the gate use the same accounts, so a process that has used a lot of the GPU through Direct3D is also behind at the gate.
The time a piece of Direct3D work took (the replay of its command stream and the device's part) is charged once, by the worker; the
gate does not charge it again (`gpusched::ActingFor`), and the time the worker stood at the gate behind other clients is taken off.

## Software mode

The devices in the tree run what they are given, one submission at a time, so the scheduler orders the work. What a piece of GPU work
costs is not known until it has run, so the policy is start-time fair queueing on measured time:

- Every client has a **virtual time** that moves on by the cost of its work divided by its weight. Of the clients that have work, the
  one with the least virtual time goes. The host test measures 1.00 between two programs whose pieces differ in size by ten, and 1.00
  between a process with eight contexts and one with a single context.
- **Classes** are Windows' (`D3DKMT_SCHEDULINGPRIORITYCLASS`): Idle, BelowNormal, Normal, AboveNormal, High, Realtime. The four in the
  middle share by weight (50 : 100 : 200 : 400). Realtime goes before them and Idle after them.
- **Nothing waits for ever.** A client that has waited longer than its class allows (`Config::max_wait_ns`: 50 ms for High up to 2 s
  for Idle) while a higher band is served goes next. Under a Realtime load a Normal client still gets a turn every 200 ms, and Idle
  work behind a saturating load one every 2 s. Inside the weighted classes the shares already give every client its turns.
- **Idle work waits for quiet.** Queued work of an Idle client starts only when every other client has been quiet for
  `idle_grace_ns` (5 ms). Work is not preempted, so otherwise a program that draws piece after piece would find an Idle piece in the
  short gap after each of its own: on the real kernel a program kept 48% of its solo rate next to an Idle process without the grace
  time, and keeps all of it with it. A thread that waits for Idle work (a lock, a fence wait) gets it at once.
- **The foreground program** has three times its weight. The desktop reports the process of the active window
  (`Desktop::set_gpu_foreground_hook`, from the Windows, X11 and Wayland sessions' `window_process`).
- **Interactive programs go first without a special rule.** A program that draws a little each frame has used less than its share, so
  its virtual time is behind and it goes as soon as the piece in progress ends. A client that comes back after doing nothing starts at
  most `wake_credit_ns` (8 ms) behind the client being served, so sleeping does not save up a long stretch of the GPU.
- **A realtime context** (Direct3D 12's `GLOBAL_REALTIME` queues) goes before every other process's work and before its own
  process's other contexts. The others still get their turns by the wait bound. Its work is in the statistics but is not counted
  against its process's share.
- **Inside a process** the context with the highest priority goes first (-7 to 7), and contexts of the same priority take turns.
- **A context's weight priority** (also -7 to 7) counts against other processes: its work is charged to its process as less or more
  than it took, by a factor of two for every 3.5 steps. Work at 4 gets about 2.2 times a share, at -4 about 0.45.
- The desktop's render thread is a High client (`gpusched::set_thread_class` in `gui::RenderLoop`), so windows, the pointer and the
  taskbar are drawn ahead of the programs' shares.

The clock is the time stamp counter. Before it is calibrated every piece costs nothing and clients simply take turns.

Work on the device is not preempted: the unit at the gate is one device call. In the Direct3D layer a long command stream runs in
**slices**. Between two passes, once it has run for 4 ms and somebody is waiting (another context has work, or a thread stands at the
layer's lock with a submission to queue), the stream runs what it has recorded on the device and stops. It stays at the head of its
queue and goes on from there when the scheduler picks its context again (`Adapter::run_stream`, `dxgk::set_stream_slicing`). A stream
alone on the GPU runs in one piece.

A **pass** that draws for longer than a slice is split the same way, after one of its draws (`StreamRunner::split_pass`): the
device's pass is ended and what was recorded runs. When the stream goes on, the walk starts again at the pass's `BeginPass`. The
pass is opened without its clears, the commands that set its state (pipeline, buffers, textures, viewport, constants, root arguments)
run again so that the new command buffer is where the old one was, and the draws and queries already done are passed over. Only a
pass made of such commands and draws is split. One that binds unordered-access views or stream output, or runs while a compute
pipeline is bound, runs in one piece; so does a single draw, however long.

Stopping after a pass relies on a rule of the command stream that every producer already follows: what a draw needs is bound again
after each `BeginPass` (`d3d12.dll`: "a new pass forgets what was bound").

## Who runs the queued work

The Direct3D layer's worker thread runs the contexts' queues, one submission at a time, in the scheduler's order
(`dxgk::Kernel::pump_one`). A program's thread that needs queued work done runs it itself, but only what it needs:

- a wait for a fence (`wait_sync_cpu`: every frame of a Direct3D 12 program) runs submissions in the scheduler's order until the fence
  is there, and
- a lock of an allocation runs them until no queued submission uses the allocation (`Adapter::pump_for`).

Before, both ran every queue empty, so a program waiting for its own frame also ran every other process's backlog first. Destroying
a device or context, exports and `context_idle` still run everything.

## The layer's lock

Every call into the Direct3D kernel holds its one lock, and so does the worker while it runs a slice of a stream. The lock is a gate
of the scheduler with accounts of its own (`dxgk::SchedulerLock`), not a mutex that serves callers in the order they came:

- The waiting thread of the client that has held the lock least for its class and weight goes next. A client is a process, or a
  kernel thread such as the worker, which is a High client there.
- The time a thread holds the lock is charged to its client: checking and queueing a stream, or running a slice.
- A process with a realtime context goes through before every class.
- The classes and the foreground process are set on the lock as on the adapters' schedulers.
- The worker lets go between two slices of a stream when a waiting thread's client would get the lock before it
  (`gate_should_yield`), and not for one that would only hand the lock back to it.

`Kernel::query_lock` gives how often the lock was taken and waited for, and how long each client held it.

## Measured on the real kernel

`tests/d3d12_qemu.sh gpuschedtest` (QEMU, 4 cores, Venus on the host's GPU). One process draws pieces of work of about 4 ms as fast as
it can; a second process never stops drawing on eight queues, with three pieces handed over ahead on each.

| | before (main at 497b1043, one run) | with the scheduler (two runs) |
|---|---|---|
| alone | 231 pieces a second | 224 to 227 |
| next to the second process | 79 (34% of alone) | 100 to 106 (44% to 47%) |
| a frame of little work every 16 ms next to it: median / 90% | 6.0 ms / 8.8 ms | 4.0 to 5.0 ms / 6.1 to 7.4 ms |
| the second process's class Idle | (no such call) | 212 to 227 (95% to 100%) |
| the second process's class High | (no such call) | 68 to 75 (30% to 33%) |

With slices, a third run: next to a process whose every piece of work takes 56 ms (one stream of many passes), a frame of little
work waits 12 ms (median; 14 ms at 90%), not for a whole piece.

A `GLOBAL_REALTIME` queue (the program run with an administrator's token and the privilege enabled) measures about the same as a
normal queue in both of these: 110 to 115 pieces a second (48% to 50%) next to the second process, and 12 ms for a light frame behind
34 ms pieces. Its work is picked first and its calls get the lock first, but what it waits for here is the piece of the other
process's stream that is running when it comes, and the device's round trip that ends that piece's slice (under QEMU a fenced
virtio-gpu command is answered at the host's next poll, several milliseconds later; stopping the other stream sooner cost more than
it saved). The scheduler's own test shows the order on simulated time.

With the lock ordered by the scheduler (it was first come, first served), the class of the other process counts for more: next to
a High process the program has 28% to 29% of its solo rate, where it had 33%; on simulated time the share is 20%.

The two processes are also limited by their own threads and by what each holds the layer's lock for, so the share is not what
the scheduler's own test measures on simulated time (0.50, and 0.20 against a High process).

## Hardware mode

A GPU that schedules by itself has queues that it switches between by priority and time slice, and can preempt running work (Intel's
GuC submission, NVIDIA's runlists and time-slice groups, AMD's MES). A device says so by returning its queues from
`IGraphicsDevice::hardware_queues()` (`gpusched::IHardwareQueues`) and taking work with `submit_on_queue`, which returns once the work
is on the queue. The scheduler takes hardware mode when the device has at least two queues (`Config::allow_hardware` switches it off).

- Each client gets a **hardware queue** of its own, with a level and a time slice from its class (Idle at the lowest level, Realtime at
  the highest, the four weighted classes spread between; 1 ms to 16 ms slices). High and Realtime queues ask to preempt lower ones. The
  foreground program's slice is three times as long. A change of class or of the foreground program updates the queue's policy.
- Work is handed over **as it comes** (the higher class first, since the handing over is the worker's time). The GPU does the sharing.
- A queue holds at most `hardware_queue_depth` (2) unfinished submissions. More wait in the kernel, where they can still be dropped
  with their context; only that client is held back.
- One of the GPU's queues is kept for sharing. A client that cannot get a queue of its own takes the queue of a client that has nothing
  to do, and otherwise goes on the shared queue until one comes free. A client only changes queue when the old one is empty, so its
  work stays in order.
- A fence signal or a present waits until the GPU has finished the process's work handed over before it.
- With `HardwareCaps::runtime_accounting` the statistics are the GPU's own count of each queue's time.

**No device in the tree offers hardware queues yet.** Every 3D device (software, virgl, Venus, SVGA, Intel Gen9, Vega, V3D) runs one
context and one submission at a time, so the system runs in software mode on all of them today. Hardware mode is tested against
simulated GPUs with queues, levels, time slices and preemption (`GpuSchedulerTest`, `DxgkrnlTest`). What each vendor's hardware needs
before it can return queues:

| GPU | What is missing |
|---|---|
| Intel Gen11+ / Xe | GuC firmware loading and its host-to-GuC channel; a context (LRC) per client. Gen9 has only execlists, where the driver schedules. |
| NVIDIA | a 3D device at all; channels on a runlist with time-slice groups (GSP firmware on RTX 20 and later) |
| AMD | a multi-context device; MES firmware (Navi and later) or per-ring priorities before it |
| virtio-gpu (virgl, Venus) | one host context per client; the host kernel then schedules them. Venus exposes one queue per family on the host tested. |

## What programs can ask for

| Call | Effect |
|---|---|
| `D3DKMTSetProcessSchedulingPriorityClass` / `Get` | the class of all of a process's GPU work, on every adapter |
| `D3DKMTSetContextSchedulingPriority` / `Get` | the context's weight priority against other processes' work, -7 .. 7 |
| `D3DKMTSetContextInProcessSchedulingPriority` / `Get` | the context's place among its process's contexts, -7 .. 7 |
| `ID3D12Device::CreateCommandQueue` with `D3D12_COMMAND_QUEUE_PRIORITY_HIGH` | the queue's context gets weight priority 4 |
| ... with `D3D12_COMMAND_QUEUE_PRIORITY_GLOBAL_REALTIME` | a realtime context, for a process whose token has `SeIncreaseBasePriorityPrivilege` enabled (an administrator's token has it, disabled until the program enables it). Otherwise `E_INVALIDARG`; never a queue of a lower priority |
| Vulkan `VK_EXT_global_priority` (the Direct3D-backed driver, Windows and Linux) | `LOW`, `MEDIUM`, `HIGH` are weight priority -4, 0, 4. `REALTIME` is `VK_ERROR_NOT_PERMITTED_EXT` |
| Linux `setpriority`, `sched_setscheduler`, `sched_setparam`, `sched_setattr` | the process's class follows its nice value and policy (below) |
| `IDXGIDevice::SetGPUThreadPriority`, `IDirect3DDevice9Ex::SetGPUThreadPriority` | the device's queue's priority inside the process, -7 .. 7 |

No privilege is asked for the Realtime class (as for the CPU's realtime class here); the wait bound keeps other processes moving.

Linux has no call for a process's GPU priority, so a Linux process's nice value and scheduling policy stand for it
(`process::linuxabi::gpu_class_of`): `SCHED_IDLE` is Idle, nice 10 to 19 BelowNormal, -9 to 9 Normal, -19 to -10 AboveNormal, and
nice -20 or a realtime policy High. `nice -n 19 program` therefore also lowers the program's share of the GPU. A child made by `fork()` has its parent's nice value and
policy, and so its class; with `SCHED_RESET_ON_FORK` a realtime policy and a negative nice value are reset in the child, as on Linux. On Venus the
`VK_KHR_global_priority` of the host's driver is passed through instead.

Inside the kernel: `dxgk::Kernel::set_process_priority_class`, `set_context_priority`, `set_foreground_process`, and
`query_scheduler` for the mode, the counters and each client's GPU time, runs and waits. The Computer Manager's program list shows
each program's share of the GPU's time since the last update ("GPU %", from `Kernel::query_gpu_clients`).

## Not done

- No real device has hardware queues (see the table above).
- A single draw is not split, nor a pass that binds unordered-access views or stream output, and device calls at the gate are not
  preempted.
- A Linux process cannot have a realtime queue (it has no token to hold the privilege); Vulkan's `REALTIME` global priority stays
  `VK_ERROR_NOT_PERMITTED_EXT`. Hardware mode ignores realtime contexts as it does weight priorities.
- A Venus submit whose completion is deferred: the wait for it is charged to the client that submitted it, whoever waits
  (`gpusched::IDeferredWork`). GPU time nobody had to wait for is not counted.
- Hardware mode ignores a context's weight priority (the queue's policy comes from the class alone).
- A stream is still checked and queued under the layer's one lock. The lock is ordered by the scheduler now, but one caller at a time
  holds it, and a slice of a stream is not interrupted for a caller.
- OpenGL work is a Dxgkrnl context's submission, so the worker runs and charges it to the program's process like Direct3D and Vulkan work.

