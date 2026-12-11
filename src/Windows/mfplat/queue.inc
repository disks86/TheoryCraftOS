/* mfplat.dll: work queues. Included by mfplat.c.
 *
 * A work queue runs asynchronous results' callbacks (IMFAsyncCallback::Invoke) on threads of its own, in the order they were put, the higher priorities first.
 *  - The platform's queues (MFASYNC_CALLBACK_QUEUE_STANDARD, _RT, _IO, _TIMER: one thread each; _MULTITHREADED and _LONG_FUNCTION: several) are made when they
 *    are first used and live while the platform runs.
 *  - A program's queues (MFAllocateWorkQueue(Ex): one thread, one thread that also dispatches window messages, or several) have identifiers above 0xFFFF and
 *    a lock count; the last unlock ends them. A serial queue (MFAllocateSerialWorkQueue) has no thread: it runs its items one at a time on another queue.
 *    A shared queue (MFLockSharedWorkQueue) is a multithreaded one that everybody who asks for the same scheduler class gets.
 *  - Scheduled items wait on the timer thread for their time, waiting items on a registered wait for their event; both are then invoked as MFInvokeCallback
 *    does. The timer thread also calls the periodic callbacks every 10 ms.
 *  - A queue registered with the Multimedia Class Scheduler has each of its threads join the class (avrt.dll) before the next item it runs.
 * Locks: g_queues.cs (the tables) is taken before a queue's own lock, never after; g_timer.cs is taken by itself. No lock is held while a callback runs or an
 * object of the program's is released. */

#define QUEUE_MAX_THREADS 8
#define USER_QUEUES 512
#define SYSTEM_QUEUES 8      /* identifiers 1 to 7 (6 is not used) */
#define TIMER_PERIOD_MS 10
#define KEY_SCHEDULED 0x8000000000000000ull
#define KEY_WAITING 0x8200000000000000ull
#define MMCSS_CLASS_CHARS 64

enum { QUEUE_STANDARD, QUEUE_WINDOW, QUEUE_MULTITHREADED, QUEUE_SERIAL };
enum { PRIORITY_HIGH, PRIORITY_NORMAL, PRIORITY_LOW, PRIORITIES };

struct Queue;
typedef struct WorkItem {
  struct WorkItem *next;
  IMFAsyncResult *result;      /* the callback to invoke, or */
  struct Queue *serial;      /* ... the serial queue whose next item this thread is to run */
} WorkItem;
typedef struct Queue {
  LONG ref;      /* the structure's life: the table, each thread, each item and serial queue that points at it */
  DWORD id;
  int type;
  CRITICAL_SECTION cs;
  CONDITION_VARIABLE wake;
  HANDLE wake_event;      /* QUEUE_WINDOW: its thread waits for messages too */
  WorkItem *first[PRIORITIES], *last[PRIORITIES];
  DWORD queued;
  BOOL stopping;
  DWORD thread_count, idle_threads, max_threads;
  HANDLE threads[QUEUE_MAX_THREADS];
  DWORD thread_ids[QUEUE_MAX_THREADS];
  LONG locks;      /* a program's queue: MFLockWorkQueue (under g_queues.cs) */
  BOOL shared;
  /* QUEUE_SERIAL */
  struct Queue *target;
  BOOL serial_running;      /* an item of the target queue stands for this queue's next item */
  /* the scheduler class (under cs): each thread compares the generation with the one it last joined for */
  WCHAR mmcss_class[MMCSS_CLASS_CHARS];
  DWORD mmcss_task_id, mmcss_generation;
  LONG mmcss_priority;
} Queue;

static struct {
  CRITICAL_SECTION cs;
  BOOL running;
  Queue *system[SYSTEM_QUEUES];
  struct { Queue *queue; WORD generation; } user[USER_QUEUES];
  /* MFRegisterPlatformWithMMCSS: what the platform's queues join when they are made */
  WCHAR mmcss_class[MMCSS_CLASS_CHARS];
  DWORD mmcss_task_id;
  LONG mmcss_priority;
} g_queues;

typedef struct ScheduledItem {
  struct ScheduledItem *next;
  UINT64 key;
  LONGLONG due;      /* MFGetSystemTime */
  IMFAsyncResult *result;
} ScheduledItem;
typedef struct WaitingItem {
  struct WaitingItem *next;
  UINT64 key;
  LONG priority;
  IMFAsyncResult *result;
  HANDLE wait;
  BOOL done;      /* fired or cancelled: whoever set it finishes the item */
} WaitingItem;
typedef struct PeriodicCallback {
  struct PeriodicCallback *next;
  DWORD key;
  MFPERIODICCALLBACK callback;
  IUnknown *context;
  LONG ref;      /* the list, and each tick that is calling it */
  BOOL removed;
} PeriodicCallback;
static struct {
  CRITICAL_SECTION cs;
  CONDITION_VARIABLE wake;
  HANDLE thread;
  DWORD thread_id;
  BOOL stop;
  ScheduledItem *scheduled;      /* by due time */
  WaitingItem *waiting;
  PeriodicCallback *periodic;
  LONGLONG next_tick;
  UINT64 next_key;
  DWORD next_periodic_key;
} g_timer;

/* avrt.dll and user32.dll, loaded when first needed. */
static struct {
  LONG tried;
  HANDLE (WINAPI *join)(LPCWSTR task, LPDWORD index);
  BOOL (WINAPI *leave)(HANDLE handle);
  BOOL (WINAPI *set_priority)(HANDLE handle, int priority);
} g_avrt;
static struct {
  LONG tried;
  DWORD (WINAPI *wait)(DWORD count, const HANDLE *handles, BOOL all, DWORD timeout, DWORD mask);
  BOOL (WINAPI *peek)(MSG *message, HWND window, UINT first, UINT last, UINT remove);
  BOOL (WINAPI *translate)(const MSG *message);
  LRESULT (WINAPI *dispatch)(const MSG *message);
} g_user32;
static CRITICAL_SECTION g_load_cs;

