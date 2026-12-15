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

// Runs statements through the SQLite engine for scripts/sqlite_differential.py, which compares the answers with those of the real SQLite.
//
// Commands come from standard input, one on a line; every one is answered with lines that end with a ".":
//   new               all connections are closed and all files are gone
//   open <n> <path>   connection n (0..7), to a file in memory ("/t.db"); made if it is not there
//   close <n>
//   sql <n> <bytes>   the statements follow on the next lines (that many bytes and a line feed)
//   crash <folder> <seeds> <bytes>   the setup and then the transactions, separated by ";;", follow: see SqliteCrash.cpp. Answers "f <file> <unit>", "x <problem>", "n ..."
//   put <host> <path>, get <path> <host>   copies a file in and out; `get` of a file that is not there removes the other one
// Answers: "c name|type ..." (hex), "r value ..." (n, i5, f<hex of the double>, t<hex>, b<hex>), "o <changes>", "e CODE message".
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <string>
#include <vector>
#include "Database/Sqlite/Engine.hpp"
#include "FileSystem/Ram/RamFileSystem.hpp"

using namespace database::sqlite;

struct SqliteCrashes {   // (SqliteCrash.cpp)
  std::vector<std::string> problems, files;
  long states = 0, failures = 0;
};
void run_sqlite_crashes(const std::string& setup, const std::vector<std::string>& units, unsigned seeds, const char* folder, SqliteCrashes* out);

namespace {

struct MallocAllocator final : allocators::IAllocator {
  void* allocate(uint64_t size) override { return malloc(size); }
  void* allocate_aligned(uint64_t size, uint64_t alignment) override { return alignment <= 16 ? malloc(size) : aligned_alloc(alignment, (size + alignment - 1) / alignment * alignment); }
  void deallocate(void* p) override { free(p); }
};

void hex(StringView s) {
  for (uint64_t i = 0; i < s.size(); ++i) printf("%02x", static_cast<uint8_t>(s[i]));
}

struct Printer final : AnswerSink {
  uint64_t rows = 0;
  bool columns(ArrayView<const AnswerColumn> columns) override {
    printf("c");
    for (const AnswerColumn& c : columns) {
      printf(" ");
      hex(c.name);
      printf("|");
      hex(c.type);
    }
    printf("\n");
    rows = 0;
    return true;
  }
  Flow row(ArrayView<const Value> values) override {
    printf("r");
    for (const Value& v : values) {
      switch (v.type()) {
        case ValueType::Null: printf(" n"); break;
        case ValueType::Integer: printf(" i%lld", static_cast<long long>(v.integer())); break;
        case ValueType::Real: {
          const double d = v.real();
          uint64_t bits;
          memcpy(&bits, &d, 8);
          printf(" f%016llx", static_cast<unsigned long long>(bits));
          break;
        }
        case ValueType::Text: printf(" t"); hex(v.text()); break;
        case ValueType::Blob: printf(" b"); hex(v.text()); break;
      }
    }
    printf("\n");
    return ++rows < 100000 ? Flow::Go : Flow::Stop;
  }
};

struct Deadline final : ICancelSource {
  time_t end = 0;
  bool cancel_wanted() const override { return time(nullptr) > end; }
};

}  // namespace

