#include "rpc.h"
#include "../os/os.h"
#include "../os/os_thread.h"

global b32       g_debug    = b_false;
global i32       g_log_fd   = -1;
global OS_Mutex *g_rpc_lock = null;

void RPC_DebugInit(i32 fd) {
    g_debug  = b_true;
    g_log_fd = fd;
}

void RPC_ThreadInit(void) {
    if (!g_rpc_lock) g_rpc_lock = OS_MutexAlloc();
}

void RPC_Log(String8 s) {
    if (!g_debug || g_log_fd < 0) return;
    OS_WriteAll(g_log_fd, s);
    OS_WriteAll(g_log_fd, Str8Lit("\n"));
}

static void rpc_log(String8 prefix, String8 body) {
    OS_WriteAll(g_log_fd, prefix);
    OS_WriteAll(g_log_fd, body);
    OS_WriteAll(g_log_fd, Str8Lit("\n---\n"));
}

String8 RPC_Read(Arena *arena) {
    /* read headers line by line until blank line */
    u8    hdr_buf[256];
    usize content_length = 0;

    while (1) {
        /* read one header line */
        usize len = 0;
        while (len < sizeof(hdr_buf) - 1) {
            u8  c;
            isize n = OS_Read(OS_STDIN, &c, 1);
            if (n <= 0) OS_Exit(0); /* client closed */
            hdr_buf[len++] = c;
            /* detect end of line */
            if (len >= 2 && hdr_buf[len-2] == '\r' && hdr_buf[len-1] == '\n') {
                len -= 2; /* strip CRLF */
                break;
            }
        }

        if (len == 0) break; /* blank line = end of headers */

        String8 line = Str8(hdr_buf, len);
        String8 cl_prefix = Str8Lit("Content-Length: ");
        if (Str8HasPrefix(line, cl_prefix)) {
            String8 num = Str8Skip(line, cl_prefix.size);
            content_length = (usize)Str8ToU64(num, 10);
        }
    }

    Assert(content_length > 0);
    u8 *body_buf = (u8*)ArenaPushBytes(arena, content_length);
    usize got = 0;
    while (got < content_length) {
        isize n = OS_Read(OS_STDIN, body_buf + got, content_length - got);
        if (n <= 0) OS_Exit(0);
        got += (usize)n;
    }
    String8 body = Str8(body_buf, content_length);
    if (g_debug) rpc_log(Str8Lit(">> "), body);
    return body;
}

void RPC_Write(String8 body) {
    ArenaTemp scratch = ScratchGet(null, 0);

    String8List header = {0};
    Str8ListPush(scratch.arena, &header, Str8Lit("Content-Length: "));
    Str8ListPush(scratch.arena, &header,
                 Str8FromU64(scratch.arena, body.size, 10));
    Str8ListPush(scratch.arena, &header, Str8Lit("\r\n\r\n"));
    String8 hdr = Str8ListJoin(scratch.arena, &header, Str8Lit(""));

    if (g_debug) rpc_log(Str8Lit("<< "), body);

    if (g_rpc_lock) OS_MutexLock(g_rpc_lock);
    OS_WriteAll(OS_STDOUT, hdr);
    OS_WriteAll(OS_STDOUT, body);
    if (g_rpc_lock) OS_MutexUnlock(g_rpc_lock);

    ScratchRelease(scratch);
}

RPCMessage RPC_Parse(Arena *arena, String8 raw) {
    RPCMessage msg = {0};
    JSONValue *root = JSON_Parse(arena, raw);
    if (!root) return msg;

    JSONValue *id_v = JSON_GetLit(root, "id");
    if (id_v) {
        if (id_v->kind == JSON_Number) {
            msg.id = Str8FromI64(arena, JSON_AsI64(id_v));
        } else if (id_v->kind == JSON_String) {
            msg.id = JSON_AsStr(id_v);
        }
    }

    msg.method           = JSON_AsStr(JSON_GetLit(root, "method"));
    msg.params           = JSON_GetLit(root, "params");
    msg.is_notification  = (id_v == null);
    return msg;
}

String8 RPC_Response(Arena *arena, String8 id, String8 result_json) {
    JSONBuilder b;
    JSON_BuildInit(&b, arena);
    JSON_ObjBegin(&b);
        JSON_KeyStr(&b, Str8Lit("jsonrpc"), Str8Lit("2.0"));
        JSON_KeyStr(&b, Str8Lit("id"), id);
        JSON_KeyRaw(&b, Str8Lit("result"), result_json);
    JSON_ObjEnd(&b);
    return JSON_BuildFinish(arena, &b);
}

String8 RPC_Error(Arena *arena, String8 id, i32 code, String8 message) {
    JSONBuilder b;
    JSON_BuildInit(&b, arena);
    JSON_ObjBegin(&b);
        JSON_KeyStr(&b, Str8Lit("jsonrpc"), Str8Lit("2.0"));
        JSON_KeyStr(&b, Str8Lit("id"), id);
        JSON_KeyObjBegin(&b, Str8Lit("error"));
            JSON_KeyI64(&b, Str8Lit("code"),    (i64)code);
            JSON_KeyStr(&b, Str8Lit("message"), message);
        JSON_ObjEnd(&b);
    JSON_ObjEnd(&b);
    return JSON_BuildFinish(arena, &b);
}
