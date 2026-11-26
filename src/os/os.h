#ifndef OS_H
#define OS_H

#include "../base/base_types.h"
#include "../base/base_arena.h"
#include "../base/base_string.h"

#define OS_STDIN  0
#define OS_STDOUT 1
#define OS_STDERR 2

typedef struct {
    String8 out;    /* stdout */
    String8 err;    /* stderr */
    i32     code;   /* exit code */
} OS_ProcResult;

/* raw I/O */
isize   OS_Read(i32 fd, void *buf, usize size);
isize   OS_Write(i32 fd, void const *buf, usize size);
void    OS_WriteAll(i32 fd, String8 s);

/* file I/O */
String8 OS_FileRead(Arena *arena, String8 path);
b32     OS_FileWrite(String8 path, String8 data);
void    OS_FileDelete(String8 path);
i32     OS_FileOpenAppend(String8 path); /* returns fd or -1 */

/* memory */
void   *OS_MemReserve(usize size);
void    OS_MemRelease(void *ptr, usize size);

/* process — run to completion */
OS_ProcResult OS_ProcRun(Arena *arena, String8 path,
                         String8 *argv, u32 argc,
                         String8 stdin_data);

/* process — persistent, bidirectional */
typedef struct {
    i32 pid;
    i32 stdin_fd;
    i32 stdout_fd;
} OS_ProcHandle;

OS_ProcHandle OS_ProcSpawn(String8 path, String8 *argv, u32 argc);
void          OS_ProcKill(OS_ProcHandle h);

/* misc */
void OS_Exit(i32 code);
void OS_MkDir(String8 path); /* create directory, ignore EEXIST */
i32  OS_GetPid(void);

/* directory listing — direct children only, full paths */
typedef struct { String8 *paths; u32 count; } OS_PathList;
OS_PathList OS_DirList(Arena *arena, String8 dir);

/* recursive walk — calls fn(path, ctx) for each regular file */
typedef void (*OS_WalkFn)(String8 path, void *ctx);
void OS_DirWalk(Arena *arena, String8 dir, OS_WalkFn fn, void *ctx);

#endif /* OS_H */