static void queues_module_init(void) {
  InitializeCriticalSection(&g_queues.cs);
  InitializeCriticalSection(&g_timer.cs);
  InitializeConditionVariable(&g_timer.wake);
  InitializeCriticalSection(&g_load_cs);
}
static BOOL avrt_load(void) {
  EnterCriticalSection(&g_load_cs);
  if (!g_avrt.tried) {
    const HMODULE module = LoadLibraryW(L"avrt.dll");
    if (module) {
      g_avrt.join = (void *)GetProcAddress(module, "AvSetMmThreadCharacteristicsW");
      g_avrt.leave = (void *)GetProcAddress(module, "AvRevertMmThreadCharacteristics");
      g_avrt.set_priority = (void *)GetProcAddress(module, "AvSetMmThreadPriority");
    }
    g_avrt.tried = 1;
  }
  LeaveCriticalSection(&g_load_cs);
  return g_avrt.join && g_avrt.leave && g_avrt.set_priority;
}
static BOOL user32_load(void) {
  EnterCriticalSection(&g_load_cs);
  if (!g_user32.tried) {
    const HMODULE module = LoadLibraryW(L"user32.dll");
    if (module) {
      g_user32.wait = (void *)GetProcAddress(module, "MsgWaitForMultipleObjects");
      g_user32.peek = (void *)GetProcAddress(module, "PeekMessageW");
      g_user32.translate = (void *)GetProcAddress(module, "TranslateMessage");
      g_user32.dispatch = (void *)GetProcAddress(module, "DispatchMessageW");
    }
    g_user32.tried = 1;
  }
  LeaveCriticalSection(&g_load_cs);
  return g_user32.wait && g_user32.peek && g_user32.translate && g_user32.dispatch;
}

/* ---- A queue's life ---- */

static void queue_release(Queue *q);
static HRESULT user_queue_unlock(DWORD id);

static Queue *queue_new(int type, DWORD max_threads) {
  Queue *q = mf_calloc(sizeof *q);
  if (!q) return NULL;
  q->ref = 1;
  q->type = type;
  q->max_threads = max_threads;
  InitializeCriticalSection(&q->cs);
  InitializeConditionVariable(&q->wake);
  if (type == QUEUE_WINDOW && !(q->wake_event = CreateEventW(NULL, FALSE, FALSE, NULL))) {
    DeleteCriticalSection(&q->cs);
    mf_free(q);
    return NULL;
  }
  return q;
}
static void queue_addref(Queue *q) { InterlockedIncrement(&q->ref); }
static void queue_release(Queue *q) {
  if (InterlockedDecrement(&q->ref)) return;
  Queue *target = q->target;
  if (q->wake_event) CloseHandle(q->wake_event);
  DeleteCriticalSection(&q->cs);
  mf_free(q);
  if (target) {
    /* (a serial queue held its target locked: MFAllocateSerialWorkQueue) */
    const DWORD target_id = target->id;
    queue_release(target);
    user_queue_unlock(target_id);
  }
}
static void work_item_free(WorkItem *item) {
  if (item->result) IMFAsyncResult_Release(item->result);
  if (item->serial) queue_release(item->serial);
  mf_free(item);
}
/* The next item, the higher priorities first. The queue's lock is held. */
static WorkItem *queue_pop(Queue *q) {
  for (int p = 0; p < PRIORITIES; ++p) {
    WorkItem *item = q->first[p];
    if (!item) continue;
    if (!(q->first[p] = item->next)) q->last[p] = NULL;
    --q->queued;
    item->next = NULL;
    return item;
  }
  return NULL;
}
static DWORD WINAPI queue_thread(void *context);
/* Appends an item (the queue owns it from here, also when this fails). A queue with threads wakes one, or starts one when all are busy; a serial queue has
 * its target run it unless that is already arranged. */
static HRESULT queue_push(Queue *q, WorkItem *item, int priority) {
  BOOL pump = FALSE;
  HRESULT hr = S_OK;
  EnterCriticalSection(&q->cs);
  if (q->stopping) hr = MF_E_SHUTDOWN;
  else {
    if (q->last[priority]) q->last[priority]->next = item;
    else q->first[priority] = item;
    q->last[priority] = item;
    ++q->queued;
    if (q->type == QUEUE_SERIAL) {
      pump = !q->serial_running;
      q->serial_running = TRUE;
    } else {
      if (q->queued > q->idle_threads && q->thread_count < q->max_threads) {
        queue_addref(q);
        HANDLE thread = CreateThread(NULL, 0, queue_thread, q, 0, &q->thread_ids[q->thread_count]);
        if (thread) q->threads[q->thread_count++] = thread;
        else {
          InterlockedDecrement(&q->ref);      /* (not the last: the caller holds one) */
          if (!q->thread_count) {
            /* (no thread will ever run it: the item is taken back) */
            WorkItem **link = &q->first[priority];
            while (*link != item) link = &(*link)->next;
            *link = NULL;
            q->last[priority] = NULL;
            for (WorkItem *i = q->first[priority]; i; i = i->next) q->last[priority] = i;
            --q->queued;
            hr = E_OUTOFMEMORY;
          }
        }
      }
      if (q->wake_event) SetEvent(q->wake_event);
      else WakeConditionVariable(&q->wake);
    }
  }
  LeaveCriticalSection(&q->cs);
  if (FAILED(hr)) {
    work_item_free(item);
    return hr;
  }
  if (pump) {
    WorkItem *turn = mf_calloc(sizeof *turn);
    if (turn) {
      turn->serial = q;
      queue_addref(q);
      hr = queue_push(q->target, turn, PRIORITY_NORMAL);
    } else hr = E_OUTOFMEMORY;
    if (FAILED(hr)) {
      /* (the target is gone: the serial queue cannot run anything any more) */
      EnterCriticalSection(&q->cs);
      q->serial_running = FALSE;
      LeaveCriticalSection(&q->cs);
    }
  }
  return hr;
}
/* Stops a queue: nothing more is accepted, what waits is dropped, and the threads end when they have finished what they are running. */
static void queue_stop(Queue *q) {
  WorkItem *dropped = NULL;
  EnterCriticalSection(&q->cs);
  q->stopping = TRUE;
  for (WorkItem *item; (item = queue_pop(q));) {
    item->next = dropped;
    dropped = item;
  }
  if (q->wake_event) SetEvent(q->wake_event);
  WakeAllConditionVariable(&q->wake);
  LeaveCriticalSection(&q->cs);
  while (dropped) {
    WorkItem *next = dropped->next;
    work_item_free(dropped);
    dropped = next;
  }
}
/* Waits for a stopped queue's threads (but not for the calling thread, when a callback stops its own queue), for at most five seconds: a callback that never
 * returns does not hang the caller. The threads end by themselves either way. */
static void queue_join(Queue *q) {
  HANDLE threads[QUEUE_MAX_THREADS];
  DWORD count = 0;
  const DWORD self = GetCurrentThreadId();
  EnterCriticalSection(&q->cs);
  for (DWORD i = 0; i < q->thread_count; ++i) {
    if (q->thread_ids[i] != self) threads[count++] = q->threads[i];
    else CloseHandle(q->threads[i]);
  }
  q->thread_count = 0;
  LeaveCriticalSection(&q->cs);
  if (count) WaitForMultipleObjects(count, threads, TRUE, 5000);
  for (DWORD i = 0; i < count; ++i) CloseHandle(threads[i]);
}

