#ifndef GHCI_SESSION_H
#define GHCI_SESSION_H

#include "../base/base_types.h"
#include "../base/base_arena.h"
#include "../base/base_string.h"
#include "../os/os_thread.h"

/*
 * One GhciSession = one persistent ghci process for a source root.
 * Session lifecycle:
 *   Open  → GhciSession_GetOrStart  (spawns ghci -v0 -fno-code <first_file>)
 *   Save  → GhciSession_Reload      (sends :reload, returns raw output)
 *   Close → GhciSession_Stop
 *   Hover → GhciSession_Type
 */

#define GHCI_SESSION_MAX 64

typedef struct {
    b32        live;
    b32        ready;    /* startup banner drained, session accepting queries */
    String8    src_dir;
    i32        pid;
    i32        stdin_fd;
    i32        stdout_fd;
    OS_Mutex  *mutex;    /* serializes Reload and Type across threads */
} GhciSession;

void         GhciSessionStore_Init(Arena *arena, String8 ghci_path);

/* pass first_file="" to look up without starting a new session */
GhciSession *GhciSession_GetOrStart(String8 src_dir, String8 first_file);
String8      GhciSession_Reload(GhciSession *s, Arena *arena);
String8      GhciSession_Type(GhciSession *s, Arena *arena, String8 word);
void         GhciSession_Stop(GhciSession *s);

String8      GhciSession_SrcDir(Arena *arena, String8 uri);
String8      GhciSession_ModuleName(Arena *arena, String8 src, String8 uri);

#endif /* GHCI_SESSION_H */
