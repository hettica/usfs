// Copyright (c) 2026 Raman Dzehtsiar
// SPDX-License-Identifier: MIT

#ifndef USFS_MEMORY_H
#define USFS_MEMORY_H

#ifdef _KERNEL
    #include <sys/inttypes.h>
#else
    #include <stdint.h>
#endif

#define USFS_MEMORY_MAGIC       0x5553464du
#define USFS_MEMORY_ABI_VERSION 1u

/* A zero limit disables admission control. All sizes and counters are bytes. */
struct usfs_memory_limit
{
    uint32_t magic;          // Identifies the memory-control ABI.
    uint16_t abi_version;    // Version of this structure.
    uint16_t size;           // Exact size of this structure.
    uint64_t limit_bytes;    // New global limit, or zero for unlimited.
    uint64_t reserved[2];   // Must be zero.
};

struct usfs_memory_state
{
    uint32_t magic;                    // Identifies the memory-control ABI.
    uint16_t abi_version;              // Version of this structure.
    uint16_t size;                     // Exact size of this structure.
    uint64_t limit_bytes;              // Effective limit, or zero for unlimited.
    uint64_t minimum_limit_bytes;      // Smallest accepted finite limit.
    uint64_t shared_capacity_bytes;    // Capacity available to every request.
    uint64_t pager_capacity_bytes;     // Protected pager capacity.
    uint64_t cleanup_capacity_bytes;   // Protected cleanup capacity.
    uint64_t current_bytes;            // All live request and call reservations.
    uint64_t peak_bytes;               // Highest observed current_bytes.
    uint64_t shared_used_bytes;        // Live tickets from the shared pool.
    uint64_t pager_used_bytes;         // Live tickets from the pager pool.
    uint64_t cleanup_used_bytes;       // Live tickets from the cleanup pool.
    uint64_t ordinary_rejections;      // Ordinary requests denied by the budget.
    uint64_t pager_rejections;         // Pager requests denied by the budget.
    uint64_t cleanup_rejections;       // Cleanup requests denied by the budget.
    uint64_t allocation_failures;      // Allocator failures after admission.
};

#endif