/* What a thread of a queue remembers about its membership of a scheduler class. */
typedef struct ThreadClass {
  HANDLE handle;
  DWORD generation;
} ThreadClass;
/* Has the thread join (or leave) the class its queue is registered for, if that changed since it last looked. */
static void thread_follow_class(Queue *q, ThreadClass *state) {
  WCHAR class_name[MMCSS_CLASS_CHARS];
  EnterCriticalSection(&q->cs);
  const DWORD generation = q->mmcss_generation;
  DWORD task_id = q->mmcss_task_id;
  const LONG priority = q->mmcss_priority;
  memcpy(class_name, q->mmcss_class, sizeof class_name);
  LeaveCriticalSection(&q->cs);
  if (generation == state->generation) return;
  state->generation = generation;
  if (!avrt_load()) return;
  if (state->handle) {
    g_avrt.leave(state->handle);
    state->handle = NULL;
  }
  if (class_name[0] && (state->handle = g_avrt.join(class_name, &task_id)))
    g_avrt.set_priority(state->handle, priority < -2 ? -2 : priority > 2 ? 2 : (int)priority);
}

static void run_result(IMFAsyncResult *result) {
  IMFAsyncCallback *callback = ((MFASYNCRESULT *)result)->pCallback;
  if (callback) IMFAsyncCallback_Invoke(callback, result);
}
/* Runs one item of a serial queue on this thread, and has the target queue run the next when there is one. */
static void run_serial_turn(Queue *serial) {
  EnterCriticalSection(&serial->cs);
  WorkItem *item = queue_pop(serial);
  LeaveCriticalSection(&serial->cs);
  if (item) {
    if (item->result) run_result(item->result);
    work_item_free(item);
  }
  BOOL more;
  EnterCriticalSection(&serial->cs);
  more = serial->queued && !serial->stopping;
  if (!more) serial->serial_running = FALSE;
  LeaveCriticalSection(&serial->cs);
  if (more) {
    WorkItem *turn = mf_calloc(sizeof *turn);
    HRESULT hr = E_OUTOFMEMORY;
    if (turn) {
      turn->serial = serial;
      queue_addref(serial);
      hr = queue_push(serial->target, turn, PRIORITY_NORMAL);
    }
    if (FAILED(hr)) {
      EnterCriticalSection(&serial->cs);
      serial->serial_running = FALSE;
      LeaveCriticalSection(&serial->cs);
    }
  }
}
static DWORD WINAPI queue_thread(void *context) {
  Queue *q = context;
  ThreadClass thread_class = {NULL, 0};
  HMODULE module = NULL;
  /* (the library stays loaded while its thread runs) */
  GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, (LPCWSTR)(void *)queue_thread, &module);
  const BOOL pump = q->type == QUEUE_WINDOW && user32_load();
  for (;;) {
    WorkItem *item;
    BOOL stopping;
    EnterCriticalSection(&q->cs);
    if (!q->wake_event) {
      while (!q->queued && !q->stopping) {
        ++q->idle_threads;
        SleepConditionVariableCS(&q->wake, &q->cs, INFINITE);
        --q->idle_threads;
      }
    }
    item = queue_pop(q);
    stopping = q->stopping;
    LeaveCriticalSection(&q->cs);
    if (item) {
      thread_follow_class(q, &thread_class);
      if (item->serial) run_serial_turn(item->serial);
      else if (item->result) run_result(item->result);
      work_item_free(item);
      continue;
    }
    if (stopping) break;
    /* (a window queue: wait for an item or a message, and dispatch the messages) */
    if (pump) {
      if (g_user32.wait(1, &q->wake_event, FALSE, INFINITE, QS_ALLINPUT) == WAIT_OBJECT_0 + 1) {
        MSG message;
        while (g_user32.peek(&message, NULL, 0, 0, PM_REMOVE)) {
          g_user32.translate(&message);
          g_user32.dispatch(&message);
        }
      }
    } else WaitForSingleObject(q->wake_event, INFINITE);
  }
  if (thread_class.handle && avrt_load()) g_avrt.leave(thread_class.handle);
  queue_release(q);
  if (module) FreeLibraryAndExitThread(module, 0);
  return 0;
}

/* ---- The tables ---- */

static DWORD pool_threads(void) {
  SYSTEM_INFO info;
  GetSystemInfo(&info);
  const DWORD cpus = info.dwNumberOfProcessors;
  return cpus < 4 ? 4 : cpus > QUEUE_MAX_THREADS ? QUEUE_MAX_THREADS : cpus;
}
/* The queue of an identifier, with a reference for the caller. */
static HRESULT queue_grab(DWORD id, Queue **out) {
  HRESULT hr = S_OK;
  Queue *q = NULL;
  *out = NULL;
  EnterCriticalSection(&g_queues.cs);
  if (!g_queues.running) hr = MF_E_SHUTDOWN;
  else if (!(id & MFASYNC_CALLBACK_QUEUE_PRIVATE_MASK)) {
    if (id == MFASYNC_CALLBACK_QUEUE_UNDEFINED || id >= SYSTEM_QUEUES || id == 6) hr = MF_E_INVALID_WORKQUEUE;
    else if (!(q = g_queues.system[id])) {
      const BOOL pool = id == MFASYNC_CALLBACK_QUEUE_MULTITHREADED || id == MFASYNC_CALLBACK_QUEUE_LONG_FUNCTION;
      if (!(q = queue_new(pool ? QUEUE_MULTITHREADED : QUEUE_STANDARD, pool ? pool_threads() : 1))) hr = E_OUTOFMEMORY;
      else {
        q->id = id;
        memcpy(q->mmcss_class, g_queues.mmcss_class, sizeof q->mmcss_class);
        q->mmcss_task_id = g_queues.mmcss_task_id;
        q->mmcss_priority = g_queues.mmcss_priority;
        q->mmcss_generation = q->mmcss_class[0] != 0;
        g_queues.system[id] = q;
      }
    }
  } else {
    const DWORD slot = (id >> 16) - 1;
    if (slot >= USER_QUEUES || !g_queues.user[slot].queue || g_queues.user[slot].generation != (WORD)id) hr = MF_E_INVALID_WORKQUEUE;
    else q = g_queues.user[slot].queue;
  }
  if (SUCCEEDED(hr)) {
    queue_addref(q);
    *out = q;
  }
  LeaveCriticalSection(&g_queues.cs);
  return hr;
}
/* Enters a new queue into the table of the program's queues, locked once; the table's reference is the caller's `q`. */
static HRESULT user_queue_register(Queue *q, DWORD *id) {
  HRESULT hr = E_OUTOFMEMORY;
  EnterCriticalSection(&g_queues.cs);
  if (!g_queues.running) hr = MF_E_SHUTDOWN;
  else {
    for (DWORD slot = 0; slot < USER_QUEUES; ++slot) {
      if (g_queues.user[slot].queue) continue;
      g_queues.user[slot].queue = q;
      q->id = (slot + 1) << 16 | g_queues.user[slot].generation;
      q->locks = 1;
      *id = q->id;
      hr = S_OK;
      break;
    }
  }
  LeaveCriticalSection(&g_queues.cs);
  return hr;
}
static HRESULT user_queue_lock(DWORD id) {
  HRESULT hr = S_OK;
  if (!(id & MFASYNC_CALLBACK_QUEUE_PRIVATE_MASK)) return S_OK;      /* (the platform's queues need no lock) */
  EnterCriticalSection(&g_queues.cs);
  const DWORD slot = (id >> 16) - 1;
  if (slot >= USER_QUEUES || !g_queues.user[slot].queue || g_queues.user[slot].generation != (WORD)id) hr = MF_E_INVALID_WORKQUEUE;
  else ++g_queues.user[slot].queue->locks;
  LeaveCriticalSection(&g_queues.cs);
  return hr;
}
static HRESULT user_queue_unlock(DWORD id) {
  Queue *ended = NULL;
  HRESULT hr = S_OK;
  if (!(id & MFASYNC_CALLBACK_QUEUE_PRIVATE_MASK)) return S_OK;
  EnterCriticalSection(&g_queues.cs);
  const DWORD slot = (id >> 16) - 1;
  if (slot >= USER_QUEUES || !g_queues.user[slot].queue || g_queues.user[slot].generation != (WORD)id) hr = MF_E_INVALID_WORKQUEUE;
  else if (--g_queues.user[slot].queue->locks == 0) {
    ended = g_queues.user[slot].queue;
    g_queues.user[slot].queue = NULL;
    ++g_queues.user[slot].generation;      /* (the identifier is not this slot's next queue's) */
  }
  LeaveCriticalSection(&g_queues.cs);
  if (ended) {
    queue_stop(ended);
    queue_join(ended);
    queue_release(ended);
  }
  return hr;
}

