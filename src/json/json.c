#include "json.h"

/* ---- parser ---- */

typedef struct {
    Arena  *arena;
    String8 src;
    usize   pos;
    b32     error;
} JSONParser;

static void json_skip_ws(JSONParser *p) {
    while (p->pos < p->src.size) {
        u8 c = p->src.str[p->pos];
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') p->pos++;
        else break;
    }
}

static u8 json_peek(JSONParser *p) {
    if (p->pos >= p->src.size) return 0;
    return p->src.str[p->pos];
}

static b32 json_expect(JSONParser *p, u8 c) {
    if (json_peek(p) != c) { p->error = b_true; return b_false; }
    p->pos++;
    return b_true;
}

static JSONValue *json_make(JSONParser *p, JSONKind kind) {
    JSONValue *v = PushStruct(p->arena, JSONValue);
    v->kind = kind;
    return v;
}

static JSONValue *json_parse_value(JSONParser *p);

static String8 json_parse_string_raw(JSONParser *p) {
    if (!json_expect(p, '"')) return Str8(null, 0);
    usize start = p->pos;
    while (p->pos < p->src.size) {
        u8 c = p->src.str[p->pos];
        if (c == '"')  { break; }
        if (c == '\\') { p->pos++; } /* skip escaped char */
        p->pos++;
    }
    usize end = p->pos;
    if (!json_expect(p, '"')) return Str8(null, 0);
    return Str8(p->src.str + start, end - start);
}

static JSONValue *json_parse_string(JSONParser *p) {
    String8 raw = json_parse_string_raw(p);
    if (p->error) return null;
    JSONValue *v = json_make(p, JSON_String);
    v->u.str_val = Str8JSONUnescape(p->arena, raw);
    return v;
}

static JSONValue *json_parse_number(JSONParser *p) {
    usize start = p->pos;
    if (json_peek(p) == '-') p->pos++;
    while (p->pos < p->src.size) {
        u8 c = p->src.str[p->pos];
        if ((c >= '0' && c <= '9') || c == '.' || c == 'e' ||
            c == 'E' || c == '+' || c == '-') p->pos++;
        else break;
    }
    String8 raw = Str8(p->src.str + start, p->pos - start);
    JSONValue *v = json_make(p, JSON_Number);
    v->u.num_val.raw = raw;
    /* simple integer parse; sufficient for LSP */
    v->u.num_val.num = (f64)Str8ToI64(raw);
    return v;
}

static JSONValue *json_parse_array(JSONParser *p) {
    if (!json_expect(p, '[')) return null;
    JSONValue *v = json_make(p, JSON_Array);
    JSONValue *tail = null;
    json_skip_ws(p);
    if (json_peek(p) == ']') { p->pos++; return v; }
    while (!p->error) {
        json_skip_ws(p);
        JSONValue *elem = json_parse_value(p);
        if (!elem || p->error) break;
        elem->next = null;
        if (tail) tail->next = elem;
        else      v->u.arr_head = elem;
        tail = elem;
        json_skip_ws(p);
        if (json_peek(p) == ',') { p->pos++; }
        else break;
    }
    json_skip_ws(p);
    json_expect(p, ']');
    return v;
}

static JSONValue *json_parse_object(JSONParser *p) {
    if (!json_expect(p, '{')) return null;
    JSONValue *v = json_make(p, JSON_Object);
    JSONPair  *tail = null;
    json_skip_ws(p);
    if (json_peek(p) == '}') { p->pos++; return v; }
    while (!p->error) {
        json_skip_ws(p);
        String8 raw_key = json_parse_string_raw(p);
        if (p->error) break;
        String8 key = Str8JSONUnescape(p->arena, raw_key);
        json_skip_ws(p);
        if (!json_expect(p, ':')) break;
        json_skip_ws(p);
        JSONValue *val = json_parse_value(p);
        if (!val || p->error) break;
        JSONPair *pair = PushStruct(p->arena, JSONPair);
        pair->key   = key;
        pair->value = val;
        pair->next  = null;
        if (tail) tail->next = pair;
        else      v->u.obj_head = pair;
        tail = pair;
        json_skip_ws(p);
        if (json_peek(p) == ',') { p->pos++; }
        else break;
    }
    json_skip_ws(p);
    json_expect(p, '}');
    return v;
}

static JSONValue *json_parse_value(JSONParser *p) {
    json_skip_ws(p);
    u8 c = json_peek(p);
    if (c == '"') return json_parse_string(p);
    if (c == '{') return json_parse_object(p);
    if (c == '[') return json_parse_array(p);
    if (c == 't') {
        p->pos += 4; /* "true" */
        JSONValue *v = json_make(p, JSON_Bool);
        v->u.bool_val = b_true;
        return v;
    }
    if (c == 'f') {
        p->pos += 5; /* "false" */
        JSONValue *v = json_make(p, JSON_Bool);
        v->u.bool_val = b_false;
        return v;
    }
    if (c == 'n') {
        p->pos += 4; /* "null" */
        return json_make(p, JSON_Null);
    }
    if (c == '-' || (c >= '0' && c <= '9')) return json_parse_number(p);
    p->error = b_true;
    return null;
}

JSONValue *JSON_Parse(Arena *arena, String8 src) {
    JSONParser p = {0};
    p.arena = arena;
    p.src   = src;
    JSONValue *v = json_parse_value(&p);
    if (p.error) return null;
    return v;
}

/* ---- access ---- */

JSONValue *JSON_Get(JSONValue *obj, String8 key) {
    if (!obj || obj->kind != JSON_Object) return null;
    for (JSONPair *pr = obj->u.obj_head; pr; pr = pr->next) {
        if (Str8Match(pr->key, key)) return pr->value;
    }
    return null;
}

