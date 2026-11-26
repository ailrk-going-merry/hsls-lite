#ifndef JSON_H
#define JSON_H

#include "../base/base_types.h"
#include "../base/base_arena.h"
#include "../base/base_string.h"

typedef enum {
    JSON_Null,
    JSON_Bool,
    JSON_Number,
    JSON_String,
    JSON_Array,
    JSON_Object
} JSONKind;

typedef struct JSONValue JSONValue;
typedef struct JSONPair  JSONPair;

struct JSONPair {
    JSONPair  *next;
    String8    key;
    JSONValue *value;
};

struct JSONValue {
    JSONKind   kind;
    JSONValue *next;    /* next sibling in array */
    union {
        b32        bool_val;
        struct { f64 num; String8 raw; } num_val;
        String8    str_val;    /* already unescaped */
        JSONValue *arr_head;
        JSONPair  *obj_head;
    } u;
};

/* parse - returns null on error */
JSONValue *JSON_Parse(Arena *arena, String8 src);

/* access helpers - all null-safe (return zero/empty on wrong type) */
JSONValue *JSON_Get(JSONValue *obj, String8 key);
JSONValue *JSON_GetLit(JSONValue *obj, char const *key);
JSONValue *JSON_Index(JSONValue *arr, u32 i);
String8    JSON_AsStr(JSONValue *v);
f64        JSON_AsNum(JSONValue *v);
i64        JSON_AsI64(JSONValue *v);
b32        JSON_AsBool(JSONValue *v);
b32        JSON_IsNull(JSONValue *v);

/* ---- builder ---- */
#define JSON_DEPTH_MAX 16

typedef struct {
    Arena      *arena;
    String8List out;
    b32         has_item[JSON_DEPTH_MAX];
    u32         depth;
} JSONBuilder;

void    JSON_BuildInit(JSONBuilder *b, Arena *arena);
void    JSON_ObjBegin(JSONBuilder *b);
void    JSON_ObjEnd(JSONBuilder *b);
void    JSON_ArrBegin(JSONBuilder *b);
void    JSON_ArrEnd(JSONBuilder *b);
/* object key variants */
void    JSON_KeyStr(JSONBuilder *b, String8 key, String8 val);
void    JSON_KeyI64(JSONBuilder *b, String8 key, i64 val);
void    JSON_KeyBool(JSONBuilder *b, String8 key, b32 val);
void    JSON_KeyNull(JSONBuilder *b, String8 key);
void    JSON_KeyObjBegin(JSONBuilder *b, String8 key);
void    JSON_KeyArrBegin(JSONBuilder *b, String8 key);
void    JSON_KeyRaw(JSONBuilder *b, String8 key, String8 raw_json);
/* array element variants (no key) */
void    JSON_ElemStr(JSONBuilder *b, String8 val);
void    JSON_ElemI64(JSONBuilder *b, i64 val);
/* finalize to String8 */
String8 JSON_BuildFinish(Arena *arena, JSONBuilder *b);

#endif /* JSON_H */
