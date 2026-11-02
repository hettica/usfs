// Copyright (c) 2026 Raman Dzehtsiar
// SPDX-License-Identifier: MIT

#include "definitions.h"
#include "device/protocol/request_wait.h"
#include <limits.h>

#define USFS_MEMORY_ROUNDING_BYTES (1024u * 1024u)

static Simple_lock g_request_memory_lock;
static struct usfs_memory_state g_request_memory;

static uint64_t complete_maximum_request_bytes (void)
{
    return sizeof (struct usfs_request) + 2u * (uint64_t)USFS_MSG_MAX +
        sizeof (struct wait_control_block) + sizeof (struct trb);
}

static uint64_t round_up_to_megabyte (const uint64_t bytes)
{
    return ((bytes + USFS_MEMORY_ROUNDING_BYTES - 1u) / USFS_MEMORY_ROUNDING_BYTES) * USFS_MEMORY_ROUNDING_BYTES;
}

void initialize_request_memory_budget (void)
{
    static const short memory_lock_class = SHRT_MAX - 7;
    static const short memory_lock_instance_index = -1;

    lock_alloc (&g_request_memory_lock, LOCK_ALLOC_PAGED, memory_lock_class, memory_lock_instance_index);
    simple_lock_init (&g_request_memory_lock);

    memset (&g_request_memory, 0, sizeof (g_request_memory));
    g_request_memory.magic = USFS_MEMORY_MAGIC;
    g_request_memory.abi_version = USFS_MEMORY_ABI_VERSION;
    g_request_memory.size = sizeof (g_request_memory);
    g_request_memory.pager_capacity_bytes = USFS_PROXY_PAGER_BUFFER_COUNT * complete_maximum_request_bytes ();
    g_request_memory.cleanup_capacity_bytes = USFS_MAX_CONNECTIONS * complete_maximum_request_bytes ();
    g_request_memory.minimum_limit_bytes = round_up_to_megabyte (
        g_request_memory.pager_capacity_bytes + g_request_memory.cleanup_capacity_bytes + complete_maximum_request_bytes ());
}

void destroy_request_memory_budget (void)
{
    lock_free (&g_request_memory_lock);
}

int request_memory_budget_is_drained (void)
{
    int drained = false;

    synchronized_with (g_request_memory_lock)
    {
        drained = g_request_memory.current_bytes == 0;
    }

    return drained;
}

static uint64_t * bucket_usage (const enum usfs_memory_bucket bucket)
{
    if (bucket == USFS_MEMORY_PAGER)
        return &g_request_memory.pager_used_bytes;

    if (bucket == USFS_MEMORY_CLEANUP)
        return &g_request_memory.cleanup_used_bytes;

    return &g_request_memory.shared_used_bytes;
}

static int is_pager_opcode (const uint16_t opcode)
{
    return opcode == USFS_OP_PAGER_READ || opcode == USFS_OP_PAGER_WRITE;
}

static int is_cleanup_opcode (const uint16_t opcode)
{
    return opcode == USFS_OP_RELEASE || opcode == USFS_OP_FORGET || opcode == USFS_OP_PAGER_RELEASE;
}

static void count_rejection (const uint16_t opcode)
{
    uint64_t * rejection_counter = &g_request_memory.ordinary_rejections;

    if (is_pager_opcode (opcode))
        rejection_counter = &g_request_memory.pager_rejections;
    else if (is_cleanup_opcode (opcode))
        rejection_counter = &g_request_memory.cleanup_rejections;

    if (*rejection_counter != (uint64_t)-1)
        *rejection_counter += 1;
}

static int bucket_has_capacity (const uint64_t used_bytes, const uint64_t capacity_bytes, const uint64_t charge_bytes)
{
    if (used_bytes > capacity_bytes)
        return false;

    return charge_bytes <= capacity_bytes - used_bytes;
}

