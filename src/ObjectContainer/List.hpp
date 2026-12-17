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

#pragma once
#include "ObjectContainer/ContainerSupport.hpp"
#include "ObjectContainer/IObjectContainer.hpp"
#include "Utility/ArrayView.hpp"

// A growable array: elements sit next to each other in one allocation, so
// indexing is O(1) and appending is amortized O(1). Growth doubles the
// capacity: the elements are moved into a new allocation and the old one is
// freed, so references and pointers into the list do not survive an insertion.
// T must be move-constructible and move-assignable. Every allocation goes
// through the IAllocator given.
template <class T>
class List final : public IObjectContainer<T> {
 public:
  explicit List(allocators::IAllocator& allocator) : allocator_(allocator) {}
  ~List() {
    clear();
    if (storage_.data()) {
      allocator_.deallocate(storage_.data());
    }
  }

  uint64_t count() const override { return size_; }
  uint64_t capacity() const { return storage_.size(); }

  // Destroys the elements; the memory is kept for reuse.
  void clear() override {
    // (elements with nothing to destroy are not walked: a list of bytes is cleared in one step)
    // (__is_trivially_destructible is GCC 16's and clang's built-in; older GCC answers the same through __has_trivial_destructor)
#if __has_builtin(__is_trivially_destructible)
    if constexpr (!__is_trivially_destructible(T)) {
#else
    if constexpr (!__has_trivial_destructor(T)) {
#endif
      for (uint64_t i = 0; i < size_; ++i) storage_[i].~T();
    }
    size_ = 0;
  }

  // Makes room for at least `capacity` elements. False if memory ran out.
  bool reserve(uint64_t capacity) {
    if (capacity <= storage_.size()) return true;
    T* fresh = container_support::allocate_array<T>(allocator_, capacity);
    if (!fresh) return false;
    
    // Move existing elements to new allocation (plain data in one copy)
    if constexpr (__is_trivially_copyable(T)) {
      if (size_) (void)ArrayView<T>(fresh, capacity).first(size_).copy_from(ArrayView<const T>(storage_).first(size_));
    } else {
      for (uint64_t i = 0; i < size_; ++i) {
        new (&fresh[i]) T(container_support::move(storage_[i]));
        storage_[i].~T();
      }
    }
    
    // Deallocate old memory, but only if it's not null
    if (storage_.data()) {
      allocator_.deallocate(storage_.data());
    }
    storage_ = ArrayView<T>(fresh, capacity);
    return true;
  }

  bool push_back(const T& value) { return insert(size_, value); }
  bool push_back(T&& value) { return insert(size_, container_support::move(value)); }
  // Appends copies of `values`, growing at most once. False (nothing appended) if memory ran out, or if `values` lies in this list's own storage (growing
  // would free it).
  bool append(ArrayView<const T> values) {
    if (values.empty()) return true;
    const T* own = storage_.data();
    if (own && values.data() + values.size() > own && values.data() < own + storage_.size()) return false;
    if (values.size() > UINT64_MAX / 2 - size_) [[unlikely]] return false;
    const uint64_t need = size_ + values.size();
    if (need > storage_.size() && !reserve(need > storage_.size() * 2 ? need : storage_.size() * 2)) [[unlikely]] return false;
    if constexpr (__is_trivially_copyable(T)) {
      (void)storage_.subview(size_, values.size()).copy_from(values);   // (one copy: room was made above)
      size_ += values.size();
    } else {
      for (const T& v : values) {
        new (&storage_[size_]) T(v);
        ++size_;
      }
    }
    return true;
  }

  // Makes the list `count` elements long: new elements are value-initialized (zero for plain data), elements past `count` are destroyed.
  // False (the list unchanged) if memory ran out.
  [[nodiscard]] bool resize(uint64_t count) {
    if (count > size_) {
      if (count > storage_.size() && !reserve(count)) [[unlikely]] return false;
      if constexpr (__is_trivially_copyable(T)) {
        storage_.subview(size_, count - size_).fill(T());
        size_ = count;
      } else {
        for (; size_ < count; ++size_) new (&storage_[size_]) T();
      }
      return true;
    }
    if constexpr (!__is_trivially_copyable(T)) {
      for (uint64_t i = count; i < size_; ++i) storage_[i].~T();
    }
    size_ = count;
    return true;
  }

  // Appends a default-constructed element, built where it stays, and returns it (valid until the list grows or shrinks). nullptr if memory ran out.
  T* emplace_back() {
    const uint64_t grown = storage_.size() <= UINT64_MAX / 2 ? storage_.size() * 2 : UINT64_MAX;
    if (size_ == storage_.size() && !reserve(storage_.size() ? grown : 8)) [[unlikely]] return nullptr;
    T* made = new (&storage_[size_]) T();
    ++size_;
    return made;
  }

  // Inserts before `index` (index == count() appends), shifting later elements up.
  bool insert(uint64_t index, const T& value) { return emplace_at(index, value); }
  bool insert(uint64_t index, T&& value) { return emplace_at(index, container_support::move(value)); }

  // Removes the element at `index`, shifting later elements down.
  bool remove_at(uint64_t index) {
    if (index >= size_) [[unlikely]] return false;
    
    // Move elements to fill the gap
    for (uint64_t i = index; i + 1 < size_; ++i) {
      storage_[i] = container_support::move(storage_[i + 1]);
    }
    
    // Destroy the last element 
    storage_[size_ - 1].~T();
    --size_;
    return true;
  }

  // Gives back the room there is for more elements (for a list that will not grow again). If memory for the smaller copy runs out, the list stays as it is.
  void shrink_to_fit() {
    if (size_ == storage_.size()) return;
    List fitting(allocator_);
    if (size_ > 0 && !fitting.reserve(size_)) [[unlikely]] return;
    if constexpr (__is_trivially_copyable(T)) {
      if (size_) (void)fitting.storage_.first(size_).copy_from(ArrayView<const T>(storage_).first(size_));
    } else {
      for (uint64_t i = 0; i < size_; ++i) new (&fitting.storage_[i]) T(container_support::move(storage_[i]));
    }
    fitting.size_ = size_;
    (void)swap(fitting);   // (the same allocator; what is destroyed with `fitting` are the elements moved from)
  }

  // Exchanges the elements of two lists without touching any of them. Only between lists of the same allocator: else false, and nothing changes.
  [[nodiscard]] bool swap(List& other) {
    if (&allocator_ != &other.allocator_) [[unlikely]] return false;
    const ArrayView<T> storage = storage_;
    const uint64_t size = size_;
    storage_ = other.storage_, size_ = other.size_;
    other.storage_ = storage, other.size_ = size;
    return true;
  }

  // Bounds-checked access; nullptr when out of range.
  T* get(uint64_t index) { return index < size_ ? &storage_[index] : nullptr; }
  const T* get(uint64_t index) const { return index < size_ ? &storage_[index] : nullptr; }
  
  // Checked access: an index at or above count() stops the OS (bounds_violation)
  // rather than touch memory that holds no element. Use get() if it may be out of range.
  T& operator[](uint64_t index) {
    if (index >= size_) [[unlikely]] bounds_violation("List::operator[]", index, size_);
    return storage_[index];
  }
  const T& operator[](uint64_t index) const {
    if (index >= size_) [[unlikely]] bounds_violation("List::operator[]", index, size_);
    return storage_[index];
  }
  
  // The elements as a view (valid until the list grows or shrinks).
  ArrayView<T> view() { return storage_.first(size_); }
  ArrayView<const T> view() const { return ArrayView<const T>(storage_).first(size_); }

  // Range-for over a List itself: the iterator of IObjectContainer makes two virtual calls an element, which is what a loop over a list in a draw or a
  // command stream then mostly costs. This one is an index into the list, read through the checked view: an element appended during the loop is still
  // reached, and the loop ends where the list ends then, as with the cursor.
  template <class Elem>
  class IndexIterator {
   public:
    Elem& operator*() const { return list_->storage_[index_]; }
    Elem* operator->() const { return &list_->storage_[index_]; }
    IndexIterator& operator++() {
      ++index_;
      return *this;
    }
    bool operator==(const IndexIterator& other) const { return (at_end() && other.at_end()) || (list_ == other.list_ && index_ == other.index_); }
    bool operator!=(const IndexIterator& other) const { return !(*this == other); }

   private:
    friend class List;
    IndexIterator(const List* list, uint64_t index) : list_(list), index_(index) {}
    bool at_end() const { return index_ >= list_->size_; }

    const List* list_;
    uint64_t index_;
  };
  using Iterator = IndexIterator<T>;
  using ConstIterator = IndexIterator<const T>;
  Iterator begin() { return Iterator(this, 0); }
  Iterator end() { return Iterator(this, UINT64_MAX); }
  ConstIterator begin() const { return ConstIterator(this, 0); }
  ConstIterator end() const { return ConstIterator(this, UINT64_MAX); }

  // --- IObjectContainer iteration: the cursor's `index` is the element's index.
  bool first(ObjectCursor* cursor) const override {
    if (size_ == 0) return false;
    cursor->index = 0;
    return true;
  }
  bool next(ObjectCursor* cursor) const override {
    if (cursor->index + 1 >= size_) return false;
    ++cursor->index;
    return true;
  }
  T* element(const ObjectCursor& cursor) const override { return &storage_[cursor.index]; }

 private:
  template <class U>
  bool emplace_at(uint64_t index, U&& value) {
    if (index > size_) [[unlikely]] return false;
    
    // Check for potential double allocation when growing; cap the doubled capacity so the
    // arithmetic cannot wrap (a wrapped capacity would make reserve() a silent no-op and the
    // placement-new land one slot past the allocation). Matches ByteBuffer/String.
    const uint64_t grown = storage_.size() <= UINT64_MAX / 2 ? storage_.size() * 2 : UINT64_MAX;
    if (size_ == storage_.size() && !reserve(storage_.size() ? grown : 8)) [[unlikely]]
      return false;
      
    // Open a gap: the last element moves into raw memory, the rest assign upward.
    if (index < size_) {
      new (&storage_[size_]) T(container_support::move(storage_[size_ - 1]));
      for (uint64_t i = size_ - 1; i > index; --i) 
        storage_[i] = container_support::move(storage_[i - 1]);
      storage_[index] = static_cast<U&&>(value);
    } else {
      new (&storage_[index]) T(static_cast<U&&>(value));
    }
    ++size_;
    return true;
  }

  allocators::IAllocator& allocator_;
  ArrayView<T> storage_;  // the allocation (the first size_ elements are alive); every index is checked against it
  uint64_t size_ = 0;
};
