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
#include "Process/WindowsSystem.hpp"
#include "Process/WindowsFiles.hpp"
#include "Process/WindowsObjects.hpp"
#include "Process/WindowsProcess.hpp"
#include "Process/WindowsTokens.hpp"
#include "Utility/ByteBuffer.hpp"
#if defined(__x86_64__)
#include <cpuid.h>
#endif

namespace process::windowsabi {

namespace {

constexpr uint32_t kSuccess = 0, kAccessViolation = 0xC0000005u, kInvalidInfoClass = 0xC0000003u, kInfoLengthMismatch = 0xC0000004u, kBufferTooSmall = 0xC0000023u,
                   kInvalidParameter = 0xC000000Du, kInvalidHandleStatus = 0xC0000008u, kNoMemory = 0xC0000017u, kNotImplemented = 0xC0000002u,
                   kDatatypeMisalignment = 0x80000002u;
constexpr uint64_t kUnixToNt = 11644473600ull * 10000000ull;

// The SYSTEM_INFORMATION_CLASS numbers answered here.
enum : uint32_t {
  kBasic = 0, kCpu = 1, kPerformance = 2, kTimeOfDay = 3, kProcesses = 5, kProcessorPerformance = 8, kModules = 11, kHandles = 16, kFileCache = 21,
  kInterrupts = 23, kTimeAdjustment = 28, kKernelDebugger = 35, kRegistryQuota = 37, kCurrentTimeZone = 44, kNumaProcessorMap = 55, kExtendedProcesses = 57,
  kSharedDataAlignment = 58, kEmulationBasic = 62, kEmulationCpu = 63, kExtendedHandles = 64, kLogicalProcessors = 73, kFirmwareTables = 76, kModulesEx = 77,
  kIdleCycleTime = 83, kProcessIdInformation = 88, kDynamicTimeZone = 102, kBrandString = 105, kLogicalProcessorsEx = 107, kNativeBasic = 114, kKernelDebuggerEx = 149, kFeatures = 154,
  kCpuSets = 175, kArchitectures = 181, kLeapSecond = 206, kArchitectures2 = 230, kFeatureBitmap = 250,
  kOwnModules = 0x80, kRandom = 0x1000,      // (this OS's own classes)
};

// Little-endian numbers appended to a byte buffer; a failed append is remembered.
class Writer {
 public:
  explicit Writer(ByteBuffer& out) : out_(out) {}
  bool ok() const { return ok_; }
  void u8(uint32_t v) { ok_ = ok_ && out_.put8(uint8_t(v)); }
  void u16(uint32_t v) { ok_ = ok_ && out_.put16(v & 0xFFFF); }
  void u32(uint32_t v) { ok_ = ok_ && out_.put32(v); }
  void u64(uint64_t v) { u32(uint32_t(v)); u32(uint32_t(v >> 32)); }
  void zeros(uint64_t n) { ok_ = ok_ && out_.put_zeros(n); }
  void bytes(ConstByteView data) { ok_ = ok_ && out_.append(data); }
  void utf16(StringView text) { for (char c : text) u16(uint8_t(c)); }
 private:
  ByteBuffer& out_;
  bool ok_ = true;
};

uint64_t processor_mask(uint32_t processors) { return processors >= 64 ? ~uint64_t{0} : (uint64_t{1} << processors) - 1; }

// ---- the processor ----------------------------------------------------------------------------------------------------------------------------------------

// What SYSTEM_CPU_INFORMATION says of the processor: the family (ProcessorLevel), the model and stepping (ProcessorRevision) and the kernel's feature flags
// (KF_* of ntddk.h: the ones that follow from CPUID).
struct CpuIdentity {
  uint16_t level = 6, revision = 0;
  uint32_t feature_bits = 0;
};

CpuIdentity cpu_identity() {
  CpuIdentity id;
  enum : uint32_t { kV86Vis = 0x1, kRdtsc = 0x2, kCr4 = 0x4, kCmov = 0x8, kGlobalPage = 0x10, kLargePage = 0x20, kMtrr = 0x40, kCmpxchg8b = 0x80, kMmx = 0x100,
                    kWorkingPte = 0x200, kPat = 0x400, kFxsr = 0x800, kFastSyscall = 0x1000, kXmmi = 0x2000, k3dNow = 0x4000, kXmmi64 = 0x10000, kDts = 0x20000,
                    kSse3 = 0x80000, kCmpxchg16b = 0x100000, kXstate = 0x800000, kNoExecute = 0x20000000 };
  id.feature_bits = kCr4 | kWorkingPte;      // (every processor that runs 64-bit code has CR4 and PTEs that work)
#if defined(__x86_64__)
  uint32_t a = 0, b = 0, c = 0, d = 0;
  __cpuid(1, a, b, c, d);
  uint32_t family = (a >> 8) & 0xF, model = (a >> 4) & 0xF;
  if (family == 0xF) family += (a >> 20) & 0xFF;
  if (family == 0x6 || family >= 0xF) model |= ((a >> 16) & 0xF) << 4;
  id.level = uint16_t(family);
  id.revision = uint16_t(model << 8 | (a & 0xF));
  static constexpr struct { uint8_t bit; uint32_t flag; } kEdx[] = {{1, kV86Vis}, {3, kLargePage}, {4, kRdtsc}, {8, kCmpxchg8b}, {12, kMtrr}, {13, kGlobalPage},
                                                                    {15, kCmov}, {16, kPat}, {21, kDts}, {23, kMmx}, {24, kFxsr}, {25, kXmmi}, {26, kXmmi64}};
  for (const auto& f : kEdx) id.feature_bits |= ((d >> f.bit) & 1) ? f.flag : 0;
  id.feature_bits |= (c & 1) ? uint32_t(kSse3) : 0u;
  id.feature_bits |= ((c >> 13) & 1) ? uint32_t(kCmpxchg16b) : 0u;
  id.feature_bits |= ((c >> 27) & 1) ? uint32_t(kXstate) : 0u;      // (OSXSAVE: the system saves the extended state)
  __cpuid(0x80000000u, a, b, c, d);
  if (a >= 0x80000001u) {
    __cpuid(0x80000001u, a, b, c, d);
    id.feature_bits |= ((d >> 11) & 1) ? uint32_t(kFastSyscall) : 0u;
    id.feature_bits |= ((d >> 20) & 1) ? uint32_t(kNoExecute) : 0u;
    id.feature_bits |= ((d >> 31) & 1) ? uint32_t(k3dNow) : 0u;
  }
#else
  id.feature_bits |= kRdtsc | kCmov | kCmpxchg8b | kMmx | kFxsr | kXmmi | kXmmi64 | kNoExecute;      // (the baseline of every x86-64 processor, for the emulator)
#endif
  return id;
}

// SYSTEM_CPU_INFORMATION (12 bytes): ProcessorArchitecture, ProcessorLevel, ProcessorRevision, MaximumProcessors, ProcessorFeatureBits. The emulated processor of a
// 32-bit program is the same one with the x86 architecture.
void cpu_information(Writer& w, uint32_t processors, bool emulated) {
  const CpuIdentity id = cpu_identity();
  w.u16(emulated ? 0 : 9);      // PROCESSOR_ARCHITECTURE_INTEL, PROCESSOR_ARCHITECTURE_AMD64
  w.u16(id.level);
  w.u16(id.revision);
  w.u16(processors);
  w.u32(id.feature_bits);
}

// The processor's name (CPUID 0x80000002 to 0x80000004): 48 characters and the terminating zero.
void brand_string(Writer& w) {
  uint8_t text[49] = {};
#if defined(__x86_64__)
  uint32_t a = 0, b = 0, c = 0, d = 0;
  __cpuid(0x80000000u, a, b, c, d);
  if (a >= 0x80000004u) {
    for (uint32_t leaf = 0; leaf < 3; ++leaf) {
      uint32_t regs[4] = {};
      __cpuid(0x80000002u + leaf, regs[0], regs[1], regs[2], regs[3]);
      for (uint32_t r = 0; r < 4; ++r) for (uint32_t k = 0; k < 4; ++k) text[leaf * 16 + r * 4 + k] = uint8_t(regs[r] >> (8 * k));
    }
  }
#endif
  w.bytes(ConstByteView(text, sizeof text));
}

// SYSTEM_BASIC_INFORMATION (64 bytes).
void basic_information(Writer& w, uint32_t processors, uint64_t total_memory) {
  const uint64_t pages = total_memory / 4096;
  w.u32(0);                              // Reserved
  w.u32(156250);                         // TimerResolution (100 ns units)
  w.u32(4096);                           // PageSize
  w.u32(uint32_t(pages));                // NumberOfPhysicalPages
  w.u32(1);                              // LowestPhysicalPageNumber
  w.u32(uint32_t(pages));                // HighestPhysicalPageNumber
  w.u64(0x10000);                        // AllocationGranularity
  w.u64(0x10000);                        // MinimumUserModeAddress
  w.u64(0x00007FFFFFFEFFFFull);          // MaximumUserModeAddress
  w.u64(processor_mask(processors));     // ActiveProcessorsAffinityMask
  w.u8(processors > 255 ? 255 : processors);      // NumberOfProcessors
  w.zeros(7);
}

// ---- the logical processors -----------------------------------------------------------------------------------------------------------------------------------

// Every logical processor is a core of its own (and a module of its own, with its own first and second level caches) in one package, one die and one NUMA
// node, which share the last level cache. `relation` is a LOGICAL_PROCESSOR_RELATIONSHIP: RelationAll (0xFFFF) lists the cores, NUMA nodes, caches, the package,
// the group and the modules; the die (5) and NumaNodeEx (6) are given when asked for.
struct Topology {
  enum Kind : uint32_t { Core = 0, Numa = 1, Cache = 2, Package = 3, Group = 4, Die = 5, NumaEx = 6, Module = 7 };
  struct CacheShape { uint8_t level, associativity; uint32_t size, type; };
};

template <typename Visit>
void walk_topology(uint32_t relation, uint32_t cores, Visit&& visit) {
  const uint64_t all = processor_mask(cores);
  const bool every = relation == 0xFFFF;
  for (uint32_t i = 0; i < cores; ++i) {
    const uint64_t mask = uint64_t{1} << i;
    if (every || relation == Topology::Core) visit(Topology::Core, mask, Topology::CacheShape{});
    if (every || relation == Topology::Cache) {
      visit(Topology::Cache, mask, Topology::CacheShape{1, 8, 32 * 1024, 2});       // data
      visit(Topology::Cache, mask, Topology::CacheShape{1, 8, 32 * 1024, 1});       // instruction
      visit(Topology::Cache, mask, Topology::CacheShape{2, 4, 256 * 1024, 0});      // unified
    }
  }
  if (every || relation == Topology::Cache) visit(Topology::Cache, all, Topology::CacheShape{3, 16, 8 * 1024 * 1024, 0});
  if (every || relation == Topology::Numa) visit(Topology::Numa, all, Topology::CacheShape{});
  if (relation == Topology::NumaEx) visit(Topology::NumaEx, all, Topology::CacheShape{});
  if (every || relation == Topology::Package) visit(Topology::Package, all, Topology::CacheShape{});
  if (relation == Topology::Die) visit(Topology::Die, all, Topology::CacheShape{});
  if (every || relation == Topology::Group) visit(Topology::Group, all, Topology::CacheShape{});
  if (every || relation == Topology::Module) for (uint32_t i = 0; i < cores; ++i) visit(Topology::Module, uint64_t{1} << i, Topology::CacheShape{});
}

// GROUP_AFFINITY: the mask, the group (always 0) and 6 reserved bytes.
void group_affinity(Writer& w, uint64_t mask) {
  w.u64(mask);
  w.u16(0);
  w.zeros(6);
}

// SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX entries (Windows 10's layout for one processor group).
void logical_processors_ex(Writer& w, uint32_t relation, uint32_t cores) {
  walk_topology(relation, cores, [&](uint32_t kind, uint64_t mask, Topology::CacheShape cache) {
    switch (kind) {
      case Topology::Core: case Topology::Package: case Topology::Die: case Topology::Module:      // PROCESSOR_RELATIONSHIP: Flags (LTP_PC_SMT: no), EfficiencyClass, Reserved, GroupCount
        w.u32(kind); w.u32(48);
        w.u8(0); w.u8(0); w.zeros(20); w.u16(1);
        group_affinity(w, mask);
        break;
      case Topology::Cache:      // CACHE_RELATIONSHIP: Level, Associativity, LineSize, CacheSize, Type, Reserved, GroupCount
        w.u32(kind); w.u32(56);
        w.u8(cache.level); w.u8(cache.associativity); w.u16(64); w.u32(cache.size); w.u32(cache.type); w.zeros(18); w.u16(1);
        group_affinity(w, mask);
        break;
      case Topology::Numa: case Topology::NumaEx:      // NUMA_NODE_RELATIONSHIP: NodeNumber, Reserved, GroupCount
        w.u32(kind); w.u32(48);
        w.u32(0); w.zeros(18); w.u16(1);
        group_affinity(w, mask);
        break;
      default: {      // GROUP_RELATIONSHIP: MaximumGroupCount, ActiveGroupCount, Reserved, PROCESSOR_GROUP_INFO
        const uint32_t count = cores > 64 ? 64 : cores;
        w.u32(kind); w.u32(80);
        w.u16(1); w.u16(1); w.zeros(20);
        w.u8(count); w.u8(count); w.zeros(38); w.u64(mask);
        break;
      }
    }
  });
}

// SYSTEM_LOGICAL_PROCESSOR_INFORMATION entries (32 bytes): ProcessorMask, Relationship and a union of the core's flags, the NUMA node number and a CACHE_DESCRIPTOR.
// The relationships the older class knows: cores, NUMA nodes, caches, packages.
void logical_processors(Writer& w, uint32_t cores) {
  walk_topology(0xFFFF, cores, [&](uint32_t kind, uint64_t mask, Topology::CacheShape cache) {
    if (kind > Topology::Package) return;
    w.u64(mask);
    w.u32(kind);
    w.u32(0);
    if (kind == Topology::Cache) { w.u8(cache.level); w.u8(cache.associativity); w.u16(64); w.u32(cache.size); w.u32(cache.type); w.u32(0); }
    else w.zeros(16);      // (a core's Flags: not SMT; NumaNode.NodeNumber 0; nothing for a package)
  });
}

// ---- the programs ------------------------------------------------------------------------------------------------------------------------------------------------

// SystemProcessIdInformation: SYSTEM_PROCESS_ID_INFORMATION { HANDLE ProcessId; UNICODE_STRING ImageName } (24 bytes; 12 for a 32-bit program, whose structure ntdll's
// WoW64 layer passes on as it is). The caller gives the buffer for the name (ImageName.Buffer, .MaximumLength) and Length 0; the NT path of the process's image
// (ProcessImageFileName's) and its terminator go there. Too small a buffer: INFO_LENGTH_MISMATCH with the MaximumLength it needs written back; the lengths are
// written before the characters, so a NULL Buffer gives an ACCESS_VIOLATION with Length and MaximumLength set. ReturnLength is always the structure's size.
uint32_t process_id_information(Process& p, uint64_t buffer, uint32_t length, uint64_t returned) {
  const bool wide = p.arch() != UserArch::X86_32;
  const uint32_t size = wide ? 24 : 12, string_at = wide ? 8 : 4, pointer_at = wide ? 16 : 8;
  if (returned != 0 && !p.write_user_u32(returned, size)) [[unlikely]] return kAccessViolation;
  if (length != size) [[unlikely]] return kInfoLengthMismatch;
  uint8_t in[24] = {};
  if (buffer == 0 || !p.read_user(buffer, ByteView(in, size))) [[unlikely]] return kAccessViolation;
  uint64_t pid = 0, chars_at = 0;
  for (uint32_t i = 0; i < string_at; ++i) pid |= uint64_t{in[i]} << (8 * i);
  for (uint32_t i = 0; i < size - pointer_at; ++i) chars_at |= uint64_t{in[pointer_at + i]} << (8 * i);
  const uint32_t name_length = in[string_at] | (uint32_t{in[string_at + 1]} << 8), maximum = in[string_at + 2] | (uint32_t{in[string_at + 3]} << 8);
  if (name_length != 0) [[unlikely]] return kInvalidParameter;
  ByteBuffer name(p.files().allocator());
  const uint32_t status = process_nt_image_name(p, pid, name);
  if (status != kSuccess) [[unlikely]] return status;
  const uint64_t needed = name.size() + 2;
  if (needed > 0xFFFF) [[unlikely]] return kNoMemory;      // (a path is at most 520 characters: never)
  const uint8_t maximum_raw[2] = {uint8_t(needed), uint8_t(needed >> 8)};
  if (!p.write_user(buffer + string_at + 2, ConstByteView(maximum_raw, 2))) [[unlikely]] return kAccessViolation;
  if (needed > maximum) return kInfoLengthMismatch;      // (the caller asks again with a buffer of the size now in MaximumLength)
  const uint8_t length_raw[2] = {uint8_t(name.size()), uint8_t(name.size() >> 8)};
  if (!p.write_user(buffer + string_at, ConstByteView(length_raw, 2))) [[unlikely]] return kAccessViolation;
  const uint8_t terminator[2] = {};
  if (chars_at == 0 || (name.size() != 0 && !p.write_user(chars_at, name.view())) || !p.write_user(chars_at + name.size(), ConstByteView(terminator, 2))) [[unlikely]]
    return kAccessViolation;
  return kSuccess;
}

// SYSTEM_PROCESS_INFORMATION for each program, one after the other: the entry (0x100 bytes), its threads (SYSTEM_THREAD_INFORMATION, 80 bytes each, or
// SYSTEM_EXTENDED_THREAD_INFORMATION, 136, for the extended class), the image name's characters. Every entry starts 8-byte aligned.
uint32_t process_list(Process& p, uint64_t buffer, uint32_t length, uint64_t returned, bool extended) {
  IProcessRuntime* runtime = p.runtime();
  IProcessRuntime::ProcessEntry entries[34];
  uint32_t count = runtime ? runtime->list_processes(entries, 32) : 0;
  {      // the processes of the system itself (session 0), which every list of Windows has
    static const struct { uint64_t pid, parent; const char* name; } kSystemProcesses[2] = {{4, 0, "System"}, {0x1D4, 4, "services.exe"}};
    for (const auto& sys : kSystemProcesses) {
      IProcessRuntime::ProcessEntry& e = entries[count++];
      e = IProcessRuntime::ProcessEntry();
      e.pid = sys.pid; e.parent = sys.parent; e.session = 0;
      for (uint32_t k = 0; sys.name[k] && k + 1 < sizeof e.name; ++k) e.name[k] = sys.name[k];
    }
  }
  for (uint32_t i = 1; i < count; ++i) {      // (in the order of their ids: a program just started comes after the ones that started it)
    IProcessRuntime::ProcessEntry moved = entries[i];
    uint32_t k = i;
    for (; k > 0 && entries[k - 1].pid > moved.pid; --k) entries[k] = entries[k - 1];
    entries[k] = moved;
  }
  constexpr uint32_t kEntry = 0x100, kName = 24 * 2 + 8, kMaxThreadsListed = 64;
  const uint32_t thread_size = extended ? 136 : 80;
  auto entry_size = [&](const IProcessRuntime::ProcessEntry& e) { return kEntry + (e.threads < kMaxThreadsListed ? e.threads : kMaxThreadsListed) * thread_size + kName; };
  uint64_t total_size = 0;
  for (uint32_t i = 0; i < count; ++i) total_size += entry_size(entries[i]);
  if (length < total_size) {
    if (returned != 0 && !p.write_user_u32(returned, uint32_t(total_size))) return kAccessViolation;
    return kInfoLengthMismatch;
  }
  ByteBuffer out(p.files().allocator());
  Writer w(out);
  const uint64_t now = p.host().realtime_ns() / 100 + kUnixToNt;
  for (uint32_t i = 0; i < count; ++i) {
    const IProcessRuntime::ProcessEntry& e = entries[i];
    const uint32_t thread_count = e.threads < kMaxThreadsListed ? e.threads : kMaxThreadsListed;
    const uint64_t at = buffer + out.size();
    uint32_t name_length = 0;
    while (name_length < sizeof e.name && e.name[name_length]) ++name_length;
    IProcessRuntime::ThreadEntry threads[kMaxThreadsListed];
    const uint32_t listed = runtime && thread_count != 0 ? runtime->list_threads(e.pid, threads, thread_count) : 0;
    w.u32(i + 1 < count ? entry_size(e) : 0);        // NextEntryOffset
    w.u32(thread_count);                             // NumberOfThreads
    w.zeros(24);                                     // WorkingSetPrivateSize, HardFaultCount, NumberOfThreadsHighWatermark, CycleTime
    w.u64(e.create_time);                            // CreateTime
    w.zeros(16);                                     // UserTime, KernelTime
    w.u16(name_length * 2); w.u16(kName); w.u32(0);  // ImageName.Length, .MaximumLength
    w.u64(at + kEntry + thread_count * thread_size); // .Buffer: the characters follow the threads
    w.u32(8); w.u32(0);                              // BasePriority
    w.u64(e.pid);                                    // UniqueProcessId
    w.u64(e.parent);                                 // InheritedFromUniqueProcessId
    w.u32(0);                                        // HandleCount
    w.u32(e.session);                                // SessionId
    w.u64(0);                                        // UniqueProcessKey
    w.u64(e.memory_bytes); w.u64(e.memory_bytes);    // PeakVirtualSize, VirtualSize
    w.u32(0); w.u32(0);                              // PageFaultCount
    w.u64(e.memory_bytes); w.u64(e.memory_bytes);    // PeakWorkingSetSize, WorkingSetSize
    w.zeros(32);                                     // the paged and nonpaged pool figures
    w.u64(e.memory_bytes); w.u64(e.memory_bytes);    // PagefileUsage, PeakPagefileUsage
    w.u64(e.memory_bytes);                           // PrivatePageCount
    w.zeros(48);                                     // IO_COUNTERS (none are counted)
    for (uint32_t k = 0; k < thread_count; ++k) {
      const IProcessRuntime::ThreadEntry t = k < listed ? threads[k] : IProcessRuntime::ThreadEntry();
      w.zeros(16);                                   // KernelTime, UserTime
      w.u64(e.create_time ? e.create_time : now);    // CreateTime (a thread's own is not kept: the program's)
      w.u32(0); w.u32(0);                            // WaitTime
      w.u64(t.start_address);                        // StartAddress
      w.u64(e.pid); w.u64(t.id);                     // ClientId
      w.u32(uint32_t(8 + t.priority));               // Priority
      w.u32(uint32_t(8 + t.priority));               // BasePriority
      w.u32(0);                                      // ContextSwitches
      w.u32(5);                                      // ThreadState: waiting
      w.u32(0); w.u32(0);                            // WaitReason
      if (extended) {
        w.u64(t.stack_base); w.u64(t.stack_limit);   // StackBase, StackLimit
        w.u64(t.start_address);                      // Win32StartAddress
        w.u64(t.teb);                                // TebBase
        w.zeros(24);                                 // Reserved2..4
      }
    }
    for (uint32_t k = 0; k < name_length; ++k) w.u16(uint8_t(e.name[k]));
    w.zeros(kName - name_length * 2);
  }
  if (!w.ok()) return kNoMemory;
  if (!p.write_user(buffer, out.view())) return kAccessViolation;
  if (returned != 0 && !p.write_user_u32(returned, uint32_t(out.size()))) return kAccessViolation;
  return kSuccess;
}

// ---- the handles ------------------------------------------------------------------------------------------------------------------------------------------------

// The object type numbers of Windows 10 (ObjectTypeIndex), by the kind of a handle.
uint8_t object_type_index(DescriptorKind kind) {
  switch (kind) {
    case DescriptorKind::ObjectDirectory: return 3;
    case DescriptorKind::SymbolicLink: return 4;
    case DescriptorKind::Token: return 5;
    case DescriptorKind::Job: return 6;
    case DescriptorKind::Process: return 7;
    case DescriptorKind::Thread: return 8;
    case DescriptorKind::Reserve: return 10;
    case DescriptorKind::DebugObject: return 15;
    case DescriptorKind::Event: return 16;
    case DescriptorKind::Mutex: return 17;
    case DescriptorKind::Semaphore: return 19;
    case DescriptorKind::Timer: return 20;
    case DescriptorKind::KeyedEvent: return 23;
    case DescriptorKind::IoCompletion: return 34;
    case DescriptorKind::Section: return 41;
    case DescriptorKind::Key: return 43;
    case DescriptorKind::Port: return 45;
    case DescriptorKind::DxgSharedResource: return 58;
    case DescriptorKind::DxgSharedSync: return 60;
    default: return 36;      // File: files, directories, pipes, devices, mailslots, change notifications
  }
}

// Reads the handle records `handle_records` wrote.
struct Handle { uint32_t value = 0, granted = 0; uint8_t type = 0, attributes = 0; };
Handle handle_at(ConstByteView records, uint32_t index) {
  const ConstByteView r = records.subview(uint64_t(index) * kHandleRecordBytes, kHandleRecordBytes);
  Handle h;
  for (uint32_t k = 0; k < 4; ++k) { h.value |= uint32_t(r[k]) << (8 * k); h.granted |= uint32_t(r[4 + k]) << (8 * k); }
  h.type = r[8];
  h.attributes = r[9];
  return h;
}

// SystemHandleInformation (SYSTEM_HANDLE_INFORMATION: a count and 24-byte entries) and SystemExtendedHandleInformation (SYSTEM_HANDLE_INFORMATION_EX: a count, a
// reserved field and 40-byte entries): the open handles of every program. The kernel addresses of the objects are not given out (as Windows does for a program
// without SeDebugPrivilege).
uint32_t handle_list(Process& p, uint64_t buffer, uint32_t length, uint64_t returned, bool extended) {
  if (extended && length != 0 && !p.user_writable(buffer, length)) [[unlikely]] return kAccessViolation;      // (the extended list probes the whole buffer first)
  IProcessRuntime* runtime = p.runtime();
  IProcessRuntime::ProcessEntry programs[32];
  uint32_t program_count = runtime ? runtime->list_processes(programs, 32) : 0;
  bool listed_self = false;
  for (uint32_t i = 0; i < program_count; ++i) listed_self = listed_self || programs[i].pid == p.id();
  if (!listed_self) {      // (without a runtime: this program alone)
    const uint32_t at = program_count < 32 ? program_count++ : 31;
    programs[at] = IProcessRuntime::ProcessEntry();
    programs[at].pid = p.id();
  }
  ByteBuffer out(p.files().allocator());
  Writer w(out);
  w.zeros(extended ? 16 : 8);
  uint64_t count = 0;
  ByteBuffer records(p.files().allocator());
  for (uint32_t i = 0; i < program_count; ++i) {
    const uint64_t pid = programs[i].pid;
    records.clear();
    uint32_t found = 0;
    if (pid == p.id()) {
      found = handle_records(p, ByteView());
      if (!records.put_zeros(uint64_t(found) * kHandleRecordBytes)) return kNoMemory;
      found = handle_records(p, records.writable_view());
    } else {
      // (how many there are first, then the records; a handle opened in between is left out)
      IProcessRuntime::RemoteOp op;
      op.kind = IProcessRuntime::RemoteOp::Handles;
      if (runtime->remote_operation(pid, op) != kSuccess) continue;
      if (!records.put_zeros(op.done * kHandleRecordBytes)) return kNoMemory;
      op.out = records.writable_view();
      op.done = 0;
      if (runtime->remote_operation(pid, op) != kSuccess) continue;
      found = uint32_t(op.done);
    }
    const uint32_t have = uint32_t(records.size() / kHandleRecordBytes);
    for (uint32_t k = 0; k < found && k < have; ++k) {
      const Handle h = handle_at(records.view(), k);
      if (extended) {
        w.u64(0);                  // Object
        w.u64(pid);                // UniqueProcessId
        w.u64(h.value);            // HandleValue
        w.u32(h.granted);          // GrantedAccess
        w.u16(0);                  // CreatorBackTraceIndex
        w.u16(h.type);             // ObjectTypeIndex
        w.u32(h.attributes);       // HandleAttributes
        w.u32(0);                  // Reserved
      } else {
        w.u32(uint32_t(pid));      // OwnerPid
        w.u8(h.type);              // ObjectType
        w.u8(h.attributes);        // HandleFlags
        w.u16(h.value);            // HandleValue
        w.u64(0);                  // ObjectPointer
        w.u32(h.granted);          // AccessMask
        w.u32(0);
      }
      ++count;
    }
  }
  if (!w.ok()) return kNoMemory;
  for (uint32_t k = 0; k < (extended ? 8u : 4u); ++k) out.writable_view()[k] = uint8_t(count >> (8 * k));
  const uint64_t need = out.size();
  if (length < need) {
    if (returned != 0 && !p.write_user_u32(returned, uint32_t(need))) return kAccessViolation;
    return kInfoLengthMismatch;
  }
  if (!p.write_user(buffer, out.view())) return kAccessViolation;
  if (returned != 0 && !p.write_user_u32(returned, uint32_t(need))) return kAccessViolation;
  return kSuccess;
}

// ---- the kernel's modules ---------------------------------------------------------------------------------------------------------------------------------

// RTL_PROCESS_MODULE_INFORMATION (296 bytes) of the kernel: the one image the system runs in (its drivers are part of it), by the name Windows gives its kernel.
void kernel_module(Writer& w, const IProcessRuntime::KernelImage& image) {
  static const char kPath[] = "\\SystemRoot\\system32\\ntoskrnl.exe";
  constexpr uint32_t kFileNameAt = 21;      // (where "ntoskrnl.exe" begins)
  w.u64(0);                     // Section
  w.u64(0);                     // MappedBaseAddress
  w.u64(image.base);            // ImageBaseAddress
  w.u32(uint32_t(image.size));  // ImageSize
  w.u32(0x08804000u);           // Flags: LDRP_IMAGE_DLL ... as Windows reports its kernel
  w.u16(0);                     // LoadOrderIndex
  w.u16(0);                     // InitOrderIndex
  w.u16(1);                     // LoadCount
  w.u16(kFileNameAt);           // NameOffset
  uint8_t name[256] = {};
  for (uint32_t k = 0; kPath[k]; ++k) name[k] = uint8_t(kPath[k]);
  w.bytes(ConstByteView(name, sizeof name));
}

// ---- the NUMA map ------------------------------------------------------------------------------------------------------------------------------------------------

// SystemNumaProcessorMap: SYSTEM_NUMA_INFORMATION {HighestNodeNumber, Reserved, GROUP_AFFINITY ActiveProcessorsGroupAffinity[]}. Fewer bytes than the whole map
// get the highest node number only; the reserved field is left as it is.
uint32_t numa_processor_map(Process& p, uint64_t buffer, uint32_t length, uint64_t returned, uint32_t processors) {
  constexpr uint32_t kNodes = 1, kHead = 8, kNodeBytes = 16;
  constexpr uint32_t kWhole = kHead + kNodes * kNodeBytes;
  if (length < 4) {
    if (returned != 0 && !p.write_user_u32(returned, 4)) return kAccessViolation;
    return kInfoLengthMismatch;
  }
  if (!p.write_user_u32(buffer, kNodes - 1)) return kAccessViolation;      // HighestNodeNumber
  uint32_t written = 4;
  if (length >= kWhole) {
    uint8_t node[kNodeBytes] = {};
    const uint64_t mask = processor_mask(processors);
    for (uint32_t k = 0; k < 8; ++k) node[k] = uint8_t(mask >> (8 * k));
    if (!p.write_user(buffer + kHead, ConstByteView(node, kNodeBytes))) return kAccessViolation;
    written = kWhole;
  }
  if (returned != 0 && !p.write_user_u32(returned, written)) return kAccessViolation;
  return kSuccess;
}

// ---- firmware tables ------------------------------------------------------------------------------------------------------------------------------------------

// SystemFirmwareTableInformation: SYSTEM_FIRMWARE_TABLE_INFORMATION {ProviderSignature, Action (0 enumerate, 1 get), TableID, TableBufferLength, TableBuffer[]}.
// The only provider is the raw SMBIOS one ('RSMB') with one table, ID 0: RawSMBIOSData (a 8 byte header: calling method, major, minor, DMI revision, table length), then the
// structures this system describes itself with: a System Information (type 1) and the end of the table (type 127). The OS reads no firmware tables of the machine, so the
// other providers ('ACPI', 'FIRM') are STATUS_NOT_IMPLEMENTED, what Windows answers for a provider it does not have.
uint32_t firmware_table(Process& p, uint64_t buffer, uint32_t length, uint64_t returned) {
  constexpr uint32_t kHeader = 16, kRsmb = 0x52534D42u, kNoSuchFile = 0xC000000Fu;
  static const uint8_t kStructures[] = {
      1, 27, 0x01, 0x00, 1, 2, 0, 0,                                                         // System Information: manufacturer, product (string numbers), version, serial
      0x54, 0x43, 0x4F, 0x53, 0x01, 0x23, 0x45, 0x67, 0x89, 0xAB, 0xCD, 0xEF, 0x10, 0x32, 0x54, 0x76,      // UUID
      6, 0, 0,                                                                               // wake-up type, SKU number, family
      'T', 'h', 'e', 'o', 'r', 'y', 'C', 'r', 'a', 'f', 't', 'O', 'S', 0,                    // string 1
      'T', 'h', 'e', 'o', 'r', 'y', 'C', 'r', 'a', 'f', 't', ' ', 'P', 'C', 0,               // string 2
      0,                                                                                     // end of the strings
      127, 4, 0x00, 0x7F, 0, 0};                                                             // End Of Table
  constexpr uint32_t kRaw = 8 + sizeof kStructures;
  auto answer_length = [&](uint32_t value) { return returned == 0 || p.write_user_u32(returned, value); };
  if (length < kHeader) return answer_length(kHeader) ? kInfoLengthMismatch : kAccessViolation;
  uint8_t head[kHeader];
  if (!p.read_user(buffer, ByteView(head, kHeader))) return kAccessViolation;
  auto get32 = [&](uint32_t at) { return uint32_t(head[at]) | uint32_t(head[at + 1]) << 8 | uint32_t(head[at + 2]) << 16 | uint32_t(head[at + 3]) << 24; };
  if (get32(0) != kRsmb) return answer_length(0) ? kNotImplemented : kAccessViolation;
  const uint32_t action = get32(4), table = get32(8);
  uint8_t data[kRaw] = {};
  uint32_t data_size = 0;
  if (action == 0) {
    data_size = 4;            // the list of table IDs: 0
  } else if (action == 1) {
    if (table != 0) return answer_length(0) ? kNoSuchFile : kAccessViolation;
    data[1] = 3;              // SMBIOS 3.0
    data[4] = uint8_t(sizeof kStructures);
    for (uint32_t k = 0; k < sizeof kStructures; ++k) data[8 + k] = kStructures[k];
    data_size = kRaw;
  } else {
    return answer_length(0) ? kInvalidParameter : kAccessViolation;
  }
  const uint32_t total_size = kHeader + data_size;
  if (!p.write_user_u32(buffer + 12, data_size)) return kAccessViolation;      // TableBufferLength: what the table needs, also when it does not fit
  if (length < total_size) return answer_length(total_size) ? kBufferTooSmall : kAccessViolation;
  if (!p.write_user(buffer + kHeader, ConstByteView(data, data_size))) return kAccessViolation;
  return answer_length(total_size) ? kSuccess : kAccessViolation;
}

// ---- processor times ----------------------------------------------------------------------------------------------------------------------------------------

// The time each processor has been idle and busy (100 ns units). Without a runtime that knows, the time since the start counts as idle on every processor.
void processor_time(Process& p, uint32_t index, uint64_t* idle, uint64_t* busy) {
  IProcessRuntime* runtime = p.runtime();
  if (runtime && runtime->processor_times(index, idle, busy)) return;
  *idle = p.host().monotonic_ns() / 100;
  *busy = 0;
}

}  // namespace

// The open handles of the program, as HandleRecord entries (kHandleRecordBytes each: the handle value, the access it holds, the object type number, the
// attributes OBJ_INHERIT (2) and OBJ_PROTECT_CLOSE (1)) into `out`, as many as fit. Returns how many handles there are.
uint32_t handle_records(Process& p, ByteView out) {
  uint32_t count = 0;
  for (uint64_t slot = 0; slot < ProcessFiles::kMaxDescriptors; ++slot) {
    const DescriptorKind kind = p.files().kind(slot);
    if (kind == DescriptorKind::Closed) continue;
    if (uint64_t(count + 1) * kHandleRecordBytes <= out.size()) {
      ByteView r = out.subview(uint64_t(count) * kHandleRecordBytes, kHandleRecordBytes);
      const uint32_t value = uint32_t((slot + 1) * 4), granted = handle_granted_access(p, slot);
      for (uint32_t k = 0; k < 4; ++k) { r[k] = uint8_t(value >> (8 * k)); r[4 + k] = uint8_t(granted >> (8 * k)); }
      r[8] = object_type_index(kind);
      r[9] = uint8_t((p.files().inheritable(slot) ? 2u : 0u) | (p.files().protected_from_close(slot) ? 1u : 0u));
      r[10] = r[11] = 0;
    }
    ++count;
  }
  return count;
}

// NtQuerySystemInformation(Class, Buffer, Length, ReturnLength). A class with a structure of a fixed size wants that size (a few: at least that size), and says it in
// ReturnLength also when the buffer is too small; a list says how long it is. ReturnLength is written after the answer, so an answer that cannot be written leaves
// it as it was.
uint32_t nt_query_system_information(Process& p, const SyscallRequest& r) {
  const uint32_t info_class = uint32_t(r.args[0]), length = uint32_t(r.args[2]);
  const uint64_t buffer = r.args[1], returned = r.args[3];
  IProcessRuntime* runtime = p.runtime();
  const uint32_t processors = runtime ? runtime->processor_count() : 1;
  uint64_t total = 0, available = 0;
  if (runtime) runtime->memory_status(&total, &available);
  if (info_class == kRandom) {      // Length bytes from the system's random source (what RtlGenRandom, BCryptGenRandom and CryptGenRandom are made of)
    if (length == 0 || length > 0x10000) return kInvalidParameter;
    ByteBuffer bytes(p.files().allocator());
    if (!bytes.put_zeros(length)) return kNoMemory;
    if (!p.host().random_bytes(bytes.writable_view())) return 0xC00000BBu;      // STATUS_NOT_SUPPORTED: no source
    if (!p.write_user(buffer, bytes.view())) return kAccessViolation;
    if (returned != 0 && !p.write_user_u32(returned, length)) return kAccessViolation;
    return kSuccess;
  }
  switch (info_class) {      // the classes with an answer of their own shape
    case kProcesses: case kExtendedProcesses: return process_list(p, buffer, length, returned, info_class == kExtendedProcesses);
    case kProcessIdInformation: return process_id_information(p, buffer, length, returned);
    case kHandles: case kExtendedHandles: return handle_list(p, buffer, length, returned, info_class == kExtendedHandles);
    case kNumaProcessorMap: return numa_processor_map(p, buffer, length, returned, processors);
    case kFirmwareTables: return firmware_table(p, buffer, length, returned);
    case kCpuSets: case kLogicalProcessorsEx: case kArchitectures: case kArchitectures2: return kInvalidParameter;      // (NtQuerySystemInformationEx's: they need an input)
    case kTimeOfDay: {      // SYSTEM_TIMEOFDAY_INFORMATION (48 bytes): as much of it as the buffer holds
      if (length > 48) {
        if (returned != 0 && !p.write_user_u32(returned, 0)) return kAccessViolation;
        return kInfoLengthMismatch;
      }
      const uint64_t now = p.host().realtime_ns() / 100 + kUnixToNt;
      const uint64_t since_boot = p.host().monotonic_ns() / 100;
      uint8_t time[48] = {};
      for (uint32_t k = 0; k < 8; ++k) { time[k] = uint8_t((now - since_boot) >> (8 * k)); time[8 + k] = uint8_t(now >> (8 * k)); }      // BootTime, CurrentTime
      // (TimeZoneBias 0 and TimeZoneId 0, TIME_ZONE_ID_UNKNOWN: the system runs on UTC; BootTimeBias and SleepTimeBias 0)
      if (length != 0 && !p.write_user(buffer, ConstByteView(time, length))) return kAccessViolation;
      if (returned != 0 && !p.write_user_u32(returned, length)) return kAccessViolation;
      return kSuccess;
    }
    case kProcessorPerformance: {      // SYSTEM_PROCESSOR_PERFORMANCE_INFORMATION (48 bytes) for as many processors as fit: IdleTime, KernelTime (idle time included), UserTime
      constexpr uint32_t kEntry = 48;
      const uint32_t fit = length / kEntry, cpus = fit < processors ? fit : processors;
      if (cpus == 0) {
        if (returned != 0 && !p.write_user_u32(returned, processors * kEntry)) return kAccessViolation;
        return kInfoLengthMismatch;
      }
      ByteBuffer out(p.files().allocator());
      Writer w(out);
      for (uint32_t i = 0; i < cpus; ++i) {
        uint64_t idle = 0, busy = 0;
        processor_time(p, i, &idle, &busy);
        w.u64(idle);           // IdleTime
        w.u64(idle + busy);    // KernelTime: (time in programs is not told apart from time in the kernel on a processor, and counts as the kernel's)
        w.u64(0);              // UserTime
        w.zeros(24);           // DpcTime, InterruptTime, InterruptCount
      }
      if (!w.ok()) return kNoMemory;
      if (!p.write_user(buffer, out.view())) return kAccessViolation;
      if (returned != 0 && !p.write_user_u32(returned, uint32_t(out.size()))) return kAccessViolation;
      return kSuccess;
    }
    case kIdleCycleTime: {      // a ULONG64 for each processor: the cycles it spent idle
      const uint32_t need = processors * 8;
      if (length < need) {
        if (returned != 0 && !p.write_user_u32(returned, need)) return kAccessViolation;
        return kBufferTooSmall;
      }
      UserClock clock;
      const uint64_t cycles_per_us = p.host().user_clock(&clock) ? clock.tsc_ticks_per_us : 0;      // (the timestamp counter's rate; 0 if it is not known)
      ByteBuffer out(p.files().allocator());
      Writer w(out);
      for (uint32_t i = 0; i < processors; ++i) {
        uint64_t idle = 0, busy = 0;
        processor_time(p, i, &idle, &busy);
        w.u64(idle / 10 * cycles_per_us);
      }
      if (!w.ok()) return kNoMemory;
      if (!p.write_user(buffer, out.view())) return kAccessViolation;
      if (returned != 0 && !p.write_user_u32(returned, need)) return kAccessViolation;
      return kSuccess;
    }
    case kBrandString:
      if ((buffer & 3) != 0) return kDatatypeMisalignment;
      break;
    default: break;
  }
  // The classes with a fixed answer: built here, then given if the buffer has the size the class asks for.
  enum class Fit { Exact, AtLeast } fit = Fit::AtLeast;
  ByteBuffer answer(p.files().allocator());
  Writer w(answer);
  switch (info_class) {
    case kBasic: case kEmulationBasic: case kNativeBasic:      // SYSTEM_BASIC_INFORMATION (the 64-bit system's, the one a 32-bit program is shown, this machine's)
      basic_information(w, processors, total);
      fit = Fit::Exact;
      break;
    case kCpu: case kEmulationCpu: cpu_information(w, processors, info_class == kEmulationCpu); break;
    case kPerformance: {      // SYSTEM_PERFORMANCE_INFORMATION (312 bytes): the idle time and the memory figures
      uint64_t idle = 0;
      for (uint32_t i = 0; i < processors; ++i) {
        uint64_t one = 0, busy = 0;
        processor_time(p, i, &one, &busy);
        idle += one;
      }
      w.u64(idle);                                                           // IdleTime
      w.zeros(36);                                                           // the transfer and operation counts
      w.u32(uint32_t(available / 4096));                                     // AvailablePages
      w.u32(uint32_t((total > available ? total - available : 0) / 4096));   // CommittedPages
      w.u32(uint32_t(total / 4096));                                         // CommitLimit
      w.u32(uint32_t((total > available ? total - available : 0) / 4096));   // PeakCommitment
      w.zeros(312 - 60);
      break;
    }
    case kModules: case kModulesEx: {      // RTL_PROCESS_MODULES (a count and the modules) / RTL_PROCESS_MODULE_INFORMATION_EX entries and a terminating NextOffset of 0
      IProcessRuntime::KernelImage image;
      const bool known = runtime && runtime->kernel_image(&image);
      if (info_class == kModules) {
        w.u32(known ? 1 : 0); w.u32(0);
        if (known) kernel_module(w, image);
      } else {
        if (known) {
          w.u16(320); w.zeros(6);      // NextOffset
          kernel_module(w, image);
          w.u32(image.checksum); w.u32(image.timestamp); w.u64(image.default_base);      // ImageCheckSum, TimeDateStamp, DefaultBase
        }
        w.u16(0);
      }
      break;
    }
    case kFileCache: w.zeros(64); break;      // SYSTEM_CACHE_INFORMATION: (file data is cached by the file systems themselves, not in a cache that has these figures)
    case kInterrupts:      // SYSTEM_INTERRUPT_INFORMATION (24 bytes) for each processor: ContextSwitches, DpcCount, DpcRate, TimeIncrement, DpcBypassCount, ApcBypassCount
      for (uint32_t i = 0; i < processors; ++i) { w.u32(0); w.u32(0); w.u32(0); w.u32(156250); w.u32(0); w.u32(0); }
      break;
    case kTimeAdjustment:      // SYSTEM_TIME_ADJUSTMENT_QUERY: TimeAdjustment, TimeIncrement, TimeAdjustmentDisabled (the clock is not adjusted)
      w.u32(156250); w.u32(156250); w.u8(1); w.zeros(3);
      fit = Fit::Exact;
      break;
    case kKernelDebugger: w.u8(0); w.u8(1); break;      // SYSTEM_KERNEL_DEBUGGER_INFORMATION: no kernel debugger (DebuggerEnabled 0, DebuggerNotPresent 1)
    case kKernelDebuggerEx: w.u8(0); w.u8(0); w.u8(0); break;      // SYSTEM_KERNEL_DEBUGGER_INFORMATION_EX: not booted for debugging, none enabled, none present
    case kRegistryQuota: w.u32(0xFFFFFFFFu); w.u32(0); w.u64(0); break;      // SYSTEM_REGISTRY_QUOTA_INFORMATION: the registry has no quota
    case kCurrentTimeZone: case kDynamicTimeZone: {      // RTL_TIME_ZONE_INFORMATION (172 bytes) / RTL_DYNAMIC_TIME_ZONE_INFORMATION (432 bytes). The system runs on UTC.
      uint8_t zone[432] = {};
      auto put_text = [&](uint32_t at, const char* text) { for (uint32_t i = 0; text[i]; ++i) zone[at + 2 * i] = uint8_t(text[i]); };
      put_text(4, "@tzres.dll,-112");      // StandardName
      put_text(88, "@tzres.dll,-111");     // DaylightName
      if (info_class == kDynamicTimeZone) put_text(172, "UTC");      // TimeZoneKeyName
      w.bytes(ConstByteView(zone, info_class == kDynamicTimeZone ? 432 : 172));
      break;
    }
    case kSharedDataAlignment: w.u32(64); break;      // the cache line
    case kLogicalProcessors: logical_processors(w, processors > 64 ? 64 : processors); break;
    case kBrandString: brand_string(w); break;
    case kFeatures: w.u64(cpu_identity().feature_bits); w.zeros(24); break;      // SYSTEM_PROCESSOR_FEATURES_INFORMATION
    case kFeatureBitmap: w.zeros(16); fit = Fit::Exact; break;      // the PF_ features from 64 on (all of them ARM's)
    case kLeapSecond: w.u8(1); w.zeros(3); w.u32(0); break;      // SYSTEM_LEAP_SECOND_INFORMATION: leap seconds are on (as on Windows 10 1809 and later), no flags
    case kOwnModules: {      // this OS's own class: the loaded modules of the process whose id is in the first 8 bytes of the buffer (0: this one)
      // Reply: u32 count, u32 record size (112), then per module: base (8), size (8), entry (8), flags (4: bit 0 the program), name length in characters (4), name (40 UTF-16 characters).
      constexpr uint32_t kRecord = 112, kMaxModules = 64;
      uint64_t pid = 0;
      if (length >= 8) p.read_user_u64(buffer, &pid);
      if (pid == 0) pid = p.id();
      IProcessRuntime::ModuleEntry modules[kMaxModules];
      const uint32_t count = runtime ? runtime->list_modules(pid, modules, kMaxModules) : 0;
      w.u32(count);
      w.u32(kRecord);
      for (uint32_t i = 0; i < count; ++i) {
        uint32_t name_length = 0;
        while (name_length < sizeof modules[i].name && modules[i].name[name_length]) ++name_length;
        w.u64(modules[i].base); w.u64(modules[i].size); w.u64(modules[i].entry);
        w.u32(modules[i].program ? 1 : 0); w.u32(name_length);
        for (uint32_t k = 0; k < 40; ++k) w.u16(k < name_length ? uint8_t(modules[i].name[k]) : 0);
      }
      break;
    }
    default: return kInvalidInfoClass;
  }
  if (!w.ok()) return kNoMemory;
  const uint32_t size = uint32_t(answer.size());
  const bool fits = fit == Fit::Exact ? length == size : length >= size;
  if (!fits) {
    if (returned != 0 && !p.write_user_u32(returned, size)) return kAccessViolation;
    return kInfoLengthMismatch;
  }
  if (!p.write_user(buffer, answer.view())) return kAccessViolation;
  if (returned != 0 && !p.write_user_u32(returned, size)) return kAccessViolation;
  return kSuccess;
}

namespace {

// SYSTEM_SUPPORTED_PROCESSOR_ARCHITECTURES_INFORMATION entries (a DWORD each: Machine, then the bits KernelMode, UserMode, Native, Process, WoW64Container) and the
// terminating zero: x86-64 runs everything, x86 runs 32-bit programs in user mode as WoW64. `process_machine` is the machine of the process asked about (0: none).
void architectures(Writer& w, uint32_t process_machine) {
  constexpr uint32_t kKernel = 1u << 16, kUser = 1u << 17, kNative = 1u << 18, kProcess = 1u << 19, kWow64 = 1u << 20;
  w.u32(0x8664u | kKernel | kUser | kNative | (process_machine == 0x8664u ? kProcess : 0));
  w.u32(0x014Cu | kUser | kWow64 | (process_machine == 0x014Cu ? kProcess : 0));
  w.u32(0);
}

// The machine of the program a process handle names (the Machine of its SECTION_IMAGE_INFORMATION), or a status for a handle that names none.
uint32_t process_machine(Process& p, uint64_t handle, uint32_t* machine) {
  if (handle == 0) { *machine = 0; return kSuccess; }
  if (names_own_process(p, handle)) {
    *machine = p.arch() == UserArch::X86_32 ? 0x014Cu : 0x8664u;
    return kSuccess;
  }
  bool exited = false;
  uint32_t code = 0;
  uint64_t pid = 0;
  if (!process_handle_info(p, handle, &exited, &code, &pid)) return kInvalidHandleStatus;
  *machine = 0x8664u;
  IProcessRuntime::RemoteOp op;
  op.kind = IProcessRuntime::RemoteOp::ProcessInfo;
  if (!exited && p.runtime() && p.runtime()->remote_operation(pid, op) == kSuccess) {
    const uint32_t image_machine = uint32_t(op.image[0x30]) | uint32_t(op.image[0x31]) << 8;      // SECTION_IMAGE_INFORMATION.Machine
    if (image_machine == 0x014Cu) *machine = image_machine;
  }
  return kSuccess;
}

}  // namespace

// NtQuerySystemInformationEx(Class, Input, InputLength, Buffer, Length, ReturnLength). The classes that need an input: the logical processors (107: a
// LOGICAL_PROCESSOR_RELATIONSHIP), the CPU sets (175: a process handle; one SYSTEM_CPU_SET_INFORMATION of 32 bytes for each processor), the machines a process
// can run (181, 230: a process handle, or 0) and the idle cycles of a processor group (83: a USHORT). The other classes are those of NtQuerySystemInformation.
uint32_t nt_set_system_information(Process& p, const SyscallRequest& r) {
  (void)p;
  const uint32_t info_class = uint32_t(r.args[0]), length = uint32_t(r.args[2]);
  if (info_class == kTimeAdjustment && length != 8) [[unlikely]] return kInfoLengthMismatch;      // SYSTEM_TIME_ADJUSTMENT { ULONG TimeAdjustment; BOOLEAN TimeAdjustmentDisabled; }
  return 0xC0000061u;      // STATUS_PRIVILEGE_NOT_HELD
}

uint32_t nt_query_system_information_ex(Process& p, const SyscallRequest& r) {
  uint64_t buffer_length = 0, returned = 0;
  if (!argument(p, r, 4, &buffer_length) || !argument(p, r, 5, &returned)) return kAccessViolation;
  const uint32_t info_class = uint32_t(r.args[0]), input_length = uint32_t(r.args[2]), length = uint32_t(buffer_length);
  const uint64_t input = r.args[1], buffer = r.args[3];
  IProcessRuntime* runtime = p.runtime();
  const uint32_t processors = runtime ? runtime->processor_count() : 1;
  const uint32_t cores = processors > 64 ? 64 : processors;
  uint32_t wanted_input = 0;
  switch (info_class) {
    case kLogicalProcessorsEx: wanted_input = 4; break;
    case kCpuSets: case kArchitectures: case kArchitectures2: wanted_input = 8; break;
    case kIdleCycleTime: wanted_input = 2; break;
    default: {
      SyscallRequest plain = r;      // the same question without an input
      plain.args[0] = info_class;
      plain.args[1] = buffer;
      plain.args[2] = buffer_length;
      plain.args[3] = returned;
      return nt_query_system_information(p, plain);
    }
  }
  // A 32-bit program's handle is 4 bytes (its ntdll passes the input as it is): it is widened as WoW64 does, sign-extended (NtCurrentProcess() stays -1).
  const bool narrow_handle = wanted_input == 8 && p.arch() == UserArch::X86_32 && input_length == 4;
  if (narrow_handle) wanted_input = 4;
  if (input == 0 || input_length != wanted_input) [[unlikely]] return kInvalidParameter;
  uint8_t in[8] = {};
  if (!p.read_user(input, ByteView(in, wanted_input))) [[unlikely]] return kAccessViolation;
  uint64_t first = 0;
  for (uint32_t i = 0; i < wanted_input; ++i) first |= uint64_t{in[i]} << (8 * i);
  if (narrow_handle) first = uint64_t(int64_t(int32_t(uint32_t(first))));
  if (info_class == kIdleCycleTime) {
    if (first != 0) return kInvalidParameter;      // (one processor group: 0)
    SyscallRequest plain = r;
    plain.args[0] = info_class;
    plain.args[1] = buffer;
    plain.args[2] = buffer_length;
    plain.args[3] = returned;
    return nt_query_system_information(p, plain);
  }
  ByteBuffer answer(p.files().allocator());
  Writer w(answer);
  uint32_t short_status = kInfoLengthMismatch;
  if (info_class == kArchitectures || info_class == kArchitectures2) {
    uint32_t machine = 0;
    const uint32_t status = process_machine(p, first, &machine);
    if (status != kSuccess) return status;
    architectures(w, machine);
    short_status = kBufferTooSmall;
  } else if (info_class == kCpuSets) {
    uint32_t machine = 0;
    if (first != 0) {
      const uint32_t status = process_machine(p, first, &machine);
      if (status != kSuccess) return status;
    }
    for (uint32_t i = 0; i < cores; ++i) {
      w.u32(32); w.u32(0);      // Size, Type: CpuSetInformation
      w.u32(0x100 + i); w.u16(0); w.u8(i); w.u8(i); w.u8(0); w.u8(0); w.u8(0); w.u8(0);      // Id, Group, LogicalProcessorIndex, CoreIndex, LastLevelCacheIndex, NumaNodeIndex, EfficiencyClass, flags
      w.zeros(4); w.u64(0);      // Reserved, AllocationTag
    }
    short_status = kBufferTooSmall;
  } else {
    const uint32_t relation = uint32_t(first);
    if (relation > Topology::Module && relation != 0xFFFF) return kInvalidParameter;
    logical_processors_ex(w, relation, cores);
  }
  if (!w.ok()) return kNoMemory;
  if (length < answer.size()) {
    if (returned != 0 && !p.write_user_u32(returned, uint32_t(answer.size()))) return kAccessViolation;
    return short_status;
  }
  if (!p.write_user(buffer, answer.view())) return kAccessViolation;
  if (returned != 0 && !p.write_user_u32(returned, uint32_t(answer.size()))) return kAccessViolation;
  return kSuccess;
}


namespace {
volatile uint32_t g_shutdown_request = 0;      // 0 none, 1 shut down, 2 restart
}  // namespace

uint32_t nt_shutdown_system(Process& p, const SyscallRequest& r) {
  const uint32_t action = static_cast<uint32_t>(r.args[0]);
  if (action > 2) return 0xC000000Du;                                  // STATUS_INVALID_PARAMETER
  if (!caller_privilege_enabled(p, 19 /* SeShutdownPrivilege */)) return 0xC0000061u;      // STATUS_PRIVILEGE_NOT_HELD
  __atomic_store_n(&g_shutdown_request, action == 1 ? 2u : 1u, __ATOMIC_RELEASE);
  return 0;
}

bool take_system_shutdown(bool* restart) {
  const uint32_t request = __atomic_exchange_n(&g_shutdown_request, 0u, __ATOMIC_ACQ_REL);
  if (request == 0) return false;
  *restart = request == 2;
  return true;
}

}  // namespace process::windowsabi
