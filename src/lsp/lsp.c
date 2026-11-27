#include "lsp.h"
#include "document.h"
#include "symbols.h"
#include "ghci_session.h"
#include "index.h"
#include "../os/os.h"
#include "../os/os_thread.h"
#include "../json/json.h"

global TSCtx   *g_ts;
global Arena   *g_perm_arena;
global String8  g_root_uri;

/* ---- background diagnostics worker ---- */

typedef struct {
    String8 uri;
} DiagItem;

typedef struct {
    OS_Mutex   *mutex;
    OS_CondVar *cv;
    Arena      *arena;              /* cleared per-post, holds snapshot */
    DiagItem    items[DOC_MAX];
    u32         item_count;
    b32         has_pending;
    b32         running;
} DiagWorker;

global DiagWorker g_diag_worker;

/* ---- diagnostics ---- */

static void publish_diagnostics(Arena *arena, String8 uri, String8 ghci_out);

/* snapshot all currently open documents and wake the worker */
static void diag_post_all(void) {
    Document *docs[DOC_MAX];
    u32 count = DocStore_All(docs, DOC_MAX);

    OS_MutexLock(g_diag_worker.mutex);
    ArenaClear(g_diag_worker.arena);
    g_diag_worker.item_count = 0;
    for (u32 i = 0; i < count; i++) {
        DiagItem *item = &g_diag_worker.items[i];
        item->uri = Str8Copy(g_diag_worker.arena, docs[i]->uri);
        g_diag_worker.item_count++;
    }
    g_diag_worker.has_pending = b_true;
    OS_CondVarSignal(g_diag_worker.cv);
    OS_MutexUnlock(g_diag_worker.mutex);
}

static void diag_worker_fn(void *ctx) {
    Unused(ctx);
    Arena *work_arena = ArenaAlloc(MB(4));

    for (;;) {
        OS_MutexLock(g_diag_worker.mutex);
        while (!g_diag_worker.has_pending && g_diag_worker.running)
            OS_CondVarWait(g_diag_worker.cv, g_diag_worker.mutex);
        if (!g_diag_worker.running) {
            OS_MutexUnlock(g_diag_worker.mutex);
            break;
        }
        OS_MutexUnlock(g_diag_worker.mutex);

        /* debounce */
        OS_SleepMs(200);

        /* grab snapshot of all pending items */
        OS_MutexLock(g_diag_worker.mutex);
        if (!g_diag_worker.has_pending) {
            OS_MutexUnlock(g_diag_worker.mutex);
            continue;
        }
        u32       count = g_diag_worker.item_count;
        DiagItem *items = PushArray(work_arena, DiagItem, count);
        for (u32 i = 0; i < count; i++)
            items[i].uri = Str8Copy(work_arena, g_diag_worker.items[i].uri);
        g_diag_worker.has_pending = b_false;
        OS_MutexUnlock(g_diag_worker.mutex);

        /* reload once per unique src_dir, publish diagnostics per uri */
        for (u32 i = 0; i < count; i++) {
            String8 src_dir = GhciSession_SrcDir(work_arena, items[i].uri);

            b32 done = b_false;
            for (u32 j = 0; j < i; j++) {
                String8 sd = GhciSession_SrcDir(work_arena, items[j].uri);
                if (Str8Match(sd, src_dir)) { done = b_true; break; }
            }
            if (done) continue;

            String8 file_path = Str8HasPrefix(items[i].uri, Str8Lit("file://"))
                                ? Str8Skip(items[i].uri, 7) : items[i].uri;
            GhciSession *s = GhciSession_GetOrStart(src_dir, file_path);
            String8 out = s ? GhciSession_Reload(s, work_arena) : Str8(null, 0);

            for (u32 j = 0; j < count; j++) {
                String8 sd = GhciSession_SrcDir(work_arena, items[j].uri);
                if (!Str8Match(sd, src_dir)) continue;
                publish_diagnostics(work_arena, items[j].uri, out);
            }
        }

        ArenaClear(work_arena);
    }
}

/* extract the last path component from a URI or file path */
static String8 uri_basename(String8 uri) {
    usize i = uri.size;
    while (i > 0 && uri.str[i-1] != '/') i--;
    return Str8(uri.str + i, uri.size - i);
}

/*
 * Parse GHCi reload output for diagnostics belonging to uri.
 * GHCi format: path:line:col[-endcol]: (error|warning)[...]:
 *                  message line(s)
 */
static void publish_diagnostics(Arena *arena, String8 uri, String8 ghci_out) {
    String8 file_path = Str8HasPrefix(uri, Str8Lit("file://"))
                        ? Str8Skip(uri, 7) : uri;

    JSONBuilder diag_arr;
    JSON_BuildInit(&diag_arr, arena);
    JSON_ArrBegin(&diag_arr);

    String8 src = ghci_out;
    while (src.size > 0) {
        usize nl   = Str8FindByte(src, '\n');
        String8 ln = (nl == ~(usize)0) ? src : Str8Prefix(src, nl);
        src = (nl == ~(usize)0) ? Str8(null, 0) : Str8Skip(src, nl + 1);

        /* skip blank lines and indented continuation lines */
        if (!ln.size || ln.str[0] == ' ' || ln.str[0] == '\t') continue;

        /* find first colon followed by digits: marks path/line boundary */
        usize colon1 = ~(usize)0;
        for (usize k = 1; k < ln.size; k++) {
            if (ln.str[k] == ':' && k + 1 < ln.size &&
                ln.str[k+1] >= '0' && ln.str[k+1] <= '9') {
                colon1 = k; break;
            }
        }
        if (colon1 == ~(usize)0) continue;

        /* check path matches our file (exact, then basename fallback) */
        String8 path = Str8Prefix(ln, colon1);
        if (!Str8Match(path, file_path)) {
            if (!Str8Match(uri_basename(path), uri_basename(file_path))) continue;
        }

        String8 rest = Str8Skip(ln, colon1 + 1);

        /* parse line number */
        usize c2 = Str8FindByte(rest, ':');
        if (c2 == ~(usize)0) continue;
        i64 row = Str8ToI64(Str8Prefix(rest, c2)) - 1;
        rest = Str8Skip(rest, c2 + 1);

        /* parse col number, strip optional -endcol range */
        usize c3 = Str8FindByte(rest, ':');
        if (c3 == ~(usize)0) continue;
        String8 col_part = Str8Prefix(rest, c3);
        usize dash = Str8FindByte(col_part, '-');
        if (dash != ~(usize)0) col_part = Str8Prefix(col_part, dash);
        i64 col = Str8ToI64(col_part) - 1;
        rest = Str8Skip(rest, c3 + 1);

        /* rest: " error[...]: msg" or " warning[...]: msg" */
        while (rest.size > 0 && rest.str[0] == ' ') rest = Str8Skip(rest, 1);

        i64 severity;
        if      (Str8HasPrefix(rest, Str8Lit("error")))   severity = 1;
        else if (Str8HasPrefix(rest, Str8Lit("warning"))) severity = 2;
        else continue;

        usize sc = Str8FindByte(rest, ':');
        if (sc == ~(usize)0) continue;
        rest = Str8Skip(rest, sc + 1);
        while (rest.size > 0 && rest.str[0] == ' ') rest = Str8Skip(rest, 1);

        /* collect single-line message and any indented continuation lines */
        ArenaTemp scratch = ScratchGet(&arena, 1);
        String8List msg_lines = {0};
        if (rest.size > 0) Str8ListPush(scratch.arena, &msg_lines, rest);

        while (src.size > 0) {
            usize nnl   = Str8FindByte(src, '\n');
            String8 nln = (nnl == ~(usize)0) ? src : Str8Prefix(src, nnl);
            if (nln.size == 0 || nln.str[0] == ' ' || nln.str[0] == '\t') {
                src = (nnl == ~(usize)0) ? Str8(null, 0) : Str8Skip(src, nnl + 1);
                String8 stripped = Str8Trim(nln);
                if (stripped.size > 0)
                    Str8ListPush(scratch.arena, &msg_lines, stripped);
            } else {
                break;
            }
        }

        String8 msg = msg_lines.node_count > 0
                      ? Str8ListJoin(arena, &msg_lines, Str8Lit("\n"))
                      : Str8Lit("error");
        ScratchRelease(scratch);

        if (row < 0) row = 0;
        if (col < 0) col = 0;

        JSON_ObjBegin(&diag_arr);
            JSON_KeyObjBegin(&diag_arr, Str8Lit("range"));
                JSON_KeyObjBegin(&diag_arr, Str8Lit("start"));
                    JSON_KeyI64(&diag_arr, Str8Lit("line"),      row);
                    JSON_KeyI64(&diag_arr, Str8Lit("character"), col);
                JSON_ObjEnd(&diag_arr);
                JSON_KeyObjBegin(&diag_arr, Str8Lit("end"));
                    JSON_KeyI64(&diag_arr, Str8Lit("line"),      row);
                    JSON_KeyI64(&diag_arr, Str8Lit("character"), col);
                JSON_ObjEnd(&diag_arr);
            JSON_ObjEnd(&diag_arr);
            JSON_KeyI64(&diag_arr, Str8Lit("severity"), severity);
            JSON_KeyStr(&diag_arr, Str8Lit("message"),  msg);
        JSON_ObjEnd(&diag_arr);
    }

    JSON_ArrEnd(&diag_arr);
    String8 diags_json = JSON_BuildFinish(arena, &diag_arr);

    JSONBuilder b;
    JSON_BuildInit(&b, arena);
    JSON_ObjBegin(&b);
        JSON_KeyStr(&b, Str8Lit("jsonrpc"), Str8Lit("2.0"));
        JSON_KeyStr(&b, Str8Lit("method"),
                    Str8Lit("textDocument/publishDiagnostics"));
        JSON_KeyObjBegin(&b, Str8Lit("params"));
            JSON_KeyStr(&b, Str8Lit("uri"),         uri);
            JSON_KeyRaw(&b, Str8Lit("diagnostics"), diags_json);
        JSON_ObjEnd(&b);
    JSON_ObjEnd(&b);
    RPC_Write(JSON_BuildFinish(arena, &b));
}

