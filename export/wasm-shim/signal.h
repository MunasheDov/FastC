#pragma once
typedef unsigned long sigset_t;
typedef void (*sighandler_t)(int);
sighandler_t signal(int sig, sighandler_t handler);
int sigemptyset(sigset_t *s);
int sigaction(int sig, const void *act, void *old);
struct sigaction { void *sa_handler; sigset_t sa_mask; int sa_flags; void *sa_restorer; };
#define SIGINT 2
#define SIGTERM 15
#define SIGPIPE 13
#define SIGSEGV 11
#define SIGBUS 7
#define SIGABRT 6
#define SIGFPE 8
#define SIG_IGN ((void*)1)
#define SA_SIGINFO 4
