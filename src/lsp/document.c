#include "document.h"

global Document g_docs[DOC_MAX];

void DocStore_Init(Arena *arena) {
    Unused(arena);
    MemZero(g_docs, sizeof(g_docs));
}

Document *DocStore_Get(String8 uri) {
    for (u32 i = 0; i < DOC_MAX; i++) {
        if (g_docs[i].live && Str8Match(g_docs[i].uri, uri)) {
            return &g_docs[i];
        }
    }
    return null;
}

Document *DocStore_Open(String8 uri, String8 content, u32 version) {
    Document *d = DocStore_Get(uri);
    if (!d) {
        for (u32 i = 0; i < DOC_MAX; i++) {
            if (!g_docs[i].live) { d = &g_docs[i]; break; }
        }
    }
    Assert(d != null); /* increase DOC_MAX if hit */
    if (!d->arena) d->arena = ArenaAlloc(MB(4));
    ArenaClear(d->arena);
    d->live    = b_true;
    d->uri     = Str8Copy(d->arena, uri);
    d->content = Str8Copy(d->arena, content);
    d->version = version;
    d->tree    = null;
    return d;
}

Document *DocStore_Update(String8 uri, String8 content, u32 version) {
    Document *d = DocStore_Get(uri);
    if (!d) return DocStore_Open(uri, content, version);
    ArenaClear(d->arena);
    d->uri     = Str8Copy(d->arena, uri);
    d->content = Str8Copy(d->arena, content);
    d->version = version;
    d->tree    = null; /* caller must reparse */
    return d;
}

void DocStore_Close(String8 uri) {
    Document *d = DocStore_Get(uri);
    if (!d) return;
    /* keep arena alive for reuse if same slot is opened again */
    Arena *a = d->arena;
    MemZero(d, sizeof(Document));
    d->arena = a;
    if (a) ArenaClear(a);
}

u32 DocStore_All(Document **out, u32 max) {
    u32 count = 0;
    for (u32 i = 0; i < DOC_MAX && count < max; i++) {
        if (g_docs[i].live) out[count++] = &g_docs[i];
    }
    return count;
}
