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

// What becomes of a database when the machine stops, or the disk fails, at any moment of a transaction: either the old content or the new, never anything else.
// Used by SqliteTest.cpp, and by scripts/sqlite_differential.py through SqliteRunner.cpp, which shows the files left behind to the real SQLite too.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>
#include "Database/Sqlite/Engine.hpp"
#include "FileSystem/IFileSystem.hpp"

using namespace database::sqlite;
using filesystem::IFile;
using filesystem::OpenMode;
using filesystem::Status;

namespace {

struct MallocAllocator final : allocators::IAllocator {
  void* allocate(uint64_t size) override { return malloc(size); }
  void* allocate_aligned(uint64_t size, uint64_t alignment) override { return alignment <= 16 ? malloc(size) : aligned_alloc(alignment, (size + alignment - 1) / alignment * alignment); }
  void deallocate(void* p) override { free(p); }
};

using Content = std::vector<uint8_t>;

// What the disk holds.
struct Disk {
  std::map<int, Content> contents;
  std::map<std::string, int> names;
};

enum class Kind { Write, Resize, Create, Remove, SyncFile, SyncAll };
struct Step {
  Kind kind;
  int file = -1;
  std::string name;
  uint64_t offset = 0;
  Content data;
};

void apply(Disk& disk, const Step& s) {
  switch (s.kind) {
    case Kind::Write: {
      Content& c = disk.contents[s.file];
      if (c.size() < s.offset + s.data.size()) c.resize(s.offset + s.data.size());
      std::copy(s.data.begin(), s.data.end(), c.begin() + static_cast<long>(s.offset));
      break;
    }
    case Kind::Resize: disk.contents[s.file].resize(s.offset); break;
    case Kind::Create: disk.names[s.name] = s.file; disk.contents[s.file]; break;
    case Kind::Remove: disk.names.erase(s.name); break;
    default: break;
  }
}

// A file system in memory that remembers every change made to it, and that can be told to fail.
class StepFiles final : public filesystem::IFileSystem {
 public:
  explicit StepFiles(allocators::IAllocator& allocator, Disk start = {}) : disk(std::move(start)), allocator_(allocator) {
    for (auto& c : disk.contents) next_ = next_ > c.first ? next_ : c.first + 1;
  }
  Disk disk;
  std::vector<Step> steps;
  bool remember = false;
  long fail_in = -1;        // so many changes work, then they fail (-1: never)
  bool fail_once = false;

  filesystem::FileSystemInfo info() const override { return {}; }
  Status open_file(StringView path, OpenMode mode, UniquePointer<IFile>* file) override {
    const std::string name(path.data(), path.size());
    auto at = disk.names.find(name);
    if (at == disk.names.end()) {
      if (mode == OpenMode::Read || mode == OpenMode::ReadWrite) return Status::NotFound;
      Step s{Kind::Create, next_, name, 0, {}};
      if (!take(std::move(s))) return Status::IoError;
      ++next_;
      at = disk.names.find(name);
    } else if (mode == OpenMode::CreateTruncate && !disk.contents[at->second].empty() && !take({Kind::Resize, at->second, "", 0, {}})) {
      return Status::IoError;
    }
    UniquePointer<File> f = UniquePointer<File>::make(allocator_, *this, at->second);
    if (!f) return Status::OutOfMemory;
    *file = util::move(f);
    return Status::Ok;
  }
  Status open_directory(StringView, UniquePointer<filesystem::IDirectory>*) override { return Status::Unsupported; }
  Status stat(StringView path, filesystem::DirectoryEntry* entry) override {
    const auto at = disk.names.find(std::string(path.data(), path.size()));
    if (at == disk.names.end()) return Status::NotFound;
    *entry = filesystem::DirectoryEntry();
    entry->size = disk.contents[at->second].size();
    return Status::Ok;
  }
  Status create_directory(StringView) override { return Status::Unsupported; }
  Status remove(StringView path) override {
    const std::string name(path.data(), path.size());
    if (!disk.names.count(name)) return Status::NotFound;
    return take({Kind::Remove, disk.names[name], name, 0, {}}) ? Status::Ok : Status::IoError;
  }
  Status rename(StringView, StringView) override { return Status::Unsupported; }
  Status flush() override { return take({Kind::SyncAll, -1, "", 0, {}}) ? Status::Ok : Status::IoError; }

