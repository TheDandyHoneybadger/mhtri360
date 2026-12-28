/* The console's file system in one respect, for the test of the saves: a file can't be renamed into another folder. */
#include <errno.h>
#include <stdio.h>
#include <string.h>

int __real_rename(const char *from, const char *to);
int __wrap_rename(const char *from, const char *to);
int __wrap_rename(const char *from, const char *to)
{
    const char *a = strrchr(from, '/'), *b = strrchr(to, '/');
    if (!a || !b || a - from != b - to || strncmp(from, to, (size_t)(a - from))) { errno = EACCES; return -1; }
    return __real_rename(from, to);
}
