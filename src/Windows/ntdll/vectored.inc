/* Vectored exception and continue handlers (RtlAddVectoredExceptionHandler and the rest), the same in both ntdlls (included from except.inc and except32.inc).
 *
 * As on Windows each registration is an entry of its own on the process heap, and its address is the cookie: the same function registered twice is two entries, removed
 * one at a time. The function is kept encoded (RtlEncodePointer). An entry holds a reference for its registration and one for each call of it that is running: the lock
 * is not held while a handler runs, so a handler may add or remove handlers, raise exceptions of its own, or never return (ExitThread). RtlRemove... drops the
 * registration's reference; an entry that is still being called stays on the list until the last call returns - and for good if a call never returns (Windows does the
 * same, which programs that end a thread inside a handler and then remove it rely on). */

/* Windows' layout of an entry, which programs look at (Wine's tests do): the LIST_ENTRY, a pointer to the reference count, a reserved word, the encoded handler. The
 * count lives at the end of the same allocation. */
typedef struct tcos_vectored_entry {
  struct tcos_vectored_entry *next, *prev;      /* LIST_ENTRY: Flink, Blink */
  ULONG_PTR *references;   /* the registration, and each call that is running */
  PVOID reserved;
  PVOID encoded;           /* the handler, RtlEncodePointer'd */
  ULONG_PTR count;         /* (what `references` points at) */
} TCOS_VECTORED_ENTRY;

typedef struct { TCOS_VECTORED_ENTRY head; } TCOS_VECTORED_LIST;      /* (head.next/prev: a circular list; an empty one points at itself) */

static TCOS_VECTORED_LIST g_vectored_exception_list = {{&g_vectored_exception_list.head, &g_vectored_exception_list.head, NULL, NULL, NULL, 0}};
static TCOS_VECTORED_LIST g_vectored_continue_list = {{&g_vectored_continue_list.head, &g_vectored_continue_list.head, NULL, NULL, NULL, 0}};
static SRWLOCK g_vectored_lock;      /* (all zero: an SRW lock that nobody holds) */

static void vectored_unlink(TCOS_VECTORED_ENTRY *entry) {
  entry->prev->next = entry->next;
  entry->next->prev = entry->prev;
  entry->next = entry->prev = entry;
}

/* NULL (and no entry) without a handler or without memory for the entry, as Windows answers. */
static PVOID vectored_add(TCOS_VECTORED_LIST *list, ULONG first, PVOID handler) {
  if (!handler) return NULL;
  TCOS_VECTORED_ENTRY *entry = RtlAllocateHeap(process_heap(), 0, sizeof(*entry));
  if (!entry) return NULL;
  entry->encoded = RtlEncodePointer(handler);
  entry->reserved = NULL;
  entry->count = 1;
  entry->references = &entry->count;
  RtlAcquireSRWLockExclusive(&g_vectored_lock);
  TCOS_VECTORED_ENTRY *after = first ? &list->head : list->head.prev;
  entry->prev = after;
  entry->next = after->next;
  after->next->prev = entry;
  after->next = entry;
  RtlReleaseSRWLockExclusive(&g_vectored_lock);
  return entry;
}

/* 1 if `cookie` is an entry of the list (its registration is gone now), 0 if not. */
static ULONG vectored_remove(TCOS_VECTORED_LIST *list, PVOID cookie) {
  TCOS_VECTORED_ENTRY *found = NULL, *to_free = NULL;
  RtlAcquireSRWLockExclusive(&g_vectored_lock);
  for (TCOS_VECTORED_ENTRY *entry = list->head.next; entry != &list->head; entry = entry->next) {
    if (entry != (TCOS_VECTORED_ENTRY *)cookie) continue;
    found = entry;
    if (!--*entry->references) {      /* (not being called: it goes now; otherwise the last call to return takes it off) */
      vectored_unlink(entry);
      to_free = entry;
    }
    break;
  }
  RtlReleaseSRWLockExclusive(&g_vectored_lock);
  if (to_free) RtlFreeHeap(process_heap(), 0, to_free);
  return found ? 1 : 0;
}

/* Calls the handlers of the list in order until one answers EXCEPTION_CONTINUE_EXECUTION, which is what this returns then (EXCEPTION_CONTINUE_SEARCH otherwise). */
static LONG vectored_call(TCOS_VECTORED_LIST *list, EXCEPTION_RECORD *record, CONTEXT *context) {
  EXCEPTION_POINTERS pointers = {record, context};
  LONG answer = EXCEPTION_CONTINUE_SEARCH;
  TCOS_VECTORED_ENTRY *to_free = NULL;
  RtlAcquireSRWLockExclusive(&g_vectored_lock);
  TCOS_VECTORED_ENTRY *entry = list->head.next;
  while (entry != &list->head) {
    ++*entry->references;      /* (it stays, and stays linked, while it runs: the next one is found from it afterwards) */
    LONG (WINAPI *handler)(PEXCEPTION_POINTERS) = (LONG (WINAPI *)(PEXCEPTION_POINTERS))RtlDecodePointer(entry->encoded);
    RtlReleaseSRWLockExclusive(&g_vectored_lock);
    if (to_free) RtlFreeHeap(process_heap(), 0, to_free);
    to_free = NULL;
    answer = handler(&pointers);
    RtlAcquireSRWLockExclusive(&g_vectored_lock);
    TCOS_VECTORED_ENTRY *next = entry->next;
    if (!--*entry->references) {      /* (removed while it ran) */
      vectored_unlink(entry);
      to_free = entry;
    }
    if (answer == EXCEPTION_CONTINUE_EXECUTION) break;
    entry = next;
  }
  RtlReleaseSRWLockExclusive(&g_vectored_lock);
  if (to_free) RtlFreeHeap(process_heap(), 0, to_free);
  return answer;
}

EXPORT PVOID NTAPI RtlAddVectoredExceptionHandler(ULONG first, PVOID handler) { return vectored_add(&g_vectored_exception_list, first, handler); }
EXPORT ULONG NTAPI RtlRemoveVectoredExceptionHandler(PVOID cookie) { return vectored_remove(&g_vectored_exception_list, cookie); }
EXPORT PVOID NTAPI RtlAddVectoredContinueHandler(ULONG first, PVOID handler) { return vectored_add(&g_vectored_continue_list, first, handler); }
EXPORT ULONG NTAPI RtlRemoveVectoredContinueHandler(PVOID cookie) { return vectored_remove(&g_vectored_continue_list, cookie); }
