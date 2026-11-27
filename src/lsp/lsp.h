#ifndef LSP_H
#define LSP_H

#include "../base/base_types.h"
#include "../base/base_arena.h"
#include "../lsp/rpc.h"
#include "../ts/ts.h"

void LSP_Init(TSCtx *ts_ctx, Arena *doc_arena, String8 ghci_path);
void LSP_Dispatch(Arena *arena, RPCMessage *msg);

#endif /* LSP_H */
