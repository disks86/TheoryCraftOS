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

// Host-side test of desktop::TransferEngine (the work of the File Transfer application): files and folders copied both ways, every answer to
// "the target exists", transfers that are cancelled, stopped, broken off by the network and gone on with, the commands of the file lists
// (also while a file is being copied), running out of memory at every allocation, and the queue used from several threads at once.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <atomic>
#include <string>
#include <mutex>
#include <thread>
#include <vector>
#include "Desktop/TransferEngine.hpp"
#include "FileSystem/Ram/RamFileSystem.hpp"

using namespace desktop;
using filesystem::DirectoryEntry;
using filesystem::IFile;
using filesystem::NodeType;
using filesystem::OpenMode;
using filesystem::Status;
using Engine = TransferEngine;

// (thread safe: the counters are atomic. `fail_at` makes the n-th allocation from now, and every one after it, fail.)
struct TestAllocator final : allocators::IAllocator {
  std::atomic<int> live{0};
  std::atomic<int64_t> fail_at{-1};
  void* allocate(uint64_t size) override {
    if (fail_at >= 0 && fail_at.fetch_sub(1) <= 0) { fail_at = 0; return nullptr; }
    ++live;
    return malloc(size);
  }
  void* allocate_aligned(uint64_t size, uint64_t) override { return allocate(size); }
  void deallocate(void* p) override { if (p) { --live; free(p); } }
};

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

// A file system that passes everything on to another one and can break: after `break_after` more bytes written, writes answer Network
// (`breaks` times: each one "drops the connection", after which the next open works again); reads likewise with read_break_after.
class FaultFs final : public filesystem::IFileSystem {
 public:
  explicit FaultFs(allocators::IAllocator& a, filesystem::IFileSystem& inner) : allocator_(a), inner_(inner) {}
  std::atomic<int64_t> break_after{-1};
  std::atomic<int> breaks{0};
  std::atomic<uint64_t> written{0}, read{0};
  std::atomic<int> opens{0};

  filesystem::FileSystemInfo info() const override { return inner_.info(); }
  Status open_file(StringView path, OpenMode mode, UniquePointer<IFile>* file) override {
    UniquePointer<IFile> real;
    const Status s = inner_.open_file(path, mode, &real);
    if (s != Status::Ok) return s;
    ++opens;
    UniquePointer<File> mine = UniquePointer<File>::make(allocator_, *this, util::move(real));
    if (!mine) return Status::OutOfMemory;
    *file = UniquePointer<IFile>(util::move(mine));
    return Status::Ok;
  }
  Status open_directory(StringView path, UniquePointer<filesystem::IDirectory>* directory) override { return inner_.open_directory(path, directory); }
  Status stat(StringView path, DirectoryEntry* entry) override { return inner_.stat(path, entry); }
  Status create_directory(StringView path) override { return inner_.create_directory(path); }
  Status remove(StringView path) override { return inner_.remove(path); }
  Status rename(StringView from, StringView to) override { return inner_.rename(from, to); }
  Status flush() override { return inner_.flush(); }
  Status set_metadata(StringView path, const filesystem::MetadataChange& change) override { return inner_.set_metadata(path, change); }

 private:
  class File final : public IFile {
   public:
    File(FaultFs& fs, UniquePointer<IFile> inner) : fs_(fs), inner_(util::move(inner)) {}
    uint64_t size() const override { return inner_->size(); }
    Status read(uint64_t offset, ByteView buffer, uint64_t* transferred) override {
      const Status s = inner_->read(offset, buffer, transferred);
      if (s == Status::Ok) fs_.read += *transferred;
      return s;
    }
    Status write(uint64_t offset, ConstByteView data, uint64_t* transferred) override {
      if (dead_) { *transferred = 0; return Status::Network; }
      const int64_t left = fs_.break_after.load();
      if (left >= 0 && fs_.breaks > 0 && static_cast<uint64_t>(left) < data.size()) {   // part of it arrives, then the line is dead
        uint64_t put = 0;
        inner_->write(offset, data.first(static_cast<uint64_t>(left)), &put);
        fs_.written += put;
        *transferred = put;
        --fs_.breaks;
        fs_.break_after = fs_.breaks > 0 ? 100000 : -1;
        dead_ = true;
        return Status::Network;
      }
      const Status s = inner_->write(offset, data, transferred);
      if (s == Status::Ok) {
        fs_.written += *transferred;
        if (left >= 0) fs_.break_after = left - static_cast<int64_t>(*transferred);
      }
      return s;
    }
    Status resize(uint64_t new_size) override { return inner_->resize(new_size); }
    Status flush() override { return dead_ ? Status::Network : inner_->flush(); }

   private:
    FaultFs& fs_;
    UniquePointer<IFile> inner_;
    bool dead_ = false;
  };
  allocators::IAllocator& allocator_;
  filesystem::IFileSystem& inner_;
};

static std::string pattern(uint64_t size, uint32_t seed) {
  std::string out(size, '\0');
  uint32_t x = seed * 2654435761u + 12345;
  for (uint64_t i = 0; i < size; ++i) {
    x = x * 1664525u + 1013904223u;
    out[i] = static_cast<char>(x >> 24);
  }
  return out;
}

static bool write_file(filesystem::IFileSystem& fs, const char* path, const std::string& data) {
  UniquePointer<IFile> file;
  uint64_t put = 0;
  return fs.open_file(path, OpenMode::CreateTruncate, &file) == Status::Ok &&
         file->write(0, ConstByteView(reinterpret_cast<const uint8_t*>(data.data()), data.size()), &put) == Status::Ok && put == data.size();
}

static std::string read_file(filesystem::IFileSystem& fs, const char* path) {
  UniquePointer<IFile> file;
  if (fs.open_file(path, OpenMode::Read, &file) != Status::Ok) return "<missing>";
  std::string out;
  std::vector<uint8_t> chunk(65536);
  for (uint64_t offset = 0;;) {
    uint64_t got = 0;
    if (file->read(offset, ByteView(chunk.data(), chunk.size()), &got) != Status::Ok) return "<error>";
    if (got == 0) return out;
    out.append(reinterpret_cast<const char*>(chunk.data()), got);
    offset += got;
  }
}

static bool exists(filesystem::IFileSystem& fs, const char* path) {
  DirectoryEntry e;
  return fs.stat(path, &e) == Status::Ok;
}

static void set_time(filesystem::IFileSystem& fs, const char* path, uint64_t seconds) {
  filesystem::MetadataChange change;
  change.set_modified = true;
  change.modified = seconds;
  CHECK(fs.set_metadata(path, change) == Status::Ok);
}

static uint64_t time_of(filesystem::IFileSystem& fs, const char* path) {
  DirectoryEntry e;
  return fs.stat(path, &e) == Status::Ok ? e.modified : 0;
}

struct Fixture {
  TestAllocator a;
  filesystem::RamFileSystem ram{a};
  FaultFs fs{a, ram};
  Fixture() {
    CHECK(ram.create_directory("/Desktop") == Status::Ok && ram.create_directory("/SFTP") == Status::Ok && ram.create_directory("/SFTP/host") == Status::Ok);
  }
  bool get(const Engine& engine, uint32_t id, Engine::Item* out) { return engine.item(id, out); }
  Engine::State state(const Engine& engine, uint32_t id) {
    Engine::Item item(a);
    return engine.item(id, &item) ? item.state : static_cast<Engine::State>(0xFF);
  }
};

