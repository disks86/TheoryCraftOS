# Network architecture: concurrency, fair sharing and latency

How the kernel's network stack (`src/Network`) runs on several cores, shares an interface fairly between connections, and keeps waits short.
The protocol details (IPv4/IPv6, TCP, UDP, DNS, offloads) are in the headers; this is about who runs what, when, and in which order.

## Threads and locks

- **One stack per interface.** `NetworkStackSet` builds a `NetworkStack` for each network interface. Stacks share nothing, so interfaces
  never contend with each other.
- **A service thread per receive queue.** `NetworkStackSet::start_service()` starts a "network" thread for every receive queue of every
  stack (`NetworkStack::receive_queues()`, from `INetworkInterface::receive_queue_count()`: 2 for the 82574 and 4 for the 82576 with RSS,
  else 1).
  - Each thread empties its own queue (`poll_receive(queue)`), and queue 0's thread also runs the stack's control poll (`poll_control()`).
  - The interface's interrupt wakes all of its threads (the interrupt masks itself until `rearm_interrupts()`, so a burst costs one). A
    thread polls again at once while its queue is still full, and otherwise sleeps 5 ms (500 µs for a polled interface, or while the stack
    has frames waiting for room or paced data).
  - RSS keeps each flow in one queue, so its frames stay in order. Several flows of one interface are handled on several cores at the same
    moment. (Before November 2026 one thread polled every stack in turn; then one thread per stack.)
- **The locks**, outermost first (a thread holding one takes only those after it; `NetworkStack.hpp` has the list too):
  1. **A receive queue's lock** (`RxQueue::lock`): the thread handling the queue, with its own receive-offload run. Drivers lock each
     receive ring separately (`receive_frame_from`), so their queues are read at once and transmitted on meanwhile.
  2. **The control lock** (`mutex()`, fair). It covers DHCP, the resolver, the order of `poll_control()`, and what applications ask of
     the stack itself (`configure`, `start_dhcp`).
  3. **A TLS connection's own lock**. TLS work (handshake arithmetic, record encryption) no longer runs under the stack's lock, so
     connections do it at the same time.
  4. **A TCP socket's own lock**. A listener's lock may be held when one of its new connections' is taken, never the other way round.
     It is never waited for on the receive path (see "Within one connection" below). UDP sockets have no such lock any more.
  5. **The socket tables' writers' lock** (`TcpManager`, `UdpManager`), **a listener's accept queue's, and a TCP connection's leaf locks**
     (its send buffer, its receive buffer, its peer address, its backlog), **and a UDP socket's queue lock**. These are only ever taken for
     a short change or copy, never while calling into a socket. Lookups take no lock at all (below).
  6. **The IP lock** (`ip_lock_`, fair, recursive). It covers everything of the IP layer:
     - addresses (IPv4 and IPv6, with their autoconfiguration, and the secondary addresses of `add_address`)
     - the ARP and neighbor caches, and the packets waiting for them or for the loopback
     - the transmit queue and the interface's transmit path
     - the ping and the multicast groups

     It is held only while a packet is built and sent or the state looked at, and nothing under it calls into a socket.
- **Receiving takes no stack-wide lock.** A TCP segment is looked up in the table by keys the sockets publish there (their ports, their
  peer, whether they listen; `TcpManager::claim_connection`, `claim_listener`, `release`), so a lookup never reads a socket's own fields.
  It is then handled by its socket (below). ARP, ICMP and neighbor discovery take the IP lock; the loopback is delivered by the control
  poll. Timers run over a snapshot of the table.
