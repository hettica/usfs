// Copyright (c) 2026 Raman Dzehtsiar
// SPDX-License-Identifier: MIT
#include "usfs_common.h"

static int query_implementation_lifecycle (const mid_t module, const dev_t device)
{
    struct usfs_kext_lifecycle_state state = { 0 };
    struct usfs_kext_lifecycle_query query = { 0 };

    query.magic = USFS_CONFIG_DDS_MAGIC;
    query.abi_version = USFS_CONFIG_ABI_VERSION;
    query.size = sizeof (query);
    query.user_buffer = (uint64_t)(unsigned long)&state;

    const int rc = usfs_proxy_command (module, device, USFS_CFG_QUERY_LIFECYCLE, &query, sizeof (query));
    if (rc != 0)
    {
        fprintf (stderr, "Failed to query implementation lifecycle: %s\n", strerror (errno));
        return 1;
    }

    return state.state == USFS_KEXT_STATE_ACTIVE ? 0 : 1;
}

static int reject_active_export (const mid_t module, const dev_t device)
{
    errno = 0;
    const int rc = usfs_proxy_command (module, device, USFS_CFG_INSTRUMENTATION_EXPORT, NULL, 0);
    if (rc != 0 && (errno == EBUSY || errno == EINVAL))
        return 0;

    fprintf (stderr, "Failed to reject active coverage export: result=%d errno=%d\n", rc, errno);
    return 1;
}

int main(int argc, char **argv)
{
    if (argc < 2 || argc > 3) return 2;
    mid_t module;
    struct usfs_proxy_status status;
    if (usfs_proxy_query_user(&module, &status) != USFS_QUERY_PRESENT) return 1;
    if (strcmp (argv[1], "config-query") == 0 && argc == 2)
        return query_implementation_lifecycle (module, (dev_t)status.device);
    if (strcmp (argv[1], "config-export") == 0 && argc == 2)
        return reject_active_export (module, (dev_t)status.device);
    if (!strcmp(argv[1], "direct-term") && argc == 2)
    {
        const mid_t implementation = usfs_kext_get_module_id();
        if (!implementation || status.state != USFS_PROXY_ACTIVE) return 1;
        errno = 0;
        const int rc = usfs_proxy_command(implementation, (dev_t)status.device,
                                          USFS_CFG_TERM, NULL, 0);
        if (rc != 0 && errno == EBUSY) return 0;
        fprintf(stderr, "direct CFG_TERM unexpectedly returned %d (errno=%d)\n", rc, errno);
        return 1;
    }
    if (!strcmp(argv[1], "open"))
    {
        int fd = open("/dev/usfs0/status", O_RDONLY);
        if (fd < 0) return errno == ENODEV || errno == ENOENT || errno == EBUSY ? 0 : 1;
        return close(fd) ? 1 : 0;
    }
    struct usfs_proxy_test_control request = {0};
    if (!strcmp(argv[1], "arm") && argc == 3)
    {
        request.operation = 1;
        request.point = (uint32_t)atoi(argv[2]);
        if (request.point < 1 || request.point > USFS_PROXY_TEST_POINT_MAX) return 2;
    }
    else if (!strcmp(argv[1], "release") && argc == 2) request.operation = 2;
    else if (strcmp(argv[1], "query") || argc != 2) return 2;
    errno = 0;
    int rc = usfs_proxy_command(module, 0, USFS_PROXY_TEST, &request, sizeof(request));
    if (request.operation == 0 && (rc == 0 || errno <= (int)USFS_PROXY_TEST_POINT_MAX))
    { printf("%d\n", rc ? errno : 0); return 0; }
    if (rc) perror("proxy test control");
    return rc ? 1 : 0;
}
