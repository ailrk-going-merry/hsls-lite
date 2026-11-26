#include "symbols.h"
#include <string.h>

/* walk the tree collecting top-level definitions.
   node type names are from tree-sitter-haskell grammar.
   verify with: tree-sitter parse sample.hs --debug */

#define SYM_CAP_INIT 128

typedef struct {
    Arena   *arena;
    String8  src;
    Symbol  *syms;
    u32      count;
    u32      cap;
} SymBuilder;

static void sym_push(SymBuilder *b, Symbol s) {
    if (b->count >= b->cap) {
        u32     new_cap  = b->cap * 2;
        Symbol *new_syms = PushArray(b->arena, Symbol, new_cap);
        MemCopy(new_syms, b->syms, sizeof(Symbol) * b->count);
        b->syms = new_syms;
        b->cap  = new_cap;
    }
    b->syms[b->count++] = s;
}

static String8 node_text(TSNode n, String8 src, Arena *arena) {
    u32 start = ts_node_start_byte(n);
    u32 end   = ts_node_end_byte(n);
    if (end > src.size) end = (u32)src.size;
    if (end <= start)   return Str8(null, 0);
    return Str8Copy(arena, Str8(src.str + start, end - start));
}

static TSPoint node_start(TSNode n) {
    return ts_node_start_point(n);
}

/* find a direct child via field name */
static TSNode child_by_field(TSNode n, char const *field) {
    return ts_node_child_by_field_name(n, field, (u32)Str8C(field).size);
}

/* find the first named child with a given node type string */
static TSNode child_by_node_type(TSNode n, char const *type_str) {
    u32 nc = ts_node_named_child_count(n);
    for (u32 i = 0; i < nc; i++) {
        TSNode c = ts_node_named_child(n, i);
        if (strcmp(ts_node_type(c), type_str) == 0) return c;
    }
    TSNode null_n = {0};
    return null_n;
}

static void walk(SymBuilder *b, TSNode node) {
    u32 child_count = ts_node_child_count(node);
    for (u32 i = 0; i < child_count; i++) {
        TSNode child = ts_node_child(node, i);
        if (!ts_node_is_named(child)) continue;

        char const *type = ts_node_type(child);
        String8 type_s   = Str8C(type);
        TSPoint  pt      = node_start(child);
        ArenaTemp scratch = ScratchGet(&b->arena, 1);

        if (Str8Match(type_s, Str8Lit("function")) ||
            Str8Match(type_s, Str8Lit("equations"))) {
            /* "equations" = function with pattern clauses (grammar 0.24+)
               "function"  = same in older grammar versions */
            TSNode name_n = child_by_field(child, "name");
            if (!ts_node_is_null(name_n)) {
                Symbol s = {0};
                s.name = node_text(name_n, b->src, b->arena);
                s.kind = SYM_Function;
                s.line = pt.row;
                s.col  = pt.column;
                sym_push(b, s);
            }
        } else if (Str8Match(type_s, Str8Lit("bind"))) {
            /* zero-argument top-level binding: "main = do ..." */
            TSNode name_n = child_by_field(child, "name");
            if (!ts_node_is_null(name_n)) {
                Symbol s = {0};
                s.name = node_text(name_n, b->src, b->arena);
                s.kind = SYM_Function;
                s.line = pt.row;
                s.col  = pt.column;
                sym_push(b, s);
            }
        } else if (Str8Match(type_s, Str8Lit("data_constructor")) ||
                   Str8Match(type_s, Str8Lit("newtype_constructor"))) {
            /* Constructor name is the first identifier in the node text.
               Arg constructors ("Cons a (List a)") have named type-arg
               children before the name in some grammar versions, so we
               can't rely on child ordering — just grab the leading word. */
            u32 start = ts_node_start_byte(child);
            usize end = start;
            while (end < b->src.size &&
                   (  (b->src.str[end] >= 'A' && b->src.str[end] <= 'Z')
                   || (b->src.str[end] >= 'a' && b->src.str[end] <= 'z')
                   || (b->src.str[end] >= '0' && b->src.str[end] <= '9')
                   ||  b->src.str[end] == '_'
                   ||  b->src.str[end] == '\''))
                end++;
            if (end > start) {
                Symbol s = {0};
                s.name = Str8Copy(b->arena, Str8(b->src.str + start, end - start));
                s.kind = SYM_Constructor;
                s.line = pt.row;
                s.col  = pt.column;
                sym_push(b, s);
            }
        } else if (Str8Match(type_s, Str8Lit("signature"))) {
            TSNode type_n  = child_by_field(child, "type");
            TSNode name_n  = child_by_field(child, "name");
            TSNode names_n = child_by_field(child, "names"); /* foo, bar :: T */
            String8 type_sig = ts_node_is_null(type_n)
                               ? Str8(null, 0)
                               : node_text(type_n, b->src, b->arena);
            /* single name */
            if (!ts_node_is_null(name_n)) {
                Symbol s = {0};
                s.name     = node_text(name_n, b->src, b->arena);
                s.type_sig = type_sig;
                s.kind     = SYM_Function;
                s.line     = pt.row;
                s.col      = pt.column;
                sym_push(b, s);
            }
            /* multiple names: iterate children of the names node */
            if (!ts_node_is_null(names_n)) {
                u32 nc = ts_node_named_child_count(names_n);
                for (u32 ni = 0; ni < nc; ni++) {
                    TSNode n = ts_node_named_child(names_n, ni);
                    Symbol s = {0};
                    s.name     = node_text(n, b->src, b->arena);
                    s.type_sig = type_sig;
                    s.kind     = SYM_Function;
                    s.line     = pt.row;
                    s.col      = pt.column;
                    sym_push(b, s);
                }
            }
        } else if (Str8Match(type_s, Str8Lit("data_type")) ||
                   Str8Match(type_s, Str8Lit("newtype"))) {
            TSNode name_n = child_by_node_type(child, "name");
            if (!ts_node_is_null(name_n)) {
                Symbol s = {0};
                s.name     = node_text(name_n, b->src, b->arena);
                s.type_sig = node_text(child,  b->src, b->arena);
                s.kind     = SYM_Type;
                s.line     = pt.row;
                s.col      = pt.column;
                sym_push(b, s);
            }
        } else if (Str8Match(type_s, Str8Lit("type_synonym")) ||
                   Str8Match(type_s, Str8Lit("type_synomym"))) {
            /* note: tree-sitter-haskell spells this "type_synomym" */
            TSNode name_n = child_by_node_type(child, "name");
            if (!ts_node_is_null(name_n)) {
                Symbol s = {0};
                s.name     = node_text(name_n, b->src, b->arena);
                s.type_sig = node_text(child,  b->src, b->arena);
                s.kind     = SYM_Type;
                s.line = pt.row;
                s.col  = pt.column;
                sym_push(b, s);
            }
        } else if (Str8Match(type_s, Str8Lit("class")) ||
                   Str8Match(type_s, Str8Lit("class_decl"))) {
            TSNode name_n = child_by_node_type(child, "name");
            if (!ts_node_is_null(name_n)) {
                Symbol s = {0};
                s.name = node_text(name_n, b->src, b->arena);
                s.kind = SYM_Class;
                s.line = pt.row;
                s.col  = pt.column;
                sym_push(b, s);
            }
        }

        ScratchRelease(scratch);
        walk(b, child); /* recurse for where-clauses etc. */
    }
}