static void test_names() {
  TestAllocator a;
  {
    String out(a);
    CHECK(Engine::numbered_name("report.txt", 2, &out) && out.view().equals("report (2).txt"));
    CHECK(Engine::numbered_name("archive.tar.gz", 3, &out) && out.view().equals("archive.tar (3).gz"));
    CHECK(Engine::numbered_name("README", 2, &out) && out.view().equals("README (2)"));
    CHECK(Engine::numbered_name(".profile", 12, &out) && out.view().equals(".profile (12)"));
    CHECK(Engine::join_path("/", "a", &out) && out.view().equals("/a"));
    CHECK(Engine::join_path("/a/b", "c", &out) && out.view().equals("/a/b/c"));
    CHECK(Engine::join_path("/a/b/", "c", &out) && out.view().equals("/a/b/c"));
  }
  CHECK(a.live == 0);
}

// One file each way, a folder with folders in it, and what the totals say.
static void test_copies() {
  Fixture f;
  {
    Engine engine(f.a);
    int changes = 0;
    engine.set_changed([](void* c) { ++*static_cast<int*>(c); }, &changes);
    // Nothing to work on yet.
    CHECK(engine.add(Engine::Direction::Download, "/SFTP/host/a.bin", "/Desktop/a.bin", false, 5) != 0);
    CHECK(!engine.processing() && engine.totals().queued == 1);
    engine.set_processing(true);
    {   // no file system: it fails, and says so
      List<Engine::Item> items(f.a);
      CHECK(engine.items(&items) && items.count() == 1 && items[0].state == Engine::State::Failed && items[0].status == Status::NoMedia && !engine.processing());
      CHECK(engine.clear_finished(true) == 0 && engine.clear_finished(false) == 1 && engine.totals().failed == 0);
    }
    engine.set_file_system(&f.fs);
    CHECK(engine.add(Engine::Direction::Download, "", "/Desktop/a.bin", false, 0) == 0 && engine.add(Engine::Direction::Download, "/a", "", false, 0) == 0);

    const std::string big = pattern(700000, 1), small = pattern(10, 2);
    CHECK(write_file(f.ram, "/SFTP/host/big.bin", big) && write_file(f.ram, "/Desktop/small.txt", small) && write_file(f.ram, "/SFTP/host/empty", ""));
    const uint32_t down = engine.add(Engine::Direction::Download, "/SFTP/host/big.bin", "/Desktop/big.bin", false, big.size());
    const uint32_t up = engine.add(Engine::Direction::Upload, "/Desktop/small.txt", "/SFTP/host/small.txt", false, small.size());
    const uint32_t none = engine.add(Engine::Direction::Download, "/SFTP/host/empty", "/Desktop/empty", false, 0);
    CHECK(down && up && none && down != up && engine.totals().queued == 3 && engine.totals().bytes_total == big.size() + small.size());
    CHECK(!exists(f.ram, "/Desktop/big.bin"));   // (not processing: nothing moves)
    changes = 0;
    engine.set_processing(true);
    CHECK(read_file(f.ram, "/Desktop/big.bin") == big && read_file(f.ram, "/SFTP/host/small.txt") == small && read_file(f.ram, "/Desktop/empty").empty());
    Engine::Item item(f.a);
    CHECK(engine.item(down, &item) && item.state == Engine::State::Done && item.done == big.size() && item.size == big.size() && !item.skipped && item.direction == Engine::Direction::Download);
    CHECK(engine.item(up, &item) && item.state == Engine::State::Done && item.direction == Engine::Direction::Upload && item.target.view().equals("/SFTP/host/small.txt"));
    CHECK(engine.totals().done == 3 && engine.totals().waiting() == 0 && engine.totals().bytes_total == 0 && !engine.processing() && !engine.busy() && changes >= 4);
    CHECK(engine.wait_until_idle(1000));

    // A folder: made at the target, its contents queued in its place (folders first, by name), and those of the folders inside in theirs.
    CHECK(f.ram.create_directory("/Desktop/site") == Status::Ok && f.ram.create_directory("/Desktop/site/css") == Status::Ok && f.ram.create_directory("/Desktop/site/empty") == Status::Ok);
    CHECK(write_file(f.ram, "/Desktop/site/index.html", "<html>") && write_file(f.ram, "/Desktop/site/css/main.css", "body{}") && write_file(f.ram, "/Desktop/site/css/a.css", "a{}"));
    CHECK(f.ram.create_symbolic_link("/Desktop/site/loop", "/Desktop/site", true) == Status::Ok);
    CHECK(engine.clear_finished(true) == 3);
    const uint32_t folder = engine.add(Engine::Direction::Upload, "/Desktop/site", "/SFTP/host/site", true, 0);
    CHECK(folder != 0);
    engine.set_processing(true);
    CHECK(read_file(f.ram, "/SFTP/host/site/index.html") == "<html>" && read_file(f.ram, "/SFTP/host/site/css/main.css") == "body{}" && read_file(f.ram, "/SFTP/host/site/css/a.css") == "a{}");
    DirectoryEntry e;
    CHECK(f.ram.stat("/SFTP/host/site/empty", &e) == Status::Ok && e.type == NodeType::Directory);
    CHECK(!exists(f.ram, "/SFTP/host/site/loop"));   // (a folder that is a link is left out)
    {
      List<Engine::Item> items(f.a);
      CHECK(engine.items(&items) && items.count() == 3 && !engine.item(folder, &item));   // (the folders are gone from the list, the three files are in it)
      CHECK(items[0].target.view().equals("/SFTP/host/site/css/a.css") && items[1].target.view().equals("/SFTP/host/site/css/main.css") && items[2].target.view().equals("/SFTP/host/site/index.html"));
      CHECK(items[0].depth == 2 && items[2].depth == 1 && items[0].direction == Engine::Direction::Upload);
      List<Engine::Item> some(f.a);
      CHECK(engine.items(&some, Engine::state_bit(Engine::State::Done), 2) && some.count() == 2 && engine.items(&some, Engine::state_bit(Engine::State::Failed)) && some.count() == 0);
    }
    // The same folder again, onto what is there: the folders are used as they are, the files are asked about.
    const uint32_t again = engine.add(Engine::Direction::Upload, "/Desktop/site", "/SFTP/host/site", true, 0);
    engine.set_processing(true);
    CHECK(again && engine.totals().asking == 3 && engine.processing());
    CHECK(engine.cancel_all() == 3 && engine.totals().cancelled == 3 && engine.clear_finished(false) == 3);
    // A folder whose name a file has at the target, one that is not there, and a "folder" that is a file.
    CHECK(write_file(f.ram, "/SFTP/host/taken", "x"));
    const uint32_t taken = engine.add(Engine::Direction::Upload, "/Desktop/site", "/SFTP/host/taken", true, 0);
    const uint32_t gone = engine.add(Engine::Direction::Upload, "/Desktop/nowhere", "/SFTP/host/nowhere", true, 0);
    const uint32_t file = engine.add(Engine::Direction::Upload, "/Desktop/small.txt", "/SFTP/host/as-file.txt", true, 0);
    engine.set_processing(true);
    CHECK(engine.item(taken, &item) && item.state == Engine::State::Failed && item.status == Status::AlreadyExists);
    CHECK(engine.item(gone, &item) && item.state == Engine::State::Failed && item.status == Status::NotFound);
    CHECK(engine.item(file, &item) && item.state == Engine::State::Done && !item.folder && read_file(f.ram, "/SFTP/host/as-file.txt") == small);
    // A file that is a folder, and a target that is one.
    const uint32_t is_folder = engine.add(Engine::Direction::Upload, "/Desktop/site", "/SFTP/host/x", false, 0);
    const uint32_t onto_folder = engine.add(Engine::Direction::Upload, "/Desktop/small.txt", "/SFTP/host/site", false, 0);
    engine.set_processing(true);
    CHECK(engine.item(is_folder, &item) && item.state == Engine::State::Failed && item.status == Status::IsADirectory);
    CHECK(engine.item(onto_folder, &item) && item.state == Engine::State::Failed && item.status == Status::IsADirectory);
    CHECK(engine.remove(is_folder) && !engine.remove(is_folder) && !engine.item(is_folder, &item));
  }
  CHECK(f.a.live > 0);   // (the file system's files)
}

