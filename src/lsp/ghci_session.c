#include "ghci_session.h"
#include "../os/os.h"
#include "../os/os_thread.h"

#include <poll.h>
#include <sys/wait.h>

#define READY_TIMEOUT_MS  10000
#define QUERY_TIMEOUT_MS   5000
#define READ_BUF_SIZE      65536

/* prompt set at startup; every command response ends with this */
static char  const g_prompt[] = "\n>>>\n";
static usize const g_plen     = 5;

global Arena       *g_session_arena;
global String8      g_ghci_path;
global GhciSession  g_sessions[GHCI_SESSION_MAX];

void GhciSessionStore_Init(Arena *arena, String8 ghci_path) {
    g_session_arena = arena;
    g_ghci_path     = ghci_path;
    MemZero(g_sessions, sizeof(g_sessions));
}

/* accumulate bytes from fd until "\n>>>\n" appears at the end or timeout */
static String8 read_until_prompt(i32 fd, Arena *arena, i32 timeout_ms) {
    u8    buf[READ_BUF_SIZE];
    usize total = 0;

    for (;;) {
        if (total >= sizeof(buf) - 1) break;

        struct pollfd pfd = { fd, POLLIN, 0 };
        if (poll(&pfd, 1, timeout_ms) <= 0) break;

        isize n = OS_Read(fd, buf + total, sizeof(buf) - total - 1);
        if (n <= 0) break;
        total += (usize)n;

        if (total >= g_plen &&
            MemMatch(buf + total - g_plen, (u8*)g_prompt, g_plen)) break;
    }

    usize result_len = (total >= g_plen) ? total - g_plen : total;
    u8 *dest = (u8*)ArenaPushBytes(arena, result_len);
    MemCopy(dest, buf, result_len);
    return Str8(dest, result_len);
}

static void session_kill(GhciSession *s) {
    OS_WriteAll(s->stdin_fd, Str8Lit(":quit\n"));
    OS_ProcKill((OS_ProcHandle){ s->pid, s->stdin_fd, s->stdout_fd });
    s->live     = b_false;
    s->stdin_fd = s->stdout_fd = -1;
}

static b32 session_start(GhciSession *s, String8 src_dir, String8 first_file) {
    ArenaTemp scratch = ScratchGet(null, 0);
    String8 iflag = Str8Cat2(scratch.arena, Str8Lit("-i"), src_dir);
    String8 argv[] = {
        Str8Lit("-v0"),
        Str8Lit("-fno-code"),
        iflag,
        first_file,
    };

    OS_ProcHandle h = OS_ProcSpawn(g_ghci_path, argv, ArrayCount(argv));
    ScratchRelease(scratch);
    if (h.pid < 0) return b_false;

    s->live      = b_true;
    s->ready     = b_false;
    s->src_dir   = Str8Copy(g_session_arena, src_dir);
    s->pid       = h.pid;
    s->stdin_fd  = h.stdin_fd;
    s->stdout_fd = h.stdout_fd;
    s->mutex     = OS_MutexAlloc();

    /* switch to an unambiguous prompt before any queries */
    OS_WriteAll(s->stdin_fd, Str8Lit(":set prompt \"\\n>>>\\n\"\n"));

    return b_true;
}

GhciSession *GhciSession_GetOrStart(String8 src_dir, String8 first_file) {
    for (u32 i = 0; i < GHCI_SESSION_MAX; i++) {
        GhciSession *s = &g_sessions[i];
        if (s->live && Str8Match(s->src_dir, src_dir)) return s;
    }
    if (!first_file.size) return null;
    for (u32 i = 0; i < GHCI_SESSION_MAX; i++) {
        GhciSession *s = &g_sessions[i];
        if (!s->live) {
            session_start(s, src_dir, first_file);
            return s->live ? s : null;
        }
    }
    return null;
}

