#ifndef DOCUMENT_H
#define DOCUMENT_H

#include "../base/base_types.h"
#include "../base/base_arena.h"
#include "../base/base_string.h"

/* forward declare to avoid pulling in tree-sitter here */
typedef struct TSTree TSTree;

#define DOC_MAX 64

typedef struct {
    b32      live;
    Arena   *arena;   /* reset on every update; owns uri + content */
    String8  uri;
    String8  content;
    TSTree  *tree;
    u32      version;
} Document;

void      DocStore_Init(Arena *arena);
Document *DocStore_Open(String8 uri, String8 content, u32 version);
Document *DocStore_Update(String8 uri, String8 content, u32 version);
void      DocStore_Close(String8 uri);
Document *DocStore_Get(String8 uri);
u32       DocStore_All(Document **out, u32 max); /* returns count of live docs */

#endif /* DOCUMENT_H */