/* ---- word extraction ---- */

static b32 is_haskell_ident(u8 c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
           (c >= '0' && c <= '9') || c == '_' || c == '\'';
}

/* scan source text for the identifier word covering (line,col) */
static String8 word_at_pos(String8 src, u32 line, u32 col, Arena *arena) {
    usize off = 0;
    u32   cur = 0;
    while (off < src.size && cur < line) {
        if (src.str[off++] == '\n') cur++;
    }
    off += col;
    if (off >= src.size || !is_haskell_ident(src.str[off])) return Str8(null, 0);
    usize s = off;
    while (s > 0 && is_haskell_ident(src.str[s-1])) s--;
    usize e = off;
    while (e < src.size && is_haskell_ident(src.str[e])) e++;
    return Str8Copy(arena, Str8(src.str + s, e - s));
}

/* characters typed before (line,col) up to the start of the current identifier */
static String8 prefix_at_pos(String8 src, u32 line, u32 col, Arena *arena) {
    usize off = 0;
    u32   cur = 0;
    while (off < src.size && cur < line) {
        if (src.str[off++] == '\n') cur++;
    }
    usize cursor = off + col;
    if (cursor > src.size) cursor = src.size;
    usize s = cursor;
    while (s > 0 && is_haskell_ident(src.str[s-1])) s--;
    if (cursor == s) return Str8(null, 0); /* cursor not inside/after an ident */
    return Str8Copy(arena, Str8(src.str + s, cursor - s));
}

/* ---- reparse helper ---- */

static SymTable doc_reparse(Arena *arena, Document *doc) {
    if (doc->tree) TS_TreeFree(doc->tree);
    doc->tree = TS_Parse(g_ts, doc->content);
    return SymTable_Build(arena, doc->tree, doc->content);
}

/* ---- handlers ---- */

static void handle_initialize(Arena *arena, RPCMessage *msg) {
    String8 root_uri = JSON_AsStr(JSON_GetLit(msg->params, "rootUri"));
    /* fall back to rootPath (deprecated but still sent by many clients) */
    if (!root_uri.size) {
        String8 root_path = JSON_AsStr(JSON_GetLit(msg->params, "rootPath"));
        if (root_path.size)
            root_uri = Str8Cat2(arena, Str8Lit("file://"), root_path);
    }
    if (root_uri.size > 0) {
        g_root_uri = Str8Copy(g_perm_arena, root_uri);
        GlobalIndex_Build(g_root_uri);
        RPC_Log(Str8Lit("[index] built from initialize"));
    }

    JSONBuilder b;
    JSON_BuildInit(&b, arena);
    JSON_ObjBegin(&b);
        JSON_KeyObjBegin(&b, Str8Lit("capabilities"));
            JSON_KeyObjBegin(&b, Str8Lit("textDocumentSync"));
                JSON_KeyI64(&b,  Str8Lit("change"),    1);
                JSON_KeyBool(&b, Str8Lit("openClose"), b_true);
                JSON_KeyBool(&b, Str8Lit("save"),      b_true);
            JSON_ObjEnd(&b);
            JSON_KeyBool(&b, Str8Lit("hoverProvider"),           b_true);
            JSON_KeyBool(&b, Str8Lit("definitionProvider"),      b_true);
            JSON_KeyBool(&b, Str8Lit("documentSymbolProvider"),  b_true);
            JSON_KeyBool(&b, Str8Lit("referencesProvider"),      b_true);
            JSON_KeyBool(&b, Str8Lit("renameProvider"),          b_true);
            JSON_KeyBool(&b, Str8Lit("workspaceSymbolProvider"), b_true);
            JSON_KeyObjBegin(&b, Str8Lit("completionProvider"));
                JSON_KeyBool(&b, Str8Lit("resolveProvider"),        b_false);
            JSON_ObjEnd(&b);
            JSON_KeyBool(&b, Str8Lit("callHierarchyProvider"), b_true);
        JSON_ObjEnd(&b);
        JSON_KeyObjBegin(&b, Str8Lit("serverInfo"));
            JSON_KeyStr(&b, Str8Lit("name"),    Str8Lit("hsls-lite"));
            JSON_KeyStr(&b, Str8Lit("version"), Str8Lit("0.1.0"));
        JSON_ObjEnd(&b);
    JSON_ObjEnd(&b);
    RPC_Write(RPC_Response(arena, msg->id, JSON_BuildFinish(arena, &b)));
}

static void handle_initialized(Arena *arena, RPCMessage *msg) {
    Unused(arena); Unused(msg);
}

static void handle_shutdown(Arena *arena, RPCMessage *msg) {
    RPC_Write(RPC_Response(arena, msg->id, Str8Lit("null")));
}

static void handle_exit(Arena *arena, RPCMessage *msg) {
    Unused(arena); Unused(msg);
    OS_Exit(0);
}

