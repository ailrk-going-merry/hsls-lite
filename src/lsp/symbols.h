#ifndef SYMBOLS_H
#define SYMBOLS_H

#include "../base/base_types.h"
#include "../base/base_arena.h"
#include "../base/base_string.h"
#include "../ts/ts.h"

typedef enum {
    SYM_Function,
    SYM_Type,
    SYM_Constructor,
    SYM_Class,
    SYM_Instance,
    SYM_Import
} SymKind;

typedef struct {
    String8 name;
    String8 type_sig;   /* empty if not found */
    SymKind kind;
    u32     line;
    u32     col;
} Symbol;

typedef struct {
    Symbol *syms;
    u32     count;
} SymTable;

SymTable SymTable_Build(Arena *arena, TSTree *tree, String8 src);
Symbol  *SymTable_Lookup(SymTable *t, String8 name);
Symbol  *SymTable_AtPos(SymTable *t, u32 line, u32 col);

#endif /* SYMBOLS_H */