 private:
  class File final : public IFile {
   public:
    File(StepFiles& files, int id) : files_(files), id_(id) {}
    uint64_t size() const override { return files_.disk.contents[id_].size(); }
    Status read(uint64_t offset, ByteView buffer, uint64_t* transferred) override {
      const Content& c = files_.disk.contents[id_];
      *transferred = 0;
      if (offset >= c.size()) return Status::Ok;
      const uint64_t n = c.size() - offset < buffer.size() ? c.size() - offset : buffer.size();
      if (n) memcpy(buffer.data(), c.data() + offset, n);
      *transferred = n;
      return Status::Ok;
    }
    Status write(uint64_t offset, ConstByteView data, uint64_t* transferred) override {
      *transferred = 0;
      if (!files_.take({Kind::Write, id_, "", offset, Content(data.begin(), data.end())})) {
        // (half of it did get there)
        apply(files_.disk, {Kind::Write, id_, "", offset, Content(data.begin(), data.begin() + data.size() / 2)});
        *transferred = data.size() / 2;
        return Status::NoSpace;
      }
      *transferred = data.size();
      return Status::Ok;
    }
    Status resize(uint64_t size) override { return files_.take({Kind::Resize, id_, "", size, {}}) ? Status::Ok : Status::NoSpace; }
    Status flush() override { return files_.take({Kind::SyncFile, id_, "", 0, {}}) ? Status::Ok : Status::IoError; }

   private:
    StepFiles& files_;
    int id_;
  };
  bool take(Step s) {
    if (fail_in == 0) {
      if (fail_once) fail_in = -1;
      return false;
    }
    if (fail_in > 0) --fail_in;
    apply(disk, s);
    if (remember) steps.push_back(std::move(s));
    return true;
  }
  allocators::IAllocator& allocator_;
  int next_ = 0;
};

struct Collector final : AnswerSink {
  std::string* out;
  explicit Collector(std::string* out) : out(out) {}
  bool columns(ArrayView<const AnswerColumn>) override { return true; }
  Flow row(ArrayView<const Value> values) override {
    char text[64];
    for (const Value& v : values) {
      switch (v.type()) {
        case ValueType::Null: *out += "n|"; break;
        case ValueType::Integer: snprintf(text, sizeof text, "%lld|", static_cast<long long>(v.integer())); *out += text; break;
        case ValueType::Real: snprintf(text, sizeof text, "%.17g|", v.real()); *out += text; break;
        default: *out += v.is_blob() ? "b" : "t"; out->append(v.text().data(), v.text().size()); *out += "|"; break;
      }
    }
    *out += "\n";
    return Flow::Go;
  }
};

struct Session {
  MallocAllocator& allocator;
  UniquePointer<FileRegistry> registry;
  UniquePointer<Engine> engine;
  std::string error;
  Session(MallocAllocator& allocator, StepFiles& files) : allocator(allocator) {
    registry = UniquePointer<FileRegistry>::make(allocator, allocator);
    engine = UniquePointer<Engine>::make(allocator, allocator, *registry, &files);
    if (!engine->open("/t.db", true)) note();
  }
  ~Session() { engine.reset(); }
  void note() {
    const Fault& f = engine->fault();
    error = std::string(f.message().data(), f.message().size()) + " (" + code_name(f.code()) + ")";
  }
  bool run(const std::string& sql, std::string* out) {
    uint64_t at = 0;
    uint32_t variables = 0;
    for (;;) {
      Collector sink(out);
      bool done;
      if (!engine->run_next(StringView(sql.data(), sql.size()), &at, &variables, ArrayView<const Value>(), sink, &done)) {
        note();
        return false;
      }
      if (done) return true;
    }
  }
  // Everything in the database, or the error as "!...".
  std::string dump(bool both) {
    std::string out, names;
    for (const char* schema : {"main", "other"}) {
      if (!strcmp(schema, "other") && !both) break;
      names.clear();
      const std::string from = std::string(schema) + ".sqlite_schema";
      if (!run("select type, name, tbl_name, sql from " + from + " order by 1, 2", &out) || !run("pragma " + std::string(schema) + ".integrity_check", &out) ||
          !run("select name from " + from + " where type = 'table'", &names)) return "!" + error;
      size_t start = 0;
      while (start < names.size()) {
        const size_t end = names.find("|\n", start);
        const std::string name = names.substr(start + 1, end - start - 1);
        out += "-- " + name + "\n";
        if (!run("select * from " + std::string(schema) + ".\"" + name + "\" order by 1, 2", &out) && !run("select * from " + std::string(schema) + ".\"" + name + "\" order by 1", &out)) return "!" + error;
        start = end + 2;
      }
    }
    return out;
  }
};

// The disk after the first `count` steps. `seed` 0: all of them were done; 1: only those made lasting by a flush; others: some of the rest too, and writes cut short.
Disk state_after(const Disk& start, const std::vector<Step>& steps, size_t count, unsigned seed) {
  Disk disk = start;
  std::set<int> flushed;
  std::vector<char> lasting(count, seed == 0);
  bool all = false;
  for (size_t i = count; i-- > 0 && seed;) {
    const Step& s = steps[i];
    if (s.kind == Kind::SyncAll) all = true;
    else if (s.kind == Kind::SyncFile) flushed.insert(s.file);
    else lasting[i] = all || (flushed.count(s.file) && s.kind != Kind::Remove);
  }
  unsigned x = seed * 2654435761u + static_cast<unsigned>(count) * 40503u;
  const auto chance = [&] { x = x * 1103515245u + 12345u; return (x >> 16) & 0x7FFF; };
  bool names_go_on = true;   // (a file system keeps the order of names made and removed)
  for (size_t i = 0; i < count; ++i) {
    const Step& s = steps[i];
    if (lasting[i]) {
      apply(disk, s);
      continue;
    }
    if (seed < 2) continue;
    if (s.kind == Kind::Create || s.kind == Kind::Remove) {
      names_go_on = names_go_on && chance() % 2;
      if (names_go_on) apply(disk, s);
    } else if (chance() % 2) {
      Step part = s;
      if (s.kind == Kind::Write && s.data.size() > 512 && chance() % 3 == 0) part.data.resize(512 * (1 + chance() % (s.data.size() / 512)));
      apply(disk, part);
    }
  }
  return disk;
}

}  // namespace

