#ifndef TS_H
#define TS_H

#include "../base/base_types.h"
#include "../base/base_arena.h"
#include "../base/base_string.h"
#include <tree_sitter/api.h>

/* tree_sitter_haskell() is in the grammar shared library */
extern TSLanguage *tree_sitter_haskell(void);

typedef struct {
    TSParser *parser;
} TSCtx;

void    TS_Init(TSCtx *ctx);
TSTree *TS_Parse(TSCtx *ctx, String8 src);
TSTree *TS_Reparse(TSCtx *ctx, TSTree *old_tree, String8 src);
void    TS_TreeFree(TSTree *tree);

/* node queries */
TSNode  TS_NodeAtPos(TSTree *tree, u32 line, u32 col);
String8 TS_NodeText(TSNode node, String8 src, Arena *arena);
String8 TS_NodeType(TSNode node);  /* points into static grammar data */
b32     TS_NodeIsNamed(TSNode node);

#endif /* TS_H */
