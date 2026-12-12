#pragma once
#include <stddef.h>
struct stat { long st_mode; long st_size; };
int stat(const char *path, struct stat *st);
int mkdir(const char *path, int mode);
#define S_IFMT 0170000
#define S_IFREG 0100000
#define S_IFDIR 0040000
