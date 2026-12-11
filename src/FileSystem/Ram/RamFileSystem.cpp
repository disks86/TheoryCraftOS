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

#include "FileSystem/Ram/RamFileSystem.hpp"
#include "FileSystem/Path.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/Move.hpp"

namespace filesystem {

namespace {
// A modification time becomes now - unless there is no clock, which leaves the time alone.
void touch_time(uint64_t* modified) {
  const uint64_t now = unix_time_now();
  if (now) *modified = now;
}
constexpr uint32_t kMaxSymlinkHops = 32;
}  // namespace

// The reparse point and the object identifier of a file or directory (FileSystemTypes.hpp's NodeAttribute), empty when it has none.
struct RamFileSystem::NodeAttributes {
  explicit NodeAttributes(allocators::IAllocator& a) : reparse(a), object_id(a) {}
  ByteBuffer reparse;
  ByteBuffer object_id;
  ByteBuffer& of(NodeAttribute which) { return which == NodeAttribute::ReparsePoint ? reparse : object_id; }
};

// What a file's name(s) point to: its bytes, and the metadata real file systems keep once per file rather than once per name (NTFS hard links work the same way). A
// directory or a symbolic link has no Content; only File nodes do, and create_hard_link() is what gives two Nodes the same one.
struct RamFileSystem::Content {
  explicit Content(allocators::IAllocator& a) : allocator(a), attributes(a) {}
  ~Content() { allocator.deallocate(data); }
  allocators::IAllocator& allocator;
  uint8_t* data = nullptr;
  uint64_t size = 0;
  uint64_t capacity = 0;
  uint32_t open_count = 0;
  uint64_t created = 0, modified = 0;    // seconds since 1970 UTC (0: no clock when it was made)
  bool read_only = false;
  uint32_t windows_attributes = 0;   // windows_attribute::kStorable bits: a new file, and one written to, is marked for backing up (archive), as on Windows
  uint64_t id = 0;          // the file's identity, the same through every hard link
  uint32_t links = 0;       // directory entries that name this data
  NodeAttributes attributes;      // the file's reparse point and object identifier (every hard link's)
};

struct RamFileSystem::Node {
  Node(allocators::IAllocator& a, Node* parent_node, StringView node_name, NodeType node_type)
      : allocator(a), parent(parent_node), type(node_type), children(a), target(a), attributes(a) {
    name.assign(node_name);
    created = modified = unix_time_now();
  }
  ~Node() { if (content && content->links) --content->links; }

  allocators::IAllocator& allocator;
  Node* parent;
  FixedString<kMaxNameLength + 1> name;
  NodeType type;
  List<UniquePointer<Node>> children;      // directories
  SharedPointer<Content> content;          // files (shared by every hard link to the same data)
  String target;                           // symbolic links: where they point (in this filesystem's own path space)
  bool target_is_directory = false;        // symbolic links: a hint for a target that may not exist yet
  uint32_t open_count = 0;                 // directories and symbolic links (files count through their Content instead, shared by every link)
  uint64_t created = 0, modified = 0;      // directories and symbolic links keep their own (a file's are on its Content, shared by every hard link)
  uint32_t windows_attributes = 0;         // directories and symbolic links: their own windows_attribute::kStorable bits (a file's are on its Content)
  NodeAttributes attributes;               // directories and symbolic links: their reparse point and object identifier (a file's are on its Content)
};

class RamFileSystem::File final : public IFile {
 public:
  File(RamFileSystem& fs, SharedPointer<Content> content, bool writable, String path)
      : fs_(fs), content_(util::move(content)), writable_(writable), path_(util::move(path)) { ++content_->open_count; }
  ~File() {
    kernel::ScopedRecursiveMutex lock(fs_.mutex_);
    --content_->open_count;
  }

