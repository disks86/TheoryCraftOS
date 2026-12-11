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
// The smart-card resource manager: what the Smart Cards service (SCardSvr) is on Windows and pcscd on Linux, in the kernel. A Remote Desktop
// server reaches it through the smart-card redirection (MS-RDPESC); it speaks PC/SC as Windows defines it (SmartCardTypes.hpp), so its
// answers are winscard's. (winscard.dll for Windows programs is not built on it yet: docs/SmartCards.md.)
//
//   Readers     the slots of the readers the service found (SmartCardService.hpp: USB CCID readers), named "<vendor> <product> <n>" with n
//               counting readers of the same name, in the reader groups SCard$AllReaders and SCard$DefaultReaders and in any group a program
//               introduced (SCardIntroduceReaderGroup, SCardAddReaderToGroup, ...); SCardIntroduceReader gives a reader another name.
//   Cards       a card is activated when it is inserted (its ATR is then known: SCardGetStatusChange reports it); a card that gives no valid ATR is
//               mute. SCardConnect shares it (SCARD_SHARE_SHARED), takes it alone (EXCLUSIVE: SCARD_E_SHARING_VIOLATION for the others) or
//               reaches the reader without a card (DIRECT), and selects the protocol the caller allows and the card offers (the one offered
//               first when both are allowed; PPS and the parameters are the reader's business). A reset or a power-down through one handle,
//               and a removal, are seen by every other handle on its next call: SCARD_W_RESET_CARD (SCardReconnect with SCARD_LEAVE_CARD
//               takes note of it) or SCARD_W_REMOVED_CARD.
//   Transactions  SCardBeginTransaction waits while another handle has one (or holds the card alone); SCardTransmit and SCardControl wait
//               for another handle's transaction to end and take one for themselves while they run, so that APDUs never interleave.
//   Events      SCardGetStatusChange compares the caller's view (dwCurrentState, with the event count in its upper 16 bits) with each reader's
//               state and returns at once when one differs (SCARD_STATE_CHANGED set on it), or when a card comes or goes, the timeout passes
//               (SCARD_E_TIMEOUT) or SCardCancel or SCardReleaseContext cancels it (SCARD_E_CANCELLED). "\\?PnP?\Notification" counts readers.
//   Attributes  SCardGetAttrib answers every SCARD_ATTR_* of the vendor, communication, protocol, power, security, mechanical, current
//               parameters, ICC state and device classes from the reader and the card; SCardSetAttrib takes SCARD_ATTR_SUPRESS_T1_IFS_REQUEST.
//               Anything else: ERROR_NOT_SUPPORTED, as Windows answers.
//   Card types  the smart-card database (SCardIntroduceCardType, SCardListCards, SCardLocateCards, provider names) and the data cache of
//               SCardReadCache / SCardWriteCache, kept in memory.
//
// Thread-safe: any number of callers on any threads. The manager's lock guards the tables and is never held during card I/O; each reader
// has an I/O lock that keeps its commands one at a time. poll() looks at the readers for card insertions and removals (the service calls it).
#pragma once
#include "Kernel/Sync.hpp"
#include "ObjectContainer/List.hpp"
#include "SmartCard/ISmartCardReader.hpp"
#include "Utility/SharedPointer.hpp"
#include "Utility/String.hpp"

namespace smartcard {

// One entry of SCardGetStatusChange / SCardLocateCards: the caller's reader name and state in, the event state and ATR out.
struct ReaderStateQuery {
  StringView reader;
  uint32_t current_state = 0;
  uint32_t event_state = 0;
  uint8_t atr[kReaderStateAtrBytes] = {};
  uint32_t atr_length = 0;
};

// One entry of SCardLocateCardsByATR.
struct AtrMask {
  uint8_t atr[kReaderStateAtrBytes] = {};
  uint8_t mask[kReaderStateAtrBytes] = {};
  uint32_t length = 0;
};

class SmartCardManager {
 public:
  static constexpr uint32_t kMaxReaders = 64;
  static constexpr uint32_t kMaxContexts = 4096, kMaxHandles = 4096;
  static constexpr uint32_t kMaxCacheItem = 65536, kMaxCacheItems = 256;
  static constexpr uint32_t kMaxGroups = 64, kMaxCardTypes = 256;

