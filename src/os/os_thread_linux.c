#define _POSIX_C_SOURCE 200809L
#include "os_thread.h"
#include "../base/base_types.h"

#include <pthread.h>
#include <stdlib.h>
#include <time.h>

struct OS_Thread {
    pthread_t handle;
};

struct OS_Mutex {
    pthread_mutex_t m;
};

struct OS_CondVar {
    pthread_cond_t c;
};

typedef struct {
    OS_ThreadFn fn;
    void       *ctx;
} ThreadTrampolineCtx;

static void *thread_trampoline(void *raw) {
    ThreadTrampolineCtx *tctx = (ThreadTrampolineCtx*)raw;
    OS_ThreadFn fn  = tctx->fn;
    void       *ctx = tctx->ctx;
    free(tctx);
    fn(ctx);
    return null;
}

OS_Thread *OS_ThreadSpawn(OS_ThreadFn fn, void *ctx) {
    OS_Thread *t = (OS_Thread*)malloc(sizeof(OS_Thread));
    ThreadTrampolineCtx *tctx = (ThreadTrampolineCtx*)malloc(sizeof(ThreadTrampolineCtx));
    tctx->fn  = fn;
    tctx->ctx = ctx;
    pthread_create(&t->handle, null, thread_trampoline, tctx);
    return t;
}

void OS_ThreadJoin(OS_Thread *t) {
    pthread_join(t->handle, null);
    free(t);
}

OS_Mutex *OS_MutexAlloc(void) {
    OS_Mutex *m = (OS_Mutex*)malloc(sizeof(OS_Mutex));
    pthread_mutex_init(&m->m, null);
    return m;
}

void OS_MutexFree(OS_Mutex *m) {
    pthread_mutex_destroy(&m->m);
    free(m);
}

void OS_MutexLock(OS_Mutex *m) {
    pthread_mutex_lock(&m->m);
}

b32 OS_MutexTryLock(OS_Mutex *m) {
    return pthread_mutex_trylock(&m->m) == 0 ? b_true : b_false;
}

void OS_MutexUnlock(OS_Mutex *m) {
    pthread_mutex_unlock(&m->m);
}

OS_CondVar *OS_CondVarAlloc(void) {
    OS_CondVar *cv = (OS_CondVar*)malloc(sizeof(OS_CondVar));
    pthread_cond_init(&cv->c, null);
    return cv;
}

void OS_CondVarFree(OS_CondVar *cv) {
    pthread_cond_destroy(&cv->c);
    free(cv);
}

void OS_CondVarWait(OS_CondVar *cv, OS_Mutex *m) {
    pthread_cond_wait(&cv->c, &m->m);
}

void OS_CondVarSignal(OS_CondVar *cv) {
    pthread_cond_signal(&cv->c);
}

void OS_SleepMs(u32 ms) {
    struct timespec ts;
    ts.tv_sec  = ms / 1000;
    ts.tv_nsec = (long)(ms % 1000) * 1000000L;
    nanosleep(&ts, null);
}