static void handle_did_open(Arena *arena, RPCMessage *msg) {
    JSONValue *td      = JSON_GetLit(msg->params, "textDocument");
    String8    uri     = JSON_AsStr(JSON_GetLit(td, "uri"));
    String8    text    = JSON_AsStr(JSON_GetLit(td, "text"));
    u32        version = (u32)JSON_AsI64(JSON_GetLit(td, "version"));

    Document *doc = DocStore_Open(uri, text, version);
    doc_reparse(arena, doc);

    ArenaTemp scratch    = ScratchGet(&arena, 1);
    String8   src_dir    = GhciSession_SrcDir(scratch.arena, uri);
    String8   file_path  = Str8HasPrefix(uri, Str8Lit("file://"))
                           ? Str8Skip(uri, 7) : uri;
    GhciSession_GetOrStart(src_dir, file_path);

    /* if initialize didn't give us a root, build the index from this file's
       directory — happens when the client sends rootUri: null */
    if (!g_root_uri.size) {
        g_root_uri = Str8Cat2(g_perm_arena, Str8Lit("file://"), src_dir);
        ScratchRelease(scratch);
        GlobalIndex_Build(g_root_uri);
        RPC_Log(Str8Lit("[index] built from first didOpen (rootUri was null)"));
    } else {
        ScratchRelease(scratch);
    }

    diag_post_all();
}

static void handle_did_change(Arena *arena, RPCMessage *msg) {
    JSONValue *td      = JSON_GetLit(msg->params, "textDocument");
    String8    uri     = JSON_AsStr(JSON_GetLit(td, "uri"));
    u32        version = (u32)JSON_AsI64(JSON_GetLit(td, "version"));
    JSONValue *changes = JSON_GetLit(msg->params, "contentChanges");
    String8    text    = JSON_AsStr(JSON_GetLit(JSON_Index(changes, 0), "text"));

    Document *doc = DocStore_Update(uri, text, version);
    doc_reparse(arena, doc);
}

static void handle_did_save(Arena *arena, RPCMessage *msg) {
    Unused(arena);
    JSONValue *td  = JSON_GetLit(msg->params, "textDocument");
    String8    uri = JSON_AsStr(JSON_GetLit(td, "uri"));
    if (!DocStore_Get(uri)) return;

    diag_post_all();

    if (g_root_uri.size > 0) GlobalIndex_Build(g_root_uri);
}

static void handle_did_close(Arena *arena, RPCMessage *msg) {
    JSONValue *td  = JSON_GetLit(msg->params, "textDocument");
    String8    uri = JSON_AsStr(JSON_GetLit(td, "uri"));

    ArenaTemp    scratch = ScratchGet(&arena, 1);
    String8      src_dir = GhciSession_SrcDir(scratch.arena, uri);
    GhciSession *session = GhciSession_GetOrStart(src_dir, Str8(null, 0));
    if (session) GhciSession_Stop(session);
    ScratchRelease(scratch);

    DocStore_Close(uri);
}

static void handle_hover(Arena *arena, RPCMessage *msg) {
    JSONValue *td  = JSON_GetLit(msg->params, "textDocument");
    JSONValue *pos = JSON_GetLit(msg->params, "position");
    String8    uri = JSON_AsStr(JSON_GetLit(td, "uri"));
    u32        ln  = (u32)JSON_AsI64(JSON_GetLit(pos, "line"));
    u32        col = (u32)JSON_AsI64(JSON_GetLit(pos, "character"));

    Document *doc = DocStore_Get(uri);
    if (!doc) {
        RPC_Write(RPC_Response(arena, msg->id, Str8Lit("null")));
        return;
    }

    ArenaTemp scratch = ScratchGet(&arena, 1);
    String8 word_tmp = word_at_pos(doc->content, ln, col, scratch.arena);
    if (!word_tmp.size) {
        ScratchRelease(scratch);
        RPC_Write(RPC_Response(arena, msg->id, Str8Lit("null")));
        return;
    }
    String8 word = Str8Copy(arena, word_tmp); /* copy before scratch release */

    String8      src_dir = GhciSession_SrcDir(scratch.arena, uri);
    GhciSession *session = GhciSession_GetOrStart(src_dir, Str8(null, 0));
    String8      type    = session ? GhciSession_Type(session, arena, word)
                                   : Str8(null, 0);
    ScratchRelease(scratch);

    /* build code and track which module defined the symbol */
    String8 code     = Str8(null, 0);
    String8 mod_name = Str8(null, 0);

    if (type.size) {
        code = Str8Cat3(arena, word, Str8Lit(" :: "), type);
        /* attribute to whichever file defines it */
        IndexSym *isym = GlobalIndex_Lookup(word);
        mod_name = isym ? isym->module_name
                        : GhciSession_ModuleName(arena, doc->content, uri);
    } else if (doc->tree) {
        ArenaTemp scratch2 = ScratchGet(&arena, 1);
        SymTable tbl = SymTable_Build(scratch2.arena, doc->tree, doc->content);
        Symbol  *sym = SymTable_Lookup(&tbl, word);
        if (sym && sym->type_sig.size) {
            code     = Str8Copy(arena, sym->type_sig);
            mod_name = GhciSession_ModuleName(arena, doc->content, uri);
        }
        ScratchRelease(scratch2);
    }

    if (!code.size) {
        IndexSym *isym = GlobalIndex_Lookup(word);
        if (isym && isym->type_sig.size) {
            code     = isym->type_sig;
            mod_name = isym->module_name;
        }
    }

    if (!code.size) {
        RPC_Write(RPC_Response(arena, msg->id, Str8Lit("null")));
        return;
    }

    /* append module attribution then wrap in a haskell code fence */
    String8 annotated = mod_name.size
        ? Str8Cat3(arena, code,
                   Str8Lit("\n-- Defined in '"),
                   Str8Cat2(arena, mod_name, Str8Lit("'")))
        : code;
    String8 value = Str8Cat3(arena, Str8Lit("```haskell\n"), annotated,
                                    Str8Lit("\n```"));

    JSONBuilder b;
    JSON_BuildInit(&b, arena);
    JSON_ObjBegin(&b);
        JSON_KeyObjBegin(&b, Str8Lit("contents"));
            JSON_KeyStr(&b, Str8Lit("kind"),  Str8Lit("markdown"));
            JSON_KeyStr(&b, Str8Lit("value"), value);
        JSON_ObjEnd(&b);
    JSON_ObjEnd(&b);
    RPC_Write(RPC_Response(arena, msg->id, JSON_BuildFinish(arena, &b)));
}