// Every answer to "the target is there already".
static void test_if_exists() {
  Fixture f;
  {
    Engine engine(f.a);
    engine.set_file_system(&f.fs);
    const std::string source = pattern(300000, 3), old = pattern(1000, 4);
    Engine::Item item(f.a);
    auto prepare = [&](const std::string& target) {
      CHECK(write_file(f.ram, "/SFTP/host/doc.bin", source) && write_file(f.ram, "/Desktop/doc.bin", target));
      set_time(f.ram, "/SFTP/host/doc.bin", 2000);
      set_time(f.ram, "/Desktop/doc.bin", 1000);
    };
    auto run = [&](Engine::IfExists action) {
      engine.set_if_exists(action);
      const uint32_t id = engine.add(Engine::Direction::Download, "/SFTP/host/doc.bin", "/Desktop/doc.bin", false, source.size());
      engine.set_processing(true);
      CHECK(engine.item(id, &item));
      return id;
    };
    CHECK(engine.if_exists() == Engine::IfExists::Ask);

    // Ask: parked with what is known about both, until the answer.
    prepare(old);
    uint32_t id = run(Engine::IfExists::Ask);
    CHECK(item.state == Engine::State::Asking && item.size == source.size() && item.target_size == old.size() && item.source_modified == 2000 && item.target_modified == 1000);
    CHECK(read_file(f.ram, "/Desktop/doc.bin") == old && engine.processing());
    Engine::Item asking(f.a);
    CHECK(engine.first_asking(&asking) && asking.id == id);
    CHECK(!engine.answer(id, Engine::IfExists::Ask, false) && !engine.answer(id + 100, Engine::IfExists::Skip, false));
    CHECK(engine.answer(id, Engine::IfExists::Skip, false) && engine.item(id, &item) && item.state == Engine::State::Done && item.skipped && read_file(f.ram, "/Desktop/doc.bin") == old);
    CHECK(!engine.first_asking(&asking) && !engine.answer(id, Engine::IfExists::Overwrite, false) && !engine.processing());
    id = run(Engine::IfExists::Ask);
    CHECK(engine.answer(id, Engine::IfExists::Overwrite, false) && engine.item(id, &item) && item.state == Engine::State::Done && !item.skipped && read_file(f.ram, "/Desktop/doc.bin") == source);

    // Overwrite, also of something longer than the source.
    prepare(pattern(source.size() + 500, 5));
    run(Engine::IfExists::Overwrite);
    CHECK(item.state == Engine::State::Done && read_file(f.ram, "/Desktop/doc.bin") == source);

    // Overwrite if newer: the newer or differently sized source replaces, the same size and not newer is left.
    prepare(old);
    run(Engine::IfExists::OverwriteIfNewer);
    CHECK(item.state == Engine::State::Done && !item.skipped && read_file(f.ram, "/Desktop/doc.bin") == source);
    const std::string same_size = pattern(source.size(), 6);
    prepare(same_size);
    run(Engine::IfExists::OverwriteIfNewer);
    CHECK(!item.skipped && read_file(f.ram, "/Desktop/doc.bin") == source);   // (the source is newer)
    prepare(same_size);
    set_time(f.ram, "/Desktop/doc.bin", 3000);
    run(Engine::IfExists::OverwriteIfNewer);
    CHECK(item.state == Engine::State::Done && item.skipped && read_file(f.ram, "/Desktop/doc.bin") == same_size);
    prepare(old);
    set_time(f.ram, "/Desktop/doc.bin", 3000);
    run(Engine::IfExists::OverwriteIfNewer);
    CHECK(!item.skipped && read_file(f.ram, "/Desktop/doc.bin") == source);   // (older, but another size)

    // Resume: the rest is added to a shorter target; a target that is as long or longer is left.
    prepare(source.substr(0, 123457));
    f.fs.written = 0;
    run(Engine::IfExists::Resume);
    CHECK(item.state == Engine::State::Done && !item.skipped && item.done == source.size() && read_file(f.ram, "/Desktop/doc.bin") == source && f.fs.written == source.size() - 123457);
    run(Engine::IfExists::Resume);
    CHECK(item.skipped && read_file(f.ram, "/Desktop/doc.bin") == source);
    prepare(pattern(source.size() + 1, 7));
    run(Engine::IfExists::Resume);
    CHECK(item.skipped && read_file(f.ram, "/Desktop/doc.bin").size() == source.size() + 1);
    prepare("");
    run(Engine::IfExists::Resume);
    CHECK(!item.skipped && read_file(f.ram, "/Desktop/doc.bin") == source);

    // Keep both: the new file gets a number; the next one the next number.
    prepare(old);
    id = run(Engine::IfExists::KeepBoth);
    CHECK(item.state == Engine::State::Done && item.target.view().equals("/Desktop/doc (2).bin") && read_file(f.ram, "/Desktop/doc (2).bin") == source && read_file(f.ram, "/Desktop/doc.bin") == old);
    run(Engine::IfExists::KeepBoth);
    CHECK(item.target.view().equals("/Desktop/doc (3).bin") && read_file(f.ram, "/Desktop/doc (3).bin") == source);

    // Skip.
    run(Engine::IfExists::Skip);
    CHECK(item.state == Engine::State::Done && item.skipped && read_file(f.ram, "/Desktop/doc.bin") == old);

    // Nothing there: every answer just copies.
    for (uint32_t action = 0; action < Engine::kIfExistsCount; ++action) {
      CHECK(f.ram.remove("/Desktop/doc.bin") == Status::Ok);
      run(static_cast<Engine::IfExists>(action));
      CHECK(item.state == Engine::State::Done && !item.skipped && read_file(f.ram, "/Desktop/doc.bin") == source);
    }

    // An answer for all: every item that waits gets it, the ones still queued too, and what a folder holds inherits it.
    engine.clear_finished(true);
    engine.set_if_exists(Engine::IfExists::Ask);
    CHECK(f.ram.create_directory("/SFTP/host/many") == Status::Ok && f.ram.create_directory("/Desktop/many") == Status::Ok);
    for (int i = 0; i < 4; ++i) {
      const std::string name = "/many/f" + std::to_string(i);
      CHECK(write_file(f.ram, ("/SFTP/host" + name).c_str(), "new" + std::to_string(i)) && write_file(f.ram, ("/Desktop" + name).c_str(), "old"));
    }
    engine.add(Engine::Direction::Download, "/SFTP/host/many", "/Desktop/many", true, 0);
    engine.set_processing(true);
    CHECK(engine.totals().asking == 4 && engine.first_asking(&asking));
    CHECK(engine.answer(asking.id, Engine::IfExists::Overwrite, true) && engine.totals().done == 4 && engine.totals().asking == 0 && !engine.processing());
    CHECK(read_file(f.ram, "/Desktop/many/f0") == "new0" && read_file(f.ram, "/Desktop/many/f3") == "new3");
    // Only this one: the others go on waiting.
    engine.add(Engine::Direction::Download, "/SFTP/host/many", "/Desktop/many", true, 0);
    engine.set_processing(true);
    CHECK(engine.totals().asking == 4 && engine.first_asking(&asking) && engine.answer(asking.id, Engine::IfExists::Skip, false) && engine.totals().asking == 3);
    CHECK(engine.first_asking(&asking) && engine.cancel(asking.id) && engine.totals().asking == 2 && engine.totals().cancelled == 1 && !engine.cancel(asking.id));
  }
}

