#pragma once
#define O_RDONLY 0
#define O_WRONLY 1
#define O_RDWR 2
#define O_CREAT 0100
#define O_NONBLOCK 04000
int fcntl(int fd, int cmd, ...);
int open(const char *path, int flags, ...);
#define F_GETFL 3
#define F_SETFL 4
#define FD_CLOEXEC 1