static void handle_completion(Arena *arena, RPCMessage *msg) {
    JSONValue *td  = JSON_GetLit(msg->params, "textDocument");
    JSONValue *pos = JSON_GetLit(msg->params, "position");
    String8    uri = JSON_AsStr(JSON_GetLit(td, "uri"));
    u32        ln  = (u32)JSON_AsI64(JSON_GetLit(pos, "line"));
    u32        col = (u32)JSON_AsI64(JSON_GetLit(pos, "character"));

    Document *doc = DocStore_Get(uri);
    if (!doc || !doc->tree) {
        RPC_Write(RPC_Response(arena, msg->id, Str8Lit("[]")));
        return;
    }

    ArenaTemp scratch = ScratchGet(&arena, 1);
    String8 prefix = prefix_at_pos(doc->content, ln, col, scratch.arena);

    SymTable tbl = SymTable_Build(scratch.arena, doc->tree, doc->content);

    JSONBuilder b;
    JSON_BuildInit(&b, arena);
    JSON_ArrBegin(&b);

    /* symbols from the current file */
    for (u32 i = 0; i < tbl.count; i++) {
        Symbol *s = &tbl.syms[i];
        if (!s->name.size) continue;
        /* prefix filter: skip if name doesn't start with prefix */
        if (prefix.size > s->name.size) continue;
        if (prefix.size > 0 &&
            !MemMatch(s->name.str, prefix.str, prefix.size)) continue;

        i64 kind;
        switch (s->kind) {
            case SYM_Function:    kind =  3; break; /* Function    */
            case SYM_Type:        kind = 22; break; /* Struct      */
            case SYM_Constructor: kind =  4; break; /* Constructor */
            case SYM_Class:       kind =  7; break; /* Class       */
            default:              kind =  6; break; /* Variable    */
        }

        JSON_ObjBegin(&b);
            JSON_KeyStr(&b, Str8Lit("label"), s->name);
            JSON_KeyI64(&b, Str8Lit("kind"),  kind);
            if (s->type_sig.size) {
                String8 detail = s->type_sig;
                if (s->kind == SYM_Function) {
                    detail = Str8Cat3(scratch.arena, s->name,
                                      Str8Lit(" :: "), s->type_sig);
                } else {
                    /* truncate at first newline for data declarations */
                    usize nl = Str8FindByte(detail, '\n');
                    if (nl != ~(usize)0) detail = Str8Prefix(detail, nl);
                }
                JSON_KeyStr(&b, Str8Lit("detail"), detail);
            }
        JSON_ObjEnd(&b);
    }

    /* global index symbols from other files */
    u32 gi_count = 0;
    IndexSym *gi_syms = GlobalIndex_Syms(&gi_count);
    for (u32 i = 0; i < gi_count; i++) {
        IndexSym *s = &gi_syms[i];
        if (!s->name.size) continue;
        if (Str8Match(s->uri, uri)) continue; /* current file already included */
        if (prefix.size > s->name.size) continue;
        if (prefix.size > 0 &&
            !MemMatch(s->name.str, prefix.str, prefix.size)) continue;

        i64 kind;
        switch (s->kind) {
            case SYM_Function:    kind =  3; break;
            case SYM_Type:        kind = 22; break;
            case SYM_Constructor: kind =  4; break;
            case SYM_Class:       kind =  7; break;
            default:              kind =  6; break;
        }
        JSON_ObjBegin(&b);
            JSON_KeyStr(&b, Str8Lit("label"), s->name);
            JSON_KeyI64(&b, Str8Lit("kind"),  kind);
            if (s->type_sig.size) {
                String8 detail = s->type_sig;
                if (s->kind == SYM_Function) {
                    detail = Str8Cat3(scratch.arena, s->name,
                                      Str8Lit(" :: "), s->type_sig);
                } else {
                    usize nl = Str8FindByte(detail, '\n');
                    if (nl != ~(usize)0) detail = Str8Prefix(detail, nl);
                }
                JSON_KeyStr(&b, Str8Lit("detail"), detail);
            }
        JSON_ObjEnd(&b);
    }

    /* Haskell keywords */
    static char const *kws[] = {
        "case", "class", "data", "deriving", "do", "else", "forall",
        "if", "import", "in", "infix", "infixl", "infixr", "instance",
        "let", "module", "newtype", "of", "then", "type", "where",
        "qualified", "as", "hiding",
    };
    for (u32 i = 0; i < ArrayCount(kws); i++) {
        String8 kw = Str8C(kws[i]);
        if (prefix.size > kw.size) continue;
        if (prefix.size > 0 &&
            !MemMatch(kw.str, prefix.str, prefix.size)) continue;
        JSON_ObjBegin(&b);
            JSON_KeyStr(&b, Str8Lit("label"), kw);
            JSON_KeyI64(&b, Str8Lit("kind"),  14); /* Keyword */
        JSON_ObjEnd(&b);
    }

    JSON_ArrEnd(&b);
    String8 resp = RPC_Response(arena, msg->id, JSON_BuildFinish(arena, &b));
    ScratchRelease(scratch);
    RPC_Write(resp);
}

static void scan_refs(JSONBuilder *b, String8 src, String8 uri, String8 word) {
    u32 ref_line = 0, ref_col = 0;
    for (usize i = 0; i < src.size; i++) {
        if (i + word.size <= src.size &&
            MemMatch(src.str + i, word.str, word.size)) {
            b32 left_ok  = (i == 0) || !is_haskell_ident(src.str[i - 1]);
            b32 right_ok = (i + word.size >= src.size) ||
                           !is_haskell_ident(src.str[i + word.size]);
            if (left_ok && right_ok) {
                JSON_ObjBegin(b);
                    JSON_KeyStr(b, Str8Lit("uri"), uri);
                    JSON_KeyObjBegin(b, Str8Lit("range"));
                        JSON_KeyObjBegin(b, Str8Lit("start"));
                            JSON_KeyI64(b, Str8Lit("line"),      (i64)ref_line);
                            JSON_KeyI64(b, Str8Lit("character"), (i64)ref_col);
                        JSON_ObjEnd(b);
                        JSON_KeyObjBegin(b, Str8Lit("end"));
                            JSON_KeyI64(b, Str8Lit("line"),      (i64)ref_line);
                            JSON_KeyI64(b, Str8Lit("character"), (i64)(ref_col + word.size));
                        JSON_ObjEnd(b);
                    JSON_ObjEnd(b);
                JSON_ObjEnd(b);
            }
        }
        if (src.str[i] == '\n') { ref_line++; ref_col = 0; }
        else                    { ref_col++;               }
    }
}

static void emit_text_edits(JSONBuilder *b, String8 src, String8 word,
                             String8 new_name) {
    u32 ref_line = 0, ref_col = 0;
    for (usize i = 0; i < src.size; i++) {
        if (i + word.size <= src.size &&
            MemMatch(src.str + i, word.str, word.size)) {
            b32 left_ok  = (i == 0) || !is_haskell_ident(src.str[i - 1]);
            b32 right_ok = (i + word.size >= src.size) ||
                           !is_haskell_ident(src.str[i + word.size]);
            if (left_ok && right_ok) {
                JSON_ObjBegin(b);
                    JSON_KeyObjBegin(b, Str8Lit("range"));
                        JSON_KeyObjBegin(b, Str8Lit("start"));
                            JSON_KeyI64(b, Str8Lit("line"),      (i64)ref_line);
                            JSON_KeyI64(b, Str8Lit("character"), (i64)ref_col);
                        JSON_ObjEnd(b);
                        JSON_KeyObjBegin(b, Str8Lit("end"));
                            JSON_KeyI64(b, Str8Lit("line"),      (i64)ref_line);
                            JSON_KeyI64(b, Str8Lit("character"), (i64)(ref_col + word.size));
                        JSON_ObjEnd(b);
                    JSON_ObjEnd(b);
                    JSON_KeyStr(b, Str8Lit("newText"), new_name);
                JSON_ObjEnd(b);
            }
        }
        if (src.str[i] == '\n') { ref_line++; ref_col = 0; }
        else                    { ref_col++;               }
    }
}