struct Hook {
  Engine* engine = nullptr;
  uint32_t id = 0;
  uint64_t at = 0;
  int what = 0;   // 1 cancel, 2 stop the queue, 3 list a folder
  bool fired = false;
  TestAllocator* a = nullptr;
  static void changed(void* context) {
    Hook* h = static_cast<Hook*>(context);
    if (h->fired || !h->what) return;
    Engine::Item item(*h->a);
    if (!h->engine->item(h->id, &item) || item.state != Engine::State::Active || item.done < h->at) return;
    h->fired = true;
    if (h->what == 1) h->engine->cancel(h->id);
    else if (h->what == 2) h->engine->set_processing(false);
    else if (h->what == 3) h->engine->list(7, "/SFTP/host");
  }
};

// Transfers that do not run through: cancelled, stopped, broken off by the network, failed - and gone on with.
static void test_interruptions() {
  Fixture f;
  {
    Engine engine(f.a);
    engine.set_file_system(&f.fs);
    Hook hook;
    hook.engine = &engine;
    hook.a = &f.a;
    engine.set_changed(&Hook::changed, &hook);
    const std::string source = pattern(5 * Engine::kChunkBytes + 1234, 8);
    CHECK(write_file(f.ram, "/Desktop/movie.bin", source));
    Engine::Item item(f.a);

    // Cancelled in the middle: what was written stays, and retry goes on from there.
    uint32_t id = engine.add(Engine::Direction::Upload, "/Desktop/movie.bin", "/SFTP/host/movie.bin", false, source.size());
    hook.id = id;
    hook.at = 2 * Engine::kChunkBytes;
    hook.what = 1;
    engine.set_processing(true);
    CHECK(hook.fired && engine.item(id, &item) && item.state == Engine::State::Cancelled && item.done == 2 * Engine::kChunkBytes && item.ours && !engine.processing());
    CHECK(read_file(f.ram, "/SFTP/host/movie.bin") == source.substr(0, 2 * Engine::kChunkBytes));
    hook.what = 0;
    f.fs.written = 0;
    CHECK(engine.retry(id) == 1 && engine.item(id, &item) && item.state == Engine::State::Done && item.done == source.size());
    CHECK(read_file(f.ram, "/SFTP/host/movie.bin") == source && f.fs.written == source.size() - 2 * Engine::kChunkBytes);   // (asked nothing, sent only the rest)
    CHECK(engine.retry(id) == 0 && engine.retry(0) == 0);

    // The queue stopped in the middle: the file waits where it is, and goes on when the queue does.
    CHECK(f.ram.remove("/SFTP/host/movie.bin") == Status::Ok);
    id = engine.add(Engine::Direction::Upload, "/Desktop/movie.bin", "/SFTP/host/movie.bin", false, source.size());
    const uint32_t behind = engine.add(Engine::Direction::Upload, "/Desktop/movie.bin", "/SFTP/host/second.bin", false, source.size());
    hook.id = id;
    hook.at = Engine::kChunkBytes;
    hook.what = 2;
    hook.fired = false;
    engine.set_processing(true);
    CHECK(hook.fired && engine.item(id, &item) && item.state == Engine::State::Queued && item.done == Engine::kChunkBytes && !engine.processing() && engine.totals().queued == 2);
    CHECK(engine.totals().bytes_done == Engine::kChunkBytes && engine.totals().bytes_total == 2 * source.size() && !exists(f.ram, "/SFTP/host/second.bin"));
    hook.what = 0;
    f.fs.written = 0;
    engine.set_processing(true);
    CHECK(engine.item(id, &item) && item.state == Engine::State::Done && engine.item(behind, &item) && item.state == Engine::State::Done);
    CHECK(read_file(f.ram, "/SFTP/host/movie.bin") == source && read_file(f.ram, "/SFTP/host/second.bin") == source && f.fs.written == 2 * source.size() - Engine::kChunkBytes);
    // ... unless the target is no longer what this item left there: then it starts over.
    CHECK(f.ram.remove("/SFTP/host/movie.bin") == Status::Ok);
    id = engine.add(Engine::Direction::Upload, "/Desktop/movie.bin", "/SFTP/host/movie.bin", false, source.size());
    hook.id = id;
    hook.what = 2;
    hook.fired = false;
    engine.set_processing(true);
    CHECK(engine.item(id, &item) && item.state == Engine::State::Queued);
    CHECK(write_file(f.ram, "/SFTP/host/movie.bin", pattern(3 * Engine::kChunkBytes, 9)));   // (somebody else wrote more than this item did)
    hook.what = 0;
    engine.set_processing(true);
    CHECK(engine.item(id, &item) && item.state == Engine::State::Done && read_file(f.ram, "/SFTP/host/movie.bin") == source);

    // The connection breaks once, twice: tried again from where the target ends, nothing is sent twice.
    for (int breaks = 1; breaks <= 2; ++breaks) {
      CHECK(f.ram.remove("/SFTP/host/movie.bin") == Status::Ok);
      f.fs.breaks = breaks;
      f.fs.break_after = 300000;
      f.fs.written = 0;
      f.fs.opens = 0;
      id = engine.add(Engine::Direction::Upload, "/Desktop/movie.bin", "/SFTP/host/movie.bin", false, source.size());
      engine.set_processing(true);
      CHECK(engine.item(id, &item) && item.state == Engine::State::Done && read_file(f.ram, "/SFTP/host/movie.bin") == source);
      CHECK(f.fs.written == source.size() && f.fs.opens == 2 * (breaks + 1) && f.fs.breaks == 0);
    }
    // It keeps breaking: the item fails with what arrived left in place; retry sends the rest.
    CHECK(f.ram.remove("/SFTP/host/movie.bin") == Status::Ok);
    f.fs.breaks = 3;
    f.fs.break_after = 300000;
    f.fs.written = 0;
    id = engine.add(Engine::Direction::Upload, "/Desktop/movie.bin", "/SFTP/host/movie.bin", false, source.size());
    engine.set_processing(true);
    CHECK(engine.item(id, &item) && item.state == Engine::State::Failed && item.status == Status::Network && item.done == 500000 && engine.totals().failed == 1);
    CHECK(read_file(f.ram, "/SFTP/host/movie.bin") == source.substr(0, 500000) && f.fs.breaks == 0);
    CHECK(engine.retry(0) == 1 && engine.item(id, &item) && item.state == Engine::State::Done && read_file(f.ram, "/SFTP/host/movie.bin") == source && f.fs.written == source.size());

    // The source goes away, comes back.
    id = engine.add(Engine::Direction::Download, "/SFTP/host/later.txt", "/Desktop/later.txt", false, 3);
    engine.set_processing(true);
    CHECK(engine.item(id, &item) && item.state == Engine::State::Failed && item.status == Status::NotFound && !exists(f.ram, "/Desktop/later.txt"));
    CHECK(write_file(f.ram, "/SFTP/host/later.txt", "now"));
    CHECK(engine.retry(id) == 1 && engine.item(id, &item) && item.state == Engine::State::Done && read_file(f.ram, "/Desktop/later.txt") == "now");

    // The modification time goes along when that is asked for.
    set_time(f.ram, "/SFTP/host/later.txt", 86400 * 365);
    engine.set_if_exists(Engine::IfExists::Overwrite);
    engine.add(Engine::Direction::Download, "/SFTP/host/later.txt", "/Desktop/later.txt", false, 3);
    engine.set_processing(true);
    CHECK(time_of(f.ram, "/Desktop/later.txt") != 86400 * 365 && !engine.preserve_times());
    engine.set_preserve_times(true);
    engine.add(Engine::Direction::Download, "/SFTP/host/later.txt", "/Desktop/later.txt", false, 3);
    engine.set_processing(true);
    CHECK(time_of(f.ram, "/Desktop/later.txt") == 86400 * 365 && engine.preserve_times());

    // Cancel what has not started; the engine going away in the middle of a queue leaves no mess.
    id = engine.add(Engine::Direction::Download, "/SFTP/host/later.txt", "/Desktop/never.txt", false, 3);
    CHECK(engine.cancel(id) && engine.item(id, &item) && item.state == Engine::State::Cancelled && !engine.cancel(id) && !engine.cancel(99999));
    engine.set_processing(true);
    CHECK(!exists(f.ram, "/Desktop/never.txt"));
    engine.add(Engine::Direction::Download, "/SFTP/host/later.txt", "/Desktop/left.txt", false, 3);
  }
}