/* Puts a result on a queue: what every MFPutWorkItem* comes to. */
static HRESULT queue_put(DWORD id, LONG priority, IMFAsyncResult *result) {
  Queue *q;
  HRESULT hr;
  if (!result) return E_INVALIDARG;
  if (FAILED(hr = queue_grab(id, &q))) return hr;
  WorkItem *item = mf_calloc(sizeof *item);
  if (!item) hr = E_OUTOFMEMORY;
  else {
    item->result = result;
    IMFAsyncResult_AddRef(result);
    hr = queue_push(q, item, priority > 0 ? PRIORITY_HIGH : priority < 0 ? PRIORITY_LOW : PRIORITY_NORMAL);
  }
  queue_release(q);
  return hr;
}
/* As invoke_callback (the queue the callback asks for), with a priority. */
static HRESULT invoke_callback_with_priority(IMFAsyncResult *result, LONG priority) {
  MFASYNCRESULT *data = (MFASYNCRESULT *)result;
  DWORD flags = 0, queue = MFASYNC_CALLBACK_QUEUE_STANDARD;
  if (!data->pCallback) return E_INVALIDARG;
  if (FAILED(IMFAsyncCallback_GetParameters(data->pCallback, &flags, &queue))) queue = MFASYNC_CALLBACK_QUEUE_STANDARD;
  HRESULT hr = queue_put(queue, priority, result);
  if (hr == MF_E_INVALID_WORKQUEUE && queue != MFASYNC_CALLBACK_QUEUE_STANDARD) hr = queue_put(MFASYNC_CALLBACK_QUEUE_STANDARD, priority, result);
  return hr;
}

/* ---- The timer thread: scheduled items and periodic callbacks ---- */

static DWORD WINAPI timer_thread(void *context) {
  HMODULE module = NULL;
  (void)context;
  GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, (LPCWSTR)(void *)timer_thread, &module);
  EnterCriticalSection(&g_timer.cs);
  while (!g_timer.stop) {
    LONGLONG now = MFGetSystemTime();
    /* The scheduled items whose time has come, in order. */
    ScheduledItem *due = NULL, **due_end = &due;
    while (g_timer.scheduled && g_timer.scheduled->due <= now) {
      ScheduledItem *item = g_timer.scheduled;
      g_timer.scheduled = item->next;
      item->next = NULL;
      *due_end = item;
      due_end = &item->next;
    }
    /* The periodic callbacks, when a period has passed: each is held by a reference while it is called outside the lock. */
    PeriodicCallback **calls = NULL;
    DWORD call_count = 0;
    if (g_timer.periodic && now >= g_timer.next_tick) {
      DWORD count = 0;
      for (PeriodicCallback *p = g_timer.periodic; p; p = p->next) ++count;
      if ((calls = mf_realloc_array(NULL, count, sizeof *calls))) {
        for (PeriodicCallback *p = g_timer.periodic; p; p = p->next) {
          ++p->ref;
          calls[call_count++] = p;
        }
      }
      g_timer.next_tick += TIMER_PERIOD_MS * 10000ll;
      if (g_timer.next_tick <= now) g_timer.next_tick = now + TIMER_PERIOD_MS * 10000ll;      /* (a late tick is not made up for) */
    }
    if (due || call_count) {
      LeaveCriticalSection(&g_timer.cs);
      while (due) {
        ScheduledItem *next = due->next;
        invoke_callback(due->result);
        IMFAsyncResult_Release(due->result);
        mf_free(due);
        due = next;
      }
      for (DWORD i = 0; i < call_count; ++i)
        if (!calls[i]->removed) calls[i]->callback(calls[i]->context);
      EnterCriticalSection(&g_timer.cs);
      PeriodicCallback *dead = NULL;
      for (DWORD i = 0; i < call_count; ++i) {
        if (--calls[i]->ref == 0) {
          calls[i]->next = dead;
          dead = calls[i];
        }
      }
      mf_free(calls);
      if (dead) {
        LeaveCriticalSection(&g_timer.cs);
        while (dead) {
          PeriodicCallback *next = dead->next;
          if (dead->context) IUnknown_Release(dead->context);
          mf_free(dead);
          dead = next;
        }
        EnterCriticalSection(&g_timer.cs);
      }
      continue;
    }
    mf_free(calls);
    /* Sleep until the next thing is due (or something is added). */
    LONGLONG next = 0x7fffffffffffffffll;
    if (g_timer.scheduled) next = g_timer.scheduled->due;
    if (g_timer.periodic && g_timer.next_tick < next) next = g_timer.next_tick;
    DWORD sleep_ms = INFINITE;
    if (next != 0x7fffffffffffffffll) {
      const LONGLONG wait = next > now ? (next - now + 9999) / 10000 : 0;
      sleep_ms = wait > 0x7ffffffe ? 0x7ffffffe : (DWORD)wait;
    }
    SleepConditionVariableCS(&g_timer.wake, &g_timer.cs, sleep_ms);
  }
  LeaveCriticalSection(&g_timer.cs);
  if (module) FreeLibraryAndExitThread(module, 0);
  return 0;
}
/* Starts the timer thread if it is not running. g_timer.cs is held. */
static BOOL timer_start(void) {
  if (g_timer.thread) return TRUE;
  g_timer.stop = FALSE;
  g_timer.thread = CreateThread(NULL, 0, timer_thread, NULL, 0, &g_timer.thread_id);
  return g_timer.thread != NULL;
}