- **Several addresses on one interface** (`INetworkStack::add_address`, as Linux's `ip address add`): besides its primary IPv4 and
  IPv6 addresses an interface holds up to 8 more of each version (`kMaxSecondaryAddresses`), each with its prefix length. ARP, neighbor
  discovery (with the solicited-node group of each) and ICMP echo answer for each, from the address asked about, and packets to any of
  them (and to a secondary subnet's broadcast address; a /31 or /32 has none) are received. The source of a packet is chosen as Linux
  does: IPv4 takes the address whose subnet holds the next hop (the destination on the link, else the gateway), else the primary one;
  IPv6 follows RFC 6724 (rules 1, 2, 6 with the default policy table, and 8), the primary one winning a tie. A TCP connection keeps the
  address it was reached on (or bound to, `ITcpSocket::bind_address`) as its local address and sends from it; a UDP socket opened on
  an address (`udp_open_at`) takes only datagrams to it and sends from it; an unbound UDP socket answers a peer from the address that
  peer's last datagram came to (`IUdpSocket::receive_from_to` says which). The socket tables keep the local address beside the port and
  compare it in the lookup, so a socket on one address and another on a second address share a port, and neither overlaps one on "any
  address". The secondary addresses are plain arrays under the IP lock, checked with a branch-free scan, so the receive path costs one
  short loop more only on interfaces that have some.
- **The socket tables are hash tables read with RCU** (`RcuSocketTable.hpp`, after the CLAUDE.md rule for read-mostly lookup tables):
  connections hashed by both ports and the peer's address, listeners and UDP ports by port. A lookup walks one bucket in an RCU read-side
  section and copies out the socket's `SharedPointer`, with no lock and no write to shared memory, so receive queues do not contend on
  the table however many connections there are. Opening and closing take the table's writer lock, unlink the node with
  `rcu_assign_pointer`, and retire it to the table's own RCU domain, which frees it after a grace period. A registry (a `Dictionary` by
  socket, under the same lock) holds every socket for the timers and for reaping.
- **The tables resize themselves.** The bucket array doubles when the table holds two entries a bucket, and halves below one in four,
  never under its least size (256 for connections, 16 for listeners, 32 for UDP ports) and never over 2^20. A resize:
  - builds a new array holding copies of every node;
  - publishes it with one `rcu_assign_pointer`;
  - retires the old array and its nodes without touching them. A reader already walking the old array finishes there, and later readers
    see only the new one.

  If memory runs out partway, the half-built array is freed at once (nobody could have seen it) and the table stays as it was.
- **UDP delivery waits for nobody.** A UDP socket's only lock is its datagram queue's, held while one datagram is copied in or out.
  Sending takes no lock (the port and IP versions never change, and `closed` is atomic), so the receive threads never wait for an
  application's send, and several threads send from one socket at once.
- **Within one connection** (after Linux's socket ownership, `TcpSocket.hpp`), nobody waits for another's protocol work:
  - The protocol state is under the connection's lock, but every hold of it goes through `TcpSocket::Owner`, whose release first runs the
    work that others left for the holder.
  - A segment that arrives while the connection is held (by an application call, a timer, or another receive queue's thread) is copied
    to the connection's **backlog** and processed by the holder before it lets go. The receive thread goes on to its next frame. The
    backlog has two halves: arrivals fill one under a leaf lock while the holder works through the other. It keeps up to 64 KiB (always
    at least one segment, since a coalesced one may be large); beyond that a segment is dropped and the peer resends it.
  - `send()` and `receive()` take only their buffer's leaf lock and copy. The protocol work they cause (sending the new data, a window
    update) is done at once if the connection is free, and otherwise flagged for the holder. A busy connection's timers are flagged the
    same way.
  - Flagging and the holder's release pair up through a sequentially consistent flag word and fence, so no flagged work is left behind:
    either the holder sees the flag after letting go and takes the lock back, or the flagger's `try_lock` succeeds.
  - Status reads (`state()`, `failed()`, the ports, buffer levels, `peer_closed()`) are atomics or leaf-locked, so they never wait for
    protocol work either.
  - So one connection's application sender, application receiver, timers and receive queues all run at the same time. What is still
    serialized is the protocol processing itself: one thread at a time runs the state machine, as in every TCP.
- **Application threads** call socket operations directly. `send()` puts data on the wire from the caller's thread when the connection
  is free, so a send never waits for a service thread.
- **Fair locks.** The control and IP locks use `kernel::Mutex(true)`: an unlock with threads waiting hands the mutex to the one that has
  waited longest (`wake_one` wakes the oldest), which holds it without trying again. The ordinary mutex lets the releasing thread barge.
  With a flood of frames arriving:
  - an application's datagram first took 17 ms to go out, while receiving held the stack lock
  - 0.3 ms with a fair stack lock
  - with receiving off the stack lock and the IP lock fair, `send()` takes about 10 µs, and a datagram crosses to the other machine in
    about 0.2 ms (`NetworkThreadTest`)

  On the host, the fair mode is a ticket lock.

## Waking waiters instead of polling them

- **The stack wakes its service thread** (`NetworkStack::ServiceHooks::wake`) when it has work its next poll should do: a packet sent to
  itself over the loopback, or frames waiting in the transmit queue. A loopback round trip between two threads takes about 270 µs on the
  host (ThreadSanitizer build), not the 10 ms of two idle periods.
- **Applications wait for progress.** After a poll that changed something sockets may be waiting for (frames received or delivered, queued
  frames sent), the stack calls `ServiceHooks::progress`. `NetworkStackSet` counts these (`progress()`) and wakes everyone in
  `wait_for_progress(seen, timeout)`. The pattern: read `progress()`, try the operation, and if it would block, wait with what was read, so
  nothing that happens in between is missed. ws2_32's blocking calls and `select()` wait this way (`WindowsSockets.cpp`, `wait_for_network`),
  in 2 ms slices so that an exiting process is noticed. Before, they slept 2 ms between tries.
- **Each stack has its own progress counter too** (`INetworkStack::progress()`, `wait_for_progress()`, and `serviced()`, true when a service
  thread polls it). `HttpClient::run` and the synchronous `TcpStream` waits use it. So does an `async::Executor` given
  `TcpStream::idle_wake(stack)`: when no task can go on, it waits for the stack instead of sleeping 200 µs. With a service thread they also
  stop polling the stack themselves, which only contended for the lock.

## Fair sharing of an interface

- **The transmit queue.** An interface's transmit ring can be full. A frame that does not fit, and any frame sent while others are already
  waiting, goes to the stack's `EgressQueue` (`src/Network/EgressQueue.hpp`) instead of being dropped. Before, it was dropped, and TCP waited a
  retransmission timeout (200 ms or more) to send it again.
- **The scheduler.** It is RFC 8290 (FQ-CoDel) without CoDel. Frames are hashed by flow (destination address, protocol, ports) into 64 queues,
  which take turns by deficit round robin, one quantum of 1514 bytes per turn. A flow with nothing queued (an ACK, a DNS query, an
  interactive packet) starts on the *new* list, which is served first.
- **Limits.** The queue holds at most 128 frames and 1 MiB. When it is full, the oldest frame of the flow with the most bytes queued is dropped.
  A frame that has waited 100 ms is dropped when its turn comes, which bounds both the latency and the cost of a frame the interface keeps
  refusing.
- **When it drains.** The queue drains at the start and end of every poll, and before any new frame is sent.
- **TCP holds back** while 4 of its frames are queued (`TcpSocket::kMaxQueuedFrames`, through `IIpLayer::queued_for`), and goes on from its
  timer once they are out, much like Linux's TCP small queues. With 2, the connection whose ACKs were handled first took what the queue left,
  and two bulk connections through a bottleneck split it 3:1. With 4 they split it evenly.
- **CoDel** (RFC 8289) runs per flow in the queue. Once a flow's frames have waited longer than 5 ms for a whole 100 ms, a frame is
  dropped, then more often (the interval over the square root of the count) while that lasts. A frame whose packet is ECN-capable is marked
  CE instead, with the IPv4 header checksum redone, and is still sent.
- **TCP congestion control** (`TcpSocket`):
  - RFC 5681 slow start and congestion avoidance, with appropriate byte counting (at most two segments per ACK in slow start).
  - Three duplicate ACKs halve the window and start RFC 6582 recovery. A timeout drops the window to one segment.
  - The initial window is ten segments (RFC 6928), and it restarts from there after an idle period longer than an RTO.
  - Connections sharing a bottleneck elsewhere on the path share it.
  - Go-back-N now keeps the highest sequence number sent (`snd_max_`). Before, an ACK for data the peer already had, beyond the rewound
    `snd_nxt_`, was thrown away, and a connection could stall for good once the congestion window stopped it resending everything at once.
- **SACK** (RFC 2018 and RFC 6675), negotiated on the SYN:
  - **Receiver:** out-of-order segments are kept, up to 8 ranges within the receive window (`SequenceRanges`, the bytes in a 16 KiB area
    indexed by sequence number), and ACKs carry SACK blocks, the latest range first.
  - **Sender:** keeps a scoreboard, and in recovery resends only the holes, counting what is in flight without what was SACKed or lost.
  - **Loss rule:** a segment counts as lost once three segments' worth beyond it are SACKed, or after three duplicate ACKs (an ACK that
    brings new SACK information is one). Receive coalescing merges the segments after a gap into one, which is acknowledged once, so three
    duplicate ACKs never came, and only the retransmission timer found the loss, 165 ms later. Now the segment is resent in the next
    millisecond, and alone.
  - After a timeout it falls back to go-back-N.
- **ECN** (RFC 3168), negotiated on the SYN. New data goes out ECT(0); retransmissions and control segments do not. The receiver echoes a CE
  mark with ECE until the sender's CWR. The sender cuts its window as for a loss, once per window, and retransmits nothing.
- **Pacing.** Data leaves at twice the congestion window per smoothed round trip in slow start and 1.2 times it after (Linux's factors),
  with up to 2 ms' worth (at least four segments) as a burst. On a 40 ms path, at most 4 segments leave in any millisecond, where unpaced the
  whole window (11 segments) left at once. On a LAN, where the round trip is under the clock's millisecond, nothing is paced. A stack with
  paced data waiting is polled again within 500 µs.
- **Measured** (`NetworkFairnessTest`, an interface that takes 8 frames per millisecond):
  - Two bulk connections get 46.3 MB and 46.7 MB (Jain's index 1.000).
  - A request/answer connection beside them is answered in 2 steps (2 ms) every time.
  - Without the transmit queue, they got 0.45 MB and 0.21 MB, and the slowest answer took 467 ms.

## Tests

- `NetworkFairnessTest` covers (besides the earlier cases): `SequenceRanges` against a model, across the 2^32 wrap; a lost segment resent at
  once and alone with SACK; CoDel drops, or marks for ECN; ECN end to end; and pacing on a 40 ms path (the fake wire's `delay_us`). It also
  covers:
  - The scheduler: a sparse flow goes ahead of a backlogged one, two bulk flows alternate, frames keep their order through a refusing
    interface, the sojourn limit, and the slot and byte limits drop from the fattest flow.
  - The flow classifier, against every truncation and bit flip of IPv4 and IPv6 frames.
  - The congestion window: initial value, growth, the cut after loss, and recovery.
  - The shared bottleneck above (`FakeNic::frames_per_ms` in `NetworkHarness.hpp` makes one).
- `NetworkThreadTest` also checks the fair lock's turn-taking and the executor's wake-up (async `TcpStream` round trips). It also has two
  512 KiB TCP flows into a machine whose interface has two receive queues: each flow lands on its own queue, both arrive intact, and both
  queues are handled at the same moment. That check fails if receiving takes a stack-wide lock. `PciNicTest` checks that the 82574's
  `receive_frame_from()` gives each frame from the queue RSS put it on.
- `NetworkThreadTest`, with real threads (`HostThreads.cpp`) under ThreadSanitizer, runs two `NetworkStackSet`s with service threads, joined by a
  wire whose interfaces interrupt. It checks:
  - Six connections echoing 96 KiB at once, a thread on each side.
  - 256 connections from four threads to one listener, all answered, with the receive path looking up every segment while connects and
    closes change the table; both tables are empty again at the end.
  - One connection with four threads (a sender and a receiver on each side), 1 MiB each way, intact, with segments going through the
    backlog.
  - The backlog, deterministically: a thread holds a connection while its peer sends. The segments go to the backlog (none is visible),
    another connection on the same machine is served meanwhile, and a `send()` on the held connection returns at once. When the holder
    lets go, the data is there and the reply goes out. With the old blocking receive and send paths put back, this check fails.
  - One UDP socket with four sender threads and a reader thread, echoed by a thread on the other machine across two receive queues:
    every echo is intact.
- `RcuSocketTableTest` (built with ASan and with ThreadSanitizer) checks the table on its own:
  - it grows to 4096 buckets for 5000 entries, keeps every entry findable, and shrinks back to its least size;
  - a resize that runs out of memory partway leaves the table whole and frees its half-built copy;
  - four readers look up 1000 fixed sockets while a writer churns 120 000 others through the table (38 resizes, up to 16384 buckets), and
    no lookup misses.

  A reader can be stranded only in the instant between loading the bucket array and reading a bucket's head. The stress test cannot
  catch a resize that unlinks the old array in place (tried: it passes), so that rule rests on the code comment.
  - The loopback ping-pong latency.
  - Datagrams sent while a thread floods the interface.

## Not done

- **One connection's protocol processing** runs on one thread at a time (application calls, timers and receive threads do not wait for
  it, see above). Splitting the sender's and the receiver's halves of the state machine, as some research stacks do, is not done.
- **RSS steering in the drivers** comes from the hardware's indirection table, set up once. Nothing moves a flow to the core its
  application runs on (no aRFS), and the queues' threads are not pinned to cores.
- **Shared per-frame work.** The IP lock is taken for a moment per received frame (to look at the addresses) and per sent packet.
  Transmitting is serialized, since one transmit ring is shared. Both are short, but a read-mostly copy of the addresses (RCU) would take
  that lock off the receive path.
- **A resize is done by the writer that triggers it**, under the table's lock: growing a table of n entries copies n nodes while the
  connect or close that triggered it waits. That is amortized over the n inserts before it, but one connect pays it all. An incremental
  resize, which moves a few buckets on each change, is not done.
- **CoDel's precision:** it works at the clock's millisecond, so its 5 ms target is coarse.
- **TCP:** no timestamps (RFC 7323), no window scaling (the window stays within 16 KiB), and no RACK.
- **Pacing** only applies on paths whose round trip is at least a millisecond.
- **An ordinary `kernel::Mutex`** elsewhere still lets the releasing thread barge; only the stacks use the fair mode.