// The commands of the file lists, alone and between the chunks of a transfer.
static void test_commands() {
  Fixture f;
  {
    Engine engine(f.a);
    CHECK(engine.list(1, "/Desktop") != 0);   // no file system
    UniquePointer<Engine::Result> r = engine.take_result();
    CHECK(r && r->status == Status::NoMedia && r->kind == Engine::CommandKind::List && r->tag == 1 && !engine.take_result());
    engine.set_file_system(&f.fs);
    CHECK(engine.list(1, "") == 0 && engine.rename(1, "/a", "") == 0);

    CHECK(write_file(f.ram, "/SFTP/host/b.txt", "bb") && write_file(f.ram, "/SFTP/host/A.txt", "a") && f.ram.create_directory("/SFTP/host/zdir") == Status::Ok);
    const uint32_t first = engine.list(2, "/SFTP/host");
    r = engine.take_result();
    CHECK(r && r->id == first && r->status == Status::Ok && r->tag == 2 && r->path.view().equals("/SFTP/host") && r->entries.count() == 3);
    CHECK(r && r->entries[0].name.view().equals("zdir") && r->entries[0].type == NodeType::Directory && r->entries[1].name.view().equals("A.txt") && r->entries[2].size == 2);
    engine.list(2, "/SFTP/nowhere");
    r = engine.take_result();
    CHECK(r && r->status == Status::NotFound && r->entries.count() == 0);

    const uint32_t made = engine.make_folder(3, "/SFTP/host/new");
    engine.make_folder(3, "/SFTP/host/new");
    const uint32_t renamed = engine.rename(4, "/SFTP/host/b.txt", "/SFTP/host/new/c.txt");
    engine.rename(4, "/SFTP/host/b.txt", "/SFTP/host/d.txt");
    r = engine.take_result();
    CHECK(r && r->id == made && r->kind == Engine::CommandKind::MakeFolder && r->status == Status::Ok && made != first);
    r = engine.take_result();
    CHECK(r && r->status == Status::AlreadyExists);
    r = engine.take_result();
    CHECK(r && r->id == renamed && r->kind == Engine::CommandKind::Rename && r->status == Status::Ok && r->path.view().equals("/SFTP/host/b.txt") && r->other.view().equals("/SFTP/host/new/c.txt"));
    r = engine.take_result();
    CHECK(r && r->status == Status::NotFound && read_file(f.ram, "/SFTP/host/new/c.txt") == "bb");
    // Remove takes a folder with everything in it.
    engine.remove_path(5, "/SFTP/host/new");
    engine.remove_path(5, "/SFTP/host/new");
    r = engine.take_result();
    CHECK(r && r->kind == Engine::CommandKind::Remove && r->status == Status::Ok && !exists(f.ram, "/SFTP/host/new"));
    r = engine.take_result();
    CHECK(r && r->status == Status::NotFound && !engine.take_result());

    // A command that arrives while a file is being copied is carried out between two chunks, not after the file.
    Hook hook;
    hook.engine = &engine;
    hook.a = &f.a;
    engine.set_changed(&Hook::changed, &hook);
    const std::string source = pattern(4 * Engine::kChunkBytes, 10);
    CHECK(write_file(f.ram, "/Desktop/big.bin", source));
    hook.id = engine.add(Engine::Direction::Upload, "/Desktop/big.bin", "/SFTP/host/big.bin", false, source.size());
    hook.at = Engine::kChunkBytes;
    hook.what = 3;
    engine.set_processing(true);
    r = engine.take_result();
    CHECK(hook.fired && r && r->tag == 7 && r->status == Status::Ok && read_file(f.ram, "/SFTP/host/big.bin") == source);
    bool partial = false;
    for (uint64_t i = 0; r && i < r->entries.count(); ++i)
      if (r->entries[i].name.view().equals("big.bin")) partial = r->entries[i].size < source.size();
    CHECK(partial);
    engine.set_changed(nullptr, nullptr);

    // Driven by hand: nothing happens until run_pending(); too many waiting commands are refused; dropped ones never run.
    engine.set_manual(true);
    for (uint32_t i = 0; i < Engine::kMaxCommands; ++i) CHECK(engine.make_folder(9, "/SFTP/host/q") != 0);
    CHECK(engine.make_folder(9, "/SFTP/host/q") == 0 && engine.busy() && !exists(f.ram, "/SFTP/host/q") && !engine.wait_until_idle(0));
    engine.drop_commands();
    CHECK(!engine.busy());
    engine.run_pending();
    CHECK(!exists(f.ram, "/SFTP/host/q") && !engine.take_result());
    engine.list(1, "/Desktop");
    engine.run_pending();
    CHECK((r = engine.take_result()) && r->status == Status::Ok);
    engine.list(1, "/Desktop");
    engine.run_pending();
    engine.drop_commands();   // (a result nobody wants)
    CHECK(!engine.take_result());
  }
}

