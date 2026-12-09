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

#include "Desktop/TransferEngine.hpp"
#include "Desktop/DirectoryListing.hpp"
#include "Desktop/FileTransfer.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/Move.hpp"

namespace desktop {

using namespace filesystem;

TransferEngine::TransferEngine(allocators::IAllocator& allocator) : allocator_(allocator), items_(allocator), commands_(allocator), results_(allocator) {}

TransferEngine::~TransferEngine() {
  {
    kernel::ScopedMutex lock(mutex_);
    closing_ = true;
    changed_ = nullptr;
  }
  while (__atomic_load_n(&workers_, __ATOMIC_ACQUIRE) != 0) kernel::sleep_us(1000);
}

void TransferEngine::set_file_system(IFileSystem* fs) {
  {
    kernel::ScopedMutex lock(mutex_);
    closing_ = true;   // (the worker lets go of the old file system: the file in progress goes back in the queue)
  }
  while (__atomic_load_n(&workers_, __ATOMIC_ACQUIRE) != 0) kernel::sleep_us(1000);
  {
    kernel::ScopedMutex lock(mutex_);
    fs_ = fs;
    closing_ = false;
  }
  kick();
}

void TransferEngine::set_changed(ChangedFunction function, void* context) {
  kernel::ScopedMutex lock(mutex_);
  changed_ = function;
  changed_context_ = context;
}

void TransferEngine::notify() {
  __atomic_fetch_add(&version_, uint64_t{1}, __ATOMIC_ACQ_REL);
  ChangedFunction function = nullptr;
  void* context = nullptr;
  {
    kernel::ScopedMutex lock(mutex_);
    function = changed_;
    context = changed_context_;
  }
  if (function) function(context);
}

void TransferEngine::set_max_transfers(uint32_t count) {
  count = count < 1 ? 1 : (count > kMaxTransfers ? kMaxTransfers : count);
  __atomic_store_n(&max_transfers_, count, __ATOMIC_RELEASE);
  kick();   // (more may start now)
}

void TransferEngine::set_speed_limit(Direction direction, uint64_t bytes_per_second) {
  __atomic_store_n(&speed_limit_[static_cast<uint8_t>(direction)], bytes_per_second, __ATOMIC_RELEASE);
  kernel::ScopedMutex lock(mutex_);
  next_free_us_[static_cast<uint8_t>(direction)] = 0;   // (what was owed under the old limit is forgotten)
}

void TransferEngine::set_time_source(const TimeSource& source) {
  kernel::ScopedMutex lock(mutex_);
  time_ = source;
}

// The size of the next read: a quarter of a second's worth under a speed limit, so that the limit is kept evenly and a stop is noticed soon.
uint64_t TransferEngine::chunk_bytes(Direction direction) const {
  const uint64_t limit = speed_limit(direction);
  if (limit == 0) return kChunkBytes;
  const uint64_t quarter = limit / 4;
  return quarter < kMinChunkBytes ? kMinChunkBytes : (quarter > kChunkBytes ? kChunkBytes : quarter);
}

// Holds the caller back for as long as `bytes` more take under the direction's speed limit. All transfers of a direction share the limit:
// each chunk books its time after the ones before it. Returns early when the item is to stop.
void TransferEngine::throttle(uint32_t id, Direction direction, uint64_t bytes) {
  const uint8_t way = static_cast<uint8_t>(direction);
  const uint64_t limit = speed_limit(direction);
  TimeSource time;
  uint64_t until = 0;
  {
    kernel::ScopedMutex lock(mutex_);
    time = time_;
    if (limit == 0 || !time.now_us) return;
    const uint64_t now = time.now_us(time.context);
    // (bytes is at most kChunkBytes, so the product cannot wrap)
    const uint64_t cost = bytes * 1000000ull / limit;
    const uint64_t start = next_free_us_[way] > now ? next_free_us_[way] : now;
    until = start + cost;
    next_free_us_[way] = until;
  }
  for (;;) {
    const uint64_t now = time.now_us(time.context);
    if (now >= until || should_stop(id)) return;
    const uint64_t left = until - now, slice = left < 50000 ? left : 50000;
    if (time.sleep_us) time.sleep_us(time.context, slice);
    else kernel::sleep_us(slice);
  }
}

// --- paths

bool TransferEngine::join_path(StringView folder, StringView name, String* out) {
  return out->assign(folder) && (folder.ends_with('/') || out->push_back('/')) && out->append(name);
}

bool TransferEngine::numbered_name(StringView name, uint32_t number, String* out) {
  // The number goes before the extension; a name that starts with its only dot (".profile") has none.
  uint64_t dot = name.rfind('.');
  if (dot == StringView::npos || dot == 0) dot = name.size();
  return out->assign(name.first(dot)) && out->append(" (") && out->append_uint(number) && out->push_back(')') && out->append(name.substr(dot));
}

// A name next to `target` that nothing has yet: "name (2).txt", "name (3).txt", ...
Status TransferEngine::free_target(StringView target, String* out) {
  const uint64_t slash = target.rfind('/');
  if (slash == StringView::npos) [[unlikely]] return Status::InvalidPath;
  const StringView folder = slash == 0 ? StringView("/") : target.first(slash), name = target.substr(slash + 1);
  String numbered(allocator_), full(allocator_);
  for (uint32_t number = 2; number < 1000; ++number) {
    if (!numbered_name(name, number, &numbered) || !join_path(folder, numbered.view(), &full)) [[unlikely]] return Status::OutOfMemory;
    DirectoryEntry entry;
    const Status status = fs_->stat(full.view(), &entry);
    if (status == Status::NotFound) return out->assign(full.view()) ? Status::Ok : Status::OutOfMemory;
    if (status != Status::Ok) [[unlikely]] return status;
  }
  return Status::AlreadyExists;
}

// --- the queue

bool TransferEngine::copy_item(const Item& from, Item* to) {
  to->id = from.id;
  to->direction = from.direction;
  to->state = from.state;
  to->if_exists = from.if_exists;
  to->status = from.status;
  to->folder = from.folder;
  to->skipped = from.skipped;
  to->ours = from.ours;
  to->cancel = from.cancel;
  to->depth = from.depth;
  to->size = from.size;
  to->done = from.done;
  to->source_modified = from.source_modified;
  to->target_size = from.target_size;
  to->target_modified = from.target_modified;
  return to->source.assign(from.source.view()) && to->target.assign(from.target.view());
}

int64_t TransferEngine::index_of(uint32_t id) const {
  for (uint64_t i = 0; i < items_.count(); ++i)
    if (items_[i].id == id) return static_cast<int64_t>(i);
  return -1;
}

uint32_t TransferEngine::add(Direction direction, StringView source, StringView target, bool folder, uint64_t size, int32_t if_exists) {
  if (source.empty() || target.empty()) return 0;
  uint32_t id = 0;
  {
    kernel::ScopedMutex lock(mutex_);
    if (items_.count() >= kMaxItems || next_id_ == 0xFFFFFFFFu) return 0;
    Item item(allocator_);
    item.id = next_id_;
    item.direction = direction;
    item.if_exists = if_exists >= 0 && static_cast<uint32_t>(if_exists) < kIfExistsCount ? static_cast<IfExists>(if_exists) : this->if_exists();
    item.folder = folder;
    item.size = folder ? 0 : size;
    if (!item.source.assign(source) || !item.target.assign(target) || !items_.push_back(util::move(item))) [[unlikely]] return 0;
    id = next_id_++;
  }
  notify();
  kick();
  return id;
}

void TransferEngine::set_processing(bool on) {
  __atomic_store_n(&processing_, on, __ATOMIC_RELEASE);
  notify();
  if (on) kick();
}

bool TransferEngine::cancel(uint32_t id) {
  {
    kernel::ScopedMutex lock(mutex_);
    const int64_t index = index_of(id);
    if (index < 0) return false;
    Item& item = items_[static_cast<uint64_t>(index)];
    if (item.state == State::Active) item.cancel = true;
    else if (item.state == State::Queued || item.state == State::Asking) item.state = State::Cancelled;
    else return false;
  }
  notify();
  return true;
}

uint32_t TransferEngine::cancel_all() {
  uint32_t count = 0;
  {
    kernel::ScopedMutex lock(mutex_);
    for (Item& item : items_) {
      if (item.state == State::Active) item.cancel = true;
      else if (item.state == State::Queued || item.state == State::Asking) item.state = State::Cancelled;
      else continue;
      ++count;
    }
  }
  if (count) notify();
  return count;
}

uint32_t TransferEngine::clear_finished(bool successful) {
  uint64_t kept = 0, before = 0;
  {
    kernel::ScopedMutex lock(mutex_);
    before = items_.count();
    for (uint64_t i = 0; i < before; ++i) {
      const State state = items_[i].state;
      const bool goes = successful ? state == State::Done : (state == State::Failed || state == State::Cancelled);
      if (goes) continue;
      if (kept != i) items_[kept] = util::move(items_[i]);
      ++kept;
    }
    while (items_.count() > kept) items_.remove_at(items_.count() - 1);
  }
  if (before != kept) notify();
  return static_cast<uint32_t>(before - kept);
}

bool TransferEngine::remove(uint32_t id) {
  {
    kernel::ScopedMutex lock(mutex_);
    const int64_t index = index_of(id);
    if (index < 0 || items_[static_cast<uint64_t>(index)].state == State::Active) return false;
    items_.remove_at(static_cast<uint64_t>(index));
  }
  notify();
  return true;
}

uint32_t TransferEngine::retry(uint32_t id) {
  uint32_t count = 0;
  {
    kernel::ScopedMutex lock(mutex_);
    for (Item& item : items_) {
      if ((id != 0 && item.id != id) || (item.state != State::Failed && item.state != State::Cancelled)) continue;
      item.state = State::Queued;
      item.status = Status::Ok;
      item.cancel = false;
      ++count;
    }
  }
  if (!count) return 0;
  __atomic_store_n(&processing_, true, __ATOMIC_RELEASE);
  notify();
  kick();
  return count;
}

bool TransferEngine::answer(uint32_t id, IfExists action, bool for_all) {
  if (action == IfExists::Ask) return false;
  {
    kernel::ScopedMutex lock(mutex_);
    const int64_t index = index_of(id);
    if (index < 0 || items_[static_cast<uint64_t>(index)].state != State::Asking) return false;
    for (Item& item : items_) {
      if (item.id != id && !(for_all && (item.state == State::Asking || item.state == State::Queued))) continue;
      item.if_exists = action;
      if (item.state == State::Asking) item.state = State::Queued;
    }
  }
  __atomic_store_n(&processing_, true, __ATOMIC_RELEASE);
  notify();
  kick();
  return true;
}

bool TransferEngine::items(List<Item>* out, uint32_t states, uint32_t limit) const {
  out->clear();
  kernel::ScopedMutex lock(mutex_);
  for (const Item& item : items_) {
    if (!(states & state_bit(item.state))) continue;
    if (out->count() >= limit) break;
    Item copy(allocator_);
    if (!copy_item(item, &copy) || !out->push_back(util::move(copy))) [[unlikely]] return false;
  }
  return true;
}

bool TransferEngine::item(uint32_t id, Item* out) const {
  kernel::ScopedMutex lock(mutex_);
  const int64_t index = index_of(id);
  return index >= 0 && copy_item(items_[static_cast<uint64_t>(index)], out);
}

bool TransferEngine::first_asking(Item* out) const {
  kernel::ScopedMutex lock(mutex_);
  for (const Item& item : items_)
    if (item.state == State::Asking) return copy_item(item, out);
  return false;
}

TransferEngine::Totals TransferEngine::totals() const {
  Totals totals;
  kernel::ScopedMutex lock(mutex_);
  for (const Item& item : items_) {
    const bool waiting = item.state == State::Queued || item.state == State::Active || item.state == State::Asking;
    totals.queued += item.state == State::Queued;
    totals.active += item.state == State::Active;
    totals.asking += item.state == State::Asking;
    totals.done += item.state == State::Done;
    totals.failed += item.state == State::Failed;
    totals.cancelled += item.state == State::Cancelled;
    // (a file that grew while it was copied has more done than its size said)
    const uint64_t size = item.size > item.done ? item.size : item.done;
    totals.bytes_total += waiting ? size : 0;
    totals.bytes_done += waiting ? item.done : 0;
  }
  return totals;
}

// --- commands

uint32_t TransferEngine::add_command(Command&& command, StringView path, StringView other) {
  if (path.empty()) return 0;
  uint32_t id = 0;
  {
    kernel::ScopedMutex lock(mutex_);
    if (commands_.count() >= kMaxCommands) return 0;
    command.id = next_command_id_;
    if (!command.path.assign(path) || !command.other.assign(other) || !commands_.push_back(util::move(command))) [[unlikely]] return 0;
    id = next_command_id_++;
    if (next_command_id_ == 0) next_command_id_ = 1;
  }
  kick();
  return id;
}

uint32_t TransferEngine::list(uint8_t tag, StringView path) {
  Command command(allocator_);
  command.kind = CommandKind::List;
  command.tag = tag;
  return add_command(util::move(command), path, StringView());
}
uint32_t TransferEngine::make_folder(uint8_t tag, StringView path) {
  Command command(allocator_);
  command.kind = CommandKind::MakeFolder;
  command.tag = tag;
  return add_command(util::move(command), path, StringView());
}
uint32_t TransferEngine::remove_path(uint8_t tag, StringView path) {
  Command command(allocator_);
  command.kind = CommandKind::Remove;
  command.tag = tag;
  return add_command(util::move(command), path, StringView());
}
uint32_t TransferEngine::rename(uint8_t tag, StringView from, StringView to) {
  if (to.empty()) return 0;
  Command command(allocator_);
  command.kind = CommandKind::Rename;
  command.tag = tag;
  return add_command(util::move(command), from, to);
}
uint32_t TransferEngine::set_mode(uint8_t tag, StringView path, uint16_t mode, ModeScope scope) {
  Command command(allocator_);
  command.kind = CommandKind::SetMode;
  command.tag = tag;
  command.mode = static_cast<uint16_t>(mode & 07777);
  command.scope = scope;
  return add_command(util::move(command), path, StringView());
}
uint32_t TransferEngine::call(uint8_t tag, StringView path, CallFunction function, void* context) {
  if (!function) return 0;
  Command command(allocator_);
  command.kind = CommandKind::Call;
  command.tag = tag;
  command.function = function;
  command.context = context;
  return add_command(util::move(command), path, StringView());
}

// Gives `path` the mode, and what is inside it as the scope says. Folders that are symbolic links are not gone into.
Status TransferEngine::set_mode_tree(StringView path, uint16_t mode, ModeScope scope, uint32_t depth) {
  MetadataChange change;
  change.set_unix_mode = true;
  change.unix_mode = mode;
  if (scope == ModeScope::OnlyThis) return fs_->set_metadata(path, change);
  DirectoryEntry entry;
  Status status = fs_->stat(path, &entry);
  if (status != Status::Ok) return status;
  const bool folder = entry.type == NodeType::Directory;
  // (the one that was named always gets it; below it the scope picks)
  const bool wanted = depth == 0 || scope == ModeScope::Everything || (scope == ModeScope::FoldersOnly ? folder : !folder);
  if (wanted) {
    status = fs_->set_metadata(path, change);
    if (status != Status::Ok) return status;
  }
  if (!folder || entry.is_symlink) return Status::Ok;
  if (depth >= kMaxDepth) [[unlikely]] return Status::TooManyLinks;
  List<DirectoryEntry> children(allocator_);
  status = read_sorted_directory(*fs_, path, &children);
  if (status != Status::Ok) return status;
  String full(allocator_);
  for (const DirectoryEntry& child : children) {
    if (child.special != SpecialNode::None) continue;
    if (!join_path(path, child.name.view(), &full)) [[unlikely]] return Status::OutOfMemory;
    status = set_mode_tree(full.view(), mode, scope, depth + 1);
    if (status != Status::Ok) return status;
    {
      kernel::ScopedMutex lock(mutex_);
      if (closing_) return Status::Busy;   // (the engine is going away: the rest is left as it was)
    }
  }
  return Status::Ok;
}

UniquePointer<TransferEngine::Result> TransferEngine::take_result() {
  kernel::ScopedMutex lock(mutex_);
  if (results_.count() == 0) return UniquePointer<Result>();
  UniquePointer<Result> result = util::move(results_[0]);
  results_.remove_at(0);
  return result;
}

void TransferEngine::drop_commands() {
  kernel::ScopedMutex lock(mutex_);
  commands_.clear();
  results_.clear();
}

bool TransferEngine::next_command(Command* out) {
  if (commands_.count() == 0) return false;
  *out = util::move(commands_[0]);
  commands_.remove_at(0);
  return true;
}

void TransferEngine::run_command(Command& command) {
  UniquePointer<Result> result = UniquePointer<Result>::make(allocator_, allocator_);
  if (!result) [[unlikely]] return;
  result->id = command.id;
  result->kind = command.kind;
  result->tag = command.tag;
  if (!fs_) {
    result->status = Status::NoMedia;
  } else {
    switch (command.kind) {
      case CommandKind::List: result->status = read_sorted_directory(*fs_, command.path.view(), &result->entries); break;
      case CommandKind::MakeFolder: result->status = fs_->create_directory(command.path.view()); break;
      case CommandKind::Remove: result->status = FileTransfer::remove_tree(allocator_, *fs_, command.path.view()); break;
      case CommandKind::Rename: result->status = fs_->rename(command.path.view(), command.other.view()); break;
      case CommandKind::SetMode: result->status = set_mode_tree(command.path.view(), command.mode, command.scope, 0); break;
      case CommandKind::Call: result->status = command.function(command.context, command.path.view(), &command.other); break;
    }
  }
  result->path = util::move(command.path);
  result->other = util::move(command.other);
  {
    kernel::ScopedMutex lock(mutex_);
    if (results_.count() >= kMaxCommands || !results_.push_back(util::move(result))) [[unlikely]] return;   // (nobody takes them: the oldest ones stay)
  }
  notify();
}

void TransferEngine::run_waiting_commands() {
  for (;;) {
    Command command(allocator_);
    {
      kernel::ScopedMutex lock(mutex_);
      if (closing_ || command_running_ || !next_command(&command)) return;
      command_running_ = true;
    }
    run_command(command);
    kernel::ScopedMutex lock(mutex_);
    command_running_ = false;
  }
}

// --- the workers

bool TransferEngine::has_work() const {
  if (commands_.count() > 0) return true;
  if (!processing()) return false;
  for (const Item& item : items_)
    if (item.state == State::Queued) return true;
  return false;
}

bool TransferEngine::work_available() const {
  if (commands_.count() > 0 && !command_running_) return true;
  if (!processing() || transfers_running_ >= max_transfers()) return false;
  for (const Item& item : items_)
    if (item.state == State::Queued) return true;
  return false;
}

bool TransferEngine::busy() const {
  kernel::ScopedMutex lock(mutex_);
  return active_workers_ > 0 || commands_.count() > 0;
}

bool TransferEngine::wait_until_idle(uint64_t timeout_us) {
  for (uint64_t waited = 0;; waited += 500) {
    if (!busy()) return true;
    if (waited >= timeout_us) return false;
    kernel::sleep_us(500);
  }
}

void TransferEngine::thread_main(void* self) { static_cast<TransferEngine*>(self)->work(); }

// Starts one more worker if there is something for it (each worker that takes an item calls this again while more wait, so as many start
// as may run). With threads there may be one worker more than transfers, so that a command does not wait for a chunk to end.
void TransferEngine::kick() {
  if (__atomic_load_n(&manual_, __ATOMIC_ACQUIRE)) return;
  const bool threads = kernel::running();
  bool alone = false;
  {
    kernel::ScopedMutex lock(mutex_);
    if (closing_ || !work_available()) return;
    if (active_workers_ >= (threads ? max_transfers() + 1 : 1)) return;
    alone = active_workers_ == 0;
    ++active_workers_;
    __atomic_fetch_add(&workers_, 1u, __ATOMIC_ACQ_REL);
  }
  if (threads) {
    if (kernel::Thread* thread = kernel::spawn(&TransferEngine::thread_main, this, "file-transfer")) {
      kernel::detach(thread);
      return;
    }
    if (!alone) {   // (no thread to be had, and the work is in somebody's hands already)
      {
        kernel::ScopedMutex lock(mutex_);
        --active_workers_;
      }
      __atomic_fetch_sub(&workers_, 1u, __ATOMIC_ACQ_REL);
      return;
    }
  }
  work();   // (no thread to be had: here and now)
}

void TransferEngine::run_pending() {
  {
    kernel::ScopedMutex lock(mutex_);
    if (closing_ || active_workers_ >= max_transfers()) return;
    ++active_workers_;
    __atomic_fetch_add(&workers_, 1u, __ATOMIC_ACQ_REL);
  }
  work();
}

void TransferEngine::work() {
  bool told = true;   // whoever listens knows that nothing is left to do
  for (;;) {
    Command command(allocator_);
    uint32_t id = 0;
    bool have_command = false, leave = false, more = false;
    {
      kernel::ScopedMutex lock(mutex_);
      if (!closing_ && !command_running_ && next_command(&command)) {
        have_command = true;
        command_running_ = true;
      }
      if (!closing_ && !have_command && processing() && transfers_running_ < max_transfers()) {
        bool asking = false;
        for (Item& item : items_) {
          asking |= item.state == State::Asking;
          if (item.state != State::Queued) continue;
          if (id) {   // (another one waits behind the one taken: for another worker)
            more = true;
            break;
          }
          item.state = State::Active;
          item.cancel = false;
          id = item.id;
        }
        if (id) {
          ++transfers_running_;
        } else if (!asking && transfers_running_ == 0) {
          // The queue is done with: processing ends by itself. (An item that waits for an answer keeps it on: the answer goes on with it.)
          told = false;
          __atomic_store_n(&processing_, false, __ATOMIC_RELEASE);
        }
      }
      if (!have_command && !id && (told || closing_)) {
        --active_workers_;
        leave = true;
      }
    }
    if (leave) break;
    if (have_command) {
      run_command(command);
      kernel::ScopedMutex lock(mutex_);
      command_running_ = false;
    } else if (id) {
      if (more) kick();
      run_item(id);
      {
        kernel::ScopedMutex lock(mutex_);
        --transfers_running_;
      }
      told = false;
    } else {
      notify();   // (before leaving, so that the last change is seen; what the listener queues in answer is picked up by the next round)
      told = true;
    }
  }
  __atomic_fetch_sub(&workers_, 1u, __ATOMIC_ACQ_REL);   // (the last thing this thread does with `this`: the destructor may free it now)
}

void TransferEngine::finish(uint32_t id, State state, Status status, bool skipped) {
  kernel::ScopedMutex lock(mutex_);
  const int64_t index = index_of(id);
  if (index < 0) return;
  Item& item = items_[static_cast<uint64_t>(index)];
  item.state = state;
  item.status = status;
  item.skipped = skipped;
  item.cancel = false;
}

// Whether the file in progress is to stop after this chunk: it was cancelled, the queue was stopped, or the engine is closing.
bool TransferEngine::should_stop(uint32_t id) {
  kernel::ScopedMutex lock(mutex_);
  const int64_t index = index_of(id);
  return closing_ || !processing() || index < 0 || items_[static_cast<uint64_t>(index)].cancel;
}

void TransferEngine::run_item(uint32_t id) {
  Item item(allocator_);
  bool copied = false;
  {
    kernel::ScopedMutex lock(mutex_);
    const int64_t index = index_of(id);
    if (index < 0) return;
    copied = copy_item(items_[static_cast<uint64_t>(index)], &item);
  }
  if (!copied) [[unlikely]] fail(id, Status::OutOfMemory);
  else if (!fs_) fail(id, Status::NoMedia);
  else if (item.folder) expand_folder(item);
  else copy_file(item);
  notify();
}

// A folder's turn: it is made at the target, and its contents take its place in the queue.
void TransferEngine::expand_folder(const Item& item) {
  DirectoryEntry source;
  Status status = fs_->stat(item.source.view(), &source);
  if (status != Status::Ok) return fail(item.id, status);
  if (source.type != NodeType::Directory) {   // (it is a file after all: copied as one)
    kernel::ScopedMutex lock(mutex_);
    const int64_t index = index_of(item.id);
    if (index < 0) return;
    items_[static_cast<uint64_t>(index)].folder = false;
    items_[static_cast<uint64_t>(index)].size = source.size;
    items_[static_cast<uint64_t>(index)].state = State::Queued;
    return;
  }
  if (item.depth >= kMaxDepth) [[unlikely]] return fail(item.id, Status::TooManyLinks);
  status = fs_->create_directory(item.target.view());
  if (status == Status::AlreadyExists) {
    DirectoryEntry target;
    status = fs_->stat(item.target.view(), &target);
    if (status == Status::Ok && target.type != NodeType::Directory) status = Status::AlreadyExists;   // (a file has the folder's name)
  }
  if (status != Status::Ok) return fail(item.id, status);
  List<DirectoryEntry> children(allocator_);
  status = read_sorted_directory(*fs_, item.source.view(), &children);
  if (status != Status::Ok) return fail(item.id, status);

  kernel::ScopedMutex lock(mutex_);
  const int64_t found = index_of(item.id);
  if (found < 0) return;
  const uint64_t index = static_cast<uint64_t>(found);
  const IfExists inherited = items_[index].if_exists;   // (an answer "for all" may have changed it since the copy was taken)
  uint64_t at = index + 1;
  status = Status::Ok;
  for (const DirectoryEntry& child : children) {
    const bool folder = child.type == NodeType::Directory;
    if ((folder && child.is_symlink) || child.special != SpecialNode::None) continue;
    if (items_.count() >= kMaxItems || next_id_ == 0xFFFFFFFFu) [[unlikely]] {
      status = Status::NoSpace;
      break;
    }
    Item next(allocator_);
    next.id = next_id_;
    next.direction = item.direction;
    next.if_exists = inherited;
    next.folder = folder;
    next.size = folder ? 0 : child.size;
    next.depth = static_cast<uint8_t>(item.depth + 1);
    if (!join_path(item.source.view(), child.name.view(), &next.source) || !join_path(item.target.view(), child.name.view(), &next.target) || !items_.insert(at, util::move(next))) [[unlikely]] {
      status = Status::OutOfMemory;
      break;
    }
    ++next_id_;
    ++at;
  }
  if (status == Status::Ok) {
    items_.remove_at(index);
  } else {   // (what did get queued stays queued; the folder says why the rest did not)
    items_[index].state = State::Failed;
    items_[index].status = status;
  }
}

void TransferEngine::copy_file(const Item& item) {
  DirectoryEntry source;
  Status status = fs_->stat(item.source.view(), &source);
  if (status == Status::Ok && source.type == NodeType::Directory) status = Status::IsADirectory;
  if (status != Status::Ok) return fail(item.id, status);
  String target(allocator_);
  if (!target.assign(item.target.view())) [[unlikely]] return fail(item.id, Status::OutOfMemory);

  // What is at the target decides where the copy starts.
  uint64_t offset = 0;
  bool skip = false;
  DirectoryEntry existing;
  status = fs_->stat(target.view(), &existing);
  if (status == Status::Ok && existing.type == NodeType::Directory) status = Status::IsADirectory;
  if (status != Status::Ok && status != Status::NotFound) return fail(item.id, status);
  if (status == Status::Ok) {
    if (item.ours) {
      // This item wrote it: it goes on where the target ends, or starts over if that is not a part of what it wrote.
      offset = existing.size <= item.done ? existing.size : 0;
    } else {
      switch (item.if_exists) {
        case IfExists::Ask: {
          kernel::ScopedMutex lock(mutex_);
          const int64_t index = index_of(item.id);
          if (index < 0) return;
          Item& asking = items_[static_cast<uint64_t>(index)];
          asking.state = State::Asking;
          asking.size = source.size;
          asking.source_modified = source.modified;
          asking.target_size = existing.size;
          asking.target_modified = existing.modified;
          return;
        }
        case IfExists::Overwrite: break;
        case IfExists::OverwriteIfNewer: skip = existing.size == source.size && source.modified <= existing.modified; break;
        case IfExists::Resume:
          skip = existing.size >= source.size;
          offset = skip ? 0 : existing.size;
          break;
        case IfExists::KeepBoth:
          status = free_target(item.target.view(), &target);
          if (status != Status::Ok) return fail(item.id, status);
          break;
        case IfExists::Skip: skip = true; break;
      }
    }
  }
  {
    kernel::ScopedMutex lock(mutex_);
    const int64_t index = index_of(item.id);
    if (index < 0) return;
    Item& mine = items_[static_cast<uint64_t>(index)];
    mine.size = source.size;
    mine.source_modified = source.modified;
    mine.done = skip ? 0 : offset;
    if (!mine.target.assign(target.view())) [[unlikely]] {
      mine.state = State::Failed;
      mine.status = Status::OutOfMemory;
      return;
    }
  }
  if (skip) return finish(item.id, State::Done, Status::Ok, true);

  bool stopped = false;
  for (uint32_t attempt = 0;; ++attempt) {
    status = copy_range(item, target.view(), &offset, offset == 0, &stopped);
    if (status != Status::Network || stopped || attempt >= kNetworkRetries) break;
    // The connection broke. How much of what was sent arrived is the target's to say; the next go starts there.
    DirectoryEntry now;
    const Status looked = fs_->stat(target.view(), &now);
    if (looked != Status::Ok && looked != Status::NotFound) break;
    offset = looked == Status::Ok && now.size <= offset ? now.size : 0;
    kernel::ScopedMutex lock(mutex_);
    const int64_t index = index_of(item.id);
    if (index >= 0) items_[static_cast<uint64_t>(index)].done = offset;
  }
  if (stopped) {
    kernel::ScopedMutex lock(mutex_);
    const int64_t index = index_of(item.id);
    if (index < 0) return;
    Item& mine = items_[static_cast<uint64_t>(index)];
    mine.state = mine.cancel ? State::Cancelled : State::Queued;   // (cancelled, or the queue was stopped: it goes on later)
    mine.cancel = false;
    return;
  }
  if (status != Status::Ok) return fail(item.id, status);
  if (preserve_times() && source.modified != 0) {
    MetadataChange change;
    change.set_modified = true;
    change.modified = source.modified;
    (void)fs_->set_metadata(target.view(), change);   // (a place that keeps no times, or does not let them be set, keeps the time of the copy)
  }
  finish(item.id, State::Done, Status::Ok, false);
}

Status TransferEngine::copy_range(const Item& item, StringView target, uint64_t* offset, bool truncate, bool* stopped) {
  UniquePointer<IFile> in, out;
  Status status = fs_->open_file(item.source.view(), OpenMode::Read, &in);
  if (status != Status::Ok) return status;
  status = fs_->open_file(target, truncate ? OpenMode::CreateTruncate : OpenMode::CreateOrOpen, &out);
  if (status != Status::Ok) return status;
  {
    kernel::ScopedMutex lock(mutex_);
    const int64_t index = index_of(item.id);
    if (index >= 0) items_[static_cast<uint64_t>(index)].ours = true;
  }
  ByteBuffer buffer(allocator_);
  if (!buffer.append_unwritten(kChunkBytes)) [[unlikely]] return Status::OutOfMemory;   // (read() fills it before anything looks at it)
  const uint8_t way = static_cast<uint8_t>(item.direction);
  for (;;) {
    if (should_stop(item.id)) {
      *stopped = true;
      break;
    }
    uint64_t got = 0;
    status = in->read(*offset, buffer.writable_view().first(chunk_bytes(item.direction)), &got);
    if (status != Status::Ok || got == 0) break;
    if (got > buffer.size()) [[unlikely]] return Status::Corrupt;
    uint64_t put = 0;
    status = out->write(*offset, buffer.view().first(got), &put);
    const uint64_t arrived = status == Status::Ok ? got : (put < got ? put : got);
    *offset += arrived;
    __atomic_fetch_add(&bytes_moved_[way], arrived, __ATOMIC_RELAXED);
    {
      kernel::ScopedMutex lock(mutex_);
      const int64_t index = index_of(item.id);
      if (index >= 0) items_[static_cast<uint64_t>(index)].done = *offset;
    }
    if (status != Status::Ok) break;
    notify();
    run_waiting_commands();
    throttle(item.id, item.direction, got);
  }
  const Status flushed = out->flush();   // (also when stopping: what was written is then really there to go on from)
  return status != Status::Ok ? status : (*stopped ? Status::Ok : flushed);
}

}  // namespace desktop
