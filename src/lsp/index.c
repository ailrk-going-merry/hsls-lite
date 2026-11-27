#include "index.h"
#include "symbols.h"
#include "ghci_session.h"
#include "../os/os.h"

#define IDX_SYM_CAP_INIT   1024
#define IDX_FILE_CAP_INIT   256

global Arena    *g_idx_arena;
global TSCtx    *g_idx_ts;
global IndexSym *g_idx_syms;
global u32       g_idx_sym_count;
global u32       g_idx_sym_cap;
global String8  *g_idx_files;
global u32       g_idx_file_count;
global u32       g_idx_file_cap;

void GlobalIndex_Init(TSCtx *ts) {
    g_idx_arena = ArenaAlloc(MB(64));
    g_idx_ts    = ts;
}

static void idx_push_sym(IndexSym s) {
    if (g_idx_sym_count >= g_idx_sym_cap) {
        u32 nc = g_idx_sym_cap ? g_idx_sym_cap * 2 : IDX_SYM_CAP_INIT;
        IndexSym *ns = PushArray(g_idx_arena, IndexSym, nc);
        MemCopy(ns, g_idx_syms, sizeof(IndexSym) * g_idx_sym_count);
        g_idx_syms    = ns;
        g_idx_sym_cap = nc;
    }
    g_idx_syms[g_idx_sym_count++] = s;
}

static void idx_push_file(String8 uri) {
    if (g_idx_file_count >= g_idx_file_cap) {
        u32 nc = g_idx_file_cap ? g_idx_file_cap * 2 : IDX_FILE_CAP_INIT;
        String8 *ns = PushArray(g_idx_arena, String8, nc);
        MemCopy(ns, g_idx_files, sizeof(String8) * g_idx_file_count);
        g_idx_files    = ns;
        g_idx_file_cap = nc;
    }
    g_idx_files[g_idx_file_count++] = uri;
}

static int idx_cmp(void const *a, void const *b) {
    IndexSym const *sa = (IndexSym const*)a;
    IndexSym const *sb = (IndexSym const*)b;
    usize min = sa->name.size < sb->name.size ? sa->name.size : sb->name.size;
    for (usize i = 0; i < min; i++) {
        if (sa->name.str[i] != sb->name.str[i])
            return (int)sa->name.str[i] - (int)sb->name.str[i];
    }
    if (sa->name.size != sb->name.size)
        return sa->name.size < sb->name.size ? -1 : 1;
    return 0;
}

static void idx_sort(void) {
    for (u32 i = 1; i < g_idx_sym_count; i++) {
        IndexSym key = g_idx_syms[i];
        u32 j = i;
        while (j > 0 && idx_cmp(&g_idx_syms[j-1], &key) > 0) {
            g_idx_syms[j] = g_idx_syms[j-1];
            j--;
        }
        g_idx_syms[j] = key;
    }
}

static void index_file_cb(String8 path, void *ctx) {
    Unused(ctx);
    if (path.size < 3 || !MemMatch(path.str + path.size - 3, (u8*)".hs", 3))
        return;

    String8 uri     = Str8Cat2(g_idx_arena, Str8Lit("file://"), path);
    String8 src     = OS_FileRead(g_idx_arena, path);
    if (!src.size) return;

    String8 mod_name = GhciSession_ModuleName(g_idx_arena, src, uri);

    TSTree *tree = TS_Parse(g_idx_ts, src);
    if (!tree) return;

    ArenaTemp scratch = ScratchGet(&g_idx_arena, 1);
    SymTable tbl = SymTable_Build(scratch.arena, tree, src);

    for (u32 i = 0; i < tbl.count; i++) {
        Symbol *s = &tbl.syms[i];
        if (!s->name.size) continue;
        IndexSym is = {0};
        is.name        = Str8Copy(g_idx_arena, s->name);
        is.type_sig    = Str8Copy(g_idx_arena, s->type_sig);
        is.uri         = uri;
        is.module_name = mod_name;
        is.kind        = s->kind;
        is.line        = s->line;
        is.col         = s->col;
        idx_push_sym(is);
    }
    ScratchRelease(scratch);
    TS_TreeFree(tree);

    idx_push_file(uri);
}

/* find first *.cabal file directly in root_path */
static String8 find_cabal(String8 root_path) {
    ArenaTemp scratch = ScratchGet(&g_idx_arena, 1);
    OS_PathList lst = OS_DirList(scratch.arena, root_path);
    String8 found = Str8(null, 0);
    for (u32 i = 0; i < lst.count; i++) {
        String8 p = lst.paths[i];
        if (p.size >= 6 && MemMatch(p.str + p.size - 6, (u8*)".cabal", 6)) {
            found = Str8Copy(g_idx_arena, p);
            break;
        }
    }
    ScratchRelease(scratch);
    return found;
}

