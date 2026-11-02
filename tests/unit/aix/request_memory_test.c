// Copyright (c) 2026 Raman Dzehtsiar
// SPDX-License-Identifier: MIT

#include "tap.h"
#include "definitions.h"
#include "device/protocol/request_wait.h"

static unsigned lock_depth;

void lock_alloc (void * lock, int flags, short class_id, uint occurrence)
{
    (void)lock;
    (void)flags;
    (void)class_id;
    (void)occurrence;
}

void lock_free (void * lock) { (void)lock; }
void simple_lock_init (simple_lock_t lock) { (void)lock; }
void simple_lock (simple_lock_t lock) { (void)lock; lock_depth += 1; }
void simple_unlock (simple_lock_t lock) { (void)lock; lock_depth -= 1; }

static struct usfs_memory_limit make_limit (const uint64_t limit_bytes)
{
    struct usfs_memory_limit limit = { 0 };

    limit.magic = USFS_MEMORY_MAGIC;
    limit.abi_version = USFS_MEMORY_ABI_VERSION;
    limit.size = sizeof (limit);
    limit.limit_bytes = limit_bytes;
    return limit;
}

static void release_reservation (const struct usfs_memory_reservation * reservation)
{
    release_request_memory (reservation->bucket, reservation->request_bytes);
    release_request_memory (reservation->bucket, reservation->call_bytes);
}

int main (void)
{
    struct tap_state tap;
    struct usfs_memory_state state = { 0 };
    struct usfs_memory_reservation shared = { 0 };
    struct usfs_memory_reservation pager = { 0 };
    struct usfs_memory_reservation cleanup = { 0 };
    struct usfs_memory_reservation grandfathered = { 0 };

    tap_plan (&tap, 22);
    initialize_request_memory_budget ();
    take_request_memory_snapshot (&state);
    tap_ok (&tap, state.limit_bytes == 0 && state.current_bytes == 0 &&
        state.minimum_limit_bytes > state.pager_capacity_bytes + state.cleanup_capacity_bytes,
        "default is unlimited and a finite cap has protected headroom");

    struct usfs_memory_limit limit = make_limit (state.minimum_limit_bytes);
    limit.magic = 0;
    tap_ok (&tap, set_request_memory_limit (&limit) == EINVAL, "limit rejects incompatible magic");
    limit = make_limit (state.minimum_limit_bytes - 1);
    tap_ok (&tap, set_request_memory_limit (&limit) == EINVAL, "finite limit has a documented minimum");
    limit = make_limit (state.minimum_limit_bytes);
    tap_ok (&tap, set_request_memory_limit (&limit) == 0, "minimum finite limit is accepted");

    const uint64_t wait_bytes = sizeof (struct wait_control_block) + sizeof (struct trb);
    tap_ok (&tap, reserve_request_memory (USFS_OP_GETATTR, state.minimum_limit_bytes -
        state.pager_capacity_bytes - state.cleanup_capacity_bytes - wait_bytes, &shared) == 0 &&
        shared.bucket == USFS_MEMORY_SHARED, "shared pool admits an exact fit");
    tap_ok (&tap, reserve_request_memory (USFS_OP_GETATTR, 1, &pager) == EAGAIN,
        "ordinary request is rejected at shared capacity");
    tap_ok (&tap, reserve_request_memory (USFS_OP_PAGER_READ, 1, &pager) == 0 &&
        pager.bucket == USFS_MEMORY_PAGER, "pager can use its protected pool");
    tap_ok (&tap, reserve_request_memory (USFS_OP_PAGER_ACQUIRE, 1, &cleanup) == EAGAIN,
        "pager acquisition cannot consume pager reserve");
    tap_ok (&tap, reserve_request_memory (USFS_OP_RELEASE, 1, &cleanup) == 0 &&
        cleanup.bucket == USFS_MEMORY_CLEANUP, "release can use cleanup reserve");
    take_request_memory_snapshot (&state);
    tap_ok (&tap, state.current_bytes == state.shared_used_bytes + state.pager_used_bytes +
        state.cleanup_used_bytes && state.ordinary_rejections == 2,
        "all pool usage and rejection counters are observable");

    release_reservation (&shared);
    release_reservation (&pager);
    release_reservation (&cleanup);
    tap_ok (&tap, request_memory_budget_is_drained () && lock_depth == 0,
        "split releases drain every reservation");

    limit = make_limit (2 * state.minimum_limit_bytes);
    tap_ok (&tap, set_request_memory_limit (&limit) == 0 &&
        reserve_request_memory (USFS_OP_GETATTR, state.minimum_limit_bytes, &shared) == 0,
        "large limit admits a live request");
    limit = make_limit (state.minimum_limit_bytes);
    tap_ok (&tap, set_request_memory_limit (&limit) == 0 &&
        reserve_request_memory (USFS_OP_GETATTR, 1, &pager) == EAGAIN,
        "lowering below live usage preserves the request and denies new work");
    release_reservation (&shared);

    limit = make_limit (0);
    tap_ok (&tap, set_request_memory_limit (&limit) == 0 &&
        reserve_request_memory (USFS_OP_GETATTR,
            state.shared_capacity_bytes + 1 - wait_bytes, &grandfathered) == 0,
        "unlimited admits a shared request beyond the future shared capacity");
    limit = make_limit (state.minimum_limit_bytes);
    tap_ok (&tap, set_request_memory_limit (&limit) == 0 &&
        reserve_request_memory (USFS_OP_GETATTR, 1, &shared) == EAGAIN,
        "finite transition blocks new shared work despite unused total capacity");
    tap_ok (&tap, reserve_request_memory (USFS_OP_PAGER_READ,
        state.pager_capacity_bytes - wait_bytes, &pager) == 0 &&
        pager.bucket == USFS_MEMORY_PAGER,
        "pager retains its entire protected pool during the transition");
    tap_ok (&tap, reserve_request_memory (USFS_OP_RELEASE,
        state.cleanup_capacity_bytes - wait_bytes, &cleanup) == 0 &&
        cleanup.bucket == USFS_MEMORY_CLEANUP,
        "cleanup retains its entire protected pool during the transition");
    take_request_memory_snapshot (&state);
    tap_ok (&tap, state.current_bytes == state.limit_bytes + 1 &&
        state.shared_used_bytes == state.shared_capacity_bytes + 1,
        "only the grandfathered shared excess may temporarily exceed the limit");
    release_reservation (&grandfathered);
    release_reservation (&pager);
    release_reservation (&cleanup);
    tap_ok (&tap, request_memory_budget_is_drained (),
        "all grandfathered and protected tickets drain after the transition");

    limit = make_limit (0);
    tap_ok (&tap, set_request_memory_limit (&limit) == 0 &&
        reserve_request_memory (USFS_OP_GETATTR, 2 * state.minimum_limit_bytes, &shared) == 0,
        "unlimited disables admission without disabling accounting");
    release_reservation (&shared);
    take_request_memory_snapshot (&state);
    tap_ok (&tap, state.current_bytes == 0 && state.peak_bytes > state.minimum_limit_bytes,
        "peak remains visible after all requests drain");

    destroy_request_memory_budget ();
    initialize_request_memory_budget ();
    take_request_memory_snapshot (&state);
    tap_ok (&tap, state.limit_bytes == 0 && state.peak_bytes == 0 && state.ordinary_rejections == 0,
        "fresh configuration resets the limit and counters");
    destroy_request_memory_budget ();

    return tap_finish (&tap);
}
