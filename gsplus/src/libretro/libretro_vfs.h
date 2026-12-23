#ifndef GSPLUS_LIBRETRO_VFS_H
#define GSPLUS_LIBRETRO_VFS_H
#include <stdio.h>
#include "libretro.h"

/* fopen that also takes a path only RetroArch opens, through its VFS */
/* a path only RetroArch opens (a scheme, as Android's saf://) */
int content_is_frontend(const char *path);
FILE *content_fopen(const char *path, const char *mode);
void content_vfs_init(retro_environment_t environ_cb);

#endif
