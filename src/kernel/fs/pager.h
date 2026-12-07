// Copyright (c) 2026 Raman Dzehtsiar
// SPDX-License-Identifier: MIT

#ifndef USFS_FS_PAGER_H
#define USFS_FS_PAGER_H

#define USFS_PAGER_BUFFER_COUNT USFS_PROXY_PAGER_BUFFER_COUNT

enum usfs_pager_direction
{
    USFS_PAGER_READ_DIRECTION = 0,
    USFS_PAGER_WRITE_DIRECTION = 1
};

enum usfs_pager_trace_channel
{
    USFS_PAGER_NO_CONNECTION_CHANNEL = -1
};

enum usfs_pager_trace_layout
{
    USFS_PAGER_TRACE_DIRECTION_SHIFT = 32
};

struct pager_transfer
{
    const struct usfs_mount_data * mount_data; // Mount supplying the backend connection.
    struct usfs_node * node;                   // Node whose cached pages are transferred.
    caddr_t page_data;                         // Attached page buffer, owned by the caller.
    uint32_t byte_count;                       // Number of bytes requested from the backend.
    uint64_t offset;                           // File offset in bytes.
};

static uint32_t get_connection_trace_channel (const struct usfs_connection * connection)
{
    if (connection == NULL)
        return (uint32_t)USFS_PAGER_NO_CONNECTION_CHANNEL;

    return (uint32_t)connection->channel;
}

static uint32_t get_mount_trace_channel (const struct usfs_mount_data * mount_data)
{
    if (mount_data == NULL)
        return (uint32_t)USFS_PAGER_NO_CONNECTION_CHANNEL;

    return get_connection_trace_channel (mount_data->conn);
}

static void trace_transfer_entry (const enum usfs_pager_direction direction, const struct pager_transfer * transfer)
{
    USFS_TRACE_FS5 (
        USFS_TRACE_PAGER_ENTRY,
        ((uint64_t)(uint32_t)direction << USFS_PAGER_TRACE_DIRECTION_SHIFT) | get_mount_trace_channel (transfer->mount_data),
        transfer->node == NULL ? 0 : transfer->node->nodeid,
        transfer->offset,
        transfer->byte_count,
        0
    );
}

static int trace_transfer_result (const enum usfs_pager_direction direction, const struct pager_transfer * transfer, const int rc)
{
    USFS_TRACE_FS5 (
        USFS_TRACE_PAGER_RESULT,
        ((uint64_t)(uint32_t)direction << USFS_PAGER_TRACE_DIRECTION_SHIFT) | get_connection_trace_channel (transfer->mount_data->conn),
        transfer->node->nodeid,
        transfer->offset,
        transfer->byte_count,
        rc
    );

    return rc;
}

static int copy_read_reply_data (const caddr_t page_data, const uint32_t byte_count, const struct usfs_request * request)
{
    if (request->reply_buffer_size == 0)
        return EFAULT;

    memcpy (page_data, request->reply_buffer, request->reply_buffer_size);

    if (request->reply_buffer_size < byte_count)
        memset (page_data + request->reply_buffer_size, 0, byte_count - request->reply_buffer_size);

    return 0;
}

static int consume_write_reply (struct usfs_request * request, const uint32_t byte_count, const uint64_t offset)
{
    struct usfs_write_out reply_body;

    if (request->reply_buffer_size < sizeof (reply_body))
    {
        free_request (request);
        return EIO;
    }

    memcpy (&reply_body, request->reply_buffer, sizeof (reply_body));
    free_request (request);

    if (!usfs_write_out_valid (&reply_body, byte_count))
        return EIO;

    if (reply_body.written != byte_count)
        return EIO;

    if (reply_body.offset != offset)
        return EIO;

    return 0;
}

