#ifndef MHS_SESSION_H
#define MHS_SESSION_H

#include "../base/base_types.h"
#include "../base/base_arena.h"
#include "../base/base_string.h"

/*
 * One MhsSession = one persistent mhs REPL process for a source root.
 *
 * Current model: one session per src_dir (the directory containing the file).
 * Future model:  one session per cabal project root, shared across documents.
 *
 * Session lifecycle:
 *   Open  → MhsSession_GetOrStart   (starts mhs --stdin --interactive)
 *   Save  → MhsSession_Restart      (reloads module so types stay fresh)
 *   Close → MhsSession_Stop
 *   Hover → MhsSession_Type
 */

#define MHS_SESSION_MAX 64

typedef struct {
    b32     live;
    b32     ready;    /* banner drained, session accepting queries */
    String8 src_dir;
    String8 module_name;
    i32     pid;
    i32     stdin_fd;
    i32     stdout_fd;
} MhsSession;

void        MhsSessionStore_Init(Arena *arena, String8 mhs_path);

MhsSession *MhsSession_GetOrStart(String8 src_dir, String8 module_name);
void        MhsSession_Restart(MhsSession *s, String8 module_name);
String8     MhsSession_Type(MhsSession *s, Arena *arena, String8 word);
void        MhsSession_Stop(MhsSession *s);

/* helpers for callers */
String8     MhsSession_SrcDir(Arena *arena, String8 uri);
String8     MhsSession_ModuleName(Arena *arena, String8 src, String8 uri);

#endif /* MHS_SESSION_H */
