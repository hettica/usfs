// Copyright (c) 2026 Raman Dzehtsiar
// SPDX-License-Identifier: MIT

#ifndef USFS_DEVICE_REQUEST_MEMORY_H
#define USFS_DEVICE_REQUEST_MEMORY_H

#include "usfs_memory.h"

enum usfs_memory_bucket
{
    USFS_MEMORY_SHARED = 0,
    USFS_MEMORY_PAGER = 1,
    USFS_MEMORY_CLEANUP = 2
};

struct usfs_memory_reservation
{
    uint64_t request_bytes;          // Request object and both message buffers.
    uint64_t call_bytes;             // Pinned waiter and timer, transferred to the call.
    enum usfs_memory_bucket bucket; // Pool charged until both owners release it.
};

void initialize_request_memory_budget (void);
void destroy_request_memory_budget (void);
int request_memory_budget_is_drained (void);
int reserve_request_memory (uint16_t opcode, uint64_t request_bytes, struct usfs_memory_reservation * reservation);
void release_request_memory (enum usfs_memory_bucket bucket, uint64_t bytes);
void record_request_allocation_failure (void);
void take_request_memory_snapshot (struct usfs_memory_state * state);
int set_request_memory_limit (const struct usfs_memory_limit * limit);

#endif