static int select_budget_bucket (const uint16_t opcode, const uint64_t charge_bytes, enum usfs_memory_bucket * bucket)
{
    *bucket = USFS_MEMORY_SHARED;

    if (g_request_memory.limit_bytes == 0)
        return 0;

    /* Shared tickets admitted under an earlier, larger limit are
     * grandfathered while they drain. Keep their excess outside the finite
     * admission check so the protected pools retain their full capacity. */
    uint64_t grandfathered_shared_bytes = 0;
    if (g_request_memory.shared_used_bytes > g_request_memory.shared_capacity_bytes)
        grandfathered_shared_bytes = g_request_memory.shared_used_bytes - g_request_memory.shared_capacity_bytes;

    if (!bucket_has_capacity (g_request_memory.current_bytes - grandfathered_shared_bytes,
        g_request_memory.limit_bytes, charge_bytes))
        return EAGAIN;

    if (bucket_has_capacity (g_request_memory.shared_used_bytes, g_request_memory.shared_capacity_bytes, charge_bytes))
        return 0;

    if (is_pager_opcode (opcode) &&
        bucket_has_capacity (g_request_memory.pager_used_bytes, g_request_memory.pager_capacity_bytes, charge_bytes))
    {
        *bucket = USFS_MEMORY_PAGER;
        return 0;
    }

    if (is_cleanup_opcode (opcode) &&
        bucket_has_capacity (g_request_memory.cleanup_used_bytes, g_request_memory.cleanup_capacity_bytes, charge_bytes))
    {
        *bucket = USFS_MEMORY_CLEANUP;
        return 0;
    }

    return EAGAIN;
}

int reserve_request_memory (
    const uint16_t opcode,
    const uint64_t request_bytes,
    struct usfs_memory_reservation * reservation
)
{
    const uint64_t call_bytes = sizeof (struct wait_control_block) + sizeof (struct trb);
    if (reservation == NULL || request_bytes > (uint64_t)-1 - call_bytes)
        return EINVAL;

    const uint64_t charge_bytes = request_bytes + call_bytes;
    int rc = 0;
    enum usfs_memory_bucket bucket = USFS_MEMORY_SHARED;

    synchronized_with (g_request_memory_lock)
    {
        if (g_request_memory.current_bytes > (uint64_t)-1 - charge_bytes)
            rc = EAGAIN;
        else
            rc = select_budget_bucket (opcode, charge_bytes, &bucket);

        if (rc != 0)
        {
            count_rejection (opcode);
        }
        else
        {
            g_request_memory.current_bytes += charge_bytes;
            *bucket_usage (bucket) += charge_bytes;
            if (g_request_memory.current_bytes > g_request_memory.peak_bytes)
                g_request_memory.peak_bytes = g_request_memory.current_bytes;
        }
    }

    if (rc != 0)
        return rc;

    reservation->request_bytes = request_bytes;
    reservation->call_bytes = call_bytes;
    reservation->bucket = bucket;
    return 0;
}

void release_request_memory (const enum usfs_memory_bucket bucket, const uint64_t bytes)
{
    if (bytes == 0)
        return;

    synchronized_with (g_request_memory_lock)
    {
        g_request_memory.current_bytes -= bytes;
        *bucket_usage (bucket) -= bytes;
    }
}

void record_request_allocation_failure (void)
{
    synchronized_with (g_request_memory_lock)
    {
        if (g_request_memory.allocation_failures != (uint64_t)-1)
            g_request_memory.allocation_failures += 1;
    }
}

void take_request_memory_snapshot (struct usfs_memory_state * state)
{
    synchronized_with (g_request_memory_lock)
    {
        *state = g_request_memory;
    }
}

int set_request_memory_limit (const struct usfs_memory_limit * limit)
{
    if (limit == NULL || limit->magic != USFS_MEMORY_MAGIC)
        return EINVAL;

    if (limit->abi_version != USFS_MEMORY_ABI_VERSION || limit->size != sizeof (*limit))
        return EINVAL;

    if (limit->reserved[0] != 0 || limit->reserved[1] != 0)
        return EINVAL;

    if (limit->limit_bytes != 0 && limit->limit_bytes < g_request_memory.minimum_limit_bytes)
        return EINVAL;

    synchronized_with (g_request_memory_lock)
    {
        g_request_memory.limit_bytes = limit->limit_bytes;
        g_request_memory.shared_capacity_bytes = limit->limit_bytes == 0 ? 0 :
            limit->limit_bytes - g_request_memory.pager_capacity_bytes - g_request_memory.cleanup_capacity_bytes;
    }

    return 0;
}