static void CALLBACK waiting_item_fired(void *context, BOOLEAN timed_out) {
  WaitingItem *item = context;
  BOOL mine = FALSE;
  (void)timed_out;
  EnterCriticalSection(&g_timer.cs);
  if (!item->done) {
    item->done = mine = TRUE;
    for (WaitingItem **link = &g_timer.waiting; *link; link = &(*link)->next) {
      if (*link != item) continue;
      *link = item->next;
      break;
    }
  }
  LeaveCriticalSection(&g_timer.cs);
  if (!mine) return;      /* (cancelled: the canceller finishes the item when this has returned) */
  invoke_callback_with_priority(item->result, item->priority);
  IMFAsyncResult_Release(item->result);
  UnregisterWaitEx(item->wait, NULL);      /* (from the wait's own callback: it goes when this returns) */
  mf_free(item);
}
/* Finishes a waiting item the caller took off the list with `done` set. */
static void waiting_item_cancel(WaitingItem *item) {
  if (item->wait) UnregisterWaitEx(item->wait, INVALID_HANDLE_VALUE);      /* (waits for a callback that is running: it does nothing, having found `done`) */
  IMFAsyncResult_Release(item->result);
  mf_free(item);
}

/* ---- The platform's start and stop ---- */

static void queues_start(void) {
  EnterCriticalSection(&g_queues.cs);
  g_queues.running = TRUE;
  LeaveCriticalSection(&g_queues.cs);
}
static void queues_stop(void) {
  Queue *stopped[SYSTEM_QUEUES + USER_QUEUES];
  DWORD count = 0;
  EnterCriticalSection(&g_queues.cs);
  g_queues.running = FALSE;
  for (DWORD i = 0; i < SYSTEM_QUEUES; ++i) {
    if (g_queues.system[i]) stopped[count++] = g_queues.system[i];
    g_queues.system[i] = NULL;
  }
  for (DWORD i = 0; i < USER_QUEUES; ++i) {
    if (g_queues.user[i].queue) {
      stopped[count++] = g_queues.user[i].queue;
      ++g_queues.user[i].generation;
    }
    g_queues.user[i].queue = NULL;
  }
  g_queues.mmcss_class[0] = 0;
  g_queues.mmcss_task_id = 0;
  LeaveCriticalSection(&g_queues.cs);
  /* The timer: its thread, and everything that waits on it. */
  EnterCriticalSection(&g_timer.cs);
  ScheduledItem *scheduled = g_timer.scheduled;
  WaitingItem *waiting = g_timer.waiting;
  PeriodicCallback *periodic = g_timer.periodic, *dead = NULL;
  HANDLE thread = g_timer.thread;
  const BOOL self = g_timer.thread_id == GetCurrentThreadId();
  g_timer.scheduled = NULL;
  g_timer.waiting = NULL;
  g_timer.periodic = NULL;
  g_timer.thread = NULL;
  g_timer.stop = TRUE;
  for (WaitingItem *item = waiting; item; item = item->next) item->done = TRUE;
  while (periodic) {
    PeriodicCallback *next = periodic->next;
    periodic->removed = TRUE;
    if (--periodic->ref == 0) {
      periodic->next = dead;
      dead = periodic;
    }
    periodic = next;
  }
  LeaveCriticalSection(&g_timer.cs);
  WakeAllConditionVariable(&g_timer.wake);
  if (thread) {
    if (!self) WaitForSingleObject(thread, 5000);
    CloseHandle(thread);
  }
  while (scheduled) {
    ScheduledItem *next = scheduled->next;
    IMFAsyncResult_Release(scheduled->result);
    mf_free(scheduled);
    scheduled = next;
  }
  while (waiting) {
    WaitingItem *next = waiting->next;
    waiting_item_cancel(waiting);
    waiting = next;
  }
  while (dead) {
    PeriodicCallback *next = dead->next;
    if (dead->context) IUnknown_Release(dead->context);
    mf_free(dead);
    dead = next;
  }
  for (DWORD i = 0; i < count; ++i) queue_stop(stopped[i]);
  for (DWORD i = 0; i < count; ++i) {
    queue_join(stopped[i]);
    queue_release(stopped[i]);
  }
}

/* ---- The exports ---- */

EXPORT HRESULT WINAPI MFAllocateWorkQueueEx(MFASYNC_WORKQUEUE_TYPE type, DWORD *id) {
  HRESULT hr;
  if (!id) return E_POINTER;
  *id = 0;
  if (type != MF_STANDARD_WORKQUEUE && type != MF_WINDOW_WORKQUEUE && type != MF_MULTITHREADED_WORKQUEUE) return E_INVALIDARG;
  if (!platform_running()) return MF_E_SHUTDOWN;
  Queue *q = queue_new(type == MF_WINDOW_WORKQUEUE ? QUEUE_WINDOW : type == MF_MULTITHREADED_WORKQUEUE ? QUEUE_MULTITHREADED : QUEUE_STANDARD,
                       type == MF_MULTITHREADED_WORKQUEUE ? pool_threads() : 1);
  if (!q) return E_OUTOFMEMORY;
  if (FAILED(hr = user_queue_register(q, id))) queue_release(q);
  return hr;
}
EXPORT HRESULT WINAPI MFAllocateWorkQueue(DWORD *id) { return MFAllocateWorkQueueEx(MF_STANDARD_WORKQUEUE, id); }
/* A queue that runs its items one after the other on the queue `target` (which may be a serial queue itself). */
EXPORT HRESULT WINAPI MFAllocateSerialWorkQueue(DWORD target, DWORD *id) {
  Queue *target_queue;
  HRESULT hr;
  if (!id) return E_POINTER;
  *id = 0;
  if (FAILED(hr = queue_grab(target, &target_queue))) return hr;
  if (FAILED(hr = user_queue_lock(target))) {
    queue_release(target_queue);
    return hr;
  }
  Queue *q = queue_new(QUEUE_SERIAL, 0);
  if (!q) {
    queue_release(target_queue);
    user_queue_unlock(target);
    return E_OUTOFMEMORY;
  }
  q->target = target_queue;      /* (with the reference and the lock taken above: both go when the serial queue does) */
  if (FAILED(hr = user_queue_register(q, id))) queue_release(q);
  return hr;
}
EXPORT HRESULT WINAPI MFLockWorkQueue(DWORD id) {
  if (!platform_running()) return MF_E_SHUTDOWN;
  return user_queue_lock(id);
}
EXPORT HRESULT WINAPI MFUnlockWorkQueue(DWORD id) { return user_queue_unlock(id); }