int run_sqlite_script() {
  MallocAllocator allocator;
  UniquePointer<filesystem::RamFileSystem> files;
  UniquePointer<FileRegistry> registry;
  UniquePointer<Engine> engines[8];
  Deadline deadline;
  const auto fresh = [&] {
    for (auto& e : engines) e.reset();
    registry = UniquePointer<FileRegistry>::make(allocator, allocator);
    files = UniquePointer<filesystem::RamFileSystem>::make(allocator, allocator);
  };
  fresh();
  char line[2048], a[1024], b[1024];
  while (fgets(line, sizeof line, stdin)) {
    uint32_t n;
    unsigned long long bytes;
    if (!strncmp(line, "new", 3)) {
      fresh();
    } else if (sscanf(line, "open %u %1023s", &n, a) == 2 && n < 8) {
      engines[n] = UniquePointer<Engine>::make(allocator, allocator, *registry, files.get());
      deadline.end = time(nullptr) + 20;
      engines[n]->set_cancel(&deadline);
      if (!engines[n]->open(a, true)) printf("e %s %.*s\n", code_name(engines[n]->fault().code_or_memory()), static_cast<int>(engines[n]->fault().message().size()), engines[n]->fault().message().data());
    } else if (sscanf(line, "close %u", &n) == 1 && n < 8) {
      engines[n].reset();
    } else if (sscanf(line, "sql %u %llu", &n, &bytes) == 2 && n < 8 && engines[n]) {
      char* text = static_cast<char*>(malloc(bytes + 1));
      if (fread(text, 1, bytes + 1, stdin) != bytes + 1) return 1;
      const StringView sql(text, bytes);
      uint64_t at = 0;
      uint32_t variables = 0;
      const Value nothing[100];
      deadline.end = time(nullptr) + 20;
      for (;;) {
        Printer printer;
        bool done;
        if (!engines[n]->run_next(sql, &at, &variables, nothing, printer, &done)) {
          Fault& f = engines[n]->fault();
          printf("e %s ", code_name(f.code_or_memory()));
          for (uint64_t i = 0; i < f.message().size(); ++i) putchar(f.message()[i] == '\n' ? ' ' : f.message()[i]);
          putchar('\n');
          break;
        }
        if (done) break;
        printf("o %lld %s\n", static_cast<long long>(engines[n]->changes()), engines[n]->statement_kind());
      }
      free(text);
    } else if (sscanf(line, "crash %1023s %u %llu", a, &n, &bytes) == 3) {
      std::string text(bytes + 1, 0);
      if (fread(text.data(), 1, bytes + 1, stdin) != bytes + 1) return 1;
      text.pop_back();
      std::vector<std::string> units;
      for (size_t at = 0; at <= text.size();) {
        const size_t end = text.find(";;", at);
        units.push_back(text.substr(at, end == std::string::npos ? end : end - at));
        at = end == std::string::npos ? text.size() + 1 : end + 2;
      }
      const std::string setup = units[0];
      units.erase(units.begin());
      SqliteCrashes result;
      run_sqlite_crashes(setup, units, n, a, &result);
      for (const std::string& f : result.files) printf("f %s\n", f.c_str());
      for (std::string p : result.problems) {
        for (char& c : p) c = c == '\n' ? '~' : c;
        printf("x %s\n", p.c_str());
      }
      printf("n %ld %ld\n", result.states, result.failures);
    } else if (sscanf(line, "put %1023s %1023s", a, b) == 2) {
      UniquePointer<filesystem::IFile> file;
      FILE* in = fopen(a, "rb");
      if (in && files->open_file(b, filesystem::OpenMode::CreateTruncate, &file) == filesystem::Status::Ok) {
        static uint8_t block[65536];
        uint64_t at = 0, put;
        for (size_t got; (got = fread(block, 1, sizeof block, in)) > 0; at += got) (void)file->write(at, ConstByteView(block, got), &put);
      }
      if (in) fclose(in);
    } else if (sscanf(line, "get %1023s %1023s", a, b) == 2) {
      UniquePointer<filesystem::IFile> file;
      if (files->open_file(a, filesystem::OpenMode::Read, &file) != filesystem::Status::Ok) {
        remove(b);
      } else if (FILE* out = fopen(b, "wb")) {
        static uint8_t block[65536];
        uint64_t got = 0;
        for (uint64_t at = 0; at < file->size() && file->read(at, ByteView(block), &got) == filesystem::Status::Ok && got; at += got) fwrite(block, 1, got, out);
        fclose(out);
      }
    } else {
      printf("? %s", line);
    }
    printf(".\n");
    fflush(stdout);
  }
  return 0;
}
