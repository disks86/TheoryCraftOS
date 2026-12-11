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
#include "SmartCard/SmartCardManager.hpp"
#include "Kernel/Delay.hpp"
#include "Utility/Move.hpp"
#include "Utility/Utf16.hpp"

namespace smartcard {

// Card state fields of a reader (present ... transmits) are written with both the reader's I/O lock and the manager's lock held, so either
// lock is enough to read them. The table fields (exclusive, transaction, users) are the manager lock's.
struct SmartCardManager::Reader {
  explicit Reader(allocators::IAllocator& a) : name(a) {}
  ISmartCardReader* device = nullptr;
  String name;
  kernel::Mutex io;
  bool gone = false;
  bool present = false, powered = false, mute = false;
  uint32_t device_events = 0;    // the device's count when last looked at
  uint32_t events = 0;           // insertions and removals (the upper word of the event state)
  Atr atr;
  uint32_t protocol = 0;         // the protocol set (0: the card is in its negotiable mode)
  uint32_t card_generation = 1;  // goes up with every reset, power-down, removal and insertion
  uint32_t removed_at = 0;       // the generation the last removal started
  uint32_t exclusive = 0;        // the handle that holds the card alone
  uint32_t transaction = 0;      // the handle with a transaction
  uint32_t transaction_depth = 0;
  uint32_t users = 0;            // handles connected
  uint32_t transmits = 0;
};

struct SmartCardManager::Context {
  uint32_t id = 0, scope = 0;
  uint32_t cancels = 0;
};

struct SmartCardManager::Handle {
  uint32_t id = 0, context = 0;
  SharedPointer<Reader> reader;
  uint32_t share = 0, protocol = 0;
  uint32_t generation = 0;
};

struct SmartCardManager::Group {
  explicit Group(allocators::IAllocator& a) : name(a), readers(a) {}
  String name;
  List<String> readers;
};

struct SmartCardManager::CardType {
  explicit CardType(allocators::IAllocator& a) : name(a), crypto_provider(a), key_storage_provider(a), card_module(a) {}
  String name;
  uint8_t provider[16] = {};
  uint8_t atr[kMaxAtr] = {}, mask[kMaxAtr] = {};
  uint32_t atr_length = 0;
  String crypto_provider, key_storage_provider, card_module;
};

struct SmartCardManager::CacheItem {
  CacheItem(allocators::IAllocator& a) : name(a), data(a) {}
  uint8_t card[16] = {};
  uint32_t freshness = 0;
  String name;
  ByteBuffer data;
};

struct SmartCardManager::Alias {
  explicit Alias(allocators::IAllocator& a) : name(a), device(a) {}
  String name, device;
};

namespace {
constexpr uint32_t kProviderPrimary = 1, kProviderCsp = 2, kProviderKsp = 3, kProviderCardModule = 0x80000001;

bool name_ok(StringView name) { return !name.empty() && name.size() < 256; }

bool atr_matches(ConstByteView card, const uint8_t* atr, const uint8_t* mask, uint32_t length) {
  if (card.size() != length) return false;
  uint8_t difference = 0;
  for (uint32_t i = 0; i < length; ++i) difference |= static_cast<uint8_t>((card[i] ^ atr[i]) & mask[i]);
  return difference == 0;
}

bool put32(ByteBuffer* out, uint32_t value) { return out->put32(value); }
bool put_text(ByteBuffer* out, StringView text, bool wide) {
  if (wide) return util::append_utf16le(out, text) && out->put16(0);
  return out->append(ConstByteView(reinterpret_cast<const uint8_t*>(text.data()), text.size())) && out->put8(0);
}
}  // namespace

SmartCardManager::SmartCardManager(allocators::IAllocator& allocator)
    : allocator_(allocator), readers_(allocator), contexts_(allocator), handles_(allocator), groups_(allocator), card_types_(allocator),
      cache_(allocator), aliases_(allocator) {}

SmartCardManager::~SmartCardManager() = default;

void SmartCardManager::changed() {
  __atomic_add_fetch(&generation_, 1, __ATOMIC_ACQ_REL);
  condition_.notify_all();
}

uint32_t SmartCardManager::next_id(uint32_t* counter) {
  // Ids are never 0 and not reused while in use; they fit 32 bits (a 32-bit program's SCARDCONTEXT and SCARDHANDLE are that wide).
  for (;;) {
    *counter += 1;
    if (*counter == 0) continue;
    if (find_context(*counter) || find_handle(*counter)) continue;
    return *counter;
  }
}

SmartCardManager::Context* SmartCardManager::find_context(uint32_t id) {
  for (UniquePointer<Context>& c : contexts_)
    if (c->id == id) return c.get();
  return nullptr;
}
const SmartCardManager::Context* SmartCardManager::find_context(uint32_t id) const {
  for (const UniquePointer<Context>& c : contexts_)
    if (c->id == id) return c.get();
  return nullptr;
}
SmartCardManager::Handle* SmartCardManager::find_handle(uint32_t id) {
  for (UniquePointer<Handle>& h : handles_)
    if (h->id == id) return h.get();
  return nullptr;
}
const SmartCardManager::Handle* SmartCardManager::find_handle(uint32_t id) const {
  for (const UniquePointer<Handle>& h : handles_)
    if (h->id == id) return h.get();
  return nullptr;
}

SharedPointer<SmartCardManager::Reader> SmartCardManager::find_reader(StringView name) {
  for (const UniquePointer<Alias>& a : aliases_)
    if (a->name.view().equals_ignore_case(name)) name = a->device.view();
  for (SharedPointer<Reader>& r : readers_)
    if (r->name.view().equals_ignore_case(name)) return r;
  return SharedPointer<Reader>();
}

// --- readers -----------------------------------------------------------------------------------------------------------------------------

bool SmartCardManager::add_reader(ISmartCardReader* device) {
  SharedPointer<Reader> reader = SharedPointer<Reader>::make(allocator_, allocator_);
  if (!reader) [[unlikely]] return false;
  reader->device = device;
  kernel::ScopedMutex lock(mutex_);
  if (readers_.count() >= kMaxReaders) [[unlikely]] return false;
  // "<name> <n>": the lowest n no reader of that name has.
  for (uint32_t n = 0; n < kMaxReaders; ++n) {
    reader->name.clear();
    if (!reader->name.assign(device->name()) || !reader->name.push_back(' ') || !reader->name.append_uint(n)) [[unlikely]] return false;
    bool taken = false;
    for (SharedPointer<Reader>& r : readers_) taken |= r->name.view().equals(reader->name.view());
    if (!taken) break;
  }
  if (!readers_.push_back(reader)) [[unlikely]] return false;
  ++reader_events_;
  changed();
  return true;
}

void SmartCardManager::remove_reader(ISmartCardReader* device) {
  SharedPointer<Reader> reader;
  {
    kernel::ScopedMutex lock(mutex_);
    for (uint64_t i = 0; i < readers_.count(); ++i) {
      if (readers_[i]->device != device) continue;
      reader = readers_[i];
      (void)readers_.remove_at(i);
      break;
    }
    if (!reader) return;
  }
  // (no more I/O will start on it: wait for the one that may be running)
  kernel::ScopedMutex io(reader->io);
  kernel::ScopedMutex lock(mutex_);
  reader->gone = true;
  reader->device = nullptr;
  reader->present = reader->powered = false;
  ++reader_events_;
  changed();
}

uint32_t SmartCardManager::reader_count() const {
  kernel::ScopedMutex lock(mutex_);
  return static_cast<uint32_t>(readers_.count());
}

void SmartCardManager::shut_down() {
  kernel::ScopedMutex lock(mutex_);
  shut_down_ = true;
  changed();
}

uint32_t SmartCardManager::activate(Reader& reader, bool warm) {
  // (the reader's I/O lock is held)
  Atr atr;
  const uint32_t status = reader.device->power_on(warm, &atr);
  kernel::ScopedMutex lock(mutex_);
  reader.protocol = 0;
  if (status == scard::kSuccess) {
    reader.atr = atr;
    reader.powered = true;
    reader.mute = false;
  } else {
    reader.powered = false;
    reader.mute = status == scard::kUnresponsiveCard;
    if (status == scard::kNoSmartcard) reader.present = false;
  }
  if (warm) ++reader.card_generation;
  changed();
  return status;
}

bool SmartCardManager::poll() {
  List<SharedPointer<Reader>> readers(allocator_);
  {
    kernel::ScopedMutex lock(mutex_);
    if (!readers.append(readers_.view())) [[unlikely]] return false;
  }
  bool any = false;
  for (SharedPointer<Reader>& reader : readers) {
    // A reader busy with a command has its card: look again next time.
    if (!reader->io.try_lock()) continue;
    if (reader->gone || !reader->device) {
      reader->io.unlock();
      continue;
    }
    const bool present = reader->device->card_present();
    const uint32_t events = reader->device->card_events();
    bool insert = false;
    {
      kernel::ScopedMutex lock(mutex_);
      if (events != reader->device_events || present != reader->present) {
        // The card went (or went and came back): every handle to it learns that it was removed.
        const uint32_t delta = events - reader->device_events;
        reader->events += delta ? delta : 1;
        reader->device_events = events;
        reader->present = present;
        reader->powered = reader->mute = false;
        reader->protocol = 0;
        reader->atr = Atr();
        ++reader->card_generation;
        reader->removed_at = reader->card_generation;
        reader->transaction = 0, reader->transaction_depth = 0;
        insert = present;
        any = true;
        changed();
      }
    }
    // A new card is activated at once, for its ATR.
    if (insert) (void)activate(*reader, false);
    reader->io.unlock();
  }
  return any;
}

// --- contexts ----------------------------------------------------------------------------------------------------------------------------

uint32_t SmartCardManager::establish_context(uint32_t scope, uint32_t* context) {
  *context = 0;
  if (scope != kScopeUser && scope != kScopeTerminal && scope != kScopeSystem) [[unlikely]] return scard::kInvalidValue;
  UniquePointer<Context> c = UniquePointer<Context>::make(allocator_);
  if (!c) [[unlikely]] return scard::kNoMemory;
  kernel::ScopedMutex lock(mutex_);
  if (shut_down_) [[unlikely]] return scard::kNoService;
  if (contexts_.count() >= kMaxContexts) [[unlikely]] return scard::kNoMemory;
  c->id = next_id(&next_context_);
  c->scope = scope;
  const uint32_t id = c->id;
  if (!contexts_.push_back(util::move(c))) [[unlikely]] return scard::kNoMemory;
  *context = id;
  return scard::kSuccess;
}

uint32_t SmartCardManager::release_context(uint32_t context) {
  List<uint32_t> cards(allocator_);
  {
    kernel::ScopedMutex lock(mutex_);
    Context* c = find_context(context);
    if (!c) [[unlikely]] return scard::kInvalidHandle;
    for (UniquePointer<Handle>& h : handles_)
      if (h->context == context && !cards.push_back(h->id)) [[unlikely]] return scard::kNoMemory;
  }
  // Its cards are let go as they are (SCARD_LEAVE_CARD), then the waits on it end.
  for (uint32_t card : cards) (void)disconnect(card, kLeaveCard);
  kernel::ScopedMutex lock(mutex_);
  for (uint64_t i = 0; i < contexts_.count(); ++i) {
    if (contexts_[i]->id != context) continue;
    (void)contexts_.remove_at(i);
    break;
  }
  changed();
  return scard::kSuccess;
}

uint32_t SmartCardManager::is_valid_context(uint32_t context) {
  kernel::ScopedMutex lock(mutex_);
  return find_context(context) ? scard::kSuccess : scard::kInvalidHandle;
}

uint32_t SmartCardManager::cancel(uint32_t context) {
  kernel::ScopedMutex lock(mutex_);
  Context* c = find_context(context);
  if (!c) [[unlikely]] return scard::kInvalidHandle;
  ++c->cancels;
  changed();
  return scard::kSuccess;
}

uint32_t SmartCardManager::cancel_count(uint32_t context) const {
  kernel::ScopedMutex lock(mutex_);
  const Context* c = find_context(context);
  return c ? c->cancels : 0;
}

uint32_t SmartCardManager::context_of(uint32_t card) const {
  kernel::ScopedMutex lock(mutex_);
  const Handle* h = find_handle(card);
  return h ? h->context : 0;
}

// --- groups and names --------------------------------------------------------------------------------------------------------------------

bool SmartCardManager::in_group(const Reader& reader, StringView group) const {
  if (group.equals_ignore_case(StringView(kAllReaders)) || group.equals_ignore_case(StringView(kDefaultReaders)) ||
      group.equals_ignore_case(StringView(kLocalReaders)) || group.equals_ignore_case(StringView(kSystemReaders)))
    return true;
  for (const UniquePointer<Group>& g : groups_) {
    if (!g->name.view().equals_ignore_case(group)) continue;
    for (const String& r : g->readers) {
      if (r.view().equals_ignore_case(reader.name.view())) return true;
      for (const UniquePointer<Alias>& a : aliases_)
        if (a->name.view().equals_ignore_case(r.view()) && a->device.view().equals_ignore_case(reader.name.view())) return true;
    }
  }
  return false;
}

uint32_t SmartCardManager::list_reader_groups(uint32_t context, List<String>* out) {
  kernel::ScopedMutex lock(mutex_);
  if (context && !find_context(context)) [[unlikely]] return scard::kInvalidHandle;
  out->clear();
  auto add = [&](StringView name) {
    String s(allocator_);
    return s.assign(name) && out->push_back(util::move(s));
  };
  bool ok = add(StringView(kDefaultReaders)) && add(StringView(kAllReaders));
  for (UniquePointer<Group>& g : groups_) ok = ok && add(g->name.view());
  return ok ? scard::kSuccess : scard::kNoMemory;
}

uint32_t SmartCardManager::list_readers(uint32_t context, ArrayView<const StringView> groups, List<String>* out) {
  kernel::ScopedMutex lock(mutex_);
  if (context && !find_context(context)) [[unlikely]] return scard::kInvalidHandle;
  if (shut_down_) [[unlikely]] return scard::kNoService;
  out->clear();
  for (SharedPointer<Reader>& r : readers_) {
    bool wanted = groups.empty();
    for (StringView g : groups) wanted |= in_group(*r, g);
    if (!wanted) continue;
    String s(allocator_);
    if (!s.assign(r->name.view()) || !out->push_back(util::move(s))) [[unlikely]] return scard::kNoMemory;
    // (the other names a program gave it)
    for (UniquePointer<Alias>& a : aliases_) {
      if (!a->device.view().equals_ignore_case(r->name.view())) continue;
      String t(allocator_);
      if (!t.assign(a->name.view()) || !out->push_back(util::move(t))) [[unlikely]] return scard::kNoMemory;
    }
  }
  return out->count() ? scard::kSuccess : scard::kNoReadersAvailable;
}

uint32_t SmartCardManager::introduce_reader_group(uint32_t context, StringView group) {
  if (!name_ok(group)) [[unlikely]] return scard::kInvalidValue;
  kernel::ScopedMutex lock(mutex_);
  if (context && !find_context(context)) [[unlikely]] return scard::kInvalidHandle;
  for (UniquePointer<Group>& g : groups_)
    if (g->name.view().equals_ignore_case(group)) return scard::kSuccess;
  if (groups_.count() >= kMaxGroups) [[unlikely]] return scard::kNoMemory;
  UniquePointer<Group> g = UniquePointer<Group>::make(allocator_, allocator_);
  if (!g || !g->name.assign(group) || !groups_.push_back(util::move(g))) [[unlikely]] return scard::kNoMemory;
  return scard::kSuccess;
}

uint32_t SmartCardManager::forget_reader_group(uint32_t context, StringView group) {
  kernel::ScopedMutex lock(mutex_);
  if (context && !find_context(context)) [[unlikely]] return scard::kInvalidHandle;
  for (uint64_t i = 0; i < groups_.count(); ++i) {
    if (!groups_[i]->name.view().equals_ignore_case(group)) continue;
    (void)groups_.remove_at(i);
    return scard::kSuccess;
  }
  return scard::kInvalidValue;
}

uint32_t SmartCardManager::introduce_reader(uint32_t context, StringView name, StringView device) {
  if (!name_ok(name) || !name_ok(device)) [[unlikely]] return scard::kInvalidValue;
  kernel::ScopedMutex lock(mutex_);
  if (context && !find_context(context)) [[unlikely]] return scard::kInvalidHandle;
  for (SharedPointer<Reader>& r : readers_)
    if (r->name.view().equals_ignore_case(name)) return scard::kDuplicateReader;
  for (UniquePointer<Alias>& a : aliases_)
    if (a->name.view().equals_ignore_case(name)) return scard::kDuplicateReader;
  UniquePointer<Alias> a = UniquePointer<Alias>::make(allocator_, allocator_);
  if (!a || !a->name.assign(name) || !a->device.assign(device) || !aliases_.push_back(util::move(a))) [[unlikely]] return scard::kNoMemory;
  changed();
  return scard::kSuccess;
}

uint32_t SmartCardManager::forget_reader(uint32_t context, StringView name) {
  kernel::ScopedMutex lock(mutex_);
  if (context && !find_context(context)) [[unlikely]] return scard::kInvalidHandle;
  bool found = false;
  for (uint64_t i = 0; i < aliases_.count();) {
    if (aliases_[i]->name.view().equals_ignore_case(name)) {
      (void)aliases_.remove_at(i);
      found = true;
    } else {
      ++i;
    }
  }
  for (UniquePointer<Group>& g : groups_)
    for (uint64_t i = 0; i < g->readers.count();) {
      if (g->readers[i].view().equals_ignore_case(name)) {
        (void)g->readers.remove_at(i);
        found = true;
      } else {
        ++i;
      }
    }
  // (a reader that is attached cannot be forgotten: it comes back with the device)
  for (SharedPointer<Reader>& r : readers_) found |= r->name.view().equals_ignore_case(name);
  if (found) changed();
  return found ? scard::kSuccess : scard::kUnknownReader;
}

uint32_t SmartCardManager::add_reader_to_group(uint32_t context, StringView reader, StringView group) {
  if (!name_ok(reader) || !name_ok(group)) [[unlikely]] return scard::kInvalidValue;
  if (introduce_reader_group(context, group) != scard::kSuccess) [[unlikely]] return scard::kNoMemory;
  kernel::ScopedMutex lock(mutex_);
  for (UniquePointer<Group>& g : groups_) {
    if (!g->name.view().equals_ignore_case(group)) continue;
    for (String& r : g->readers)
      if (r.view().equals_ignore_case(reader)) return scard::kSuccess;
    String s(allocator_);
    if (!s.assign(reader) || !g->readers.push_back(util::move(s))) [[unlikely]] return scard::kNoMemory;
    return scard::kSuccess;
  }
  return scard::kInvalidValue;
}

uint32_t SmartCardManager::remove_reader_from_group(uint32_t context, StringView reader, StringView group) {
  kernel::ScopedMutex lock(mutex_);
  if (context && !find_context(context)) [[unlikely]] return scard::kInvalidHandle;
  for (UniquePointer<Group>& g : groups_) {
    if (!g->name.view().equals_ignore_case(group)) continue;
    for (uint64_t i = 0; i < g->readers.count(); ++i) {
      if (!g->readers[i].view().equals_ignore_case(reader)) continue;
      (void)g->readers.remove_at(i);
      return scard::kSuccess;
    }
  }
  return scard::kInvalidValue;
}

uint32_t SmartCardManager::get_device_type_id(uint32_t context, StringView name, uint32_t* type) {
  *type = 0;
  kernel::ScopedMutex lock(mutex_);
  if (!find_context(context)) [[unlikely]] return scard::kInvalidHandle;
  SharedPointer<Reader> reader = find_reader(name);
  if (!reader) [[unlikely]] return scard::kUnknownReader;
  *type = reader->device->info().device_type;
  return scard::kSuccess;
}

// --- card types --------------------------------------------------------------------------------------------------------------------------

uint32_t SmartCardManager::introduce_card_type(uint32_t context, StringView name, const uint8_t provider[16], ConstByteView atr, ConstByteView mask) {
  if (!name_ok(name) || atr.empty() || atr.size() > kMaxAtr || (!mask.empty() && mask.size() != atr.size())) [[unlikely]] return scard::kInvalidParameter;
  kernel::ScopedMutex lock(mutex_);
  if (context && !find_context(context)) [[unlikely]] return scard::kInvalidHandle;
  for (UniquePointer<CardType>& t : card_types_)
    if (t->name.view().equals_ignore_case(name)) return scard::kSuccess;   // (introduced already: Windows keeps the first)
  if (card_types_.count() >= kMaxCardTypes) [[unlikely]] return scard::kNoMemory;
  UniquePointer<CardType> t = UniquePointer<CardType>::make(allocator_, allocator_);
  if (!t || !t->name.assign(name)) [[unlikely]] return scard::kNoMemory;
  for (uint32_t i = 0; i < 16; ++i) t->provider[i] = provider ? provider[i] : 0;
  for (uint64_t i = 0; i < atr.size(); ++i) t->atr[i] = atr[i], t->mask[i] = mask.empty() ? 0xFF : mask[i];
  t->atr_length = static_cast<uint32_t>(atr.size());
  if (!card_types_.push_back(util::move(t))) [[unlikely]] return scard::kNoMemory;
  return scard::kSuccess;
}

uint32_t SmartCardManager::forget_card_type(uint32_t context, StringView name) {
  kernel::ScopedMutex lock(mutex_);
  if (context && !find_context(context)) [[unlikely]] return scard::kInvalidHandle;
  for (uint64_t i = 0; i < card_types_.count(); ++i) {
    if (!card_types_[i]->name.view().equals_ignore_case(name)) continue;
    (void)card_types_.remove_at(i);
    return scard::kSuccess;
  }
  return scard::kUnknownCard;
}

uint32_t SmartCardManager::list_cards(uint32_t context, ConstByteView atr, List<String>* out) {
  kernel::ScopedMutex lock(mutex_);
  if (context && !find_context(context)) [[unlikely]] return scard::kInvalidHandle;
  out->clear();
  for (UniquePointer<CardType>& t : card_types_) {
    if (!atr.empty() && !atr_matches(atr, t->atr, t->mask, t->atr_length)) continue;
    String s(allocator_);
    if (!s.assign(t->name.view()) || !out->push_back(util::move(s))) [[unlikely]] return scard::kNoMemory;
  }
  return scard::kSuccess;
}

uint32_t SmartCardManager::get_provider_id(uint32_t context, StringView card, uint8_t provider[16]) {
  kernel::ScopedMutex lock(mutex_);
  if (context && !find_context(context)) [[unlikely]] return scard::kInvalidHandle;
  for (UniquePointer<CardType>& t : card_types_) {
    if (!t->name.view().equals_ignore_case(card)) continue;
    for (uint32_t i = 0; i < 16; ++i) provider[i] = t->provider[i];
    return scard::kSuccess;
  }
  return scard::kUnknownCard;
}

uint32_t SmartCardManager::set_card_type_provider_name(uint32_t context, StringView card, uint32_t provider_id, StringView provider) {
  kernel::ScopedMutex lock(mutex_);
  if (context && !find_context(context)) [[unlikely]] return scard::kInvalidHandle;
  for (UniquePointer<CardType>& t : card_types_) {
    if (!t->name.view().equals_ignore_case(card)) continue;
    String* target = provider_id == kProviderCsp ? &t->crypto_provider : provider_id == kProviderKsp ? &t->key_storage_provider
                     : provider_id == kProviderCardModule ? &t->card_module : nullptr;
    if (!target) [[unlikely]] return scard::kInvalidParameter;   // (the primary provider is a GUID: SCardIntroduceCardType sets it)
    return target->assign(provider) ? scard::kSuccess : scard::kNoMemory;
  }
  return scard::kUnknownCard;
}

uint32_t SmartCardManager::get_card_type_provider_name(uint32_t context, StringView card, uint32_t provider_id, String* out) {
  kernel::ScopedMutex lock(mutex_);
  if (context && !find_context(context)) [[unlikely]] return scard::kInvalidHandle;
  for (UniquePointer<CardType>& t : card_types_) {
    if (!t->name.view().equals_ignore_case(card)) continue;
    if (provider_id == kProviderPrimary) [[unlikely]] return scard::kInvalidParameter;
    const String* source = provider_id == kProviderCsp ? &t->crypto_provider : provider_id == kProviderKsp ? &t->key_storage_provider
                           : provider_id == kProviderCardModule ? &t->card_module : nullptr;
    if (!source) [[unlikely]] return scard::kInvalidParameter;
    if (source->empty()) return scard::kUnknownCard;
    return out->assign(source->view()) ? scard::kSuccess : scard::kNoMemory;
  }
  return scard::kUnknownCard;
}

// --- states ------------------------------------------------------------------------------------------------------------------------------

uint32_t SmartCardManager::reader_state_bits(const Reader& reader) const {
  if (reader.gone) return kStateUnavailable;
  if (!reader.present) return kStateEmpty;
  uint32_t bits = kStatePresent;
  if (reader.mute) bits |= kStateMute;
  else if (!reader.powered) bits |= kStateUnpowered;
  if (reader.exclusive) bits |= kStateExclusive;
  else if (reader.users) bits |= kStateInUse;
  return bits;
}

bool SmartCardManager::fill_state(ReaderStateQuery& q) {
  // (the manager lock is held) Whether this entry differs from what the caller knows.
  const uint32_t current = q.current_state;
  constexpr uint32_t kCompared = kStateUnknownBit | kStateUnavailable | kStateEmpty | kStatePresent | kStateExclusive | kStateInUse | kStateMute |
                                 kStateUnpowered;
  if (current & kStateIgnore) {
    q.event_state = current & ~kStateChanged;
    return false;
  }
  if (q.reader.equals_ignore_case(StringView(kPnpNotification))) {
    // The upper word counts the readers attached; it changes as they come and go.
    const uint32_t count = static_cast<uint32_t>(readers_.count()) & 0xFFFF;
    q.event_state = count << 16;
    q.atr_length = 0;
    const bool differs = (current >> 16) != count;
    if (differs) q.event_state |= kStateChanged;
    return differs;
  }
  SharedPointer<Reader> reader = find_reader(q.reader);
  if (!reader) {
    q.event_state = kStateUnknownBit | kStateChanged | kStateIgnore;
    q.atr_length = 0;
    return (current & kStateUnknownBit) == 0;
  }
  const uint32_t bits = reader_state_bits(*reader);
  q.event_state = bits | ((reader->events & 0xFFFF) << 16);
  q.atr_length = 0;
  if (reader->present && (reader->powered || reader->atr.length)) {
    for (uint32_t i = 0; i < reader->atr.length; ++i) q.atr[i] = reader->atr.bytes[i];
    q.atr_length = reader->atr.length;
  }
  bool differs = current == kStateUnaware || (current & kCompared) != (bits & kCompared);
  // (the event count is compared only when the caller gave one back)
  if ((current >> 16) != 0 && (current >> 16) != (reader->events & 0xFFFF)) differs = true;
  // An ATR match the caller asked about (SCardLocateCards) stays marked.
  q.event_state |= current & kStateAtrMatch;
  if (differs) q.event_state |= kStateChanged;
  return differs;
}

uint32_t SmartCardManager::check_status_change(uint32_t context, ArrayView<ReaderStateQuery> states) {
  kernel::ScopedMutex lock(mutex_);
  if (shut_down_) [[unlikely]] return scard::kSystemCancelled;
  if (!find_context(context)) [[unlikely]] return scard::kInvalidHandle;
  bool any = false;
  for (ReaderStateQuery& q : states) any |= fill_state(q);
  return any ? scard::kSuccess : scard::kTimeout;
}

uint32_t SmartCardManager::get_status_change(uint32_t context, uint32_t timeout_ms, ArrayView<ReaderStateQuery> states) {
  const uint64_t start = hardware::uptime_us();
  kernel::ScopedMutex lock(mutex_);
  Context* c = find_context(context);
  if (!c) [[unlikely]] return scard::kInvalidHandle;
  const uint32_t cancels = c->cancels;
  for (;;) {
    if (shut_down_) [[unlikely]] return scard::kSystemCancelled;
    c = find_context(context);
    if (!c || c->cancels != cancels) return scard::kCancelled;   // (SCardCancel, or the context was released)
    bool any = false;
    for (ReaderStateQuery& q : states) any |= fill_state(q);
    if (any) return scard::kSuccess;
    uint64_t wait_us = 0;
    if (timeout_ms != kInfinite) {
      const uint64_t elapsed = hardware::uptime_us() - start;
      const uint64_t limit = uint64_t{timeout_ms} * 1000;
      if (elapsed >= limit) return scard::kTimeout;
      wait_us = limit - elapsed;
    }
    (void)condition_.wait(mutex_, wait_us);
  }
}

uint32_t SmartCardManager::locate_cards(uint32_t context, ArrayView<const StringView> cards, ArrayView<ReaderStateQuery> states) {
  kernel::ScopedMutex lock(mutex_);
  if (!find_context(context)) [[unlikely]] return scard::kInvalidHandle;
  for (StringView name : cards) {
    bool known = false;
    for (UniquePointer<CardType>& t : card_types_) known |= t->name.view().equals_ignore_case(name);
    if (!known) [[unlikely]] return scard::kUnknownCard;
  }
  for (ReaderStateQuery& q : states) {
    (void)fill_state(q);
    q.event_state &= ~kStateAtrMatch;
    if (q.atr_length == 0) continue;
    for (StringView name : cards)
      for (UniquePointer<CardType>& t : card_types_)
        if (t->name.view().equals_ignore_case(name) && atr_matches(ConstByteView(q.atr, q.atr_length), t->atr, t->mask, t->atr_length))
          q.event_state |= kStateAtrMatch;
    if ((q.event_state & kStateAtrMatch) != (q.current_state & kStateAtrMatch)) q.event_state |= kStateChanged;
  }
  return scard::kSuccess;
}

uint32_t SmartCardManager::locate_cards_by_atr(uint32_t context, ArrayView<const AtrMask> masks, ArrayView<ReaderStateQuery> states) {
  kernel::ScopedMutex lock(mutex_);
  if (!find_context(context)) [[unlikely]] return scard::kInvalidHandle;
  for (const AtrMask& m : masks)
    if (m.length > kReaderStateAtrBytes) [[unlikely]] return scard::kInvalidParameter;
  for (ReaderStateQuery& q : states) {
    (void)fill_state(q);
    q.event_state &= ~kStateAtrMatch;
    if (q.atr_length == 0) continue;
    for (const AtrMask& m : masks)
      if (atr_matches(ConstByteView(q.atr, q.atr_length), m.atr, m.mask, m.length)) q.event_state |= kStateAtrMatch;
    if ((q.event_state & kStateAtrMatch) != (q.current_state & kStateAtrMatch)) q.event_state |= kStateChanged;
  }
  return scard::kSuccess;
}

// --- cards -------------------------------------------------------------------------------------------------------------------------------

uint32_t SmartCardManager::check_handle(const Handle& h) const {
  const Reader& reader = *h.reader;
  if (reader.gone) return scard::kReaderUnavailable;
  if (h.share == kShareDirect && h.protocol == 0) return scard::kSuccess;   // (direct access to the reader: no card to have changed)
  if (h.generation < reader.removed_at) return scard::kRemovedCard;
  if (h.generation != reader.card_generation) return scard::kResetCard;
  return scard::kSuccess;
}

uint32_t SmartCardManager::card_state(const Reader& reader) const {
  if (!reader.present) return kAbsent;
  if (reader.mute || !reader.powered) return kPresent;
  if (reader.protocol) return kSpecific;
  return kNegotiable;
}

uint32_t SmartCardManager::negotiate(Reader& reader, uint32_t preferred, uint32_t* protocol) {
  // (the reader's I/O lock is held)
  *protocol = 0;
  if (preferred & kProtocolDefault) preferred |= kProtocolT0 | kProtocolT1;
  preferred &= kProtocolT0 | kProtocolT1 | kProtocolRaw;
  if (reader.protocol) {
    if (!(preferred & reader.protocol)) return scard::kProtoMismatch;
    *protocol = reader.protocol;
    return scard::kSuccess;
  }
  const uint32_t candidates = preferred & reader.atr.protocols & reader.device->info().async_protocols;
  if (!candidates) return scard::kProtoMismatch;   // (raw transfers are not something a CCID reader does)
  const uint32_t first = reader.atr.first_protocol == 1 ? kProtocolT1 : kProtocolT0;
  uint32_t chosen = (candidates & first) ? first : (candidates & kProtocolT1) ? kProtocolT1 : kProtocolT0;
  if (reader.atr.specific_mode) chosen = reader.atr.specific_protocol == 1 ? kProtocolT1 : kProtocolT0;
  if (!(candidates & chosen)) return scard::kProtoMismatch;
  const uint32_t status = reader.device->set_protocol(chosen);
  kernel::ScopedMutex lock(mutex_);
  if (status != scard::kSuccess) return status;
  reader.protocol = chosen;
  *protocol = chosen;
  changed();
  return scard::kSuccess;
}

uint32_t SmartCardManager::connect(uint32_t context, StringView name, uint32_t share, uint32_t preferred, uint32_t* card, uint32_t* protocol) {
  *card = 0;
  *protocol = 0;
  if (share != kShareExclusive && share != kShareShared && share != kShareDirect) [[unlikely]] return scard::kInvalidValue;
  if (share != kShareDirect && (preferred & (kProtocolT0 | kProtocolT1 | kProtocolRaw | kProtocolDefault)) == 0) [[unlikely]] return scard::kInvalidValue;
  SharedPointer<Reader> reader;
  {
    kernel::ScopedMutex lock(mutex_);
    if (shut_down_) [[unlikely]] return scard::kNoService;
    if (!find_context(context)) [[unlikely]] return scard::kInvalidHandle;
    reader = find_reader(name);
    if (!reader) [[unlikely]] return scard::kUnknownReader;
  }
  kernel::ScopedMutex io(reader->io);
  {
    kernel::ScopedMutex lock(mutex_);
    if (reader->gone) [[unlikely]] return scard::kReaderUnavailable;
    if (reader->exclusive || (share == kShareExclusive && reader->users)) return scard::kSharingViolation;
    if (share != kShareDirect && !reader->present) return scard::kRemovedCard;
    if (share != kShareDirect && reader->mute) return scard::kUnresponsiveCard;
  }
  uint32_t chosen = 0;
  if (reader->present && (share != kShareDirect || preferred != 0)) {
    if (!reader->powered) {
      const uint32_t status = activate(*reader, false);
      if (status != scard::kSuccess) return status == scard::kNoSmartcard ? scard::kRemovedCard : status;
    }
    const uint32_t status = negotiate(*reader, preferred, &chosen);
    if (status != scard::kSuccess) return status;
  }
  UniquePointer<Handle> h = UniquePointer<Handle>::make(allocator_);
  if (!h) [[unlikely]] return scard::kNoMemory;
  kernel::ScopedMutex lock(mutex_);
  if (!find_context(context)) [[unlikely]] return scard::kInvalidHandle;
  if (handles_.count() >= kMaxHandles) [[unlikely]] return scard::kNoMemory;
  h->id = next_id(&next_handle_);
  h->context = context;
  h->reader = reader;
  h->share = share;
  h->protocol = chosen;
  h->generation = reader->card_generation;
  const uint32_t id = h->id;
  if (!handles_.push_back(util::move(h))) [[unlikely]] return scard::kNoMemory;
  ++reader->users;
  if (share == kShareExclusive) reader->exclusive = id;
  *card = id;
  *protocol = chosen;
  changed();
  return scard::kSuccess;
}

uint32_t SmartCardManager::apply_disposition(Reader& reader, uint32_t disposition, uint32_t keep_handle) {
  // (the reader's I/O lock is held) What a disconnect or the end of a transaction does to the card.
  if (disposition == kLeaveCard || !reader.present || reader.gone) return scard::kSuccess;
  uint32_t status = scard::kSuccess;
  if (disposition == kResetCard) {
    status = activate(reader, true);
  } else if (disposition == kUnpowerCard || disposition == kEjectCard) {
    // Eject where the reader can; otherwise the card is powered down, which is as far as a reader without a mechanism goes.
    if (disposition == kEjectCard) (void)reader.device->eject();
    status = reader.device->power_off();
    kernel::ScopedMutex lock(mutex_);
    reader.powered = false;
    reader.protocol = 0;
    ++reader.card_generation;
    changed();
  } else {
    return scard::kInvalidValue;
  }
  // The handle that asked keeps going (Reconnect and EndTransaction).
  if (keep_handle) {
    kernel::ScopedMutex lock(mutex_);
    if (Handle* h = find_handle(keep_handle)) h->generation = reader.card_generation;
  }
  return status;
}

uint32_t SmartCardManager::reconnect(uint32_t card, uint32_t share, uint32_t preferred, uint32_t initialization, uint32_t* protocol) {
  *protocol = 0;
  if (share != kShareExclusive && share != kShareShared && share != kShareDirect) [[unlikely]] return scard::kInvalidValue;
  if (initialization > kUnpowerCard) [[unlikely]] return scard::kInvalidValue;
  SharedPointer<Reader> reader;
  {
    kernel::ScopedMutex lock(mutex_);
    Handle* h = find_handle(card);
    if (!h) [[unlikely]] return scard::kInvalidHandle;
    reader = h->reader;
  }
  kernel::ScopedMutex io(reader->io);
  {
    kernel::ScopedMutex lock(mutex_);
    Handle* h = find_handle(card);
    if (!h) [[unlikely]] return scard::kInvalidHandle;
    if (reader->gone) [[unlikely]] return scard::kReaderUnavailable;
    if ((reader->exclusive && reader->exclusive != card) || (share == kShareExclusive && reader->users > 1)) return scard::kSharingViolation;
    if (reader->transaction && reader->transaction != card) return scard::kSharingViolation;
    if (share != kShareDirect && !reader->present) return scard::kNoSmartcard;
  }
  uint32_t status = scard::kSuccess;
  if (reader->present) {
    if (initialization != kLeaveCard) status = apply_disposition(*reader, initialization, card);
    if (status == scard::kSuccess && !reader->powered) status = activate(*reader, false);
  }
  uint32_t chosen = 0;
  if (status == scard::kSuccess && reader->present && (share != kShareDirect || preferred != 0)) status = negotiate(*reader, preferred, &chosen);
  kernel::ScopedMutex lock(mutex_);
  Handle* h = find_handle(card);
  if (!h) [[unlikely]] return scard::kInvalidHandle;
  if (status != scard::kSuccess) return status;
  // The handle has seen the reset or the new card now.
  h->generation = reader->card_generation;
  h->share = share;
  h->protocol = chosen;
  if (share == kShareExclusive) reader->exclusive = card;
  else if (reader->exclusive == card) reader->exclusive = 0;
  *protocol = chosen;
  changed();
  return scard::kSuccess;
}

uint32_t SmartCardManager::disconnect(uint32_t card, uint32_t disposition) {
  if (disposition > kEjectCard) [[unlikely]] return scard::kInvalidValue;
  SharedPointer<Reader> reader;
  {
    kernel::ScopedMutex lock(mutex_);
    Handle* h = find_handle(card);
    if (!h) [[unlikely]] return scard::kInvalidHandle;
    reader = h->reader;
  }
  kernel::ScopedMutex io(reader->io);
  bool affects_card = false;
  {
    kernel::ScopedMutex lock(mutex_);
    Handle* h = find_handle(card);
    if (!h) [[unlikely]] return scard::kInvalidHandle;
    affects_card = check_handle(*h) == scard::kSuccess;   // (a handle that missed a reset or removal does nothing to the new state)
  }
  if (affects_card && !reader->gone) (void)apply_disposition(*reader, disposition, 0);
  kernel::ScopedMutex lock(mutex_);
  for (uint64_t i = 0; i < handles_.count(); ++i) {
    if (handles_[i]->id != card) continue;
    (void)handles_.remove_at(i);
    break;
  }
  if (reader->users) --reader->users;
  if (reader->exclusive == card) reader->exclusive = 0;
  if (reader->transaction == card) reader->transaction = 0, reader->transaction_depth = 0;
  changed();
  return scard::kSuccess;
}

uint32_t SmartCardManager::wait_for_transaction(Handle& handle_in, bool block, bool* took) {
  // (the manager lock is held) Waits until no other handle has a transaction; *took when the caller now has one it did not have before.
  *took = false;
  const uint32_t card = handle_in.id;
  for (;;) {
    Handle* h = find_handle(card);
    if (!h) [[unlikely]] return scard::kInvalidHandle;
    if (shut_down_) [[unlikely]] return scard::kSystemCancelled;
    const uint32_t status = check_handle(*h);
    if (status != scard::kSuccess) return status;
    Reader& reader = *h->reader;
    if (reader.transaction == 0 || reader.transaction == card) {
      if (reader.transaction == 0) {
        reader.transaction = card;
        reader.transaction_depth = 0;
        *took = true;
      }
      return scard::kSuccess;
    }
    if (!block) return scard::kTimeout;
    (void)condition_.wait(mutex_, 0);
  }
}

void SmartCardManager::end_implicit(Handle& handle, bool took) {
  // (the manager lock is held)
  if (!took) return;
  Reader& reader = *handle.reader;
  if (reader.transaction == handle.id && reader.transaction_depth == 0) reader.transaction = 0;
  changed();
}

uint32_t SmartCardManager::begin_transaction(uint32_t card) {
  kernel::ScopedMutex lock(mutex_);
  Handle* h = find_handle(card);
  if (!h) [[unlikely]] return scard::kInvalidHandle;
  bool took = false;
  const uint32_t status = wait_for_transaction(*h, true, &took);
  if (status != scard::kSuccess) return status;
  h = find_handle(card);
  ++h->reader->transaction_depth;
  return scard::kSuccess;
}

uint32_t SmartCardManager::try_begin_transaction(uint32_t card) {
  kernel::ScopedMutex lock(mutex_);
  Handle* h = find_handle(card);
  if (!h) [[unlikely]] return scard::kInvalidHandle;
  bool took = false;
  const uint32_t status = wait_for_transaction(*h, false, &took);
  if (status != scard::kSuccess) return status;
  ++h->reader->transaction_depth;
  return scard::kSuccess;
}

uint32_t SmartCardManager::end_transaction(uint32_t card, uint32_t disposition) {
  if (disposition > kEjectCard) [[unlikely]] return scard::kInvalidValue;
  SharedPointer<Reader> reader;
  {
    kernel::ScopedMutex lock(mutex_);
    Handle* h = find_handle(card);
    if (!h) [[unlikely]] return scard::kInvalidHandle;
    const uint32_t status = check_handle(*h);
    if (status != scard::kSuccess) return status;
    if (h->reader->transaction != card || h->reader->transaction_depth == 0) return scard::kNotTransacted;
    reader = h->reader;
  }
  kernel::ScopedMutex io(reader->io);
  const uint32_t status = apply_disposition(*reader, disposition, card);
  kernel::ScopedMutex lock(mutex_);
  if (reader->transaction == card && reader->transaction_depth > 0 && --reader->transaction_depth == 0) reader->transaction = 0;
  changed();
  return status;
}

uint32_t SmartCardManager::status(uint32_t card, String* name, uint32_t* state, uint32_t* protocol, uint8_t atr[kMaxAtr], uint32_t* atr_length) {
  *state = 0, *protocol = 0, *atr_length = 0;
  kernel::ScopedMutex lock(mutex_);
  Handle* h = find_handle(card);
  if (!h) [[unlikely]] return scard::kInvalidHandle;
  const uint32_t check = check_handle(*h);
  if (check != scard::kSuccess) return check;
  const Reader& reader = *h->reader;
  if (!name->assign(reader.name.view())) [[unlikely]] return scard::kNoMemory;
  *state = card_state(reader);
  *protocol = h->protocol;
  if (reader.present && reader.atr.length) {
    for (uint32_t i = 0; i < reader.atr.length; ++i) atr[i] = reader.atr.bytes[i];
    *atr_length = reader.atr.length;
  }
  return scard::kSuccess;
}

uint32_t SmartCardManager::transmit(uint32_t card, uint32_t protocol, ConstByteView command, ByteBuffer* response) {
  response->clear();
  SharedPointer<Reader> reader;
  bool took = false;
  {
    kernel::ScopedMutex lock(mutex_);
    Handle* h = find_handle(card);
    if (!h) [[unlikely]] return scard::kInvalidHandle;
    if (h->protocol == 0) return scard::kNotReady;
    if (protocol != h->protocol) [[unlikely]] return scard::kProtoMismatch;
    const uint32_t status = wait_for_transaction(*h, true, &took);
    if (status != scard::kSuccess) return status;
    reader = h->reader;
  }
  uint32_t status = scard::kReaderUnavailable;
  {
    kernel::ScopedMutex io(reader->io);
    if (!reader->gone && reader->device) status = reader->device->transmit(command, response);
  }
  kernel::ScopedMutex lock(mutex_);
  ++reader->transmits;
  if (Handle* h = find_handle(card)) end_implicit(*h, took);
  return status;
}

uint32_t SmartCardManager::get_transmit_count(uint32_t card, uint32_t* count) {
  *count = 0;
  kernel::ScopedMutex lock(mutex_);
  Handle* h = find_handle(card);
  if (!h) [[unlikely]] return scard::kInvalidHandle;
  const uint32_t status = check_handle(*h);
  if (status != scard::kSuccess) return status;
  *count = h->reader->transmits;
  return scard::kSuccess;
}

uint32_t SmartCardManager::control(uint32_t card, uint32_t code, ConstByteView in, ByteBuffer* out) {
  out->clear();
  // The attribute controls of the Windows smart-card class (smclib): answered as SCardGetAttrib / SCardSetAttrib.
  if (code == ioctl::kGetAttribute) {
    if (in.size() < 4) [[unlikely]] return scard::kErrorInvalidParameter;
    return get_attrib(card, in[0] | (in[1] << 8) | (in[2] << 16) | (uint32_t{in[3]} << 24), out);
  }
  if (code == ioctl::kSetAttribute) {
    if (in.size() < 4) [[unlikely]] return scard::kErrorInvalidParameter;
    return set_attrib(card, in[0] | (in[1] << 8) | (in[2] << 16) | (uint32_t{in[3]} << 24), in.subview(4));
  }
  SharedPointer<Reader> reader;
  bool took = false;
  {
    kernel::ScopedMutex lock(mutex_);
    Handle* h = find_handle(card);
    if (!h) [[unlikely]] return scard::kInvalidHandle;
    if (code == ioctl::kGetState) {
      // IOCTL_SMARTCARD_GET_STATE: the card's state as SCardStatus gives it.
      return out->put32(card_state(*h->reader)) ? scard::kSuccess : scard::kNoMemory;
    }
    if (h->share == kShareDirect && h->protocol == 0) {
      if (h->reader->gone) [[unlikely]] return scard::kReaderUnavailable;
      if (h->reader->transaction && h->reader->transaction != card) {
        const uint32_t status = wait_for_transaction(*h, true, &took);
        if (status != scard::kSuccess) return status;
      }
    } else {
      const uint32_t status = wait_for_transaction(*h, true, &took);
      if (status != scard::kSuccess) return status;
    }
    reader = h->reader;
  }
  uint32_t status = scard::kReaderUnavailable;
  {
    kernel::ScopedMutex io(reader->io);
    if (!reader->gone && reader->device) status = reader->device->control(code, in, out);
  }
  kernel::ScopedMutex lock(mutex_);
  if (Handle* h = find_handle(card)) end_implicit(*h, took);
  return status;
}

uint32_t SmartCardManager::reader_attribute(Reader& reader, const Handle& handle, uint32_t id, ByteBuffer* out) {
  // (the manager lock is held)
  const ReaderInfo& info = reader.device->info();
  const CardParameters& p = reader.device->parameters();
  const bool card = reader.present && reader.powered;
  const uint32_t f = fi_value(p.ta1 >> 4), d = di_value(p.ta1 & 15);
  const uint32_t clock = p.clock_khz ? p.clock_khz : info.default_clock_khz;
  // One elementary time unit in microseconds is F / (D * f).
  const uint64_t etu_ns = clock && d ? uint64_t{f} * 1000000 / (uint64_t{d} * clock) : 0;
  bool ok = true;
  switch (id) {
    case attr::kVendorName: ok = put_text(out, StringView(info.vendor), false); break;
    case attr::kVendorIfdType: ok = put_text(out, StringView(info.ifd_type), false); break;
    case attr::kVendorIfdVersion: ok = put32(out, info.ifd_version); break;
    case attr::kVendorIfdSerialNo:
      if (!info.serial[0]) return scard::kErrorNotSupported;
      ok = put_text(out, StringView(info.serial), false);
      break;
    case attr::kChannelId: ok = put32(out, info.channel_id); break;
    case attr::kAsyncProtocolTypes: ok = put32(out, info.async_protocols); break;
    case attr::kSyncProtocolTypes: ok = put32(out, info.sync_protocols); break;
    case attr::kDefaultClk: ok = put32(out, info.default_clock_khz); break;
    case attr::kMaxClk: ok = put32(out, info.max_clock_khz); break;
    case attr::kDefaultDataRate: ok = put32(out, info.default_data_rate); break;
    case attr::kMaxDataRate: ok = put32(out, info.max_data_rate); break;
    case attr::kMaxIfsd: ok = put32(out, info.max_ifsd); break;
    case attr::kPowerMgmtSupport: ok = put32(out, info.power_management); break;
    case attr::kUserToCardAuthDevice: ok = put32(out, info.user_auth_device); break;
    case attr::kUserAuthInputDevice: ok = put32(out, info.user_auth_device); break;
    case attr::kCharacteristics: ok = put32(out, info.characteristics); break;
    case attr::kCurrentProtocolType: ok = put32(out, handle.protocol); break;
    case attr::kCurrentClk: ok = put32(out, card ? clock : 0); break;
    case attr::kCurrentF: ok = put32(out, card ? f : 0); break;
    case attr::kCurrentD: ok = put32(out, card ? d : 0); break;
    case attr::kCurrentN: ok = put32(out, card ? p.guard_time : 0); break;
    case attr::kCurrentW:
      if (p.protocol != kProtocolT0) return scard::kErrorNotSupported;
      ok = put32(out, p.wi);
      break;
    case attr::kCurrentIfsc:
    case attr::kCurrentIfsd:
      if (p.protocol != kProtocolT1) return scard::kErrorNotSupported;
      ok = put32(out, id == attr::kCurrentIfsc ? p.ifsc : p.ifsd);
      break;
    case attr::kCurrentBwt:
    case attr::kCurrentCwt:
      if (p.protocol != kProtocolT1) return scard::kErrorNotSupported;
      // ISO 7816-3 11.4.3: BWT = 11 etu + 2^BWI x 960 x 372 / f; CWT = (11 + 2^CWI) etu (microseconds).
      if (id == attr::kCurrentBwt) ok = put32(out, static_cast<uint32_t>((11 * etu_ns + (uint64_t{1} << p.bwi) * 960 * 372 * 1000000 / (clock ? clock : 1) / 1000) / 1000));
      else ok = put32(out, static_cast<uint32_t>((11 + (uint64_t{1} << p.cwi)) * etu_ns / 1000));
      break;
    case attr::kCurrentEbcEncoding:
      if (p.protocol != kProtocolT1) return scard::kErrorNotSupported;
      ok = put32(out, p.crc ? 1 : 0);
      break;
    case attr::kIccPresence: ok = put32(out, reader.present ? 1 : 0); break;
    case attr::kIccInterfaceStatus: ok = put32(out, card ? 1 : 0); break;
    case attr::kAtrString:
      if (!reader.present || reader.atr.length == 0) return scard::kNoSmartcard;
      ok = out->append(reader.atr.view());
      break;
    case attr::kIccTypePerAtr: ok = put32(out, reader.present && reader.atr.length ? 1 : 0); break;   // (1: ISO 7816 asynchronous)
    case attr::kDeviceUnit: {
      // The unit number: the n of the reader's name.
      const StringView name = reader.name.view();
      const uint64_t space = name.rfind(' ');
      uint32_t unit = 0;
      if (space != StringView::npos)
        for (char c : name.substr(space + 1)) unit = unit * 10 + static_cast<uint32_t>(c - '0');
      ok = put32(out, unit);
      break;
    }
    case attr::kDeviceInUse: ok = put32(out, reader.users > 1 || reader.exclusive ? 1 : 0); break;
    case attr::kDeviceFriendlyNameA:
    case attr::kDeviceSystemNameA: ok = put_text(out, reader.name.view(), false); break;
    case attr::kDeviceFriendlyNameW:
    case attr::kDeviceSystemNameW: ok = put_text(out, reader.name.view(), true); break;
    default: return scard::kErrorNotSupported;   // (ESC_*, CURRENT_IO_STATE, EXTENDED_BWT, MAXINPUT: not kept by these readers)
  }
  return ok ? scard::kSuccess : scard::kNoMemory;
}

uint32_t SmartCardManager::get_attrib(uint32_t card, uint32_t id, ByteBuffer* out) {
  out->clear();
  kernel::ScopedMutex lock(mutex_);
  Handle* h = find_handle(card);
  if (!h) [[unlikely]] return scard::kInvalidHandle;
  const uint32_t status = check_handle(*h);
  if (status != scard::kSuccess) return status;
  if (h->reader->gone || !h->reader->device) [[unlikely]] return scard::kReaderUnavailable;
  return reader_attribute(*h->reader, *h, id, out);
}

uint32_t SmartCardManager::set_attrib(uint32_t card, uint32_t id, ConstByteView value) {
  SharedPointer<Reader> reader;
  {
    kernel::ScopedMutex lock(mutex_);
    Handle* h = find_handle(card);
    if (!h) [[unlikely]] return scard::kInvalidHandle;
    const uint32_t status = check_handle(*h);
    if (status != scard::kSuccess) return status;
    reader = h->reader;
  }
  if (id != attr::kSupressT1IfsRequest) return scard::kErrorNotSupported;
  if (value.size() < 1) [[unlikely]] return scard::kInvalidParameter;
  bool on = false;
  for (uint8_t b : value) on |= b != 0;
  kernel::ScopedMutex io(reader->io);
  if (reader->gone || !reader->device) [[unlikely]] return scard::kReaderUnavailable;
  reader->device->set_suppress_ifs_request(on);
  return scard::kSuccess;
}

// --- the cache ---------------------------------------------------------------------------------------------------------------------------

uint32_t SmartCardManager::read_cache(uint32_t context, const uint8_t card_id[16], uint32_t freshness, StringView name, ByteBuffer* out) {
  out->clear();
  kernel::ScopedMutex lock(mutex_);
  if (!find_context(context)) [[unlikely]] return scard::kInvalidHandle;
  for (UniquePointer<CacheItem>& item : cache_) {
    bool same = item->name.view().equals(name);
    for (uint32_t i = 0; i < 16; ++i) same &= item->card[i] == card_id[i];
    if (!same) continue;
    if (item->freshness != freshness) return scard::kCacheItemStale;
    return out->append(item->data.view()) ? scard::kSuccess : scard::kNoMemory;
  }
  return scard::kCacheItemNotFound;
}

uint32_t SmartCardManager::write_cache(uint32_t context, const uint8_t card_id[16], uint32_t freshness, StringView name, ConstByteView data) {
  if (!name_ok(name)) [[unlikely]] return scard::kInvalidParameter;
  if (data.size() > kMaxCacheItem) [[unlikely]] return scard::kCacheItemTooBig;
  kernel::ScopedMutex lock(mutex_);
  if (!find_context(context)) [[unlikely]] return scard::kInvalidHandle;
  for (uint64_t i = 0; i < cache_.count(); ++i) {
    CacheItem& item = *cache_[i];
    bool same = item.name.view().equals(name);
    for (uint32_t k = 0; k < 16; ++k) same &= item.card[k] == card_id[k];
    if (!same) continue;
    item.data.clear();
    item.freshness = freshness;
    return item.data.append(data) ? scard::kSuccess : scard::kNoMemory;
  }
  if (cache_.count() >= kMaxCacheItems) (void)cache_.remove_at(0);   // (the oldest goes)
  UniquePointer<CacheItem> item = UniquePointer<CacheItem>::make(allocator_, allocator_);
  if (!item || !item->name.assign(name) || !item->data.append(data)) [[unlikely]] return scard::kNoMemory;
  for (uint32_t k = 0; k < 16; ++k) item->card[k] = card_id[k];
  item->freshness = freshness;
  return cache_.push_back(util::move(item)) ? scard::kSuccess : scard::kNoMemory;
}

}  // namespace smartcard