  explicit SmartCardManager(allocators::IAllocator& allocator);
  ~SmartCardManager();
  SmartCardManager(const SmartCardManager&) = delete;
  SmartCardManager& operator=(const SmartCardManager&) = delete;

  // --- the readers (the service): a reader stays valid until remove_reader() returns. False if memory ran out or there are too many.
  [[nodiscard]] bool add_reader(ISmartCardReader* reader);
  // The reader is gone: its handles fail from now on (SCARD_E_READER_UNAVAILABLE), waiters wake. Waits for I/O in progress on it.
  void remove_reader(ISmartCardReader* reader);
  // Looks at every reader for cards coming and going (activating new ones to read their ATR). Returns whether anything changed.
  bool poll();
  uint32_t reader_count() const;
  // Ends every wait (SCARD_E_SYSTEM_CANCELLED) and refuses new calls (SCARD_E_NO_SERVICE).
  void shut_down();
  // Goes up with every change of a reader or a card (for callers that look again instead of waiting).
  uint64_t generation() const { return __atomic_load_n(&generation_, __ATOMIC_ACQUIRE); }

  // --- contexts
  [[nodiscard]] uint32_t establish_context(uint32_t scope, uint32_t* context);
  [[nodiscard]] uint32_t release_context(uint32_t context);
  [[nodiscard]] uint32_t is_valid_context(uint32_t context);
  [[nodiscard]] uint32_t cancel(uint32_t context);
  // The number of SCardCancel calls on the context (a waiter that started before one ends with SCARD_E_CANCELLED); 0 for no context.
  uint32_t cancel_count(uint32_t context) const;

  // --- reader groups and names. Lists come back as names (no terminators).
  [[nodiscard]] uint32_t list_reader_groups(uint32_t context, List<String>* out);
  // `groups` empty: every reader. SCARD_E_NO_READERS_AVAILABLE when none is in the groups.
  [[nodiscard]] uint32_t list_readers(uint32_t context, ArrayView<const StringView> groups, List<String>* out);
  [[nodiscard]] uint32_t introduce_reader_group(uint32_t context, StringView group);
  [[nodiscard]] uint32_t forget_reader_group(uint32_t context, StringView group);
  [[nodiscard]] uint32_t introduce_reader(uint32_t context, StringView name, StringView device);
  [[nodiscard]] uint32_t forget_reader(uint32_t context, StringView name);
  [[nodiscard]] uint32_t add_reader_to_group(uint32_t context, StringView reader, StringView group);
  [[nodiscard]] uint32_t remove_reader_from_group(uint32_t context, StringView reader, StringView group);
  [[nodiscard]] uint32_t get_device_type_id(uint32_t context, StringView reader, uint32_t* type);

  // --- the card database
  [[nodiscard]] uint32_t introduce_card_type(uint32_t context, StringView name, const uint8_t provider[16], ConstByteView atr, ConstByteView mask);
  [[nodiscard]] uint32_t forget_card_type(uint32_t context, StringView name);
  // The card types whose ATR (with its mask) matches `atr` (empty: all).
  [[nodiscard]] uint32_t list_cards(uint32_t context, ConstByteView atr, List<String>* out);
  [[nodiscard]] uint32_t get_provider_id(uint32_t context, StringView card, uint8_t provider[16]);
  [[nodiscard]] uint32_t set_card_type_provider_name(uint32_t context, StringView card, uint32_t provider_id, StringView provider);
  [[nodiscard]] uint32_t get_card_type_provider_name(uint32_t context, StringView card, uint32_t provider_id, String* out);
  [[nodiscard]] uint32_t locate_cards(uint32_t context, ArrayView<const StringView> cards, ArrayView<ReaderStateQuery> states);
  [[nodiscard]] uint32_t locate_cards_by_atr(uint32_t context, ArrayView<const AtrMask> masks, ArrayView<ReaderStateQuery> states);

  // --- events. timeout_ms: kInfinite to wait without end.
  [[nodiscard]] uint32_t get_status_change(uint32_t context, uint32_t timeout_ms, ArrayView<ReaderStateQuery> states);
  // The same without waiting, for callers that wait themselves: kSuccess when something differs, kTimeout when nothing does.
  [[nodiscard]] uint32_t check_status_change(uint32_t context, ArrayView<ReaderStateQuery> states);

