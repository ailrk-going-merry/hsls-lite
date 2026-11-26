#include "ts.h"

void TS_Init(TSCtx *ctx) {
    ctx->parser = ts_parser_new();
    b32 ok = ts_parser_set_language(ctx->parser, tree_sitter_haskell());
    Assert(ok);
}

TSTree *TS_Parse(TSCtx *ctx, String8 src) {
    return ts_parser_parse_string(ctx->parser, null,
                                  (char const*)src.str, (u32)src.size);
}

TSTree *TS_Reparse(TSCtx *ctx, TSTree *old_tree, String8 src) {
    return ts_parser_parse_string(ctx->parser, old_tree,
                                  (char const*)src.str, (u32)src.size);
}

void TS_TreeFree(TSTree *tree) {
    ts_tree_delete(tree);
}

TSNode TS_NodeAtPos(TSTree *tree, u32 line, u32 col) {
    TSPoint pt;
    pt.row    = line;
    pt.column = col;
    TSNode root = ts_tree_root_node(tree);
    return ts_node_descendant_for_point_range(root, pt, pt);
}

String8 TS_NodeText(TSNode node, String8 src, Arena *arena) {
    u32 start = ts_node_start_byte(node);
    u32 end   = ts_node_end_byte(node);
    if (start > src.size) start = (u32)src.size;
    if (end   > src.size) end   = (u32)src.size;
    if (end <= start) return Str8(null, 0);
    return Str8Copy(arena, Str8(src.str + start, end - start));
}

String8 TS_NodeType(TSNode node) {
    char const *t = ts_node_type(node);
    return Str8C(t);
}

b32 TS_NodeIsNamed(TSNode node) {
    return ts_node_is_named(node) ? b_true : b_false;
}