EXPORT HRESULT WINAPI MFPutWorkItemEx2(DWORD queue, LONG priority, IMFAsyncResult *result) {
  if (!platform_running()) return MF_E_SHUTDOWN;
  if (!result || !((MFASYNCRESULT *)result)->pCallback) return E_INVALIDARG;
  return queue_put(queue, priority, result);
}
EXPORT HRESULT WINAPI MFPutWorkItemEx(DWORD queue, IMFAsyncResult *result) { return MFPutWorkItemEx2(queue, 0, result); }
EXPORT HRESULT WINAPI MFPutWorkItem2(DWORD queue, LONG priority, IMFAsyncCallback *callback, IUnknown *state) {
  IMFAsyncResult *result;
  HRESULT hr;
  if (!platform_running()) return MF_E_SHUTDOWN;
  if (!callback) return E_INVALIDARG;
  if (FAILED(hr = MFCreateAsyncResult(NULL, callback, state, &result))) return hr;
  hr = queue_put(queue, priority, result);
  IMFAsyncResult_Release(result);
  return hr;
}
EXPORT HRESULT WINAPI MFPutWorkItem(DWORD queue, IMFAsyncCallback *callback, IUnknown *state) { return MFPutWorkItem2(queue, 0, callback, state); }

/* The callback is invoked (as MFInvokeCallback does) once -timeout milliseconds have passed; a timeout of zero or more is at once. The key cancels it. */
EXPORT HRESULT WINAPI MFScheduleWorkItemEx(IMFAsyncResult *result, INT64 timeout, MFWORKITEM_KEY *key) {
  if (key) *key = 0;
  if (!platform_running()) return MF_E_SHUTDOWN;
  if (!result || !((MFASYNCRESULT *)result)->pCallback) return E_INVALIDARG;
  ScheduledItem *item = mf_calloc(sizeof *item);
  if (!item) return E_OUTOFMEMORY;
  const LONGLONG now = MFGetSystemTime();
  /* (a delay too long for the clock is as long as the clock goes) */
  const LONGLONG delay = timeout >= 0 ? 0 : timeout < -0x7fffffffffffffffll / 20000 ? 0x7fffffffffffffffll / 2 : -timeout * 10000;
  item->due = now + delay;
  item->result = result;
  IMFAsyncResult_AddRef(result);
  EnterCriticalSection(&g_timer.cs);
  if (!timer_start()) {
    LeaveCriticalSection(&g_timer.cs);
    IMFAsyncResult_Release(result);
    mf_free(item);
    return E_OUTOFMEMORY;
  }
  item->key = KEY_SCHEDULED | ++g_timer.next_key;
  if (key) *key = item->key;
  ScheduledItem **link = &g_timer.scheduled;
  while (*link && (*link)->due <= item->due) link = &(*link)->next;
  item->next = *link;
  *link = item;
  LeaveCriticalSection(&g_timer.cs);
  WakeAllConditionVariable(&g_timer.wake);
  return S_OK;
}
EXPORT HRESULT WINAPI MFScheduleWorkItem(IMFAsyncCallback *callback, IUnknown *state, INT64 timeout, MFWORKITEM_KEY *key) {
  IMFAsyncResult *result;
  HRESULT hr;
  if (key) *key = 0;
  if (!platform_running()) return MF_E_SHUTDOWN;
  if (!callback) return E_INVALIDARG;
  if (FAILED(hr = MFCreateAsyncResult(NULL, callback, state, &result))) return hr;
  hr = MFScheduleWorkItemEx(result, timeout, key);
  IMFAsyncResult_Release(result);
  return hr;
}
/* The callback is invoked when the event is signalled. Without an event the item only waits to be cancelled. */
EXPORT HRESULT WINAPI MFPutWaitingWorkItem(HANDLE event, LONG priority, IMFAsyncResult *result, MFWORKITEM_KEY *key) {
  HRESULT hr = S_OK;
  if (key) *key = 0;
  if (!platform_running()) return MF_E_SHUTDOWN;
  if (!result || !((MFASYNCRESULT *)result)->pCallback) return E_INVALIDARG;
  WaitingItem *item = mf_calloc(sizeof *item);
  if (!item) return E_OUTOFMEMORY;
  item->priority = priority;
  item->result = result;
  IMFAsyncResult_AddRef(result);
  /* (the lock is held over the registration: a wait that fires at once finds the item whole and on the list) */
  EnterCriticalSection(&g_timer.cs);
  item->key = KEY_WAITING | ++g_timer.next_key;
  if (event && !RegisterWaitForSingleObject(&item->wait, event, waiting_item_fired, item, INFINITE, WT_EXECUTEONLYONCE)) hr = HRESULT_FROM_WIN32(GetLastError());
  if (SUCCEEDED(hr)) {
    item->next = g_timer.waiting;
    g_timer.waiting = item;
    if (key) *key = item->key;
  }
  LeaveCriticalSection(&g_timer.cs);
  if (FAILED(hr)) {
    IMFAsyncResult_Release(result);
    mf_free(item);
  }
  return hr;
}
/* Cancels a scheduled or waiting item that has not been invoked yet: MF_E_NOT_FOUND for a key that is none (any more). */
EXPORT HRESULT WINAPI MFCancelWorkItem(MFWORKITEM_KEY key) {
  ScheduledItem *scheduled = NULL;
  WaitingItem *waiting = NULL;
  EnterCriticalSection(&g_timer.cs);
  for (ScheduledItem **link = &g_timer.scheduled; *link; link = &(*link)->next) {
    if ((*link)->key != key) continue;
    scheduled = *link;
    *link = scheduled->next;
    break;
  }
  for (WaitingItem **link = &g_timer.waiting; !scheduled && *link; link = &(*link)->next) {
    if ((*link)->key != key) continue;
    waiting = *link;
    *link = waiting->next;
    waiting->done = TRUE;
    break;
  }
  LeaveCriticalSection(&g_timer.cs);
  if (scheduled) {
    IMFAsyncResult_Release(scheduled->result);
    mf_free(scheduled);
    return S_OK;
  }
  if (waiting) {
    waiting_item_cancel(waiting);
    return S_OK;
  }
  return MF_E_NOT_FOUND;
}

