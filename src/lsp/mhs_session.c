#include "mhs_session.h"
#include "../os/os.h"

#include <poll.h>
#include <sys/wait.h>

#define READY_POLL_MS      100   /* quick check: is the banner ready yet? */
#define QUERY_TIMEOUT_MS  3000
#define READ_BUF_SIZE     8192

/* mhs REPL prompt in --stdin mode ends each section with "\nmhs> " */
static char const g_prompt[]  = "\nmhs> ";
static usize const g_plen     = 6;

global Arena    *g_session_arena;
global String8   g_mhs_path;
global MhsSession g_sessions[MHS_SESSION_MAX];

void MhsSessionStore_Init(Arena *arena, String8 mhs_path) {
    g_session_arena = arena;
    g_mhs_path      = mhs_path;
    MemZero(g_sessions, sizeof(g_sessions));
}

/* accumulate bytes from fd until "\nmhs> " appears at the end or timeout */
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

static void session_kill(MhsSession *s) {
    OS_WriteAll(s->stdin_fd, Str8Lit(":quit\n"));
    OS_ProcKill((OS_ProcHandle){ s->pid, s->stdin_fd, s->stdout_fd });
    s->live     = b_false;
    s->stdin_fd = s->stdout_fd = -1;
}

static b32 session_start(MhsSession *s, String8 src_dir, String8 module_name) {
    ArenaTemp scratch = ScratchGet(&g_session_arena, 1);

    String8 iflag = Str8Cat2(scratch.arena, Str8Lit("-i"), src_dir);
    String8 argv[] = {
        Str8Lit("--stdin"),
        Str8Lit("--interactive"),
        iflag,
        module_name,
    };

    OS_ProcHandle h = OS_ProcSpawn(g_mhs_path, argv, ArrayCount(argv));
    ScratchRelease(scratch);

    if (h.pid < 0) return b_false;

    s->live        = b_true;
    s->ready       = b_false;  /* banner drained lazily on first query */
    s->src_dir     = Str8Copy(g_session_arena, src_dir);
    s->module_name = Str8Copy(g_session_arena, module_name);
    s->pid         = h.pid;
    s->stdin_fd    = h.stdin_fd;
    s->stdout_fd   = h.stdout_fd;

    return b_true;
}

MhsSession *MhsSession_GetOrStart(String8 src_dir, String8 module_name) {
    for (u32 i = 0; i < MHS_SESSION_MAX; i++) {
        MhsSession *s = &g_sessions[i];
        if (s->live && Str8Match(s->src_dir, src_dir)) return s;
    }
    for (u32 i = 0; i < MHS_SESSION_MAX; i++) {
        MhsSession *s = &g_sessions[i];
        if (!s->live) {
            session_start(s, src_dir, module_name);
            return s->live ? s : null;
        }
    }
    return null;
}

void MhsSession_Restart(MhsSession *s, String8 module_name) {
    if (!s) return;
    String8 src_dir = s->src_dir;
    if (s->live) session_kill(s);
    s->ready = b_false;
    session_start(s, src_dir, module_name);
}

String8 MhsSession_Type(MhsSession *s, Arena *arena, String8 word) {
    if (!s || !s->live) return Str8(null, 0);

    /* drain startup banner if not yet done; return null if still loading */
    if (!s->ready) {
        ArenaTemp tmp = ScratchGet(&arena, 1);
        read_until_prompt(s->stdout_fd, tmp.arena, READY_POLL_MS);
        ScratchRelease(tmp);

        struct pollfd pfd = { s->stdout_fd, POLLIN, 0 };
        if (poll(&pfd, 1, 0) > 0) return Str8(null, 0); /* still data buffered */
        s->ready = b_true;
    }

    ArenaTemp scratch = ScratchGet(&arena, 1);
    String8 cmd = Str8Cat3(scratch.arena, Str8Lit(":type "), word, Str8Lit("\n"));
    OS_WriteAll(s->stdin_fd, cmd);
    ScratchRelease(scratch);

    String8 resp = read_until_prompt(s->stdout_fd, arena, QUERY_TIMEOUT_MS);

    /* if nothing came back the process likely died */
    if (resp.size == 0) {
        int st;
        if (waitpid((pid_t)s->pid, &st, WNOHANG) == (pid_t)s->pid)
            s->live = b_false;
        return Str8(null, 0);
    }

    resp = Str8Trim(resp);
    if (resp.size == 0)                                    return Str8(null, 0);
    if (Str8HasPrefix(resp, Str8Lit("error:")))            return Str8(null, 0);
    if (Str8HasPrefix(resp, Str8Lit("no location:")))      return Str8(null, 0);

    return resp;
}

void MhsSession_Stop(MhsSession *s) {
    if (!s || !s->live) return;
    session_kill(s);
}

String8 MhsSession_SrcDir(Arena *arena, String8 uri) {
    String8 path = Str8HasPrefix(uri, Str8Lit("file://"))
                   ? Str8Skip(uri, 7) : uri;
    usize slash = 0;
    for (usize i = path.size; i > 0; i--) {
        if (path.str[i-1] == '/') { slash = i - 1; break; }
    }
    return Str8Copy(arena, Str8Prefix(path, slash));
}

String8 MhsSession_ModuleName(Arena *arena, String8 src, String8 uri) {
    /* scan source for "module <Name>" at start of a line */
    String8 kw = Str8Lit("module ");
    b32 at_line_start = b_true;
    for (usize i = 0; i + kw.size <= src.size; i++) {
        if (at_line_start && MemMatch(src.str + i, kw.str, kw.size)) {
            String8 rest = Str8Skip(src, i + kw.size);
            usize end = 0;
            while (end < rest.size &&
                   rest.str[end] != ' '  && rest.str[end] != '(' &&
                   rest.str[end] != '\n' && rest.str[end] != '\r') {
                end++;
            }
            if (end > 0) return Str8Copy(arena, Str8Prefix(rest, end));
        }
        at_line_start = (src.str[i] == '\n');
    }

    /* fall back to filename stem from URI */
    String8 path = Str8HasPrefix(uri, Str8Lit("file://"))
                   ? Str8Skip(uri, 7) : uri;
    usize slash = 0;
    for (usize i = path.size; i > 0; i--) {
        if (path.str[i-1] == '/') { slash = i; break; }
    }
    String8 stem = Str8Skip(path, slash);
    if (stem.size > 3 && MemMatch(stem.str + stem.size - 3, (u8*)".hs", 3))
        stem = Str8Prefix(stem, stem.size - 3);
    return Str8Copy(arena, stem);
}