static int sym_cmp(void const *a, void const *b) {
    Symbol const *sa = (Symbol const*)a;
    Symbol const *sb = (Symbol const*)b;
    usize min_sz = Min(sa->name.size, sb->name.size);
    for (usize i = 0; i < min_sz; i++) {
        if (sa->name.str[i] != sb->name.str[i])
            return (int)sa->name.str[i] - (int)sb->name.str[i];
    }
    if (sa->name.size != sb->name.size)
        return (sa->name.size < sb->name.size) ? -1 : 1;
    return 0;
}

/* merge signature entries into their corresponding function entries */
static void merge_sigs(Arena *arena, Symbol *syms, u32 count) {
    /* snapshot which entries started as pure-sig entries BEFORE any propagation,
       so propagated function equations are not mistaken for sig entries */
    b32 *is_sig = (b32*)ArenaPushZero(arena, sizeof(b32) * count);
    for (u32 i = 0; i < count; i++) {
        is_sig[i] = (syms[i].type_sig.size > 0 && syms[i].kind == SYM_Function);
    }
    for (u32 i = 0; i < count; i++) {
        if (!is_sig[i]) continue;
        for (u32 j = 0; j < count; j++) {
            if (i == j) continue;
            if (Str8Match(syms[i].name, syms[j].name) &&
                syms[j].kind == SYM_Function) {
                syms[j].type_sig = syms[i].type_sig;
            }
        }
        syms[i].name = Str8(null, 0);
    }
}

static void sym_sort(Symbol *syms, u32 count) {
    for (u32 i = 1; i < count; i++) {
        Symbol key = syms[i];
        u32 j = i;
        while (j > 0 && sym_cmp(&syms[j-1], &key) > 0) {
            syms[j] = syms[j-1];
            j--;
        }
        syms[j] = key;
    }
}

SymTable SymTable_Build(Arena *arena, TSTree *tree, String8 src) {
    SymBuilder b;
    b.arena = arena;
    b.src   = src;
    b.cap   = SYM_CAP_INIT;
    b.count = 0;
    b.syms  = PushArray(arena, Symbol, b.cap);

    TSNode root = ts_tree_root_node(tree);
    walk(&b, root);
    merge_sigs(arena, b.syms, b.count);

    /* compact out nulled sig entries */
    u32 out = 0;
    for (u32 i = 0; i < b.count; i++) {
        if (b.syms[i].name.size > 0) b.syms[out++] = b.syms[i];
    }
    b.count = out;

    sym_sort(b.syms, b.count);

    SymTable t;
    t.syms  = b.syms;
    t.count = b.count;
    return t;
}

Symbol *SymTable_Lookup(SymTable *t, String8 name) {
    u32 lo = 0, hi = t->count;
    while (lo < hi) {
        u32 mid = lo + (hi - lo) / 2;
        int cmp = sym_cmp(&t->syms[mid], &(Symbol){.name=name});
        if      (cmp == 0) return &t->syms[mid];
        else if (cmp < 0)  lo = mid + 1;
        else               hi = mid;
    }
    return null;
}

Symbol *SymTable_AtPos(SymTable *t, u32 line, u32 col) {
    /* find symbol whose definition is closest to (line,col) from above */
    Symbol *best = null;
    for (u32 i = 0; i < t->count; i++) {
        Symbol *s = &t->syms[i];
        if (s->line > line) continue;
        if (s->line == line && s->col > col) continue;
        if (!best || s->line > best->line ||
            (s->line == best->line && s->col > best->col)) {
            best = s;
        }
    }
    return best;
}