EXPORT HRESULT WINAPI MFGetTimerPeriodicity(DWORD *period) {
  if (!period) return E_INVALIDARG;
  *period = TIMER_PERIOD_MS;
  return S_OK;
}
/* The callback is called with the context on the timer thread every MFGetTimerPeriodicity milliseconds until it is removed. */
EXPORT HRESULT WINAPI MFAddPeriodicCallback(MFPERIODICCALLBACK callback, IUnknown *context, DWORD *key) {
  if (key) *key = 0;
  if (!platform_running()) return MF_E_SHUTDOWN;
  if (!callback) return E_INVALIDARG;
  PeriodicCallback *entry = mf_calloc(sizeof *entry);
  if (!entry) return E_OUTOFMEMORY;
  entry->callback = callback;
  entry->ref = 1;
  if ((entry->context = context)) IUnknown_AddRef(context);
  EnterCriticalSection(&g_timer.cs);
  if (!timer_start()) {
    LeaveCriticalSection(&g_timer.cs);
    if (context) IUnknown_Release(context);
    mf_free(entry);
    return E_OUTOFMEMORY;
  }
  if (!++g_timer.next_periodic_key) ++g_timer.next_periodic_key;
  entry->key = g_timer.next_periodic_key;
  if (key) *key = entry->key;
  if (!g_timer.periodic) g_timer.next_tick = MFGetSystemTime() + TIMER_PERIOD_MS * 10000ll;
  entry->next = g_timer.periodic;
  g_timer.periodic = entry;
  LeaveCriticalSection(&g_timer.cs);
  WakeAllConditionVariable(&g_timer.wake);
  return S_OK;
}
EXPORT HRESULT WINAPI MFRemovePeriodicCallback(DWORD key) {
  PeriodicCallback *removed = NULL;
  BOOL dead = FALSE;
  EnterCriticalSection(&g_timer.cs);
  for (PeriodicCallback **link = &g_timer.periodic; *link; link = &(*link)->next) {
    if ((*link)->key != key) continue;
    removed = *link;
    *link = removed->next;
    removed->removed = TRUE;
    dead = --removed->ref == 0;      /* (else a tick is calling it: the tick frees it) */
    break;
  }
  LeaveCriticalSection(&g_timer.cs);
  if (!removed) return MF_E_NOT_FOUND;
  if (dead) {
    if (removed->context) IUnknown_Release(removed->context);
    mf_free(removed);
  }
  return S_OK;
}

/* ---- The Multimedia Class Scheduler ---- */

/* Whether the scheduler knows the class, and the task identifier it gives (for 0: a new one): the calling thread joins and leaves. */
static HRESULT mmcss_probe(const WCHAR *class_name, DWORD *task_id) {
  if (!class_name || !task_id) return E_INVALIDARG;
  if (wide_length(class_name) >= MMCSS_CLASS_CHARS) return E_INVALIDARG;
  if (!avrt_load()) return E_NOTIMPL;      /* (no avrt.dll: there is no scheduler to register with) */
  const HANDLE handle = g_avrt.join(class_name, task_id);
  if (!handle) {
    const DWORD error = GetLastError();
    return error ? HRESULT_FROM_WIN32(error) : E_FAIL;
  }
  g_avrt.leave(handle);
  return S_OK;
}
static void queue_set_class(Queue *q, const WCHAR *class_name, DWORD task_id, LONG priority) {
  EnterCriticalSection(&q->cs);
  memset(q->mmcss_class, 0, sizeof q->mmcss_class);
  if (class_name) memcpy(q->mmcss_class, class_name, wide_length(class_name) * sizeof(WCHAR));
  q->mmcss_task_id = class_name ? task_id : 0;
  q->mmcss_priority = class_name ? priority : 0;
  ++q->mmcss_generation;
  LeaveCriticalSection(&q->cs);
}
/* What a registration's result carries to MFEndRegisterWorkQueueWithMMCSS: the task identifier. */
typedef struct MmcssOutcome {
  IUnknown IUnknown_iface;
  LONG ref;
  DWORD task_id;
} MmcssOutcome;
static HRESULT WINAPI outcome_QueryInterface(IUnknown *iface, REFIID riid, void **out) {
  if (!out) return E_POINTER;
  if (guid_equal(riid, &IID_IUnknown)) {
    *out = iface;
    IUnknown_AddRef(iface);
    return S_OK;
  }
  *out = NULL;
  return E_NOINTERFACE;
}
static ULONG WINAPI outcome_AddRef(IUnknown *iface) { return (ULONG)InterlockedIncrement(&CONTAINING_RECORD(iface, MmcssOutcome, IUnknown_iface)->ref); }
static ULONG WINAPI outcome_Release(IUnknown *iface) {
  MmcssOutcome *me = CONTAINING_RECORD(iface, MmcssOutcome, IUnknown_iface);
  const LONG ref = InterlockedDecrement(&me->ref);
  if (!ref) mf_free(me);
  return (ULONG)ref;
}
static const IUnknownVtbl outcome_vtbl = {outcome_QueryInterface, outcome_AddRef, outcome_Release};

/* Registers (class_name) or unregisters (NULL) a queue and has the callback invoked on that queue: its thread has joined or left the class by then. */
static HRESULT mmcss_change(DWORD id, const WCHAR *class_name, DWORD task_id, LONG priority, IMFAsyncCallback *callback, IUnknown *state) {
  IMFAsyncResult *result = NULL;
  Queue *q;
  HRESULT hr;
  if (!platform_running()) return MF_E_SHUTDOWN;
  if (!callback) return E_INVALIDARG;
  if (class_name && FAILED(hr = mmcss_probe(class_name, &task_id))) return hr;
  if (FAILED(hr = queue_grab(id, &q))) return hr;
  MmcssOutcome *outcome = mf_calloc(sizeof *outcome);
  if (!outcome) hr = E_OUTOFMEMORY;
  else {
    outcome->IUnknown_iface.lpVtbl = (void *)&outcome_vtbl;
    outcome->ref = 1;
    outcome->task_id = class_name ? task_id : 0;
    if (SUCCEEDED(hr = MFCreateAsyncResult(&outcome->IUnknown_iface, callback, state, &result))) {
      queue_set_class(q, class_name, task_id, priority);
      WorkItem *item = mf_calloc(sizeof *item);
      if (!item) hr = E_OUTOFMEMORY;
      else {
        item->result = result;
        IMFAsyncResult_AddRef(result);
        hr = queue_push(q, item, PRIORITY_NORMAL);
      }
      IMFAsyncResult_Release(result);
    }
    outcome_Release(&outcome->IUnknown_iface);
  }
  queue_release(q);
  return hr;
}
EXPORT HRESULT WINAPI MFBeginRegisterWorkQueueWithMMCSSEx(DWORD queue, const WCHAR *class_name, DWORD task_id, LONG priority, IMFAsyncCallback *callback, IUnknown *state) {
  if (!class_name) return E_INVALIDARG;
  return mmcss_change(queue, class_name, task_id, priority, callback, state);
}
EXPORT HRESULT WINAPI MFBeginRegisterWorkQueueWithMMCSS(DWORD queue, const WCHAR *class_name, DWORD task_id, IMFAsyncCallback *callback, IUnknown *state) {
  return MFBeginRegisterWorkQueueWithMMCSSEx(queue, class_name, task_id, 0, callback, state);
}
EXPORT HRESULT WINAPI MFEndRegisterWorkQueueWithMMCSS(IMFAsyncResult *result, DWORD *task_id) {
  IUnknown *object = NULL;
  if (!result || !task_id) return E_INVALIDARG;
  *task_id = 0;
  if (SUCCEEDED(IMFAsyncResult_GetObject(result, &object))) {
    if (object->lpVtbl == &outcome_vtbl) *task_id = CONTAINING_RECORD(object, MmcssOutcome, IUnknown_iface)->task_id;
    IUnknown_Release(object);
  }
  return IMFAsyncResult_GetStatus(result);
}
EXPORT HRESULT WINAPI MFBeginUnregisterWorkQueueWithMMCSS(DWORD queue, IMFAsyncCallback *callback, IUnknown *state) {
  return mmcss_change(queue, NULL, 0, 0, callback, state);
}
EXPORT HRESULT WINAPI MFEndUnregisterWorkQueueWithMMCSS(IMFAsyncResult *result) {
  if (!result) return E_INVALIDARG;
  return IMFAsyncResult_GetStatus(result);
}
/* The class a queue is registered for (an empty string for none). *length is the buffer's size in characters on the way in and the characters copied, with
 * the terminator, on the way out; MF_E_BUFFERTOOSMALL with the size needed when the buffer is too small. */