/* On success the caller owns the reply; every failure disposes of it. */
static int exchange_pager_request (
    struct usfs_connection * connection,
    const struct usfs_request_allocation_spec * request_spec,
    struct usfs_request ** reply
)
{
    struct usfs_request * request = NULL;

    int rc = allocate_request (request_spec, &request);
    if (rc != 0)
        return rc;

    rc = usfs_call_with_specific_request_class (connection, request, USFS_REQUEST_PAGER);
    if (rc != 0)
        return rc;

    if (request->error != 0)
    {
        rc = request->error;
        free_request (request);

        return rc;
    }

    *reply = request;

    return 0;
}

static int request_pager_read (const struct pager_transfer * transfer, const uint64_t pager_token)
{
    if (!usfs_pager_count_valid (transfer->page_data, transfer->byte_count))
        return EINVAL;

    struct usfs_pager_read_in request_body;

    memset (&request_body, 0, sizeof (request_body));
    request_body.token = pager_token;
    request_body.offset = transfer->offset;
    request_body.size = transfer->byte_count;

    const struct usfs_request_allocation_spec request_spec = { .opcode = (uint16_t)USFS_OP_PAGER_READ,
                                                               .node_id = transfer->node->nodeid,
                                                               .opcode_specific_body = { .bytes = &request_body, .length = sizeof (request_body) },
                                                               .max_allowed_reply_buffer_size = transfer->byte_count };
    struct usfs_request * request = NULL;

    int rc = exchange_pager_request (transfer->mount_data->conn, &request_spec, &request);
    if (rc != 0)
        return rc;

    rc = copy_read_reply_data (transfer->page_data, transfer->byte_count, request);
    free_request (request);

    return rc;
}

static int request_pager_write (const struct pager_transfer * transfer, const uint64_t pager_token)
{
    if (!transfer->mount_data->writable)
        return EROFS;

    if (!usfs_pager_count_valid (transfer->page_data, transfer->byte_count))
        return EINVAL;

    struct usfs_pager_write_in request_body;

    memset (&request_body, 0, sizeof (request_body));
    request_body.token = pager_token;
    request_body.offset = transfer->offset;
    request_body.size = transfer->byte_count;

    const struct usfs_request_allocation_spec request_spec = { .opcode = (uint16_t)USFS_OP_PAGER_WRITE,
                                                               .node_id = transfer->node->nodeid,
                                                               .opcode_specific_body = { .bytes = &request_body, .length = sizeof (request_body) },
                                                               .opcode_specific_payload = { .bytes = transfer->page_data,
                                                                                            .length = transfer->byte_count },
                                                               .max_allowed_reply_buffer_size = (uint32_t)sizeof (struct usfs_write_out) };

    struct usfs_request * request = NULL;

    const int rc = exchange_pager_request (transfer->mount_data->conn, &request_spec, &request);
    if (rc != 0)
        return rc;

    return consume_write_reply (request, transfer->byte_count, transfer->offset);
}

static int read_pager_data (const struct pager_transfer * transfer, const uint64_t pager_token)
{
    trace_transfer_entry (USFS_PAGER_READ_DIRECTION, transfer);

    const int rc = request_pager_read (transfer, pager_token);

    return trace_transfer_result (USFS_PAGER_READ_DIRECTION, transfer, rc);
}

static int write_pager_data (const struct pager_transfer * transfer, const uint64_t pager_token)
{
    trace_transfer_entry (USFS_PAGER_WRITE_DIRECTION, transfer);

    const int rc = request_pager_write (transfer, pager_token);

    return trace_transfer_result (USFS_PAGER_WRITE_DIRECTION, transfer, rc);
}

struct usfs_pager_reference
{
    struct vnode * file_vnode; // Vnode retained until the submitted buffer completes.
    int retained;              // Whether file_vnode has an additional reference.
};

static uint32_t calculate_transfer_count (const uint64_t file_size, const uint64_t offset, const uint32_t requested_count)
{
    const uint64_t remaining = file_size - offset;

    return requested_count > remaining ? (uint32_t)remaining : requested_count;
}

static int fill_pager_buffer (struct pager_transfer transfer, const uint64_t pager_token, const uint64_t file_size)
{
    if (transfer.offset >= file_size)
        return EFAULT;

    const uint32_t requested_count = transfer.byte_count;

    transfer.byte_count = calculate_transfer_count (file_size, transfer.offset, requested_count);

    const int rc = read_pager_data (&transfer, pager_token);
    if (rc != 0)
        return rc;

    if (transfer.byte_count < requested_count)
        memset (transfer.page_data + transfer.byte_count, 0, requested_count - transfer.byte_count);

    return 0;
}

