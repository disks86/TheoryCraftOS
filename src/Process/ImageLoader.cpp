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
#include "Process/ImageLoader.hpp"

namespace process {

namespace {

// [offset, offset + size) lies inside the file.
bool in_file(ConstByteView file, uint64_t offset, uint64_t size) { return offset <= file.size() && size <= file.size() - offset; }

uint8_t elf_protection(uint32_t flags) {
  return uint8_t(((flags & exe::kPfRead) ? kProtRead : 0) | ((flags & exe::kPfWrite) ? kProtWrite : 0) | ((flags & exe::kPfExecute) ? kProtExecute : 0));
}

bool put_word(AddressSpace& space, uint64_t address, uint64_t value) {
  uint8_t raw[8];
  for (uint32_t i = 0; i < 8; ++i) raw[i] = uint8_t(value >> (8 * i));
  return space.write_privileged(address, ConstByteView(raw, 8));
}

// One page-aligned run of the image and the permissions it needs.
struct Run {
  uint64_t start = 0, end = 0;
  uint8_t protection = 0;
};

}  // namespace

namespace {

// Maps the PT_LOAD segments of `elf` at `bias` (0 for a fixed-address executable) and copies their file bytes.
LoadStatus map_elf(const exe::ElfFile& elf, ConstByteView file, AddressSpace& space, uint64_t bias, LoadedImage* out) {

  // Pass 1: check every PT_LOAD and map the runs.
  Run run;
  bool have_run = false;
  uint64_t previous_end = 0, low = ~uint64_t{0}, high = 0;
  for (const exe::ElfSegment& seg : elf.segments().view()) {
    if (seg.type != exe::kPtLoad || seg.mem_size == 0) continue;
    if (seg.file_size > seg.mem_size || !in_file(file, seg.offset, seg.file_size)) [[unlikely]] return LoadStatus::Malformed;
    if (seg.vaddr > AddressSpace::kUserTop || bias > AddressSpace::kUserTop - seg.vaddr) [[unlikely]] return LoadStatus::Malformed;
    const uint64_t start = seg.vaddr + bias;
    if (seg.mem_size > AddressSpace::kUserTop - start) [[unlikely]] return LoadStatus::Malformed;
    const uint64_t end = start + seg.mem_size;
    if (start < previous_end) [[unlikely]] return LoadStatus::Malformed;      // the table must be in ascending order and not overlap
    previous_end = end;
    uint64_t page_end = 0;
    if (!AddressSpace::round_up(end, &page_end)) [[unlikely]] return LoadStatus::Malformed;
    const uint64_t page_start = AddressSpace::round_down(start);
    if (page_start == 0) [[unlikely]] return LoadStatus::Malformed;      // page zero stays unmapped so null pointers fault
    if (have_run && page_start < run.end) {
      if (page_end > run.end) run.end = page_end;
      run.protection |= elf_protection(seg.flags);
    } else {
      if (have_run && !space.map(run.start, run.end - run.start, run.protection)) [[unlikely]] return LoadStatus::OutOfMemory;
      run = Run{page_start, page_end, elf_protection(seg.flags)};
      have_run = true;
    }
    if (page_start < low) low = page_start;
    if (page_end > high) high = page_end;
  }
  if (!have_run) [[unlikely]] return LoadStatus::Malformed;
  if (!space.map(run.start, run.end - run.start, run.protection)) [[unlikely]] return LoadStatus::OutOfMemory;

  // Pass 2: copy the file bytes (the zero tail is already there).
  LoadedImage image;
  image.base = low;
  image.end = high;
  image.entry = elf.entry() + bias;
  image.phent = elf.program_header_size();
  image.phnum = elf.program_header_count();
  for (const exe::ElfSegment& seg : elf.segments().view()) {
    if (seg.type != exe::kPtLoad || seg.mem_size == 0) continue;
    if (seg.file_size && !space.write_privileged(seg.vaddr + bias, file.subview(seg.offset, seg.file_size))) [[unlikely]] return LoadStatus::Malformed;
    if (image.phdr == 0 && elf.program_header_offset() >= seg.offset && elf.program_header_offset() - seg.offset < seg.file_size) image.phdr = seg.vaddr + bias + (elf.program_header_offset() - seg.offset);
  }
  if (!space.check(image.entry, 1, kProtExecute)) [[unlikely]] return LoadStatus::Malformed;
  *out = image;
  return LoadStatus::Ok;
}

// A program whose segments reach into the interpreter's place (a fixed-address program at that height) cannot have one there.
bool loader_overlaps(const LoadedImage& program) { return program.end > kElfInterpreterBase && program.base < kElfInterpreterBase + kElfInterpreterSpan; }

bool loadable(const exe::ElfFile& elf) {
  return elf.is_64() && elf.data_encoding() == exe::ElfData::Little && (elf.type() == exe::kElfExecutable || elf.type() == exe::kElfShared);
}

}  // namespace

LoadStatus load_elf(const exe::ElfFile& elf, ConstByteView file, AddressSpace& space, LoadedImage* out) {
  if (!loadable(elf)) [[unlikely]] return LoadStatus::Unsupported;
  if (!elf.interpreter().empty()) return LoadStatus::NeedsLibraries;
  return map_elf(elf, file, space, elf.type() == exe::kElfShared ? kElfPieBase : 0, out);
}

LoadStatus load_dynamic_elf(const exe::ElfFile& elf, ConstByteView file, const exe::ElfFile& interpreter, ConstByteView interpreter_file, AddressSpace& space,
                            LoadedImage* out) {
  if (!loadable(elf)) [[unlikely]] return LoadStatus::Unsupported;
  // The interpreter is a shared object of its own (ld.so asks for no interpreter itself), for the same CPU as the program.
  if (!loadable(interpreter) || interpreter.type() != exe::kElfShared || !interpreter.interpreter().empty() || interpreter.machine() != elf.machine()) [[unlikely]]
    return LoadStatus::Malformed;
  LoadedImage program, loader;
  LoadStatus status = map_elf(elf, file, space, elf.type() == exe::kElfShared ? kElfPieBase : 0, &program);
  if (status != LoadStatus::Ok) [[unlikely]] return status;
  if (loader_overlaps(program)) [[unlikely]] return LoadStatus::Malformed;
  status = map_elf(interpreter, interpreter_file, space, kElfInterpreterBase, &loader);
  if (status != LoadStatus::Ok) [[unlikely]] return status;
  if (loader.end > kElfInterpreterBase + kElfInterpreterSpan) [[unlikely]] return LoadStatus::Malformed;
  LoadedImage image = program;
  image.entry = loader.entry;      // the thread starts in the loader, which finds the program by AT_PHDR and jumps to AT_ENTRY
  image.program_entry = program.entry;
  image.interpreter_base = kElfInterpreterBase;
  *out = image;
  return LoadStatus::Ok;
}

LoadStatus load_pe(const exe::PeFile& pe, ConstByteView file, AddressSpace& space, LoadedImage* out, bool require_entry) {
  if (pe.is_dll()) [[unlikely]] return LoadStatus::Unsupported;
  // A 64-bit program, or a 32-bit one into an address space that was made for one (set_top: its pointers do not reach further).
  if (!pe.is_pe32_plus() && !(pe.machine() == exe::kPeMachineI386 && space.is_32bit())) [[unlikely]] return LoadStatus::Unsupported;
  return map_pe_image(pe, file, space, pe.image_base(), require_entry, out);
}

bool pe_image_contains_code(const exe::PeFile& pe) {
  // Windows: code if it has a size of code or an entry point; otherwise only an odd section alignment, or a single executable section, makes it code.
  bool code = pe.entry_rva() != 0 || pe.size_of_code() != 0 || (pe.section_alignment() % 4096) != 0;
  if (pe.sections().count() == 1 && (pe.sections().view()[0].characteristics & 0x20000000u)) code = true;      // IMAGE_SCN_MEM_EXECUTE
  return code;
}

void describe_pe_image(const exe::PeFile& pe, uint64_t file_size, uint8_t (&out)[64], ConstByteView file) {
  for (uint8_t& b : out) b = 0;
  auto put = [&](uint32_t at, uint64_t value, uint32_t bytes) { for (uint32_t i = 0; i < bytes; ++i) out[at + i] = uint8_t(value >> (8 * i)); };
  put(0, pe.image_base() + pe.entry_rva(), 8);
  put(16, pe.stack_reserve(), 8);
  put(24, pe.stack_commit(), 8);
  put(32, pe.subsystem(), 4);
  put(36, pe.subsystem_minor(), 2);
  put(38, pe.subsystem_major(), 2);
  put(40, pe.os_major(), 2);
  put(42, pe.os_minor(), 2);
  put(44, pe.characteristics(), 2);
  put(46, pe.dll_characteristics(), 2);
  put(48, pe.machine(), 2);
  const bool code = pe_image_contains_code(pe);
  put(50, code ? 1 : 0, 1);
  uint32_t flags = (pe.dll_characteristics() & 0x40) ? 0x04 : 0;      // ImageDynamicallyRelocated
  uint32_t com_rva = 0, com_size = 0;
  const bool managed = pe.directory(14, &com_rva, &com_size) && com_rva != 0 && com_size != 0;      // IMAGE_DIRECTORY_ENTRY_COM_DESCRIPTOR
  uint64_t at = 0;
  if (managed && pe.rva_to_offset(com_rva, &at) && at <= file.size() && file.size() - at >= 20) {      // IMAGE_COR20_HEADER: cb, version 2.5 or later, Flags at 16
    const uint32_t major = file[at + 4] | (uint32_t(file[at + 5]) << 8), minor = file[at + 6] | (uint32_t(file[at + 7]) << 8);
    const uint32_t cor_flags = file[at + 16] | (uint32_t(file[at + 17]) << 8) | (uint32_t(file[at + 18]) << 16) | (uint32_t(file[at + 19]) << 24);
    if ((cor_flags & 1) && (major > 2 || (major == 2 && minor >= 5))) {      // COMIMAGE_FLAGS_ILONLY
      flags |= 0x02;      // ComPlusILOnly
      if (!pe.is_pe32_plus()) {
        if (!(cor_flags & 2)) flags |= 0x01;      // ComPlusNativeReady (not 32BITREQUIRED)
        if (cor_flags & 0x20000) flags |= 0x20;      // ComPlusPrefer32bit
      }
    }
  }
  put(51, flags, 1);
  put(52, managed ? 1 : 0, 4);      // LoaderFlags
  put(56, file_size, 4);
  put(60, pe.checksum(), 4);
}

bool place_pe_sections(const exe::PeFile& pe, ConstByteView file, uint64_t image_pages, PeSectionPlacement* out, uint32_t capacity, uint32_t* count) {
  *count = 0;
  for (const exe::PeSection& section : pe.sections().view()) {
    const uint64_t span = section.virtual_size ? section.virtual_size : section.raw_size;
    if (span == 0) continue;
    if (*count >= capacity) [[unlikely]] return false;
    if (section.virtual_address % AddressSpace::kPageSize != 0 || section.virtual_address > image_pages || span > image_pages - section.virtual_address) return false;
    PeSectionPlacement& p = out[(*count)++];
    p.rva = section.virtual_address;
    p.span = span;
    p.protection = uint8_t(((section.characteristics & exe::kPeSectionRead) ? kProtRead : 0) | ((section.characteristics & exe::kPeSectionWrite) ? kProtWrite : 0) |
                           ((section.characteristics & exe::kPeSectionExecute) ? kProtExecute : 0));
    // The file is mapped from the 512-byte boundary below the raw data, so a raw pointer that is not aligned shows the bytes in front of it too, and (then) the rest of the
    // page is what the file has there rather than zeros.
    const uint64_t delta = section.raw_offset & 511u;
    const uint64_t from = section.raw_offset - delta;
    uint64_t copy = section.raw_size < span ? section.raw_size : span;
    uint64_t source = section.raw_offset;
    if (delta != 0 && copy != 0 && from < file.size()) {
      uint64_t page_end = 0, mapped = 0;
      if (!AddressSpace::round_up(delta + section.raw_size, &page_end) || !AddressSpace::round_up(span, &mapped)) return false;
      copy = page_end < mapped ? page_end : mapped;
      if (copy > file.size() - from) copy = file.size() - from;
      source = from;
    }
    if (copy && !in_file(file, source, copy)) return false;
    p.source = source;
    p.copy = copy;
  }
  return true;
}

namespace {
// The pieces of an image that were mapped so far, to give back if the rest fails.
struct MappedPieces {
  static constexpr uint32_t kMax = 97;      // the headers and up to 96 sections
  uint64_t base[kMax] = {}, size[kMax] = {};
  uint32_t count = 0;
  bool add(uint64_t at, uint64_t bytes) { if (count >= kMax) [[unlikely]] return false; base[count] = at; size[count++] = bytes; return true; }
  void release(AddressSpace& space) { while (count > 0) { --count; space.unmap(base[count], size[count]); } }
};

LoadStatus map_pe_image_pieces(const exe::PeFile& pe, ConstByteView file, AddressSpace& space, uint64_t base, bool require_entry, LoadedImage* out, MappedPieces& pieces,
                               bool foreign_view) {
  // (a 32-bit image with nothing to run can be mapped like data; one with code too when it is only a view of an image section in a 64-bit program)
  const bool data_only_32bit = !pe.is_pe32_plus() && pe.machine() == 0x14C && (foreign_view || !pe_image_contains_code(pe));
  // What runs in this address space: x86-64 code in a 64-bit program's, i386 code in a 32-bit program's.
  const bool runs_here = space.is_32bit() ? !pe.is_pe32_plus() && pe.machine() == exe::kPeMachineI386 : pe.is_pe32_plus() && pe.machine() == exe::kPeMachineAmd64;
  if (!runs_here && !data_only_32bit) [[unlikely]] return LoadStatus::Unsupported;
  if (pe.section_alignment() < AddressSpace::kPageSize) [[unlikely]] return LoadStatus::Unsupported;      // the old 512-byte layout shares pages between sections
  const uint64_t image_size = pe.size_of_image();
  uint64_t image_pages = 0;
  if (base == 0 || base % AddressSpace::kPageSize != 0 || !AddressSpace::round_up(image_size, &image_pages) || image_pages == 0 ||
      base >= space.top() || image_pages > space.top() - base) [[unlikely]]
    return LoadStatus::Malformed;

  const uint64_t header_bytes = pe.size_of_headers() < file.size() ? pe.size_of_headers() : file.size();
  if (header_bytes == 0 || header_bytes > image_pages) [[unlikely]] return LoadStatus::Malformed;      // (the last page of the image is whole whatever SizeOfImage says)
  if (pe.sections().count() > MappedPieces::kMax - 1) [[unlikely]] return LoadStatus::Malformed;
  if (!space.map(base, header_bytes, kProtRead)) [[unlikely]] return LoadStatus::OutOfMemory;
  pieces.add(base, header_bytes);
  if (!space.write_privileged(base, file.first(header_bytes))) [[unlikely]] return LoadStatus::Malformed;

  PeSectionPlacement placed[MappedPieces::kMax - 1];
  uint32_t placed_count = 0;
  if (!place_pe_sections(pe, file, image_pages, placed, MappedPieces::kMax - 1, &placed_count)) [[unlikely]] return LoadStatus::Malformed;
  for (uint32_t i = 0; i < placed_count; ++i) {
    const PeSectionPlacement& section = placed[i];
    if (!space.map(base + section.rva, section.span, section.protection)) [[unlikely]] return LoadStatus::Malformed;      // overlaps the headers or another section
    pieces.add(base + section.rva, section.span);
    if (section.copy && !space.write_privileged(base + section.rva, file.subview(section.source, section.copy))) [[unlikely]] return LoadStatus::Malformed;
  }
  if (pe.entry_rva() >= image_pages || (require_entry && pe.entry_rva() == 0)) [[unlikely]] return LoadStatus::Malformed;
  LoadedImage image;
  image.base = base;
  image.end = base + image_pages;
  image.entry = pe.entry_rva() ? base + pe.entry_rva() : 0;
  if (!pe.is_dll() && image.entry != 0 && !space.check(image.entry, 1, kProtExecute)) [[unlikely]] return LoadStatus::Malformed;      // (a library whose entry point cannot run fails when it is called)
  *out = image;
  return LoadStatus::Ok;
}
}  // namespace

LoadStatus map_pe_image(const exe::PeFile& pe, ConstByteView file, AddressSpace& space, uint64_t base, bool require_entry, LoadedImage* out, bool foreign_view) {
  MappedPieces pieces;
  const LoadStatus status = map_pe_image_pieces(pe, file, space, base, require_entry, out, pieces, foreign_view);
  if (status != LoadStatus::Ok) pieces.release(space);      // (what was mapped goes back: a failed load leaves nothing behind)
  return status;
}

LoadStatus map_stack(AddressSpace& space, uint64_t size, uint64_t* top, bool windows) {
  uint64_t rounded = 0;
  if (size == 0 || !AddressSpace::round_up(size, &rounded) || rounded > space.top() - 2 * AddressSpace::kPageSize) [[unlikely]] return LoadStatus::Malformed;
  // The page above stays unmapped. (In a 32-bit program the shared user data page is the last one below the top: the stack ends 64 KiB under it. A 64-bit Windows
  // program's addresses end 64 KiB below the top: its stack ends a page under that.)
  const uint64_t end = space.is_32bit() ? space.top() - 0x20000
                     : windows && space.top() > AddressSpace::kWindowsUserLimit64 ? AddressSpace::kWindowsUserLimit64 - AddressSpace::kPageSize
                     : space.top() - AddressSpace::kPageSize;
  if (rounded >= end) [[unlikely]] return LoadStatus::Malformed;
  if (!space.map(end - rounded, rounded, kProtRead | kProtWrite)) [[unlikely]] return LoadStatus::OutOfMemory;
  *top = end;
  return LoadStatus::Ok;
}

LoadStatus build_linux_stack(AddressSpace& space, uint64_t stack_top, const LoadedImage& image, ArrayView<const StringView> arguments,
                             ArrayView<const StringView> environment, StringView executable, ConstByteView random, uint64_t* stack_pointer, StringView platform) {
  if (random.size() != 16 || arguments.size() > 4096 || environment.size() > 4096) [[unlikely]] return LoadStatus::Malformed;
  uint64_t string_bytes = 0;
  for (const StringView& s : arguments) string_bytes += s.size() + 1;      // each is bounded below, so the sum cannot wrap
  for (const StringView& s : environment) string_bytes += s.size() + 1;
  if (executable.size() > kMaxStartupStrings) [[unlikely]] return LoadStatus::Malformed;
  string_bytes += executable.size() + 1 + platform.size() + 1;
  if (string_bytes > kMaxStartupStrings) [[unlikely]] return LoadStatus::Malformed;
  if (string_bytes > stack_top) [[unlikely]] return LoadStatus::Malformed;

  // Strings first (arguments then environment, ascending from `strings`), then the 16 random bytes just below them.
  const uint64_t strings = stack_top - string_bytes;
  uint64_t cursor = strings;
  const uint8_t nul = 0;
  const uint64_t executable_at = strings + (string_bytes - platform.size() - 1 - executable.size() - 1);
  const uint64_t platform_at = strings + (string_bytes - platform.size() - 1);
  for (uint32_t pass = 0; pass < 4; ++pass) {
    ArrayView<const StringView> group = pass == 0 ? arguments : pass == 1 ? environment : ArrayView<const StringView>();
    if (pass == 2) group = ArrayView<const StringView>(&executable, 1);
    if (pass == 3) group = ArrayView<const StringView>(&platform, 1);
    for (const StringView& s : group) {
      if (!space.write_privileged(cursor, s.bytes()) || !space.write_privileged(cursor + s.size(), ConstByteView(&nul, 1))) [[unlikely]]
        return LoadStatus::OutOfMemory;
      cursor += s.size() + 1;
    }
  }
  const uint64_t random_address = (strings - 16) & ~uint64_t{15};
  if (strings < 16 || !space.write_privileged(random_address, random)) [[unlikely]] return LoadStatus::OutOfMemory;

  // AT_HWCAP / AT_HWCAP2 of an AArch64 program: what the emulator implements (FP, Advanced SIMD, crypto, CRC32, LSE atomics, half precision, dot product, SVE, SVE2, SME and the Armv8.6 matrix and BFloat16 extensions)
  uint64_t hwcap = 0, hwcap2 = 0;
  if (platform == StringView("aarch64")) {
    hwcap = 0x4fef7fb;
    hwcap2 = 0x777e | 0x7F800000 | (uint64_t{1} << 37) | (uint64_t{0xFFF} << 48);      // + SME, its integer and floating point outer products, FA64, SME2, and FPMR, LUT, FAMINMAX, FP8 (and its SME forms, and SME_LUTv2)
  }
  // Of a LoongArch program: CPUCFG, the AM* atomics, unaligned access, floating point and CRC32 (no vector extensions: the emulator has none)
  if (platform == StringView("loongarch64")) hwcap = 0x4F;
  struct Aux { uint64_t key, value; };
  const Aux aux[] = {{3, image.phdr}, {4, image.phent}, {5, image.phnum}, {6, AddressSpace::kPageSize}, {7, image.interpreter_base}, {8, 0},
                     {9, image.program_entry ? image.program_entry : image.entry}, {11, 0}, {12, 0},
                     {13, 0}, {14, 0}, {15, platform_at}, {16, hwcap}, {17, 100}, {23, 0}, {25, random_address}, {26, hwcap2}, {31, executable_at},
                     {image.vdso_base ? 33u : 1u, image.vdso_base}, {0, 0}};      // AT_SYSINFO_EHDR, or AT_IGNORE without a vDSO
  const uint64_t words = 1 + arguments.size() + 1 + environment.size() + 1 + 2 * (sizeof(aux) / sizeof(aux[0]));
  if (words * 8 > random_address) [[unlikely]] return LoadStatus::Malformed;
  const uint64_t sp = (random_address - words * 8) & ~uint64_t{15};
  uint64_t at = sp;
  bool ok = put_word(space, at, arguments.size());
  at += 8;
  uint64_t string_at = strings;
  for (const StringView& s : arguments) { ok = ok && put_word(space, at, string_at); at += 8; string_at += s.size() + 1; }
  ok = ok && put_word(space, at, 0); at += 8;
  for (const StringView& s : environment) { ok = ok && put_word(space, at, string_at); at += 8; string_at += s.size() + 1; }
  ok = ok && put_word(space, at, 0); at += 8;
  for (const Aux& a : aux) { ok = ok && put_word(space, at, a.key) && put_word(space, at + 8, a.value); at += 16; }
  if (!ok) [[unlikely]] return LoadStatus::OutOfMemory;      // the stack mapping is too small
  *stack_pointer = sp;
  return LoadStatus::Ok;
}

uint64_t windows_initial_stack_pointer(uint64_t stack_top) { return ((stack_top - 0x28) & ~uint64_t{15}) | 8; }

bool windows_initial_stack_32(IUserMemory& memory, uint64_t stack_top, uint32_t argument, uint32_t argument2, uint64_t* stack_pointer) {
  // As a call leaves it: the return address (none: the routine never returns), then the two arguments. ESP + 4 is 16-byte aligned, as compilers expect.
  const uint64_t sp = ((stack_top - 0x40) & ~uint64_t{15}) - 4;
  uint8_t words[12] = {};
  for (uint32_t i = 0; i < 4; ++i) {
    words[4 + i] = static_cast<uint8_t>(argument >> (8 * i));
    words[8 + i] = static_cast<uint8_t>(argument2 >> (8 * i));
  }
  if (!memory.write(sp, ConstByteView(words))) [[unlikely]] return false;
  *stack_pointer = sp;
  return true;
}

}  // namespace process