static void handle_rename(Arena *arena, RPCMessage *msg) {
    JSONValue *td       = JSON_GetLit(msg->params, "textDocument");
    JSONValue *pos      = JSON_GetLit(msg->params, "position");
    String8    uri      = JSON_AsStr(JSON_GetLit(td, "uri"));
    u32        ln       = (u32)JSON_AsI64(JSON_GetLit(pos, "line"));
    u32        col      = (u32)JSON_AsI64(JSON_GetLit(pos, "character"));
    String8    new_name = JSON_AsStr(JSON_GetLit(msg->params, "newName"));

    Document *doc = DocStore_Get(uri);
    if (!doc || !new_name.size) {
        RPC_Write(RPC_Response(arena, msg->id, Str8Lit("null")));
        return;
    }

    ArenaTemp scratch = ScratchGet(&arena, 1);
    String8 word = word_at_pos(doc->content, ln, col, scratch.arena);
    if (!word.size) {
        ScratchRelease(scratch);
        RPC_Write(RPC_Response(arena, msg->id, Str8Lit("null")));
        return;
    }

    JSONBuilder b;
    JSON_BuildInit(&b, arena);
    JSON_ObjBegin(&b);
        JSON_KeyObjBegin(&b, Str8Lit("changes"));

            /* edits in the current file */
            {
                JSONBuilder arr;
                JSON_BuildInit(&arr, arena);
                JSON_ArrBegin(&arr);
                emit_text_edits(&arr, doc->content, word, new_name);
                JSON_ArrEnd(&arr);
                String8 edits = JSON_BuildFinish(arena, &arr);
                if (edits.size > 2) JSON_KeyRaw(&b, uri, edits);
            }

            /* edits in indexed files */
            u32 fi_count = 0;
            String8 *fi_uris = GlobalIndex_Files(&fi_count);
            for (u32 fi = 0; fi < fi_count; fi++) {
                String8 fi_uri = fi_uris[fi];
                if (Str8Match(fi_uri, uri)) continue;

                String8 fi_src;
                Document *fi_doc = DocStore_Get(fi_uri);
                if (fi_doc) {
                    fi_src = fi_doc->content;
                } else {
                    String8 fi_path = Str8HasPrefix(fi_uri, Str8Lit("file://"))
                                      ? Str8Skip(fi_uri, 7) : fi_uri;
                    fi_src = OS_FileRead(arena, fi_path);
                }
                if (!fi_src.size) continue;

                JSONBuilder arr;
                JSON_BuildInit(&arr, arena);
                JSON_ArrBegin(&arr);
                emit_text_edits(&arr, fi_src, word, new_name);
                JSON_ArrEnd(&arr);
                String8 edits = JSON_BuildFinish(arena, &arr);
                if (edits.size > 2) JSON_KeyRaw(&b, fi_uri, edits);
            }

        JSON_ObjEnd(&b);
    JSON_ObjEnd(&b);

    String8 resp = RPC_Response(arena, msg->id, JSON_BuildFinish(arena, &b));
    ScratchRelease(scratch);
    RPC_Write(resp);
}

static void handle_references(Arena *arena, RPCMessage *msg) {
    JSONValue *td  = JSON_GetLit(msg->params, "textDocument");
    JSONValue *pos = JSON_GetLit(msg->params, "position");
    String8    uri = JSON_AsStr(JSON_GetLit(td, "uri"));
    u32        ln  = (u32)JSON_AsI64(JSON_GetLit(pos, "line"));
    u32        col = (u32)JSON_AsI64(JSON_GetLit(pos, "character"));

    Document *doc = DocStore_Get(uri);
    if (!doc) {
        RPC_Write(RPC_Response(arena, msg->id, Str8Lit("[]")));
        return;
    }

    ArenaTemp scratch = ScratchGet(&arena, 1);
    String8 word = word_at_pos(doc->content, ln, col, scratch.arena);
    if (!word.size) {
        ScratchRelease(scratch);
        RPC_Write(RPC_Response(arena, msg->id, Str8Lit("[]")));
        return;
    }

    JSONBuilder b;
    JSON_BuildInit(&b, arena);
    JSON_ArrBegin(&b);

    scan_refs(&b, doc->content, uri, word);

    /* cross-file references */
    u32 fi_count = 0;
    String8 *fi_uris = GlobalIndex_Files(&fi_count);
    for (u32 fi = 0; fi < fi_count; fi++) {
        String8 fi_uri = fi_uris[fi];
        if (Str8Match(fi_uri, uri)) continue; /* current file already scanned */

        String8 fi_src;
        Document *fi_doc = DocStore_Get(fi_uri);
        if (fi_doc) {
            fi_src = fi_doc->content;
        } else {
            String8 fi_path = Str8HasPrefix(fi_uri, Str8Lit("file://"))
                              ? Str8Skip(fi_uri, 7) : fi_uri;
            fi_src = OS_FileRead(arena, fi_path);
        }
        if (fi_src.size > 0) scan_refs(&b, fi_src, fi_uri, word);
    }

    JSON_ArrEnd(&b);
    String8 resp = RPC_Response(arena, msg->id, JSON_BuildFinish(arena, &b));
    ScratchRelease(scratch);
    RPC_Write(resp);
}

static void handle_document_symbols(Arena *arena, RPCMessage *msg) {
    JSONValue *td  = JSON_GetLit(msg->params, "textDocument");
    String8    uri = JSON_AsStr(JSON_GetLit(td, "uri"));

    Document *doc = DocStore_Get(uri);
    if (!doc || !doc->tree) {
        RPC_Write(RPC_Response(arena, msg->id, Str8Lit("[]")));
        return;
    }

    ArenaTemp scratch = ScratchGet(&arena, 1);
    SymTable tbl = SymTable_Build(scratch.arena, doc->tree, doc->content);

    /* re-sort by source order for the outline panel */
    for (u32 i = 1; i < tbl.count; i++) {
        Symbol key = tbl.syms[i];
        u32 j = i;
        while (j > 0 &&
               (tbl.syms[j-1].line > key.line ||
                (tbl.syms[j-1].line == key.line && tbl.syms[j-1].col > key.col))) {
            tbl.syms[j] = tbl.syms[j-1];
            j--;
        }
        tbl.syms[j] = key;
    }

    /* LSP SymbolKind numbers */
    JSONBuilder b;
    JSON_BuildInit(&b, arena);
    JSON_ArrBegin(&b);
    for (u32 i = 0; i < tbl.count; i++) {
        Symbol *s = &tbl.syms[i];
        if (!s->name.size) continue;

        i64 kind;
        switch (s->kind) {
            case SYM_Function:    kind = 12; break; /* Function    */
            case SYM_Type:        kind = 23; break; /* Struct      */
            case SYM_Constructor: kind =  9; break; /* Constructor */
            case SYM_Class:       kind =  5; break; /* Class       */
            default:              kind = 13; break; /* Variable    */
        }

        u32 end_col = s->col + (u32)s->name.size;

        JSON_ObjBegin(&b);
            JSON_KeyStr(&b, Str8Lit("name"), s->name);
            JSON_KeyI64(&b, Str8Lit("kind"), kind);
            JSON_KeyObjBegin(&b, Str8Lit("range"));
                JSON_KeyObjBegin(&b, Str8Lit("start"));
                    JSON_KeyI64(&b, Str8Lit("line"),      (i64)s->line);
                    JSON_KeyI64(&b, Str8Lit("character"), (i64)s->col);
                JSON_ObjEnd(&b);
                JSON_KeyObjBegin(&b, Str8Lit("end"));
                    JSON_KeyI64(&b, Str8Lit("line"),      (i64)s->line);
                    JSON_KeyI64(&b, Str8Lit("character"), (i64)end_col);
                JSON_ObjEnd(&b);
            JSON_ObjEnd(&b);
            JSON_KeyObjBegin(&b, Str8Lit("selectionRange"));
                JSON_KeyObjBegin(&b, Str8Lit("start"));
                    JSON_KeyI64(&b, Str8Lit("line"),      (i64)s->line);
                    JSON_KeyI64(&b, Str8Lit("character"), (i64)s->col);
                JSON_ObjEnd(&b);
                JSON_KeyObjBegin(&b, Str8Lit("end"));
                    JSON_KeyI64(&b, Str8Lit("line"),      (i64)s->line);
                    JSON_KeyI64(&b, Str8Lit("character"), (i64)end_col);
                JSON_ObjEnd(&b);
            JSON_ObjEnd(&b);
        JSON_ObjEnd(&b);
    }
    JSON_ArrEnd(&b);

    String8 resp = RPC_Response(arena, msg->id, JSON_BuildFinish(arena, &b));
    ScratchRelease(scratch);
    RPC_Write(resp);
}