static int fill_shmat_store_page (struct pager_transfer transfer, const uint64_t pager_token)
{
    struct usfs_node * node = transfer.node;
    const uint64_t page_end = transfer.offset + transfer.byte_count;

    /* Serialize the backing-file extension and cached EOF with truncation.
     * The faulting thread may already own the vnode mutation lock. */
    write_synchronized_with (node->pageout_lock)
    {
        uint64_t file_size;
        int writable_attachment;
        read_synchronized_with (global_lock)
        {
            file_size = node->cache_size;
            writable_attachment = node->mappings.shmat_write != 0;
        }

        if (!writable_attachment || page_end <= file_size)
            return fill_pager_buffer (transfer, pager_token, file_size);

        if (transfer.offset < file_size)
        {
            const int rc = fill_pager_buffer (transfer, pager_token, file_size);
            if (rc != 0)
                return rc;
        }
        else
            memset (transfer.page_data, 0, transfer.byte_count);

        /* Reserve the new EOF through the authorized pager lease before
         * admitting the store. A one-byte write preserves sparse holes. */
        transfer.page_data += transfer.byte_count - 1;
        transfer.offset = page_end - 1;
        transfer.byte_count = 1;
        const int rc = write_pager_data (&transfer, pager_token);
        if (rc != 0)
            return rc;

        write_synchronized_with (global_lock)
        {
            node->cache_size = page_end;
            if (node->cache_extent < page_end)
                node->cache_extent = page_end;
        }
    }

    return 0;
}

static int read_pager_buffer (const struct pager_transfer transfer, const uint64_t pager_token, const long flags)
{
    const uint64_t file_size = get_cache_size (transfer.node);

    /* mmap store faults request EOF checking; writable shmat faults do not. */
    if ((flags & (B_PFSTORE | B_PFEOF)) == B_PFSTORE && transfer.offset + transfer.byte_count > file_size)
        return fill_shmat_store_page (transfer, pager_token);

    return fill_pager_buffer (transfer, pager_token, file_size);
}

static int write_buffer_to_backend (struct pager_transfer transfer, const uint64_t pager_token)
{
    const uint64_t file_size = get_cache_size (transfer.node);
    if (transfer.offset >= file_size)
        return 0;

    transfer.byte_count = calculate_transfer_count (file_size, transfer.offset, transfer.byte_count);

    return write_pager_data (&transfer, pager_token);
}

static int write_pager_buffer (const struct pager_transfer * transfer, const uint64_t pager_token)
{
    int rc = 0;

    write_synchronized_with (transfer->node->pageout_lock)
    {
        rc = write_buffer_to_backend (*transfer, pager_token);
    }

    record_writeback_error (transfer->node, rc);

    return rc;
}

static int resolve_buffer_transfer_target (
    const struct buf * buffer,
    struct vnode ** file_vnode,
    struct usfs_mount_data ** mount_data,
    struct usfs_node ** node,
    uint64_t * pager_token
)
{
    if (buffer == NULL)
        return EIO;

    if (buffer->b_vp == NULL)
        return EIO;

    int rc = EIO;

    write_synchronized_with (global_lock)
    {
        struct gnode * gnode = (struct gnode *)buffer->b_vp;
        struct vnode * resolved_vnode = gnode->gn_vnode;
        if (resolved_vnode == NULL || resolved_vnode->v_gnode != gnode)
            return EIO;

        struct usfs_mount_data * resolved_mount_data = _mount_of (resolved_vnode);
        struct usfs_node * resolved_node = _node_of (resolved_vnode);
        if (resolved_mount_data == NULL || resolved_node == NULL)
            return EIO;

        rc = retain_pager_vnode_locked (resolved_node, pager_token);
        if (rc != 0)
            return rc;

        *file_vnode = resolved_vnode;
        *mount_data = resolved_mount_data;
        *node = resolved_node;
    }

    return rc;
}

