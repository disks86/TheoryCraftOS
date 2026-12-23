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

// The memory barriers the AGX protocol names (Agx.md 6.1, 6.4, 9.1.4, 10.9), in one place. On AArch64 they are the instructions the
// document gives; on the host (tests) they are compiler and CPU fences of the same strength, which is all a model in the same process needs.
#pragma once

namespace hardware::agx {

// Before a mailbox send: every write to shared memory the message refers to is visible to the coprocessor first (dma_wmb).
inline void write_barrier() {
#if defined(__aarch64__)
  __asm__ volatile("dmb oshst" ::: "memory");
#else
  __atomic_thread_fence(__ATOMIC_RELEASE);
#endif
}

// After a mailbox receive, before reading the buffers it names (dma_rmb).
inline void read_barrier() {
#if defined(__aarch64__)
  __asm__ volatile("dmb oshld" ::: "memory");
#else
  __atomic_thread_fence(__ATOMIC_ACQUIRE);
#endif
}

// `dsb sy`: between a ring entry and its write pointer (10.9), after a TLB invalidation (9.1.4).
inline void system_barrier() {
#if defined(__aarch64__)
  __asm__ volatile("dsb sy" ::: "memory");
#else
  __atomic_thread_fence(__ATOMIC_SEQ_CST);
#endif
}

// A full memory barrier between page-table stores and the invalidation (9.1.4), and in the handoff lock (9.1.3).
inline void full_barrier() { __atomic_thread_fence(__ATOMIC_SEQ_CST); }

}  // namespace hardware::agx