// Memory running out at any allocation: nothing crashes or leaks, and what was queued either arrives whole or says that it failed.
static void test_out_of_memory() {
  for (int64_t n = 0; n < 400; ++n) {
    Fixture f;
    const std::string source = pattern(70000, 11);
    CHECK(f.ram.create_directory("/Desktop/dir") == Status::Ok && write_file(f.ram, "/Desktop/dir/a", source) && write_file(f.ram, "/Desktop/dir/b", "b") && write_file(f.ram, "/SFTP/host/b", "old"));
    const int before = f.a.live;
    {
      Engine engine(f.a);
      engine.set_file_system(&f.fs);
      engine.set_if_exists(Engine::IfExists::KeepBoth);
      f.a.fail_at = n;
      const uint32_t id = engine.add(Engine::Direction::Upload, "/Desktop/dir", "/SFTP/host", true, 0);
      engine.list(1, "/Desktop/dir");
      engine.set_processing(true);
      UniquePointer<Engine::Result> r = engine.take_result();
      List<Engine::Item> items(f.a);
      engine.items(&items);
      const bool failed_early = f.a.fail_at == 0;
      f.a.fail_at = -1;
      const Engine::Totals totals = engine.totals();
      CHECK(totals.active == 0 && totals.asking == 0);
      if (!failed_early) CHECK(id && totals.done == 2 && read_file(f.ram, "/SFTP/host/a") == source && read_file(f.ram, "/SFTP/host/b (2)") == "b" && r && r->entries.count() == 2);
      const std::string arrived = read_file(f.ram, "/SFTP/host/a");
      CHECK(arrived == "<missing>" || arrived == source.substr(0, arrived.size()));
      CHECK(read_file(f.ram, "/SFTP/host/b") == "old");
      if (!failed_early) n = 400;   // (every allocation of the scenario has had its turn)
    }
    f.a.fail_at = -1;
    CHECK(f.a.live >= before);   // (the engine gave back all of its own; the file system holds the copies)
  }
}

// The queue from several threads: one works (as the worker thread does), others add, cancel, answer, list and look.
static void test_threads() {
  Fixture f;
  const int kFiles = 120;
  std::vector<std::string> contents;
  for (int i = 0; i < kFiles; ++i) {
    contents.push_back(pattern(1000 + static_cast<uint64_t>(i) * 37, 100 + static_cast<uint32_t>(i)));
    CHECK(write_file(f.ram, ("/SFTP/host/f" + std::to_string(i)).c_str(), contents.back()));
  }
  CHECK(write_file(f.ram, "/Desktop/f5", "old") && write_file(f.ram, "/Desktop/f50", "old"));
  {
    Engine engine(f.a);
    engine.set_manual(true);
    engine.set_file_system(&f.fs);
    std::atomic<uint64_t> changes{0};
    engine.set_changed([](void* c) { ++*static_cast<std::atomic<uint64_t>*>(c); }, &changes);
    std::atomic<bool> stop{false};
    std::atomic<int> results{0}, cancelled{0};
    std::thread worker([&] {
      while (!stop) {
        engine.run_pending();
        std::this_thread::yield();
      }
      engine.run_pending();
    });
    std::thread second_worker([&] {   // (run_pending from two threads: one of them works, the other returns)
      while (!stop) {
        engine.run_pending();
        std::this_thread::yield();
      }
    });
    std::thread adder([&] {
      for (int i = 0; i < kFiles; ++i) {
        const std::string name = "f" + std::to_string(i);
        const uint32_t id = engine.add(Engine::Direction::Download, ("/SFTP/host/" + name).c_str(), ("/Desktop/" + name).c_str(), false, contents[static_cast<size_t>(i)].size());
        CHECK(id != 0);
        engine.set_processing(true);
        if (i % 10 == 3 && engine.cancel(id)) ++cancelled;
        if (i % 7 == 0) engine.list(1, "/Desktop");
      }
    });
    std::thread watcher([&] {
      TestAllocator mine;
      while (!stop) {
        List<Engine::Item> items(f.a);
        engine.items(&items, Engine::kAllStates, 50);
        const Engine::Totals totals = engine.totals();
        CHECK(totals.active <= 1);
        Engine::Item asking(f.a);
        if (engine.first_asking(&asking)) engine.answer(asking.id, Engine::IfExists::Overwrite, false);
        while (UniquePointer<Engine::Result> r = engine.take_result()) {
          CHECK(r->status == Status::Ok);
          ++results;
        }
        std::this_thread::yield();
      }
    });
    adder.join();
    for (int spin = 0; spin < 2000000; ++spin) {
      const Engine::Totals totals = engine.totals();
      if (totals.waiting() == 0 && !engine.busy()) break;
      engine.set_processing(true);
      std::this_thread::yield();
    }
    stop = true;
    worker.join();
    second_worker.join();
    watcher.join();
    while (UniquePointer<Engine::Result> r = engine.take_result()) ++results;
    const Engine::Totals totals = engine.totals();
    CHECK(totals.waiting() == 0 && totals.failed == 0 && totals.done + totals.cancelled == static_cast<uint32_t>(kFiles) && changes > 0);
    CHECK(results == (kFiles + 6) / 7);
    List<Engine::Item> items(f.a);
    CHECK(engine.items(&items) && items.count() == static_cast<uint64_t>(kFiles));
    int done = 0;
    for (const Engine::Item& item : items) {
      const std::string name(item.target.view().data(), item.target.view().size());
      const size_t index = static_cast<size_t>(atoi(name.substr(name.rfind('f') + 1).c_str()));
      if (item.state == Engine::State::Done) {
        ++done;
        CHECK(read_file(f.ram, name.c_str()) == contents[index]);
      } else {
        CHECK(item.state == Engine::State::Cancelled);
      }
    }
    CHECK(done == static_cast<int>(totals.done) && done >= kFiles - cancelled);
  }
}

// The RAM file system's lock is the kernel's, which does nothing in a host test: this one puts a real lock around every call, so that several
// workers can be in the file system at once as they can in the kernel.
class LockedFs final : public filesystem::IFileSystem {
 public:
  LockedFs(allocators::IAllocator& a, filesystem::IFileSystem& inner) : allocator_(a), inner_(inner) {}
  filesystem::FileSystemInfo info() const override { std::lock_guard<std::mutex> l(lock_); return inner_.info(); }
  Status open_file(StringView path, OpenMode mode, UniquePointer<IFile>* file) override {
    std::lock_guard<std::mutex> l(lock_);
    UniquePointer<IFile> real;
    const Status s = inner_.open_file(path, mode, &real);
    if (s != Status::Ok) return s;
    UniquePointer<File> mine = UniquePointer<File>::make(allocator_, *this, util::move(real));
    if (!mine) return Status::OutOfMemory;
    *file = UniquePointer<IFile>(util::move(mine));
    return Status::Ok;
  }
  Status open_directory(StringView path, UniquePointer<filesystem::IDirectory>* directory) override {
    std::lock_guard<std::mutex> l(lock_);
    UniquePointer<filesystem::IDirectory> real;
    const Status s = inner_.open_directory(path, &real);
    if (s != Status::Ok) return s;
    UniquePointer<Directory> mine = UniquePointer<Directory>::make(allocator_, *this, util::move(real));
    if (!mine) return Status::OutOfMemory;
    *directory = UniquePointer<filesystem::IDirectory>(util::move(mine));
    return Status::Ok;
  }
  Status stat(StringView path, DirectoryEntry* entry) override { std::lock_guard<std::mutex> l(lock_); return inner_.stat(path, entry); }
  Status create_directory(StringView path) override { std::lock_guard<std::mutex> l(lock_); return inner_.create_directory(path); }
  Status remove(StringView path) override { std::lock_guard<std::mutex> l(lock_); return inner_.remove(path); }
  Status rename(StringView from, StringView to) override { std::lock_guard<std::mutex> l(lock_); return inner_.rename(from, to); }
  Status flush() override { std::lock_guard<std::mutex> l(lock_); return inner_.flush(); }
  Status set_metadata(StringView path, const filesystem::MetadataChange& change) override { std::lock_guard<std::mutex> l(lock_); return inner_.set_metadata(path, change); }