static int validate_buffer_transfer_request (const struct buf * buffer, uint64_t * offset, uint32_t * byte_count)
{
    const int rc = usfs_pager_offset (buffer, offset);
    if (rc != 0)
        return rc;

    if (buffer->b_bcount == 0)
        return EINVAL;

    if (buffer->b_bcount > USFS_MAX_DATA)
        return EINVAL;

    *byte_count = (uint32_t)buffer->b_bcount;
    if (!usfs_file_offset_count_valid ((int64_t)*offset, *byte_count))
        return EFBIG;

    return 0;
}

static int transfer_pager_buffer (const struct buf * buffer, struct usfs_pager_reference * reference)
{
    struct vnode * file_vnode;
    struct usfs_mount_data * mount_data;
    struct usfs_node * node;
    memset (reference, 0, sizeof (*reference));

    uint64_t pager_token = 0;
    int rc = resolve_buffer_transfer_target (buffer, &file_vnode, &mount_data, &node, &pager_token);
    if (rc != 0)
        return rc;

    reference->file_vnode = file_vnode;
    reference->retained = true;

    uint64_t offset;
    uint32_t byte_count;

    rc = validate_buffer_transfer_request (buffer, &offset, &byte_count);
    if (rc != 0)
        return rc;

    const struct pager_transfer transfer = { .mount_data = mount_data,
                                             .node = node,
                                             .page_data = vm_att (buffer->b_xmemd.subspace_id, buffer->b_baddr),
                                             .byte_count = byte_count,
                                             .offset = offset };

    if ((buffer->b_flags & B_READ) != 0)
        rc = read_pager_buffer (transfer, pager_token, buffer->b_flags);
    else
        rc = write_pager_buffer (&transfer, pager_token);

    vm_det (transfer.page_data);

    return rc;
}

static int transfer_pager_buffer_in_thread_context (const struct buf * buffer, struct usfs_pager_reference * reference)
{
    ut_pgio_context_t context = { 0 };

    vm_thrpgio_push (&context);

    const int rc = transfer_pager_buffer (buffer, reference);
    vm_thrpgio_pop (&context);

    return rc;
}

static void complete_pager_buffer (struct buf * buffer, const int rc)
{
    buffer->b_resid = rc == 0 ? 0 : buffer->b_bcount;

    if (rc != 0)
    {
        buffer->b_flags |= B_ERROR;
        buffer->b_error = (char)rc;
    }
    else
    {
        buffer->b_flags &= ~B_ERROR;
        buffer->b_error = 0;
    }

    iodone (buffer);
}

static void release_retained_references (const struct usfs_pager_reference * references, const unsigned reference_count)
{
    if (reference_count == 0)
        return;

    ut_pgio_context_t context = { 0 };

    vm_thrpgio_push (&context);

    for (unsigned reference_index = 0; reference_index < reference_count; ++reference_index)
    {
        if (!references[reference_index].retained)
            continue;

        VNOP_RELE (references[reference_index].file_vnode);
    }

    vm_thrpgio_pop (&context);
}

void usfs_pager_strategy (struct buf * head, const int flags, const int path)
{
    struct buf * buffer = head;

    struct usfs_pager_reference references[USFS_PAGER_BUFFER_COUNT];
    unsigned retained_reference_count = 0;

    (void)flags;
    (void)path;

    while (buffer != NULL)
    {
        struct buf * next_buffer = buffer->av_forw;
        int rc;

        if ((buffer->b_flags & B_PFPROT) != 0)
        {
            rc = 0;
        }
        else if (retained_reference_count == USFS_PAGER_BUFFER_COUNT)
        {
            rc = EIO;
        }
        else
        {
            rc = transfer_pager_buffer_in_thread_context (buffer, &references[retained_reference_count]);

            ++retained_reference_count;
        }

        complete_pager_buffer (buffer, rc);
        buffer = next_buffer;
    }

    release_retained_references (references, retained_reference_count);
}

#endif
