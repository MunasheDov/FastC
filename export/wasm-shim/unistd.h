#pragma once
#include <stddef.h>
typedef long ssize_t;
ssize_t read(int fd, void *buf, size_t n);
ssize_t write(int fd, const void *buf, size_t n);
int close(int fd);
int getpid(void);
int usleep(unsigned int usec);
extern char **environ;
