#ifndef INDEX_H
#define INDEX_H

#include "../base/base_types.h"
#include "../base/base_arena.h"
#include "../base/base_string.h"
#include "symbols.h"
#include "../ts/ts.h"

typedef struct {
    String8 name;
    String8 type_sig;
    String8 uri;
    String8 module_name;
    SymKind kind;
    u32     line;
    u32     col;
} IndexSym;

void      GlobalIndex_Init(TSCtx *ts);
void      GlobalIndex_Build(String8 root_uri);
IndexSym *GlobalIndex_Lookup(String8 name);
IndexSym *GlobalIndex_Syms(u32 *count_out);
String8  *GlobalIndex_Files(u32 *count_out);

#endif /* INDEX_H */