  uint64_t size() const override {
    kernel::ScopedRecursiveMutex lock(fs_.mutex_);
    return content_->size;
  }
  Status read(uint64_t offset, ByteView buffer, uint64_t* transferred) override {
    kernel::ScopedRecursiveMutex lock(fs_.mutex_);
    *transferred = 0;
    if (offset >= content_->size) return Status::Ok;
    uint64_t count = content_->size - offset;
    if (count > buffer.size()) count = buffer.size();
    if (count) __builtin_memcpy(buffer.data(), content_->data + offset, count);
    *transferred = count;
    return Status::Ok;
  }
  Status write(uint64_t offset, ConstByteView data, uint64_t* transferred) override {
    kernel::ScopedRecursiveMutex lock(fs_.mutex_);
    *transferred = 0;
    if (!writable_) [[unlikely]] return Status::ReadOnly;
    if (data.empty()) return Status::Ok;
    if (data.size() > ~uint64_t{0} - offset) [[unlikely]] return Status::InvalidArgument;
    const uint64_t end = offset + data.size();
    if (end > content_->size) {
      const Status grown = fs_.set_size(*content_, end);  // zero-fills the gap
      if (grown != Status::Ok) [[unlikely]] return grown;
    }
    __builtin_memmove(content_->data + offset, data.data(), data.size());
    touch_time(&content_->modified);
    content_->windows_attributes |= windows_attribute::kArchive;
    *transferred = data.size();
    fs_.report(ChangeAction::Modified, path_.view(), false);
    return Status::Ok;
  }
  Status resize(uint64_t new_size) override {
    kernel::ScopedRecursiveMutex lock(fs_.mutex_);
    if (!writable_) [[unlikely]] return Status::ReadOnly;
    const uint64_t old_size = content_->size;
    const Status s = fs_.set_size(*content_, new_size);
    if (s == Status::Ok) {
      touch_time(&content_->modified);
      content_->windows_attributes |= windows_attribute::kArchive;
      if (old_size != new_size) fs_.report(ChangeAction::Modified, path_.view(), false);
    }
    return s;
  }
  Status flush() override { return Status::Ok; }

 private:
  RamFileSystem& fs_;
  SharedPointer<Content> content_;
  const bool writable_;
  String path_;   // the name it was opened by (watch_path()), for the change watches; empty when nobody watched then or memory ran out
};

class RamFileSystem::Directory final : public IDirectory {
 public:
  Directory(RamFileSystem& fs, Node& node) : fs_(fs), node_(node) { ++node_.open_count; }
  ~Directory() {
    kernel::ScopedRecursiveMutex lock(fs_.mutex_);
    --node_.open_count;
  }

  Status next(DirectoryEntry* entry) override {
    kernel::ScopedRecursiveMutex lock(fs_.mutex_);
    if (index_ >= node_.children.count()) return Status::EndOfDirectory;
    describe(*node_.children[index_++], entry);
    return Status::Ok;
  }
  void rewind() override {
    kernel::ScopedRecursiveMutex lock(fs_.mutex_);
    index_ = 0;
  }