static void handle_workspace_symbol(Arena *arena, RPCMessage *msg) {
    String8 query = JSON_AsStr(JSON_GetLit(msg->params, "query"));

    u32 count = 0;
    IndexSym *syms = GlobalIndex_Syms(&count);

    JSONBuilder b;
    JSON_BuildInit(&b, arena);
    JSON_ArrBegin(&b);

    for (u32 i = 0; i < count; i++) {
        IndexSym *s = &syms[i];
        if (!s->name.size) continue;

        /* case-insensitive substring match; empty query matches everything */
        if (query.size > 0) {
            b32 found = b_false;
            for (usize off = 0; off + query.size <= s->name.size; off++) {
                if (Str8MatchCI(Str8(s->name.str + off, query.size), query)) {
                    found = b_true;
                    break;
                }
            }
            if (!found) continue;
        }

        i64 kind;
        switch (s->kind) {
            case SYM_Function:    kind = 12; break;
            case SYM_Type:        kind = 23; break;
            case SYM_Constructor: kind =  9; break;
            case SYM_Class:       kind =  5; break;
            default:              kind = 13; break;
        }
        u32 end_col = s->col + (u32)s->name.size;

        JSON_ObjBegin(&b);
            JSON_KeyStr(&b, Str8Lit("name"), s->name);
            JSON_KeyI64(&b, Str8Lit("kind"), kind);
            if (s->module_name.size)
                JSON_KeyStr(&b, Str8Lit("containerName"), s->module_name);
            JSON_KeyObjBegin(&b, Str8Lit("location"));
                JSON_KeyStr(&b, Str8Lit("uri"), s->uri);
                JSON_KeyObjBegin(&b, Str8Lit("range"));
                    JSON_KeyObjBegin(&b, Str8Lit("start"));
                        JSON_KeyI64(&b, Str8Lit("line"),      (i64)s->line);
                        JSON_KeyI64(&b, Str8Lit("character"), (i64)s->col);
                    JSON_ObjEnd(&b);
                    JSON_KeyObjBegin(&b, Str8Lit("end"));
                        JSON_KeyI64(&b, Str8Lit("line"),      (i64)s->line);
                        JSON_KeyI64(&b, Str8Lit("character"), (i64)end_col);
                    JSON_ObjEnd(&b);
                JSON_ObjEnd(&b);
            JSON_ObjEnd(&b);
        JSON_ObjEnd(&b);
    }

    JSON_ArrEnd(&b);
    RPC_Write(RPC_Response(arena, msg->id, JSON_BuildFinish(arena, &b)));
}

static void handle_definition(Arena *arena, RPCMessage *msg) {
    JSONValue *td  = JSON_GetLit(msg->params, "textDocument");
    JSONValue *pos = JSON_GetLit(msg->params, "position");
    String8    uri = JSON_AsStr(JSON_GetLit(td, "uri"));
    u32        ln  = (u32)JSON_AsI64(JSON_GetLit(pos, "line"));
    u32        col = (u32)JSON_AsI64(JSON_GetLit(pos, "character"));

    Document *doc = DocStore_Get(uri);
    if (!doc || !doc->tree) {
        RPC_Write(RPC_Error(arena, msg->id, RPC_ERR_INTERNAL,
                            Str8Lit("document not open")));
        return;
    }

    ArenaTemp scratch = ScratchGet(&arena, 1);
    SymTable tbl  = SymTable_Build(scratch.arena, doc->tree, doc->content);
    String8  word = word_at_pos(doc->content, ln, col, scratch.arena);
    Symbol  *sym  = SymTable_Lookup(&tbl, word);

    /* fall back to global index */
    if (!sym) {
        IndexSym *isym = GlobalIndex_Lookup(word);
        if (!isym) {
            ScratchRelease(scratch);
            RPC_Write(RPC_Response(arena, msg->id, Str8Lit("null")));
            return;
        }
        JSONBuilder ib;
        JSON_BuildInit(&ib, arena);
        JSON_ObjBegin(&ib);
            JSON_KeyStr(&ib, Str8Lit("uri"), isym->uri);
            JSON_KeyObjBegin(&ib, Str8Lit("range"));
                JSON_KeyObjBegin(&ib, Str8Lit("start"));
                    JSON_KeyI64(&ib, Str8Lit("line"),      (i64)isym->line);
                    JSON_KeyI64(&ib, Str8Lit("character"), (i64)isym->col);
                JSON_ObjEnd(&ib);
                JSON_KeyObjBegin(&ib, Str8Lit("end"));
                    JSON_KeyI64(&ib, Str8Lit("line"),      (i64)isym->line);
                    JSON_KeyI64(&ib, Str8Lit("character"),
                                (i64)(isym->col + isym->name.size));
                JSON_ObjEnd(&ib);
            JSON_ObjEnd(&ib);
        JSON_ObjEnd(&ib);
        String8 iresp = RPC_Response(arena, msg->id, JSON_BuildFinish(arena, &ib));
        ScratchRelease(scratch);
        RPC_Write(iresp);
        return;
    }

    JSONBuilder b;
    JSON_BuildInit(&b, arena);
    JSON_ObjBegin(&b);
        JSON_KeyStr(&b, Str8Lit("uri"), uri);
        JSON_KeyObjBegin(&b, Str8Lit("range"));
            JSON_KeyObjBegin(&b, Str8Lit("start"));
                JSON_KeyI64(&b, Str8Lit("line"),      (i64)sym->line);
                JSON_KeyI64(&b, Str8Lit("character"), (i64)sym->col);
            JSON_ObjEnd(&b);
            JSON_KeyObjBegin(&b, Str8Lit("end"));
                JSON_KeyI64(&b, Str8Lit("line"),      (i64)sym->line);
                JSON_KeyI64(&b, Str8Lit("character"),
                            (i64)(sym->col + sym->name.size));
            JSON_ObjEnd(&b);
        JSON_ObjEnd(&b);
    JSON_ObjEnd(&b);
    String8 resp = RPC_Response(arena, msg->id, JSON_BuildFinish(arena, &b));
    ScratchRelease(scratch);
    RPC_Write(resp);
}

/* ---- call hierarchy ---- */

static i64 ch_lsp_kind(SymKind k) {
    switch (k) {
        case SYM_Function:    return 12;
        case SYM_Constructor: return  9;
        case SYM_Type:        return 23;
        case SYM_Class:       return  5;
        default:              return 12;
    }
}

/* emit CallHierarchyItem fields into an already-open object */
static void chi_emit_fields(JSONBuilder *b, String8 name, SymKind kind,
                             String8 uri, u32 line, u32 col) {
    u32 ec = col + (u32)name.size;
    JSON_KeyStr(b, Str8Lit("name"), name);
    JSON_KeyI64(b, Str8Lit("kind"), ch_lsp_kind(kind));
    JSON_KeyStr(b, Str8Lit("uri"),  uri);
    for (u32 rr = 0; rr < 2; rr++) {
        String8 key = rr == 0 ? Str8Lit("range") : Str8Lit("selectionRange");
        JSON_KeyObjBegin(b, key);
            JSON_KeyObjBegin(b, Str8Lit("start"));
                JSON_KeyI64(b, Str8Lit("line"),      (i64)line);
                JSON_KeyI64(b, Str8Lit("character"), (i64)col);
            JSON_ObjEnd(b);
            JSON_KeyObjBegin(b, Str8Lit("end"));
                JSON_KeyI64(b, Str8Lit("line"),      (i64)line);
                JSON_KeyI64(b, Str8Lit("character"), (i64)ec);
            JSON_ObjEnd(b);
        JSON_ObjEnd(b);
    }
}

/* emit a range object as an array element */
static void ch_emit_range(JSONBuilder *b, u32 line, u32 col, u32 end_col) {
    JSON_ObjBegin(b);
        JSON_KeyObjBegin(b, Str8Lit("start"));
            JSON_KeyI64(b, Str8Lit("line"),      (i64)line);
            JSON_KeyI64(b, Str8Lit("character"), (i64)col);
        JSON_ObjEnd(b);
        JSON_KeyObjBegin(b, Str8Lit("end"));
            JSON_KeyI64(b, Str8Lit("line"),      (i64)line);
            JSON_KeyI64(b, Str8Lit("character"), (i64)end_col);
        JSON_ObjEnd(b);
    JSON_ObjEnd(b);
}

