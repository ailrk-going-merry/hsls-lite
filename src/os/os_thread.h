#ifndef OS_THREAD_H
#define OS_THREAD_H

#include "../base/base_types.h"

typedef struct OS_Thread   OS_Thread;
typedef struct OS_Mutex    OS_Mutex;
typedef struct OS_CondVar  OS_CondVar;

typedef void (*OS_ThreadFn)(void *ctx);

OS_Thread  *OS_ThreadSpawn(OS_ThreadFn fn, void *ctx);
void        OS_ThreadJoin(OS_Thread *t);

OS_Mutex   *OS_MutexAlloc(void);
void        OS_MutexFree(OS_Mutex *m);
void        OS_MutexLock(OS_Mutex *m);
b32         OS_MutexTryLock(OS_Mutex *m);
void        OS_MutexUnlock(OS_Mutex *m);

OS_CondVar *OS_CondVarAlloc(void);
void        OS_CondVarFree(OS_CondVar *cv);
void        OS_CondVarWait(OS_CondVar *cv, OS_Mutex *m);
void        OS_CondVarSignal(OS_CondVar *cv);

void        OS_SleepMs(u32 ms);

#endif /* OS_THREAD_H */
