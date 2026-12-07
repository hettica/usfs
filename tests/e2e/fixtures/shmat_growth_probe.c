// Copyright (c) 2026 Raman Dzehtsiar
// SPDX-License-Identifier: MIT

#include <sys/shm.h>
#include <sys/stat.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

enum { PAGE_BYTES = 4096, HEADER_OFFSET = 16, HEADER_BYTE = 0xa5 };

static int copy_to_mapping (const int descriptor)
{
    unsigned char * mapping = shmat (descriptor, NULL, SHM_MAP);
    if (mapping == (void *)-1)
    {
        perror ("shmat");
        return 1;
    }

    int failed = 1;
    int ends[2];
    if (pipe (ends) != 0)
        perror ("pipe");
    else
    {
        const unsigned char marker = HEADER_BYTE;
        if (write (ends[1], &marker, sizeof (marker)) != sizeof (marker))
            perror ("write marker to pipe");
        else
        {
            const ssize_t copied = read (ends[0], mapping + HEADER_OFFSET, sizeof (marker));
            const int error = copied < 0 ? errno : 0;
            printf ("copy=%ld errno=%d ", (long)copied, error);
            failed = copied != sizeof (marker);
        }
        close (ends[0]);
        close (ends[1]);
    }
    if (shmdt (mapping) != 0)
    {
        perror ("shmdt");
        return 1;
    }
    return failed;
}

static int verify_page (const char * path)
{
    const int descriptor = open (path, O_RDONLY);
    if (descriptor < 0)
    {
        perror ("reopen file");
        return 1;
    }

    unsigned char actual[PAGE_BYTES];
    const unsigned char expected[PAGE_BYTES] = { [HEADER_OFFSET] = HEADER_BYTE };
    struct stat attributes;
    int failed = 1;
    if (fstat (descriptor, &attributes) != 0)
        perror ("stat reopened file");
    else
    {
        const ssize_t count = read (descriptor, actual, sizeof (actual));
        const int match = count == sizeof (actual) && memcmp (actual, expected, sizeof (actual)) == 0;
        printf ("size=%lld bytes_read=%ld byte16=%d page_match=%d\n", (long long)attributes.st_size,
                (long)count, count > HEADER_OFFSET ? actual[HEADER_OFFSET] : -1, match);
        failed = attributes.st_size != PAGE_BYTES || !match;
    }
    if (close (descriptor) != 0)
        return 1;
    return failed;
}

static int check_growth (const off_t initial_size)
{
    char path[] = "shmat-growth-XXXXXX";
    const int descriptor = mkstemp (path);
    if (descriptor < 0)
    {
        perror ("create mapped file");
        return 1;
    }

    printf ("initial=%ld ", (long)initial_size);
    int failed = 1;
    if (initial_size && ftruncate (descriptor, initial_size) != 0)
        perror ("pre-size mapped file");
    else
        failed = copy_to_mapping (descriptor);

    if (close (descriptor) != 0)
        failed = 1;
    if (verify_page (path) != 0)
        failed = 1;
    if (unlink (path) != 0)
        failed = 1;
    return failed;
}

int main (int argc, char ** argv)
{
    if (argc != 2 || chdir (argv[1]) != 0)
        return 1;

    const int empty_failed = check_growth (0);
    const int sized_failed = check_growth (PAGE_BYTES);
    return empty_failed || sized_failed;
}