 private:
  class File final : public IFile {
   public:
    File(LockedFs& fs, UniquePointer<IFile> inner) : fs_(fs), inner_(util::move(inner)) {}
    ~File() { std::lock_guard<std::mutex> l(fs_.lock_); inner_.reset(); }
    uint64_t size() const override { std::lock_guard<std::mutex> l(fs_.lock_); return inner_->size(); }
    Status read(uint64_t offset, ByteView buffer, uint64_t* transferred) override { std::lock_guard<std::mutex> l(fs_.lock_); return inner_->read(offset, buffer, transferred); }
    Status write(uint64_t offset, ConstByteView data, uint64_t* transferred) override { std::lock_guard<std::mutex> l(fs_.lock_); return inner_->write(offset, data, transferred); }
    Status resize(uint64_t size) override { std::lock_guard<std::mutex> l(fs_.lock_); return inner_->resize(size); }
    Status flush() override { std::lock_guard<std::mutex> l(fs_.lock_); return inner_->flush(); }
   private:
    LockedFs& fs_;
    UniquePointer<IFile> inner_;
  };
  class Directory final : public filesystem::IDirectory {
   public:
    Directory(LockedFs& fs, UniquePointer<filesystem::IDirectory> inner) : fs_(fs), inner_(util::move(inner)) {}
    ~Directory() { std::lock_guard<std::mutex> l(fs_.lock_); inner_.reset(); }
    Status next(DirectoryEntry* entry) override { std::lock_guard<std::mutex> l(fs_.lock_); return inner_->next(entry); }
    void rewind() override { std::lock_guard<std::mutex> l(fs_.lock_); inner_->rewind(); }
   private:
    LockedFs& fs_;
    UniquePointer<filesystem::IDirectory> inner_;
  };
  allocators::IAllocator& allocator_;
  filesystem::IFileSystem& inner_;
  mutable std::mutex lock_;
};

// Several files at once: no more than the limit, everything arrives, and the commands stay in order.
static void test_parallel() {
  Fixture f;
  const int kFiles = 60;
  std::vector<std::string> contents;
  for (int i = 0; i < kFiles; ++i) {
    contents.push_back(pattern(300000 + static_cast<uint64_t>(i) * 4099, 7 + static_cast<uint32_t>(i)));
    CHECK(write_file(f.ram, ("/Desktop/p" + std::to_string(i)).c_str(), contents.back()));
  }
  CHECK(f.ram.create_directory("/SFTP/host/up") == Status::Ok);
  LockedFs locked(f.a, f.ram);
  {
    Engine engine(f.a);
    engine.set_manual(true);
    engine.set_file_system(&locked);
    engine.set_max_transfers(99);
    CHECK(engine.max_transfers() == Engine::kMaxTransfers);
    engine.set_max_transfers(0);
    CHECK(engine.max_transfers() == 1);
    engine.set_max_transfers(4);
    std::atomic<bool> stop{false};
    std::atomic<uint32_t> most{0};
    std::vector<std::thread> workers;
    for (int w = 0; w < 6; ++w)   // (more threads than may work: the extra ones return at once)
      workers.emplace_back([&] {
        while (!stop) {
          engine.run_pending();
          std::this_thread::yield();
        }
        engine.run_pending();
      });
    std::thread watcher([&] {
      while (!stop) {
        const Engine::Totals totals = engine.totals();
        CHECK(totals.active <= 4);
        uint32_t seen = most.load();
        while (totals.active > seen && !most.compare_exchange_weak(seen, totals.active)) {}
        std::this_thread::yield();
      }
    });
    std::vector<uint32_t> listed;
    for (int i = 0; i < kFiles; ++i) {
      const std::string name = "p" + std::to_string(i);
      CHECK(engine.add(Engine::Direction::Upload, ("/Desktop/" + name).c_str(), ("/SFTP/host/up/" + name).c_str(), false, contents[static_cast<size_t>(i)].size()) != 0);
      if (i % 5 == 0) listed.push_back(engine.list(static_cast<uint8_t>(i), "/SFTP/host/up"));
      if (i == 10) engine.set_processing(true);
    }
    engine.set_processing(true);
    for (int spin = 0; spin < 4000000; ++spin) {
      if (engine.totals().waiting() == 0 && !engine.busy()) break;
      engine.set_processing(true);
      std::this_thread::yield();
    }
    stop = true;
    for (std::thread& t : workers) t.join();
    watcher.join();
    const Engine::Totals totals = engine.totals();
    CHECK(totals.done == static_cast<uint32_t>(kFiles) && totals.failed == 0 && totals.waiting() == 0);
    CHECK(most.load() >= 1);
    CHECK(engine.bytes_moved(Engine::Direction::Upload) >= 300000ull * kFiles && engine.bytes_moved(Engine::Direction::Download) == 0);
    for (int i = 0; i < kFiles; ++i) CHECK(read_file(f.ram, ("/SFTP/host/up/p" + std::to_string(i)).c_str()) == contents[static_cast<size_t>(i)]);
    // The commands came out in the order they went in.
    size_t at = 0;
    while (UniquePointer<Engine::Result> r = engine.take_result()) {
      CHECK(at < listed.size() && r->id == listed[at] && r->status == Status::Ok);
      ++at;
    }
    CHECK(at == listed.size());
  }
}

// A speed limit: the clock of the test only moves when the engine waits, so the time a transfer takes is exactly what the limit asks for.
struct FakeTime {
  std::atomic<uint64_t> now{1000}, slept{0};
  static uint64_t now_us(void* c) { return static_cast<FakeTime*>(c)->now.load(); }
  static void sleep_us(void* c, uint64_t us) { static_cast<FakeTime*>(c)->now += us; static_cast<FakeTime*>(c)->slept += us; }
};