  // --- cards
  [[nodiscard]] uint32_t connect(uint32_t context, StringView reader, uint32_t share, uint32_t preferred, uint32_t* card, uint32_t* protocol);
  [[nodiscard]] uint32_t reconnect(uint32_t card, uint32_t share, uint32_t preferred, uint32_t initialization, uint32_t* protocol);
  [[nodiscard]] uint32_t disconnect(uint32_t card, uint32_t disposition);
  // Blocks while another handle has a transaction. try_begin_transaction: SCARD_E_TIMEOUT instead of blocking.
  [[nodiscard]] uint32_t begin_transaction(uint32_t card);
  [[nodiscard]] uint32_t try_begin_transaction(uint32_t card);
  [[nodiscard]] uint32_t end_transaction(uint32_t card, uint32_t disposition);
  // SCardStatus: the reader's name, the card's state (kAbsent ... kSpecific), the protocol and the ATR (at most 33 bytes).
  [[nodiscard]] uint32_t status(uint32_t card, String* reader, uint32_t* state, uint32_t* protocol, uint8_t atr[kMaxAtr], uint32_t* atr_length);
  // SCardTransmit: `protocol` is the send PCI's; *response gets the card's answer.
  [[nodiscard]] uint32_t transmit(uint32_t card, uint32_t protocol, ConstByteView command, ByteBuffer* response);
  [[nodiscard]] uint32_t control(uint32_t card, uint32_t code, ConstByteView in, ByteBuffer* out);
  [[nodiscard]] uint32_t get_attrib(uint32_t card, uint32_t id, ByteBuffer* out);
  [[nodiscard]] uint32_t set_attrib(uint32_t card, uint32_t id, ConstByteView value);
  [[nodiscard]] uint32_t get_transmit_count(uint32_t card, uint32_t* count);
  // The context a card handle belongs to (0 if none).
  uint32_t context_of(uint32_t card) const;

  // --- the data cache (SCardReadCache / SCardWriteCache)
  [[nodiscard]] uint32_t read_cache(uint32_t context, const uint8_t card_id[16], uint32_t freshness, StringView name, ByteBuffer* out);
  [[nodiscard]] uint32_t write_cache(uint32_t context, const uint8_t card_id[16], uint32_t freshness, StringView name, ConstByteView data);

 private:
  struct Reader;
  struct Context;
  struct Handle;
  struct Group;
  struct CardType;
  struct CacheItem;
  struct Alias;

  Context* find_context(uint32_t id);
  const Context* find_context(uint32_t id) const;
  Handle* find_handle(uint32_t id);
  const Handle* find_handle(uint32_t id) const;
  SharedPointer<Reader> find_reader(StringView name);
  uint32_t check_handle(const Handle& handle) const;
  uint32_t reader_state_bits(const Reader& reader) const;
  bool fill_state(ReaderStateQuery& query);
  uint32_t card_state(const Reader& reader) const;
  uint32_t negotiate(Reader& reader, uint32_t preferred, uint32_t* protocol);
  uint32_t activate(Reader& reader, bool warm);
  uint32_t apply_disposition(Reader& reader, uint32_t disposition, uint32_t keep_handle);
  uint32_t wait_for_transaction(Handle& handle, bool block, bool* took);
  void end_implicit(Handle& handle, bool took);
  uint32_t reader_attribute(Reader& reader, const Handle& handle, uint32_t id, ByteBuffer* out);
  uint32_t next_id(uint32_t* counter);
  void changed();
  bool in_group(const Reader& reader, StringView group) const;

  allocators::IAllocator& allocator_;
  mutable kernel::Mutex mutex_;
  kernel::ConditionVariable condition_;
  List<SharedPointer<Reader>> readers_;
  List<UniquePointer<Context>> contexts_;
  List<UniquePointer<Handle>> handles_;
  List<UniquePointer<Group>> groups_;
  List<UniquePointer<CardType>> card_types_;
  List<UniquePointer<CacheItem>> cache_;
  List<UniquePointer<Alias>> aliases_;
  uint32_t next_context_ = 0, next_handle_ = 0;
  uint32_t reader_events_ = 0;   // readers added and removed (the PnP pseudo reader)
  uint64_t generation_ = 0;
  bool shut_down_ = false;
};

}  // namespace smartcard
