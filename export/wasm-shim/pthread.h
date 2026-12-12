#pragma once
typedef unsigned long pthread_t;
typedef struct { int __magic; } pthread_mutex_t;
#define PTHREAD_MUTEX_INITIALIZER {0}
int pthread_mutex_init(pthread_mutex_t *m, const void *attr);
int pthread_mutex_lock(pthread_mutex_t *m);
int pthread_mutex_unlock(pthread_mutex_t *m);
int pthread_create(pthread_t *t, const void *attr, void *(*fn)(void*), void *arg);
int pthread_detach(pthread_t t);