static void test_speed_limit() {
  Fixture f;
  const std::string big = pattern(400000, 3), small = pattern(50000, 4);
  CHECK(write_file(f.ram, "/SFTP/host/big", big) && write_file(f.ram, "/Desktop/small", small));
  Engine engine(f.a);
  engine.set_file_system(&f.fs);
  FakeTime time;
  Engine::TimeSource source;
  source.now_us = &FakeTime::now_us;
  source.sleep_us = &FakeTime::sleep_us;
  source.context = &time;
  engine.set_time_source(source);
  engine.set_speed_limit(Engine::Direction::Download, 100000);   // 400000 bytes: four seconds
  CHECK(engine.speed_limit(Engine::Direction::Download) == 100000 && engine.speed_limit(Engine::Direction::Upload) == 0);
  CHECK(engine.add(Engine::Direction::Download, "/SFTP/host/big", "/Desktop/big", false, big.size()) != 0);
  engine.set_processing(true);
  CHECK(read_file(f.ram, "/Desktop/big") == big);
  CHECK(time.slept.load() >= 3900000 && time.slept.load() <= 4100000);
  // The other direction has no limit and does not wait.
  uint64_t before = time.slept.load();
  CHECK(engine.add(Engine::Direction::Upload, "/Desktop/small", "/SFTP/host/small", false, small.size()) != 0);
  engine.set_processing(true);
  CHECK(read_file(f.ram, "/SFTP/host/small") == small && time.slept.load() == before);
  // A very slow limit: the chunks get small, and a cancelled transfer does not sit out its wait.
  engine.set_speed_limit(Engine::Direction::Upload, 1000);
  CHECK(write_file(f.ram, "/Desktop/slow", big));
  const uint32_t id = engine.add(Engine::Direction::Upload, "/Desktop/slow", "/SFTP/host/slow", false, big.size());
  struct Canceller { Engine* engine; uint32_t id; int calls; };
  Canceller canceller{&engine, id, 0};
  engine.set_changed([](void* c) { Canceller* k = static_cast<Canceller*>(c); if (++k->calls == 3) k->engine->cancel(k->id); }, &canceller);
  before = time.slept.load();
  engine.set_processing(true);
  Engine::Item item(f.a);
  CHECK(engine.item(id, &item) && item.state == Engine::State::Cancelled && item.done > 0 && item.done <= 3 * Engine::kMinChunkBytes);
  CHECK(time.slept.load() - before <= 3 * 4096ull * 1000);   // (4096 bytes at 1000 a second: about four seconds a chunk)
  engine.set_changed(nullptr, nullptr);
  // No limit again.
  engine.set_speed_limit(Engine::Direction::Upload, 0);
  before = time.slept.load();
  CHECK(engine.retry(id) == 1);
  CHECK(read_file(f.ram, "/SFTP/host/slow") == big && time.slept.load() == before);
}

// Permissions, and a piece of the caller's work.
struct ModeFs final : filesystem::IFileSystem {
  explicit ModeFs(filesystem::IFileSystem& inner) : inner_(inner) {}
  std::vector<std::pair<std::string, uint16_t>> set;
  std::string refuse;
  filesystem::FileSystemInfo info() const override { return inner_.info(); }
  Status open_file(StringView path, OpenMode mode, UniquePointer<IFile>* file) override { return inner_.open_file(path, mode, file); }
  Status open_directory(StringView path, UniquePointer<filesystem::IDirectory>* directory) override { return inner_.open_directory(path, directory); }
  Status stat(StringView path, DirectoryEntry* entry) override { return inner_.stat(path, entry); }
  Status create_directory(StringView path) override { return inner_.create_directory(path); }
  Status remove(StringView path) override { return inner_.remove(path); }
  Status rename(StringView from, StringView to) override { return inner_.rename(from, to); }
  Status flush() override { return inner_.flush(); }
  Status set_metadata(StringView path, const filesystem::MetadataChange& change) override {
    if (!change.set_unix_mode) return Status::Unsupported;
    const std::string name(path.data(), path.size());
    if (name == refuse) return Status::AccessDenied;
    set.emplace_back(name, change.unix_mode);
    return Status::Ok;
  }
  filesystem::IFileSystem& inner_;
};

static void test_modes_and_calls() {
  Fixture f;
  CHECK(f.ram.create_directory("/SFTP/host/site") == Status::Ok && f.ram.create_directory("/SFTP/host/site/css") == Status::Ok);
  CHECK(write_file(f.ram, "/SFTP/host/site/index.html", "x") && write_file(f.ram, "/SFTP/host/site/css/a.css", "y"));
  ModeFs fs(f.ram);
  Engine engine(f.a);
  engine.set_file_system(&fs);
  auto take = [&](Status expected) {
    UniquePointer<Engine::Result> r = engine.take_result();
    CHECK(r && r->kind == Engine::CommandKind::SetMode && r->status == expected);
  };
  CHECK(engine.set_mode(1, "/SFTP/host/site/index.html", 0170644, Engine::ModeScope::OnlyThis) != 0);   // (only the low twelve bits count)
  take(Status::Ok);
  CHECK(fs.set.size() == 1 && fs.set[0].first == "/SFTP/host/site/index.html" && fs.set[0].second == 0644);
  fs.set.clear();
  CHECK(engine.set_mode(1, "/SFTP/host/site", 0755, Engine::ModeScope::Everything) != 0);
  take(Status::Ok);
  CHECK(fs.set.size() == 4);
  fs.set.clear();
  CHECK(engine.set_mode(1, "/SFTP/host/site", 0750, Engine::ModeScope::FoldersOnly) != 0);
  take(Status::Ok);
  CHECK(fs.set.size() == 2 && fs.set[0].first == "/SFTP/host/site" && fs.set[1].first == "/SFTP/host/site/css");
  fs.set.clear();
  CHECK(engine.set_mode(1, "/SFTP/host/site", 0640, Engine::ModeScope::FilesOnly) != 0);
  take(Status::Ok);
  CHECK(fs.set.size() == 3 && fs.set[0].first == "/SFTP/host/site");   // (the one that was named, and the two files)
  for (const auto& entry : fs.set) CHECK(entry.second == 0640);
  fs.set.clear();
  fs.refuse = "/SFTP/host/site/css/a.css";
  CHECK(engine.set_mode(1, "/SFTP/host/site", 0600, Engine::ModeScope::Everything) != 0);
  take(Status::AccessDenied);
  CHECK(engine.set_mode(1, "/SFTP/host/gone", 0600, Engine::ModeScope::Everything) != 0);
  take(Status::NotFound);
  CHECK(engine.set_mode(1, "", 0600, Engine::ModeScope::OnlyThis) == 0);

  struct Home { int calls = 0; };
  Home home;
  CHECK(engine.call(7, "/SFTP/host", nullptr, &home) == 0);
  CHECK(engine.call(7, "/SFTP/host", [](void* c, StringView path, String* other) {
    ++static_cast<Home*>(c)->calls;
    return path.equals("/SFTP/host") && other->assign("/home/ann") ? Status::Ok : Status::OutOfMemory;
  }, &home) != 0);
  UniquePointer<Engine::Result> r = engine.take_result();
  CHECK(r && r->kind == Engine::CommandKind::Call && r->tag == 7 && r->status == Status::Ok && r->path.view().equals("/SFTP/host") && r->other.view().equals("/home/ann") && home.calls == 1);
}

int main() {
  test_names();
  test_copies();
  test_if_exists();
  test_interruptions();
  test_commands();
  test_out_of_memory();
  test_threads();
  test_parallel();
  test_speed_limit();
  test_modes_and_calls();
  if (g_failed) {
    printf("TransferEngineTest: %d FAILED\n", g_failed);
    return 1;
  }
  printf("TransferEngineTest: all passed\n");
  return 0;
}