/* extract hs-source-dirs values from cabal text, resolve relative to root */
static void parse_src_dirs(String8 cabal, String8 root,
                            String8 **dirs_out, u32 *count_out) {
    u32 cap = 16;
    String8 *dirs = PushArray(g_idx_arena, String8, cap);
    u32 count = 0;

    String8 kw   = Str8Lit("hs-source-dirs");
    String8 rest = cabal;

    while (rest.size > 0) {
        usize nl   = Str8FindByte(rest, '\n');
        String8 ln = nl == ~(usize)0 ? rest : Str8Prefix(rest, nl);
        rest = nl == ~(usize)0 ? Str8(null, 0) : Str8Skip(rest, nl + 1);

        if (ln.size > 0 && ln.str[ln.size - 1] == '\r')
            ln = Str8Chop(ln, 1);

        /* strip leading whitespace */
        String8 t = ln;
        while (t.size > 0 && (t.str[0] == ' ' || t.str[0] == '\t'))
            t = Str8Skip(t, 1);

        if (!Str8HasPrefix(t, kw)) continue;
        t = Str8Skip(t, kw.size);
        while (t.size > 0 && t.str[0] == ' ') t = Str8Skip(t, 1);
        if (!t.size || t.str[0] != ':') continue;
        t = Str8Skip(t, 1);

        /* collect space/comma-separated words on this line */
        while (t.size > 0) {
            while (t.size > 0 &&
                   (t.str[0] == ' ' || t.str[0] == '\t' || t.str[0] == ','))
                t = Str8Skip(t, 1);
            if (!t.size) break;

            usize we = 0;
            while (we < t.size &&
                   t.str[we] != ' ' && t.str[we] != '\t' && t.str[we] != ',')
                we++;
            String8 word = Str8Prefix(t, we);
            t = Str8Skip(t, we);
            if (!word.size) break;

            String8 abs;
            if (word.str[0] == '/') {
                abs = Str8Copy(g_idx_arena, word);
            } else if (Str8Match(word, Str8Lit("."))) {
                abs = root;
            } else {
                abs = Str8Cat3(g_idx_arena, root, Str8Lit("/"), word);
            }

            if (count >= cap) {
                u32 nc = cap * 2;
                String8 *nd = PushArray(g_idx_arena, String8, nc);
                MemCopy(nd, dirs, sizeof(String8) * count);
                dirs = nd; cap = nc;
            }
            dirs[count++] = abs;
        }
    }

    *dirs_out  = dirs;
    *count_out = count;
}

void GlobalIndex_Build(String8 root_uri) {
    if (!g_idx_arena || !g_idx_ts) return;

    ArenaClear(g_idx_arena);
    g_idx_syms       = null;
    g_idx_sym_count  = 0;
    g_idx_sym_cap    = 0;
    g_idx_files      = null;
    g_idx_file_count = 0;
    g_idx_file_cap   = 0;

    String8 root_path = Str8HasPrefix(root_uri, Str8Lit("file://"))
                        ? Str8Skip(root_uri, 7) : root_uri;
    root_path = Str8Copy(g_idx_arena, root_path);

    String8  cabal    = find_cabal(root_path);
    String8 *src_dirs = null;
    u32      src_n    = 0;

    if (cabal.size > 0) {
        ArenaTemp scratch = ScratchGet(&g_idx_arena, 1);
        String8 txt = OS_FileRead(scratch.arena, cabal);
        if (txt.size > 0)
            parse_src_dirs(txt, root_path, &src_dirs, &src_n);
        ScratchRelease(scratch);
    }

    if (src_n == 0) {
        src_dirs    = PushArray(g_idx_arena, String8, 1);
        src_dirs[0] = root_path;
        src_n       = 1;
    }

    for (u32 i = 0; i < src_n; i++)
        OS_DirWalk(g_idx_arena, src_dirs[i], index_file_cb, null);

    idx_sort();
}

IndexSym *GlobalIndex_Lookup(String8 name) {
    if (!g_idx_sym_count) return null;
    IndexSym key = {0}; key.name = name;
    u32 lo = 0, hi = g_idx_sym_count;
    while (lo < hi) {
        u32 mid = lo + (hi - lo) / 2;
        int cmp = idx_cmp(&g_idx_syms[mid], &key);
        if      (cmp == 0) return &g_idx_syms[mid];
        else if (cmp <  0) lo = mid + 1;
        else               hi = mid;
    }
    return null;
}

IndexSym *GlobalIndex_Syms(u32 *count_out) {
    *count_out = g_idx_sym_count;
    return g_idx_syms;
}

String8 *GlobalIndex_Files(u32 *count_out) {
    *count_out = g_idx_file_count;
    return g_idx_files;
}