/* find the last SYM_Function in tbl with line <= ref_line */
static Symbol *containing_sym(SymTable *tbl, u32 ref_line) {
    Symbol *best = null;
    for (u32 i = 0; i < tbl->count; i++) {
        Symbol *s = &tbl->syms[i];
        if (s->kind != SYM_Function) continue;
        if (s->line <= ref_line && (!best || s->line >= best->line))
            best = s;
    }
    return best;
}

/* first line of the next function after def_line, or total_lines */
static u32 fn_end_line(SymTable *tbl, u32 def_line, u32 total_lines) {
    u32 next = total_lines;
    for (u32 i = 0; i < tbl->count; i++) {
        Symbol *s = &tbl->syms[i];
        if (s->kind != SYM_Function) continue;
        if (s->line > def_line && s->line < next)
            next = s->line;
    }
    return next;
}

static u32 count_lines(String8 s) {
    u32 n = 1;
    for (usize i = 0; i < s.size; i++)
        if (s.str[i] == '\n') n++;
    return n;
}

#define MAX_CH_ENTRIES 128
#define MAX_CH_REFS     64

typedef struct {
    String8 name, uri;
    u32     def_line, def_col;
    SymKind kind;
    u32     ref_lines[MAX_CH_REFS];
    u32     ref_cols[MAX_CH_REFS];
    u32     ref_count;
} CHEntry;

static CHEntry *ch_find_or_add(CHEntry *entries, u32 *count,
                                String8 name, String8 uri,
                                u32 def_line, u32 def_col, SymKind kind) {
    for (u32 i = 0; i < *count; i++) {
        if (Str8Match(entries[i].name, name) && Str8Match(entries[i].uri, uri))
            return &entries[i];
    }
    if (*count >= MAX_CH_ENTRIES) return null;
    CHEntry *e  = &entries[(*count)++];
    e->name     = name;
    e->uri      = uri;
    e->def_line = def_line;
    e->def_col  = def_col;
    e->kind     = kind;
    e->ref_count = 0;
    return e;
}

static void ch_add_ref(CHEntry *e, u32 line, u32 col) {
    if (e && e->ref_count < MAX_CH_REFS) {
        e->ref_lines[e->ref_count] = line;
        e->ref_cols[e->ref_count]  = col;
        e->ref_count++;
    }
}

/* scan content for calls to target, grouping by containing caller function */
static void scan_callers(String8 content, String8 uri, String8 target,
                          SymTable *tbl, CHEntry *entries, u32 *count) {
    Symbol *target_def = SymTable_Lookup(tbl, target);
    u32 line = 0, col = 0;
    for (usize i = 0; i < content.size; i++) {
        if (i + target.size <= content.size &&
            MemMatch(content.str + i, target.str, target.size)) {
            b32 lb = (i == 0) || !is_haskell_ident(content.str[i-1]);
            b32 rb = (i + target.size >= content.size) ||
                     !is_haskell_ident(content.str[i + target.size]);
            if (lb && rb) {
                /* skip the definition site of target in this file */
                if (target_def && line == target_def->line && col == target_def->col)
                    goto next_char;
                Symbol *caller = containing_sym(tbl, line);
                if (caller) {
                    CHEntry *e = ch_find_or_add(entries, count,
                                                 caller->name, uri,
                                                 caller->line, caller->col,
                                                 caller->kind);
                    ch_add_ref(e, line, col);
                }
            }
        }
        next_char:
        if (content.str[i] == '\n') { line++; col = 0; }
        else                        { col++;           }
    }
}

/* scan content[start_line..end_line) for outgoing function calls */
static void scan_callees(String8 content, u32 start_line, u32 end_line,
                          String8 file_uri, SymTable *tbl,
                          CHEntry *entries, u32 *count) {
    u32   line = 0, col = 0;
    usize i    = 0;
    /* fast-forward to start_line */
    while (i < content.size && line < start_line) {
        if (content.str[i++] == '\n') { line++; col = 0; } else col++;
    }
    while (i < content.size && line < end_line) {
        u8 c = content.str[i];
        if (c == '\n') { line++; col = 0; i++; continue; }
        /* detect start of lowercase identifier (potential function call) */
        b32 prev_ident = (i > 0) && is_haskell_ident(content.str[i-1]);
        if (!prev_ident && col > 0 && c >= 'a' && c <= 'z') {
            usize end = i;
            while (end < content.size && is_haskell_ident(content.str[end])) end++;
            String8 ident = Str8(content.str + i, end - i);
            /* look up in local SymTable then global index */
            Symbol *sym = SymTable_Lookup(tbl, ident);
            if (sym && sym->kind == SYM_Function &&
                !(sym->line == line && sym->col == col)) {
                CHEntry *e = ch_find_or_add(entries, count, sym->name, file_uri,
                                             sym->line, sym->col, sym->kind);
                ch_add_ref(e, line, col);
            } else if (!sym) {
                IndexSym *isym = GlobalIndex_Lookup(ident);
                if (isym && isym->kind == SYM_Function) {
                    CHEntry *e = ch_find_or_add(entries, count, isym->name, isym->uri,
                                                 isym->line, isym->col, isym->kind);
                    ch_add_ref(e, line, col);
                }
            }
        }
        col++; i++;
    }
}

/* helper: get tree+content for a URI (uses doc store if open, reads from disk otherwise) */
static String8 load_file_content(Arena *arena, String8 uri, TSTree **tree_out) {
    Document *doc = DocStore_Get(uri);
    if (doc) { *tree_out = null; return doc->content; }
    String8 path = Str8HasPrefix(uri, Str8Lit("file://")) ? Str8Skip(uri, 7) : uri;
    String8 src  = OS_FileRead(arena, path);
    *tree_out = src.size ? TS_Parse(g_ts, src) : null;
    return src;
}

static void handle_prepare_call_hierarchy(Arena *arena, RPCMessage *msg) {
    JSONValue *td  = JSON_GetLit(msg->params, "textDocument");
    JSONValue *pos = JSON_GetLit(msg->params, "position");
    String8    uri = JSON_AsStr(JSON_GetLit(td, "uri"));
    u32 ln  = (u32)JSON_AsI64(JSON_GetLit(pos, "line"));
    u32 col = (u32)JSON_AsI64(JSON_GetLit(pos, "character"));

    Document *doc = DocStore_Get(uri);
    if (!doc) { RPC_Write(RPC_Response(arena, msg->id, Str8Lit("null"))); return; }

    ArenaTemp scratch = ScratchGet(&arena, 1);
    String8 word = word_at_pos(doc->content, ln, col, scratch.arena);
    if (!word.size) {
        ScratchRelease(scratch);
        RPC_Write(RPC_Response(arena, msg->id, Str8Lit("null")));
        return;
    }

    String8 def_uri  = uri;
    u32     def_line = ln, def_col = col;
    SymKind def_kind = SYM_Function;

    SymTable tbl = SymTable_Build(scratch.arena, doc->tree, doc->content);
    Symbol  *sym = SymTable_Lookup(&tbl, word);
    if (sym) {
        def_line = sym->line; def_col = sym->col; def_kind = sym->kind;
    } else {
        IndexSym *isym = GlobalIndex_Lookup(word);
        if (isym) {
            def_uri = isym->uri; def_line = isym->line;
            def_col = isym->col; def_kind = isym->kind;
        }
    }
    String8 w = Str8Copy(arena, word);
    ScratchRelease(scratch);

    JSONBuilder b;
    JSON_BuildInit(&b, arena);
    JSON_ArrBegin(&b);
        JSON_ObjBegin(&b); chi_emit_fields(&b, w, def_kind, def_uri, def_line, def_col); JSON_ObjEnd(&b);
    JSON_ArrEnd(&b);
    RPC_Write(RPC_Response(arena, msg->id, JSON_BuildFinish(arena, &b)));
}