EXPORT HRESULT WINAPI MFGetWorkQueueMMCSSClass(DWORD id, WCHAR *class_name, DWORD *length) {
  Queue *q;
  HRESULT hr;
  if (!length) return E_INVALIDARG;
  if (FAILED(hr = queue_grab(id, &q))) return hr;
  EnterCriticalSection(&q->cs);
  const DWORD needed = (DWORD)wide_length(q->mmcss_class) + 1;
  if (!class_name || *length < needed) hr = MF_E_BUFFERTOOSMALL;
  else memcpy(class_name, q->mmcss_class, needed * sizeof(WCHAR));
  *length = needed;
  LeaveCriticalSection(&q->cs);
  queue_release(q);
  return hr;
}
EXPORT HRESULT WINAPI MFGetWorkQueueMMCSSTaskId(DWORD id, DWORD *task_id) {
  Queue *q;
  HRESULT hr;
  if (!task_id) return E_INVALIDARG;
  *task_id = 0;
  if (FAILED(hr = queue_grab(id, &q))) return hr;
  EnterCriticalSection(&q->cs);
  *task_id = q->mmcss_task_id;
  LeaveCriticalSection(&q->cs);
  queue_release(q);
  return S_OK;
}
EXPORT HRESULT WINAPI MFGetWorkQueueMMCSSPriority(DWORD id, LONG *priority) {
  Queue *q;
  HRESULT hr;
  if (!priority) return E_INVALIDARG;
  *priority = 0;
  if (FAILED(hr = queue_grab(id, &q))) return hr;
  EnterCriticalSection(&q->cs);
  *priority = q->mmcss_priority;
  LeaveCriticalSection(&q->cs);
  queue_release(q);
  return S_OK;
}
/* The platform's own queues join a class: the ones that exist now, and the ones made later. */
EXPORT HRESULT WINAPI MFRegisterPlatformWithMMCSS(const WCHAR *class_name, DWORD *task_id, LONG priority) {
  HRESULT hr;
  if (!platform_running()) return MF_E_SHUTDOWN;
  if (FAILED(hr = mmcss_probe(class_name, task_id))) return hr;
  EnterCriticalSection(&g_queues.cs);
  memset(g_queues.mmcss_class, 0, sizeof g_queues.mmcss_class);
  memcpy(g_queues.mmcss_class, class_name, wide_length(class_name) * sizeof(WCHAR));
  g_queues.mmcss_task_id = *task_id;
  g_queues.mmcss_priority = priority;
  for (DWORD i = 0; i < SYSTEM_QUEUES; ++i)
    if (g_queues.system[i]) queue_set_class(g_queues.system[i], class_name, *task_id, priority);
  LeaveCriticalSection(&g_queues.cs);
  return S_OK;
}
EXPORT HRESULT WINAPI MFUnregisterPlatformFromMMCSS(void) {
  if (!platform_running()) return MF_E_SHUTDOWN;
  EnterCriticalSection(&g_queues.cs);
  g_queues.mmcss_class[0] = 0;
  g_queues.mmcss_task_id = 0;
  g_queues.mmcss_priority = 0;
  for (DWORD i = 0; i < SYSTEM_QUEUES; ++i)
    if (g_queues.system[i]) queue_set_class(g_queues.system[i], NULL, 0, 0);
  LeaveCriticalSection(&g_queues.cs);
  return S_OK;
}
/* The multithreaded queue everybody who names this class and priority shares, locked once more for the caller (MFUnlockWorkQueue gives it back). An empty
 * class is a queue that joins none. */
EXPORT HRESULT WINAPI MFLockSharedWorkQueue(const WCHAR *class_name, LONG priority, DWORD *task_id, DWORD *id) {
  DWORD task = task_id ? *task_id : 0;
  HRESULT hr;
  if (!class_name || !id) return E_INVALIDARG;
  *id = 0;
  if (!platform_running()) return MF_E_SHUTDOWN;
  if (wide_length(class_name) >= MMCSS_CLASS_CHARS) return E_INVALIDARG;
  if (class_name[0] && FAILED(hr = mmcss_probe(class_name, &task))) return hr;
  /* (the search and the making under one lock: two callers at once get one queue) */
  EnterCriticalSection(&g_queues.cs);
  hr = S_FALSE;
  for (DWORD slot = 0; slot < USER_QUEUES && hr == S_FALSE; ++slot) {
    Queue *q = g_queues.user[slot].queue;
    if (!q || !q->shared) continue;
    EnterCriticalSection(&q->cs);
    if (wide_equal_nocase(q->mmcss_class, class_name) && q->mmcss_priority == priority) {
      ++q->locks;
      *id = q->id;
      task = q->mmcss_task_id;
      hr = S_OK;
    }
    LeaveCriticalSection(&q->cs);
  }
  if (hr == S_FALSE) {
    Queue *q = queue_new(QUEUE_MULTITHREADED, pool_threads());
    if (!q) hr = E_OUTOFMEMORY;
    else {
      q->shared = TRUE;
      memcpy(q->mmcss_class, class_name, wide_length(class_name) * sizeof(WCHAR));
      q->mmcss_task_id = class_name[0] ? task : 0;
      q->mmcss_priority = priority;
      q->mmcss_generation = class_name[0] != 0;
      if (FAILED(hr = user_queue_register(q, id))) queue_release(q);
    }
  }
  LeaveCriticalSection(&g_queues.cs);
  if (SUCCEEDED(hr) && task_id) *task_id = task;
  return SUCCEEDED(hr) ? S_OK : hr;
}
