#ifndef HOST_CPU_AFFINITY_H
#define HOST_CPU_AFFINITY_H
/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
*/

#include <errno.h>
#include <limits.h>
#include <stddef.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <unistd.h>

struct HostCpuAffinity
{
    unsigned long *words;
    size_t map_size;
    size_t word_count;
    unsigned int count;
};

static inline void host_cpu_affinity_release(const struct HostCpuAffinity *affinity)
{
    munmap(affinity->words, affinity->map_size);
}

static inline int host_cpu_affinity(struct HostCpuAffinity *affinity)
{
    /* The raw Linux ABI returns the number of bytes used in a native
       unsigned-long bitmap and rejects buffers smaller than its mask. */
    const size_t maximum = (size_t)INT_MAX / CHAR_BIT;
    for (size_t size = sizeof(unsigned long); size <= maximum; size *= 2)
    {
        unsigned long *mask = mmap(NULL, size, PROT_READ | PROT_WRITE,
                                   MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (mask == MAP_FAILED)
            return 0;

        long used = syscall(SYS_sched_getaffinity, 0, size, mask);
        int error = errno;
        if (used > 0 && (size_t)used <= size && used % sizeof(*mask) == 0)
        {
            size_t words = (size_t)used / sizeof(*mask);
            unsigned int count = 0;
            for (size_t i = 0; i < words; i++)
                count += __builtin_popcountl(mask[i]);
            if (count)
            {
                *affinity = (struct HostCpuAffinity){ mask, size, words, count };
                return 1;
            }
        }

        munmap(mask, size);
        if (used != -1 || error != EINVAL)
            return 0;
    }
    return 0;
}

#endif