JSONValue *JSON_GetLit(JSONValue *obj, char const *key) {
    return JSON_Get(obj, Str8C(key));
}

JSONValue *JSON_Index(JSONValue *arr, u32 idx) {
    if (!arr || arr->kind != JSON_Array) return null;
    JSONValue *v = arr->u.arr_head;
    for (u32 i = 0; i < idx && v; i++) v = v->next;
    return v;
}

String8 JSON_AsStr(JSONValue *v) {
    if (!v || v->kind != JSON_String) return Str8(null, 0);
    return v->u.str_val;
}

f64 JSON_AsNum(JSONValue *v) {
    if (!v || v->kind != JSON_Number) return 0.0;
    return v->u.num_val.num;
}

i64 JSON_AsI64(JSONValue *v) {
    if (!v || v->kind != JSON_Number) return 0;
    return (i64)v->u.num_val.num;
}

b32 JSON_AsBool(JSONValue *v) {
    if (!v || v->kind != JSON_Bool) return b_false;
    return v->u.bool_val;
}

b32 JSON_IsNull(JSONValue *v) {
    return !v || v->kind == JSON_Null;
}

/* ---- builder ---- */

static void json_sep(JSONBuilder *b) {
    if (b->depth < JSON_DEPTH_MAX && b->has_item[b->depth]) {
        Str8ListPush(b->arena, &b->out, Str8Lit(","));
    }
    if (b->depth < JSON_DEPTH_MAX) b->has_item[b->depth] = b_true;
}

static void json_key(JSONBuilder *b, String8 key) {
    json_sep(b);
    Str8ListPush(b->arena, &b->out, Str8Lit("\""));
    Str8ListPush(b->arena, &b->out, Str8JSONEscape(b->arena, key));
    Str8ListPush(b->arena, &b->out, Str8Lit("\":"));
}

void JSON_BuildInit(JSONBuilder *b, Arena *arena) {
    b->arena = arena;
    b->depth = 0;
    MemZero(&b->out,      sizeof(b->out));
    MemZero(b->has_item,  sizeof(b->has_item));
}

void JSON_ObjBegin(JSONBuilder *b) {
    json_sep(b);
    Str8ListPush(b->arena, &b->out, Str8Lit("{"));
    if (b->depth + 1 < JSON_DEPTH_MAX) {
        b->has_item[++b->depth] = b_false;
    }
}

void JSON_ObjEnd(JSONBuilder *b) {
    Str8ListPush(b->arena, &b->out, Str8Lit("}"));
    if (b->depth > 0) b->depth--;
}

void JSON_ArrBegin(JSONBuilder *b) {
    json_sep(b);
    Str8ListPush(b->arena, &b->out, Str8Lit("["));
    if (b->depth + 1 < JSON_DEPTH_MAX) {
        b->has_item[++b->depth] = b_false;
    }
}

void JSON_ArrEnd(JSONBuilder *b) {
    Str8ListPush(b->arena, &b->out, Str8Lit("]"));
    if (b->depth > 0) b->depth--;
}

void JSON_KeyStr(JSONBuilder *b, String8 key, String8 val) {
    json_key(b, key);
    Str8ListPush(b->arena, &b->out, Str8Lit("\""));
    Str8ListPush(b->arena, &b->out, Str8JSONEscape(b->arena, val));
    Str8ListPush(b->arena, &b->out, Str8Lit("\""));
}

void JSON_KeyI64(JSONBuilder *b, String8 key, i64 val) {
    json_key(b, key);
    Str8ListPush(b->arena, &b->out, Str8FromI64(b->arena, val));
}

void JSON_KeyBool(JSONBuilder *b, String8 key, b32 val) {
    json_key(b, key);
    Str8ListPush(b->arena, &b->out, val ? Str8Lit("true") : Str8Lit("false"));
}

void JSON_KeyNull(JSONBuilder *b, String8 key) {
    json_key(b, key);
    Str8ListPush(b->arena, &b->out, Str8Lit("null"));
}

void JSON_KeyObjBegin(JSONBuilder *b, String8 key) {
    json_key(b, key);
    Str8ListPush(b->arena, &b->out, Str8Lit("{"));
    if (b->depth + 1 < JSON_DEPTH_MAX) {
        b->has_item[++b->depth] = b_false;
    }
}

void JSON_KeyArrBegin(JSONBuilder *b, String8 key) {
    json_key(b, key);
    Str8ListPush(b->arena, &b->out, Str8Lit("["));
    if (b->depth + 1 < JSON_DEPTH_MAX) {
        b->has_item[++b->depth] = b_false;
    }
}

void JSON_KeyRaw(JSONBuilder *b, String8 key, String8 raw_json) {
    json_key(b, key);
    Str8ListPush(b->arena, &b->out, raw_json);
}

void JSON_ElemStr(JSONBuilder *b, String8 val) {
    json_sep(b);
    Str8ListPush(b->arena, &b->out, Str8Lit("\""));
    Str8ListPush(b->arena, &b->out, Str8JSONEscape(b->arena, val));
    Str8ListPush(b->arena, &b->out, Str8Lit("\""));
}

void JSON_ElemI64(JSONBuilder *b, i64 val) {
    json_sep(b);
    Str8ListPush(b->arena, &b->out, Str8FromI64(b->arena, val));
}

String8 JSON_BuildFinish(Arena *arena, JSONBuilder *b) {
    return Str8ListJoin(arena, &b->out, Str8Lit(""));
}