String8 GhciSession_Reload(GhciSession *s, Arena *arena) {
    if (!s || !s->live) return Str8(null, 0);

    OS_MutexLock(s->mutex);

    if (!s->ready) {
        ArenaTemp tmp = ScratchGet(&arena, 1);
        read_until_prompt(s->stdout_fd, tmp.arena, READY_TIMEOUT_MS);
        ScratchRelease(tmp);
        s->ready = b_true;
    }

    OS_WriteAll(s->stdin_fd, Str8Lit(":reload\n"));
    String8 out = read_until_prompt(s->stdout_fd, arena, QUERY_TIMEOUT_MS);

    if (out.size == 0) {
        int st;
        if (waitpid((pid_t)s->pid, &st, WNOHANG) == (pid_t)s->pid)
            s->live = b_false;
    }

    OS_MutexUnlock(s->mutex);
    return out;
}

String8 GhciSession_Type(GhciSession *s, Arena *arena, String8 word) {
    if (!s || !s->live) return Str8(null, 0);

    /* don't block hover — if GHCi is busy or not yet ready, return nothing */
    if (!OS_MutexTryLock(s->mutex)) return Str8(null, 0);
    if (!s->ready) { OS_MutexUnlock(s->mutex); return Str8(null, 0); }

    ArenaTemp scratch = ScratchGet(&arena, 1);
    String8 cmd = Str8Cat3(scratch.arena, Str8Lit(":type "), word, Str8Lit("\n"));
    OS_WriteAll(s->stdin_fd, cmd);
    ScratchRelease(scratch);

    String8 resp = read_until_prompt(s->stdout_fd, arena, QUERY_TIMEOUT_MS);

    if (resp.size == 0) {
        int st;
        if (waitpid((pid_t)s->pid, &st, WNOHANG) == (pid_t)s->pid)
            s->live = b_false;
        OS_MutexUnlock(s->mutex);
        return Str8(null, 0);
    }

    OS_MutexUnlock(s->mutex);

    resp = Str8Trim(resp);
    if (!resp.size) return Str8(null, 0);
    if (Str8HasPrefix(resp, Str8Lit("<interactive>"))) return Str8(null, 0);

    return resp;
}

void GhciSession_Stop(GhciSession *s) {
    if (!s || !s->live) return;
    session_kill(s);
}

String8 GhciSession_SrcDir(Arena *arena, String8 uri) {
    String8 path = Str8HasPrefix(uri, Str8Lit("file://"))
                   ? Str8Skip(uri, 7) : uri;
    usize slash = 0;
    for (usize i = path.size; i > 0; i--) {
        if (path.str[i-1] == '/') { slash = i - 1; break; }
    }
    return Str8Copy(arena, Str8Prefix(path, slash));
}

String8 GhciSession_ModuleName(Arena *arena, String8 src, String8 uri) {
    String8 kw = Str8Lit("module ");
    b32 at_line_start = b_true;
    for (usize i = 0; i + kw.size <= src.size; i++) {
        if (at_line_start && MemMatch(src.str + i, kw.str, kw.size)) {
            String8 rest = Str8Skip(src, i + kw.size);
            usize end = 0;
            while (end < rest.size &&
                   rest.str[end] != ' '  && rest.str[end] != '(' &&
                   rest.str[end] != '\n' && rest.str[end] != '\r') end++;
            if (end > 0) return Str8Copy(arena, Str8Prefix(rest, end));
        }
        at_line_start = (src.str[i] == '\n');
    }
    String8 path = Str8HasPrefix(uri, Str8Lit("file://")) ? Str8Skip(uri, 7) : uri;
    usize slash = 0;
    for (usize i = path.size; i > 0; i--) {
        if (path.str[i-1] == '/') { slash = i; break; }
    }
    String8 stem = Str8Skip(path, slash);
    if (stem.size > 3 && MemMatch(stem.str + stem.size - 3, (u8*)".hs", 3))
        stem = Str8Prefix(stem, stem.size - 3);
    return Str8Copy(arena, stem);
}