 private:
  RamFileSystem& fs_;
  Node& node_;
  uint64_t index_ = 0;
};

RamFileSystem::RamFileSystem(allocators::IAllocator& allocator, uint64_t limit_bytes)
    : allocator_(allocator), limit_(limit_bytes), root_(UniquePointer<Node>::make(allocator, allocator, nullptr, StringView(), NodeType::Directory)),
      watches_(allocator) {}

Status RamFileSystem::add_watch(StringView directory, bool subtree, IChangeListener& listener, uint64_t* id) {
  return watches_.add(directory, subtree, listener, id);
}

void RamFileSystem::report(ChangeAction action, StringView path, bool is_directory) {
  if (watches_.empty()) return;
  String spelled(allocator_);
  if (!watch_path(path, &spelled)) [[unlikely]] return;      // (no memory to say what changed: the watcher misses one notification, the change itself stands)
  watches_.notify(action, spelled.view(), is_directory);
}

Status RamFileSystem::lookup_no_follow(StringView path, Node** node) {
  StringView rest = path, component;
  bool any = false;
  while (next_component(&rest, &component)) if (!is_dot(component)) { any = true; break; }
  if (!any) {      // the root
    if (!root_) [[unlikely]] return Status::OutOfMemory;
    *node = root_.get();
    return Status::Ok;
  }
  Node* parent = nullptr;
  StringView leaf;
  const Status found = resolve_parent(path, &parent, &leaf);
  if (found != Status::Ok) return found;
  const uint64_t at = find_child(*parent, leaf);
  if (at == StringView::npos) return Status::NotFound;
  *node = parent->children[at].get();
  return Status::Ok;
}

Status RamFileSystem::get_node_attribute(StringView path, NodeAttribute which, ByteBuffer* out) {
  kernel::ScopedRecursiveMutex lock(mutex_);
  out->clear();
  Node* node = nullptr;
  const Status found = lookup_no_follow(path, &node);
  if (found != Status::Ok) return found;
  if (!out->append(node_attributes(*node).of(which).view())) [[unlikely]] return Status::OutOfMemory;
  return Status::Ok;
}

Status RamFileSystem::set_node_attribute(StringView path, NodeAttribute which, ConstByteView data) {
  kernel::ScopedRecursiveMutex lock(mutex_);
  if (data.size() > (which == NodeAttribute::ReparsePoint ? kMaxReparsePoint : kObjectIdSize)) [[unlikely]] return Status::InvalidArgument;
  Node* node = nullptr;
  const Status found = lookup_no_follow(path, &node);
  if (found != Status::Ok) return found;
  ByteBuffer& kept = node_attributes(*node).of(which);
  if (data.empty()) {
    kept.clear();
    report(ChangeAction::Modified, path, node->type == NodeType::Directory);
    return Status::Ok;
  }
  ByteBuffer fresh(allocator_);      // (built aside: the attribute stays as it was if there is no memory for the new one)
  if (!fresh.append(data)) [[unlikely]] return Status::OutOfMemory;
  kept.clear();
  if (!kept.append(fresh.view())) [[unlikely]] return Status::OutOfMemory;
  if (which == NodeAttribute::ReparsePoint) __atomic_store_n(&reparse_used_, true, __ATOMIC_RELEASE);
  report(ChangeAction::Modified, path, node->type == NodeType::Directory);
  return Status::Ok;
}

bool RamFileSystem::find_object_id_below(const Node& directory, ConstByteView object_id, String* path, uint32_t depth) {
  if (depth > 256) [[unlikely]] return false;      // (deeper than any path can name)
  for (const UniquePointer<Node>& child : directory.children) {
    const uint64_t mark = path->size();
    if ((mark != 1 && !path->push_back('/')) || !path->append(child->name.view())) [[unlikely]] return false;
    const Node& node = *child;
    const ConstByteView id = (node.type == NodeType::File && node.content ? node.content->attributes : node.attributes).object_id.view();
    if (id.size() >= object_id.size() && id.first(object_id.size()).equals(object_id)) return true;
    if (node.type == NodeType::Directory && find_object_id_below(node, object_id, path, depth + 1)) return true;
    path->truncate(mark);
  }
  return false;
}

Status RamFileSystem::find_object_id(StringView within, ConstByteView object_id, String* found) {
  (void)within;      // (one volume)
  kernel::ScopedRecursiveMutex lock(mutex_);
  if (object_id.empty() || !root_) [[unlikely]] return Status::InvalidArgument;
  if (!found->assign("/")) [[unlikely]] return Status::OutOfMemory;
  const ConstByteView root_id = root_->attributes.object_id.view();
  if (root_id.size() >= object_id.size() && root_id.first(object_id.size()).equals(object_id)) return Status::Ok;
  if (find_object_id_below(*root_, object_id, found, 0)) return Status::Ok;
  found->clear();
  return Status::NotFound;
}

RamFileSystem::~RamFileSystem() = default;

FileSystemInfo RamFileSystem::info() const {
  kernel::ScopedRecursiveMutex lock(mutex_);
  FileSystemInfo result;
  result.type_name.assign("ramfs");
  result.total_bytes = limit_;
  result.free_bytes = limit_ ? limit_ - used_ : 0;
  result.node_attributes = true;
  result.windows_attributes = windows_attribute::kStorable;
  result.watches = true;
  return result;
}

uint64_t RamFileSystem::find_child(const Node& directory, StringView name) {
  for (uint64_t i = 0; i < directory.children.count(); ++i)
    if (directory.children[i]->name.equals(name)) return i;
  return StringView::npos;
}

void RamFileSystem::describe(const Node& node, DirectoryEntry* entry) {
  entry->name = node.name;
  entry->is_symlink = node.type == NodeType::Symlink;
  entry->type = node.type == NodeType::Directory || (node.type == NodeType::Symlink && node.target_is_directory) ? NodeType::Directory : NodeType::File;
  const bool file_node = node.type == NodeType::File && node.content;
  entry->size = file_node ? node.content->size : 0;
  entry->read_only = file_node ? node.content->read_only : false;
  entry->modified = file_node ? node.content->modified : node.modified;
  entry->created = file_node ? node.content->created : node.created;
  entry->file_id = file_node ? node.content->id : 0;
  entry->link_count = file_node ? node.content->links : 0;
  entry->windows_attributes = file_node ? node.content->windows_attributes : node.windows_attributes;
  entry->windows_attributes_known = true;
  const ConstByteView reparse = (file_node ? node.content->attributes : node.attributes).reparse.view();
  entry->reparse_tag = reparse.size() >= 4 ? reparse[0] | (uint32_t{reparse[1]} << 8) | (uint32_t{reparse[2]} << 16) | (uint32_t{reparse[3]} << 24) : 0;
}

RamFileSystem::NodeAttributes& RamFileSystem::node_attributes(Node& node) { return node.type == NodeType::File && node.content ? node.content->attributes : node.attributes; }

Status RamFileSystem::follow_symlink(const Node& link, Node* from, Node** node, uint32_t* hops) {
  if (++*hops > kMaxSymlinkHops) return Status::TooManyLinks;
  const StringView target = link.target.view();
  if (target.empty()) return Status::NotFound;
  Node* start = !target.empty() && target[0] == '/' ? root_.get() : from;
  return resolve_from(start, target, node, hops, /*allow_dotdot=*/true);
}

Status RamFileSystem::resolve(StringView path, Node** node, uint32_t* hops) {
  if (!root_) [[unlikely]] return Status::OutOfMemory;
  return resolve_from(root_.get(), path, node, hops);
}

Status RamFileSystem::resolve_from(Node* start, StringView path, Node** node, uint32_t* hops, bool allow_dotdot) {
  Node* current = start;
  StringView rest = path, component;
  while (next_component(&rest, &component)) {
    if (is_dot(component)) continue;
    if (component.equals("..")) {
      if (!allow_dotdot) [[unlikely]] return Status::InvalidPath;
      if (current->parent) current = current->parent;      // a relative symbolic link's target climbing back up; at the root it stays put
      continue;
    }
    if (current->type == NodeType::Symlink) {
      Node* target = nullptr;
      const Status followed = follow_symlink(*current, current->parent, &target, hops);
      if (followed != Status::Ok) return followed;
      current = target;
    }
    if (current->type != NodeType::Directory) [[unlikely]] return Status::NotADirectory;
    const uint64_t at = find_child(*current, component);
    if (at == StringView::npos) return Status::NotFound;
    current = current->children[at].get();
  }
  if (current->type == NodeType::Symlink) {
    Node* target = nullptr;
    const Status followed = follow_symlink(*current, current->parent, &target, hops);
    if (followed != Status::Ok) return followed;
    current = target;
  }
  *node = current;
  return Status::Ok;
}

Status RamFileSystem::resolve_parent(StringView path, Node** parent, StringView* leaf) {
  StringView parent_path;
  if (!split_parent(path, &parent_path, leaf)) [[unlikely]] return Status::InvalidPath;  // the root has no parent
  if (!valid_name(*leaf)) [[unlikely]] return Status::InvalidPath;
  Node* directory = nullptr;
  const Status found = resolve(parent_path, &directory);
  if (found != Status::Ok) return found;
  if (directory->type != NodeType::Directory) [[unlikely]] return Status::NotADirectory;
  *parent = directory;
  return Status::Ok;
}

Status RamFileSystem::add_child(Node& parent, StringView name, NodeType type, Node** created) {
  UniquePointer<Node> node = UniquePointer<Node>::make(allocator_, allocator_, &parent, name, type);
  if (!node) [[unlikely]] return Status::OutOfMemory;
  Node* raw = node.get();
  if (!parent.children.push_back(util::move(node))) [[unlikely]] return Status::OutOfMemory;
  touch_time(&parent.modified);
  *created = raw;
  return Status::Ok;
}

// Sets a file's length, zero-filling anything new, within the size limit.
Status RamFileSystem::set_size(Content& content, uint64_t new_size) {
  if (new_size > content.size) {
    if (limit_ && new_size - content.size > limit_ - used_) [[unlikely]] return Status::NoSpace;
    if (new_size > content.capacity) {
      uint64_t capacity = content.capacity ? content.capacity * 2 : 64;
      if (capacity < new_size) capacity = new_size;
      if (limit_ && capacity > limit_) capacity = new_size > limit_ ? new_size : limit_;
      uint8_t* fresh = static_cast<uint8_t*>(allocator_.allocate(capacity));
      if (!fresh) [[unlikely]] return Status::OutOfMemory;
      if (content.size) __builtin_memcpy(fresh, content.data, content.size);
      allocator_.deallocate(content.data);
      content.data = fresh;
      content.capacity = capacity;
    }
    __builtin_memset(content.data + content.size, 0, new_size - content.size);
    used_ += new_size - content.size;
  } else {
    used_ -= content.size - new_size;
  }
  content.size = new_size;
  return Status::Ok;
}

Status RamFileSystem::open_file(StringView path, OpenMode mode, UniquePointer<IFile>* file) {
  kernel::ScopedRecursiveMutex lock(mutex_);
  Node* node = nullptr;
  if (mode == OpenMode::Read || mode == OpenMode::ReadWrite) {
    const Status found = resolve(path, &node);
    if (found != Status::Ok) return found;
    if (node->type != NodeType::File) return node->type == NodeType::Directory ? Status::IsADirectory : Status::NotFound;
    if (mode == OpenMode::ReadWrite && node->content->read_only) [[unlikely]] return Status::ReadOnly;
  } else {
    Node* parent = nullptr;
    StringView leaf;
    const Status found = resolve_parent(path, &parent, &leaf);
    if (found != Status::Ok) return found;
    const uint64_t at = find_child(*parent, leaf);
    if (at == StringView::npos) {
      const Status added = add_child(*parent, leaf, NodeType::File, &node);
      if (added != Status::Ok) return added;
      node->content = SharedPointer<Content>::make(allocator_, allocator_);
      if (!node->content) [[unlikely]] { parent->children.remove_at(parent->children.count() - 1); return Status::OutOfMemory; }
      node->content->created = node->content->modified = unix_time_now();
      node->content->id = (uint64_t{1} << 62) | ++next_file_id_;
      node->content->links = 1;
      node->content->windows_attributes = windows_attribute::kArchive;
      report(ChangeAction::Added, path, false);
    } else {
      node = parent->children[at].get();
      if (node->type == NodeType::Symlink) {
        uint32_t hops = 0;
        const Status followed = follow_symlink(*node, parent, &node, &hops);
        if (followed != Status::Ok) return followed;
      }
      if (node->type != NodeType::File) [[unlikely]] return Status::IsADirectory;
      if (node->content->read_only) [[unlikely]] return Status::ReadOnly;
      if (mode == OpenMode::CreateTruncate) {
        if (node->content->open_count) return Status::Busy;
        set_size(*node->content, 0);
        node->content->windows_attributes |= windows_attribute::kArchive;
        report(ChangeAction::Modified, path, false);
      }
    }
  }
  String opened_as(allocator_);      // (only a writable handle reports: it keeps its name for when somebody watches)
  if (mode != OpenMode::Read && !watch_path(path, &opened_as)) [[unlikely]] return Status::OutOfMemory;
  UniquePointer<IFile> handle = UniquePointer<IFile>::make_as<File>(allocator_, *this, node->content, mode != OpenMode::Read, util::move(opened_as));
  if (!handle) [[unlikely]] return Status::OutOfMemory;
  *file = util::move(handle);
  return Status::Ok;
}

Status RamFileSystem::open_directory(StringView path, UniquePointer<IDirectory>* directory) {
  kernel::ScopedRecursiveMutex lock(mutex_);
  Node* node = nullptr;
  const Status found = resolve(path, &node);
  if (found != Status::Ok) return found;
  if (node->type != NodeType::Directory) [[unlikely]] return Status::NotADirectory;
  UniquePointer<IDirectory> handle = UniquePointer<IDirectory>::make_as<Directory>(allocator_, *this, *node);
  if (!handle) [[unlikely]] return Status::OutOfMemory;
  *directory = util::move(handle);
  return Status::Ok;
}

Status RamFileSystem::stat(StringView path, DirectoryEntry* entry) {
  kernel::ScopedRecursiveMutex lock(mutex_);
  Node* node = nullptr;
  const Status found = resolve(path, &node);
  if (found != Status::Ok) return found;
  describe(*node, entry);
  return Status::Ok;
}

Status RamFileSystem::set_metadata(StringView path, const MetadataChange& change) {
  kernel::ScopedRecursiveMutex lock(mutex_);
  Node* node = nullptr;
  const Status found = resolve(path, &node);
  if (found != Status::Ok) return found;
  const bool file_node = node->type == NodeType::File && node->content;
  // Directories and symbolic links keep only the Windows attributes of all this.
  if (!file_node && (change.set_read_only || change.set_modified || change.set_created)) [[unlikely]] return Status::Unsupported;
  if (change.set_read_only) node->content->read_only = change.read_only;
  if (change.set_modified) node->content->modified = change.modified;
  if (change.set_created) node->content->created = change.created;
  if (change.set_windows_attributes) (file_node ? node->content->windows_attributes : node->windows_attributes) = change.windows_attributes & windows_attribute::kStorable;
  if (change.set_read_only || change.set_modified || change.set_created || change.set_windows_attributes) report(ChangeAction::Modified, path, !file_node);
  return Status::Ok;
}

Status RamFileSystem::create_directory(StringView path) {
  kernel::ScopedRecursiveMutex lock(mutex_);
  Node* parent = nullptr;
  StringView leaf;
  const Status found = resolve_parent(path, &parent, &leaf);
  if (found != Status::Ok) return found;
  if (find_child(*parent, leaf) != StringView::npos) return Status::AlreadyExists;
  Node* created = nullptr;
  const Status added = add_child(*parent, leaf, NodeType::Directory, &created);
  if (added == Status::Ok) report(ChangeAction::Added, path, true);
  return added;
}

Status RamFileSystem::remove(StringView path) {
  kernel::ScopedRecursiveMutex lock(mutex_);
  Node* parent = nullptr;
  StringView leaf;
  const Status found = resolve_parent(path, &parent, &leaf);
  if (found != Status::Ok) return found;
  const uint64_t at = find_child(*parent, leaf);
  if (at == StringView::npos) return Status::NotFound;
  Node& node = *parent->children[at];
  // An open file keeps its data, not its names: one name of several (a hard link) can go while the file is open (open files hold the Content); the last one cannot.
  const bool busy = node.type == NodeType::File ? (node.content && node.content->open_count && node.content->links <= 1) : node.open_count != 0;
  if (busy) return Status::Busy;
  if (node.type == NodeType::Directory && node.children.count()) return Status::NotEmpty;
  // Only when this is the last name for the content (no other hard link, and nothing has it open, or this would have been Busy above) does removing it free the bytes.
  if (node.type == NodeType::File && node.content && node.content.use_count() == 1) used_ -= node.content->size;
  const bool directory = node.type == NodeType::Directory;
  parent->children.remove_at(at);
  touch_time(&parent->modified);
  report(ChangeAction::Removed, path, directory);
  return Status::Ok;
}

Status RamFileSystem::rename(StringView from, StringView to) {
  kernel::ScopedRecursiveMutex lock(mutex_);
  Node* from_parent = nullptr;
  Node* to_parent = nullptr;
  StringView from_leaf, to_leaf;
  Status found = resolve_parent(from, &from_parent, &from_leaf);
  if (found != Status::Ok) return found;
  found = resolve_parent(to, &to_parent, &to_leaf);
  if (found != Status::Ok) return found;
  const uint64_t at = find_child(*from_parent, from_leaf);
  if (at == StringView::npos) return Status::NotFound;
  Node* node = from_parent->children[at].get();
  if (find_child(*to_parent, to_leaf) != StringView::npos)
    return from_parent == to_parent && from_leaf.equals(to_leaf) ? Status::Ok : Status::AlreadyExists;
  for (const Node* up = to_parent; up; up = up->parent)
    if (up == node) [[unlikely]] return Status::InvalidArgument;  // into itself
  if (!to_parent->children.reserve(to_parent->children.count() + 1)) [[unlikely]] return Status::OutOfMemory;
  UniquePointer<Node> moved = util::move(from_parent->children[at]);
  from_parent->children.remove_at(at);
  node->name.assign(to_leaf);
  node->parent = to_parent;
  to_parent->children.push_back(util::move(moved));  // cannot fail: reserved above
  touch_time(&from_parent->modified);
  touch_time(&to_parent->modified);
  if (!watches_.empty()) {
    String old_name(allocator_), new_name(allocator_);
    if (!watch_path(from, &old_name) || !watch_path(to, &new_name)) [[unlikely]] return Status::Ok;      // (the rename stands; only its report is lost)
    watches_.notify_rename(old_name.view(), new_name.view(), node->type == NodeType::Directory);
  }
  return Status::Ok;
}

Status RamFileSystem::create_hard_link(StringView existing, StringView link) {
  kernel::ScopedRecursiveMutex lock(mutex_);
  Node* target = nullptr;
  Status found = resolve(existing, &target);
  if (found != Status::Ok) return found;
  if (target->type != NodeType::File) [[unlikely]] return Status::IsADirectory;      // only files can be hard-linked, as on a real file system
  Node* parent = nullptr;
  StringView leaf;
  found = resolve_parent(link, &parent, &leaf);
  if (found != Status::Ok) return found;
  if (find_child(*parent, leaf) != StringView::npos) return Status::AlreadyExists;
  Node* created = nullptr;
  found = add_child(*parent, leaf, NodeType::File, &created);
  if (found != Status::Ok) return found;
  created->content = target->content;      // the new name shares the same data, size, times and read-only flag
  ++created->content->links;
  report(ChangeAction::Added, link, false);
  return Status::Ok;
}

Status RamFileSystem::create_symbolic_link(StringView link, StringView target, bool target_is_directory) {
  kernel::ScopedRecursiveMutex lock(mutex_);
  Node* parent = nullptr;
  StringView leaf;
  const Status found = resolve_parent(link, &parent, &leaf);
  if (found != Status::Ok) return found;
  if (target.empty() || target.size() > 4096) [[unlikely]] return Status::InvalidPath;
  if (find_child(*parent, leaf) != StringView::npos) return Status::AlreadyExists;
  Node* created = nullptr;
  const Status added = add_child(*parent, leaf, NodeType::Symlink, &created);
  if (added != Status::Ok) [[unlikely]] return added;
  if (!created->target.assign(target)) [[unlikely]] { parent->children.remove_at(parent->children.count() - 1); return Status::OutOfMemory; }
  created->target_is_directory = target_is_directory;
  report(ChangeAction::Added, link, target_is_directory);
  return Status::Ok;
}

Status RamFileSystem::read_symbolic_link(StringView path, String* target, bool* target_is_directory) {
  kernel::ScopedRecursiveMutex lock(mutex_);
  Node* parent = nullptr;
  StringView leaf;
  const Status found = resolve_parent(path, &parent, &leaf);
  if (found != Status::Ok) return found;
  const uint64_t at = find_child(*parent, leaf);
  if (at == StringView::npos) return Status::NotFound;
  Node& node = *parent->children[at];
  if (node.type != NodeType::Symlink) [[unlikely]] return Status::InvalidArgument;
  if (!target->assign(node.target.view())) [[unlikely]] return Status::OutOfMemory;
  *target_is_directory = node.target_is_directory;
  return Status::Ok;
}

}  // namespace filesystem
