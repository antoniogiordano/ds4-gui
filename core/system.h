/* What macOS and Linux do in different ways: system_mac.c and system_linux.c.
 * Everything else in core is the same source on both. */
#ifndef SYSTEM_H
#define SYSTEM_H
#include <spawn.h>
#include <stdint.h>
#include <sys/types.h>
#include "util.h"

#ifdef __APPLE__
#define st_mtim st_mtimespec
#endif

double sys_time(void);                         /* seconds, not counting sleep */
int sys_gpu_load(void);                        /* % of the whole computer, -1 when unknown */
typedef struct { uint64_t cpu, disk; double memory; } sys_use; /* ns, bytes read, bytes */
bool sys_usage(int pid, sys_use *u);
void sys_no_sigpipe(int fd);                   /* writing to a closed fd fails instead of ending the app */
int sys_open(const char *path, int flags, mode_t mode); /* refuses a link anywhere in the path */
/* posix_spawn, but the child gets only the files named in fa. flags: for posix_spawnattr_setflags. */
int sys_spawn(pid_t *pid, const char *program, posix_spawn_file_actions_t *fa, posix_spawnattr_t *at, int flags, char *const argv[], char *const env[]);
bool sys_is_image(const void *data, size_t len);
/* On white, turned as the camera says, at most side pixels. NULL when it cannot be read; the caller frees it. */
char *sys_jpeg(const void *data, size_t len, int side, size_t *size);
char *sys_composed(char *name);                /* accents joined to their letters; takes name, returns one to free */
#endif