static void handle_incoming_calls(Arena *arena, RPCMessage *msg) {
    JSONValue *item   = JSON_GetLit(msg->params, "item");
    String8    target = JSON_AsStr(JSON_GetLit(item, "name"));
    if (!target.size) { RPC_Write(RPC_Response(arena, msg->id, Str8Lit("[]"))); return; }

    ArenaTemp scratch = ScratchGet(&arena, 1);
    CHEntry *entries    = PushArray(scratch.arena, CHEntry, MAX_CH_ENTRIES);
    u32      entry_count = 0;

    u32 file_count = 0;
    String8 *file_uris = GlobalIndex_Files(&file_count);
    for (u32 fi = 0; fi < file_count; fi++) {
        TSTree  *tmp_tree = null;
        String8  src      = load_file_content(scratch.arena, file_uris[fi], &tmp_tree);
        if (!src.size) continue;
        Document *d = DocStore_Get(file_uris[fi]);
        TSTree  *tree = (d && d->tree) ? d->tree : tmp_tree;
        if (!tree) { if (tmp_tree) TS_TreeFree(tmp_tree); continue; }
        SymTable tbl = SymTable_Build(scratch.arena, tree, src);
        scan_callers(src, file_uris[fi], target, &tbl, entries, &entry_count);
        if (tmp_tree) TS_TreeFree(tmp_tree);
    }

    JSONBuilder b;
    JSON_BuildInit(&b, arena);
    JSON_ArrBegin(&b);
    for (u32 i = 0; i < entry_count; i++) {
        CHEntry *e = &entries[i];
        JSON_ObjBegin(&b);
            JSON_KeyObjBegin(&b, Str8Lit("from"));
                chi_emit_fields(&b, e->name, e->kind, e->uri, e->def_line, e->def_col);
            JSON_ObjEnd(&b);
            JSON_KeyArrBegin(&b, Str8Lit("fromRanges"));
            for (u32 r = 0; r < e->ref_count; r++)
                ch_emit_range(&b, e->ref_lines[r], e->ref_cols[r],
                              e->ref_cols[r] + (u32)target.size);
            JSON_ArrEnd(&b);
        JSON_ObjEnd(&b);
    }
    JSON_ArrEnd(&b);
    ScratchRelease(scratch);
    RPC_Write(RPC_Response(arena, msg->id, JSON_BuildFinish(arena, &b)));
}

static void handle_outgoing_calls(Arena *arena, RPCMessage *msg) {
    JSONValue *item    = JSON_GetLit(msg->params, "item");
    String8    fn_uri  = JSON_AsStr(JSON_GetLit(item, "uri"));
    u32        fn_line = (u32)JSON_AsI64(
                             JSON_GetLit(JSON_GetLit(JSON_GetLit(item, "range"), "start"), "line"));
    if (!fn_uri.size) { RPC_Write(RPC_Response(arena, msg->id, Str8Lit("[]"))); return; }

    ArenaTemp scratch  = ScratchGet(&arena, 1);
    TSTree   *tmp_tree = null;
    String8   content  = load_file_content(scratch.arena, fn_uri, &tmp_tree);
    if (!content.size) {
        if (tmp_tree) TS_TreeFree(tmp_tree);
        ScratchRelease(scratch);
        RPC_Write(RPC_Response(arena, msg->id, Str8Lit("[]")));
        return;
    }
    Document *doc  = DocStore_Get(fn_uri);
    TSTree   *tree = (doc && doc->tree) ? doc->tree : tmp_tree;
    SymTable  tbl  = SymTable_Build(scratch.arena, tree, content);
    if (tmp_tree) TS_TreeFree(tmp_tree);

    u32 end = fn_end_line(&tbl, fn_line, count_lines(content));

    CHEntry *entries    = PushArray(scratch.arena, CHEntry, MAX_CH_ENTRIES);
    u32      entry_count = 0;
    scan_callees(content, fn_line, end, fn_uri, &tbl, entries, &entry_count);

    JSONBuilder b;
    JSON_BuildInit(&b, arena);
    JSON_ArrBegin(&b);
    for (u32 i = 0; i < entry_count; i++) {
        CHEntry *e = &entries[i];
        JSON_ObjBegin(&b);
            JSON_KeyObjBegin(&b, Str8Lit("to"));
                chi_emit_fields(&b, e->name, e->kind, e->uri, e->def_line, e->def_col);
            JSON_ObjEnd(&b);
            JSON_KeyArrBegin(&b, Str8Lit("fromRanges"));
            for (u32 r = 0; r < e->ref_count; r++)
                ch_emit_range(&b, e->ref_lines[r], e->ref_cols[r],
                              e->ref_cols[r] + (u32)e->name.size);
            JSON_ArrEnd(&b);
        JSON_ObjEnd(&b);
    }
    JSON_ArrEnd(&b);
    ScratchRelease(scratch);
    RPC_Write(RPC_Response(arena, msg->id, JSON_BuildFinish(arena, &b)));
}

typedef void (*Handler)(Arena *, RPCMessage *);

typedef struct {
    String8  method;
    Handler  fn;
} HandlerEntry;

#define METHOD(s) { (u8*)(s), sizeof(s) - 1 }

global HandlerEntry g_handlers[] = {
    { METHOD("initialize"),                        handle_initialize   },
    { METHOD("initialized"),                       handle_initialized  },
    { METHOD("shutdown"),                          handle_shutdown     },
    { METHOD("exit"),                              handle_exit         },
    { METHOD("textDocument/didOpen"),              handle_did_open     },
    { METHOD("textDocument/didChange"),            handle_did_change   },
    { METHOD("textDocument/didClose"),             handle_did_close    },
    { METHOD("textDocument/didSave"),              handle_did_save     },
    { METHOD("textDocument/hover"),                handle_hover             },
    { METHOD("textDocument/definition"),           handle_definition        },
    { METHOD("textDocument/documentSymbol"),       handle_document_symbols  },
    { METHOD("textDocument/references"),           handle_references        },
    { METHOD("textDocument/rename"),               handle_rename            },
    { METHOD("workspace/symbol"),                  handle_workspace_symbol  },
    { METHOD("textDocument/completion"),           handle_completion        },
    { METHOD("textDocument/prepareCallHierarchy"), handle_prepare_call_hierarchy },
    { METHOD("callHierarchy/incomingCalls"),       handle_incoming_calls         },
    { METHOD("callHierarchy/outgoingCalls"),       handle_outgoing_calls         },
};

/* ---- public ---- */

void LSP_Init(TSCtx *ts_ctx, Arena *doc_arena, String8 ghci_path) {
    g_ts         = ts_ctx;
    g_perm_arena = doc_arena;
    DocStore_Init(doc_arena);
    GhciSessionStore_Init(doc_arena, ghci_path);
    GlobalIndex_Init(ts_ctx);

    RPC_ThreadInit();

    g_diag_worker.mutex       = OS_MutexAlloc();
    g_diag_worker.cv          = OS_CondVarAlloc();
    g_diag_worker.arena       = ArenaAlloc(MB(2));
    g_diag_worker.has_pending = b_false;
    g_diag_worker.running     = b_true;
    OS_ThreadSpawn(diag_worker_fn, null);
}

void LSP_Dispatch(Arena *arena, RPCMessage *msg) {
    for (u32 i = 0; i < ArrayCount(g_handlers); i++) {
        if (Str8Match(g_handlers[i].method, msg->method)) {
            g_handlers[i].fn(arena, msg);
            return;
        }
    }
    if (!msg->is_notification) {
        RPC_Write(RPC_Error(arena, msg->id, RPC_ERR_NO_METHOD,
                            Str8Lit("method not found")));
    }
}
