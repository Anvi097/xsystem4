/* Minimal mmap shim for Vita: copies file contents into malloc'd memory. */
#ifndef VITA_COMPAT_MMAN_H
#define VITA_COMPAT_MMAN_H
#include <stdlib.h>
#include <unistd.h>
#include <sys/types.h>
#define PROT_NONE 0
#define PROT_READ 1
#define PROT_WRITE 2
#define PROT_EXEC 4
#define MAP_SHARED 1
#define MAP_PRIVATE 2
#define MAP_ANONYMOUS 0x20
#define MAP_ANON MAP_ANONYMOUS
#define MAP_FAILED ((void *)-1)
static inline void *mmap(void *addr, size_t len, int prot, int flags, int fd, off_t off)
{
    (void)addr; (void)prot;
    void *p = calloc(1, len ? len : 1);
    if (!p) return MAP_FAILED;
    if (!(flags & MAP_ANONYMOUS)) {
        size_t done = 0;
        if (lseek(fd, off, SEEK_SET) < 0) { free(p); return MAP_FAILED; }
        while (done < len) {
            ssize_t n = read(fd, (char *)p + done, len - done);
            if (n <= 0) break;
            done += n;
        }
    }
    return p;
}
static inline int munmap(void *addr, size_t len) { (void)len; free(addr); return 0; }
#endif