struct SqliteCrashes {
  std::vector<std::string> problems;
  std::vector<std::string> files;   // "<path> <n>": the files written to the folder, and which unit they are from
  long states = 0, failures = 0;
};

// Runs `setup`, then each unit (one transaction), and looks at every state in which the disk can be left during it. With `folder` the states are written there too:
// <n>.db with -journal and -wal; "0.db" to "<units>.db" are the states before and after the units ("<n>" counts on from there).
void run_sqlite_crashes(const std::string& setup, const std::vector<std::string>& units, unsigned seeds, const char* folder, SqliteCrashes* out) {
  MallocAllocator allocator;
  const bool both = setup.find("as other") != std::string::npos;
  std::string ignored;
  size_t attach = setup.find("attach");
  const std::string again = both ? setup.substr(attach, setup.find(';', attach) - attach) : "";
  int written = 0;
  const auto write = [&](const Disk& disk, size_t unit) {
    if (!folder || both) return;
    char name[512];
    for (const char* suffix : {"", "-journal", "-wal"}) {
      const auto at = disk.names.find(std::string("/t.db") + suffix);
      snprintf(name, sizeof name, "%s/%d.db%s", folder, written, suffix);
      remove(name);
      if (at == disk.names.end()) continue;
      const Content& c = disk.contents.at(at->second);
      FILE* f = fopen(name, "wb");
      if (!f) continue;
      if (!c.empty()) fwrite(c.data(), 1, c.size(), f);
      fclose(f);
    }
    snprintf(name, sizeof name, "%s/%d.db %zu", folder, written++, unit);
    out->files.push_back(name);
  };
  const auto problem = [&](size_t unit, const char* what, long step, unsigned seed, const std::string& text) {
    char head[200];
    snprintf(head, sizeof head, "unit %zu, %s %ld, seed %u: ", unit, what, step, seed);
    if (out->problems.size() < 50) out->problems.push_back(head + text.substr(0, 300));
  };
  // What a new start finds on the disk.
  const auto look = [&](const Disk& disk, std::vector<Step>* steps) {
    StepFiles files(allocator, disk);
    files.remember = steps != nullptr;
    std::string found;
    {
      Session s(allocator, files);
      if (!s.error.empty()) return "!" + s.error;
      if (both && !s.run(again, &found)) return "!" + s.error;
      found = s.dump(both);
    }
    if (steps) *steps = files.steps;
    return found;
  };

  StepFiles files(allocator);
  Session session(allocator, files);
  if (!session.run(setup, &ignored)) return problem(0, "setup", 0, 0, session.error);
  std::vector<std::string> dumps;
  std::vector<Disk> disks;
  dumps.push_back(session.dump(both));
  disks.push_back(files.disk);
  write(files.disk, 0);
  files.remember = true;
  const Disk start = files.disk;
  std::vector<size_t> ends;
  for (size_t u = 0; u < units.size(); ++u) {
    if (!session.run(units[u], &ignored)) return problem(u, "statement", 0, 0, session.error);
    ends.push_back(files.steps.size());
    files.remember = false;
    dumps.push_back(session.dump(both));
    files.remember = true;
    disks.push_back(files.disk);
    write(files.disk, u + 1);
  }
  // The machine stops after every step.
  std::set<std::pair<size_t, size_t>> seen;
  size_t unit = 0;
  const size_t stride = files.steps.size() / 400 + 1;   // (the first and last steps of a long one, and a sample of the others)
  for (size_t k = 0; k <= files.steps.size(); ++k) {
    while (unit + 1 < units.size() && k > ends[unit]) ++unit;
    const size_t from = unit ? ends[unit - 1] : 0;
    if (k % stride && k > from + 10 && k + 20 < ends[unit]) continue;
    for (unsigned seed = 0; seed < seeds; ++seed) {
      const Disk disk = state_after(start, files.steps, k, seed);
      std::string all;
      for (const auto& name : disk.names) {
        const Content& c = disk.contents.at(name.second);
        all += name.first + "\n" + std::to_string(c.size()) + "\n";
        all.append(reinterpret_cast<const char*>(c.data()), c.size());
      }
      if (!seen.insert({unit, std::hash<std::string>()(all)}).second) continue;
      ++out->states;
      std::vector<Step> recovery;
      const std::string found = look(disk, &recovery);
      if (found != dumps[unit] && found != dumps[unit + 1]) problem(unit, "step", static_cast<long>(k), seed, found);
      write(disk, unit);
      // It stops again while the next start puts things right.
      if (seed < 2 && (k % (files.steps.size() / 40 + 1) == 0 || k + 3 > ends[unit]))
        for (size_t n = 1; n < recovery.size(); n += recovery.size() > 40 && n > 5 && n + 8 < recovery.size() ? recovery.size() / 20 : 1)
          for (unsigned second = 0; second < 3; ++second) {
            ++out->states;
            const std::string after = look(state_after(disk, recovery, n, second), nullptr);
            if (after != dumps[unit] && after != dumps[unit + 1]) problem(unit, "step of the recovery", static_cast<long>(n), second, after);
          }
    }
  }
  // A change fails: the statement may fail, but what it says is what happened, and the connection goes on.
  for (size_t u = 0; u < units.size(); ++u) {
    for (int once = 0; once < 2; ++once) {
      for (long n = 0; n < 2000; n += n < 60 ? 1 : 7) {
        StepFiles broken(allocator, disks[u]);
        bool hit;
        {
          Session s(allocator, broken);
          if (both && !s.run(again, &ignored)) return problem(u, "attach", n, 0, s.error);
          if (!s.run("select count(*) from sqlite_schema", &ignored)) return problem(u, "open", n, 0, s.error);
          broken.fail_in = n;
          broken.fail_once = once;
          const bool ok = s.run(units[u], &ignored);
          const std::string why = s.error;
          hit = once ? broken.fail_in < 0 : broken.fail_in == 0;
          broken.fail_in = -1;
          if (s.engine->in_transaction()) (void)s.run("rollback", &ignored);
          std::string now = s.dump(both);
          ++out->failures;
          if (now != dumps[ok ? u + 1 : u]) problem(u, once ? "one failure at" : "failure from", n, ok, "now: " + now + " after: " + why);
          if (!s.run("create table after_all(x); insert into after_all values(1)", &ignored)) problem(u, once ? "one failure at" : "failure from", n, ok, "then: " + s.error);
          else now = s.dump(both);
          const Disk left = broken.disk;
          const std::string found = look(left, nullptr);
          if (found != now) problem(u, once ? "one failure at" : "failure from", n, ok, "next start: " + found + " after: " + why);
        }
        if (!hit) break;
      }
    }
  }
}
