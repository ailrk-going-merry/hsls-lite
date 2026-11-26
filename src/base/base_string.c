#include "base_string.h"

static b32 is_space(u8 c) {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

static u8 to_lower(u8 c) {
    return (c >= 'A' && c <= 'Z') ? (c + 32) : c;
}

String8 Str8C(char const *cstr) {
    usize len = 0;
    while (cstr[len]) len++;
    return Str8((u8*)cstr, len);
}

String8 Str8Range(u8 *first, u8 *opl) {
    Assert(opl >= first);
    return Str8(first, (usize)(opl - first));
}

String8 Str8Prefix(String8 s, usize n) {
    return Str8(s.str, Min(n, s.size));
}

String8 Str8Suffix(String8 s, usize n) {
    n = Min(n, s.size);
    return Str8(s.str + s.size - n, n);
}

String8 Str8Skip(String8 s, usize n) {
    n = Min(n, s.size);
    return Str8(s.str + n, s.size - n);
}

String8 Str8Chop(String8 s, usize n) {
    n = Min(n, s.size);
    return Str8(s.str, s.size - n);
}

String8 Str8Substr(String8 s, usize lo, usize hi) {
    lo = Min(lo, s.size);
    hi = Min(hi, s.size);
    if (hi <= lo) return Str8(s.str, 0);
    return Str8(s.str + lo, hi - lo);
}

String8 Str8Trim(String8 s) {
    while (s.size > 0 && is_space(s.str[0]))
        { s.str++; s.size--; }
    while (s.size > 0 && is_space(s.str[s.size-1]))
        { s.size--; }
    return s;
}

usize Str8FindByte(String8 s, u8 byte) {
    for (usize i = 0; i < s.size; i++) {
        if (s.str[i] == byte) return i;
    }
    return ~(usize)0;
}

usize Str8FindSubstr(String8 hay, String8 needle) {
    if (needle.size == 0) return 0;
    if (needle.size > hay.size) return ~(usize)0;
    usize limit = hay.size - needle.size;
    for (usize i = 0; i <= limit; i++) {
        if (MemMatch(hay.str + i, needle.str, needle.size)) return i;
    }
    return ~(usize)0;
}

b32 Str8Match(String8 a, String8 b) {
    if (a.size != b.size) return b_false;
    return MemMatch(a.str, b.str, a.size);
}

b32 Str8MatchCI(String8 a, String8 b) {
    if (a.size != b.size) return b_false;
    for (usize i = 0; i < a.size; i++) {
        if (to_lower(a.str[i]) != to_lower(b.str[i])) return b_false;
    }
    return b_true;
}

b32 Str8HasPrefix(String8 s, String8 prefix) {
    if (prefix.size > s.size) return b_false;
    return MemMatch(s.str, prefix.str, prefix.size);
}

void Str8ListPush(Arena *arena, String8List *list, String8 str) {
    String8Node *node = PushStruct(arena, String8Node);
    node->string = str;
    node->next   = null;
    if (list->last) list->last->next = node;
    else            list->first      = node;
    list->last = node;
    list->node_count++;
    list->total_size += str.size;
}

String8 Str8ListJoin(Arena *arena, String8List *list, String8 sep) {
    usize total = list->total_size;
    if (sep.size > 0 && list->node_count > 1) {
        total += sep.size * (list->node_count - 1);
    }
    u8 *buf = (u8*)ArenaPushBytes(arena, total);
    u8 *cur = buf;
    for (String8Node *n = list->first; n; n = n->next) {
        MemCopy(cur, n->string.str, n->string.size);
        cur += n->string.size;
        if (sep.size > 0 && n->next) {
            MemCopy(cur, sep.str, sep.size);
            cur += sep.size;
        }
    }
    return Str8(buf, total);
}

String8 Str8Cat2(Arena *arena, String8 a, String8 b) {
    usize total = a.size + b.size;
    u8 *buf = (u8*)ArenaPushBytes(arena, total);
    MemCopy(buf,          a.str, a.size);
    MemCopy(buf + a.size, b.str, b.size);
    return Str8(buf, total);
}

String8 Str8Cat3(Arena *arena, String8 a, String8 b, String8 c) {
    usize total = a.size + b.size + c.size;
    u8 *buf = (u8*)ArenaPushBytes(arena, total);
    MemCopy(buf,                   a.str, a.size);
    MemCopy(buf + a.size,          b.str, b.size);
    MemCopy(buf + a.size + b.size, c.str, c.size);
    return Str8(buf, total);
}

String8 Str8Copy(Arena *arena, String8 s) {
    u8 *buf = (u8*)ArenaPushBytes(arena, s.size);
    MemCopy(buf, s.str, s.size);
    return Str8(buf, s.size);
}

String8 Str8FromU64(Arena *arena, u64 value, u32 base) {
    Assert(base >= 2 && base <= 16);
    static u8 const digits[] = "0123456789abcdef";
    u8 tmp[64];
    u32 len = 0;
    if (value == 0) {
        tmp[len++] = '0';
    } else {
        while (value > 0) {
            tmp[len++] = digits[value % base];
            value /= base;
        }
    }
    u8 *buf = (u8*)ArenaPushBytes(arena, len);
    for (u32 i = 0; i < len; i++) buf[i] = tmp[len - 1 - i];
    return Str8(buf, len);
}

String8 Str8FromI64(Arena *arena, i64 value) {
    if (value >= 0) return Str8FromU64(arena, (u64)value, 10);
    u8 *buf = (u8*)ArenaPushBytes(arena, 1);
    buf[0] = '-';
    String8 digits = Str8FromU64(arena, (u64)(-value), 10);
    return Str8(buf, 1 + digits.size);
}

u64 Str8ToU64(String8 s, u32 base) {
    u64 result = 0;
    for (usize i = 0; i < s.size; i++) {
        u8 c = s.str[i];
        u64 digit = 0;
        if      (c >= '0' && c <= '9') digit = (u64)(c - '0');
        else if (c >= 'a' && c <= 'f') digit = (u64)(10 + c - 'a');
        else if (c >= 'A' && c <= 'F') digit = (u64)(10 + c - 'A');
        else break;
        if (digit >= base) break;
        result = result * base + digit;
    }
    return result;
}

i64 Str8ToI64(String8 s) {
    if (s.size > 0 && s.str[0] == '-') {
        return -(i64)Str8ToU64(Str8Skip(s, 1), 10);
    }
    return (i64)Str8ToU64(s, 10);
}

String8 Str8JSONEscape(Arena *arena, String8 s) {
    /* two-pass: measure then fill */
    usize out_size = 0;
    for (usize i = 0; i < s.size; i++) {
        u8 c = s.str[i];
        if      (c == '"' || c == '\\') out_size += 2;
        else if (c == '\n' || c == '\r' || c == '\t') out_size += 2;
        else if (c < 0x20) out_size += 6; /* \uXXXX */
        else out_size += 1;
    }
    u8 *buf = (u8*)ArenaPushBytes(arena, out_size);
    u8 *cur = buf;
    for (usize i = 0; i < s.size; i++) {
        u8 c = s.str[i];
        if      (c == '"')  { *cur++ = '\\'; *cur++ = '"';  }
        else if (c == '\\') { *cur++ = '\\'; *cur++ = '\\'; }
        else if (c == '\n') { *cur++ = '\\'; *cur++ = 'n';  }
        else if (c == '\r') { *cur++ = '\\'; *cur++ = 'r';  }
        else if (c == '\t') { *cur++ = '\\'; *cur++ = 't';  }
        else if (c < 0x20) {
            static u8 const hex[] = "0123456789abcdef";
            *cur++ = '\\'; *cur++ = 'u';
            *cur++ = '0';  *cur++ = '0';
            *cur++ = hex[(c >> 4) & 0xf];
            *cur++ = hex[c & 0xf];
        } else {
            *cur++ = c;
        }
    }
    return Str8(buf, out_size);
}

String8 Str8JSONUnescape(Arena *arena, String8 s) {
    u8 *buf = (u8*)ArenaPushBytes(arena, s.size); /* output <= input */
    u8 *cur = buf;
    for (usize i = 0; i < s.size; i++) {
        if (s.str[i] == '\\' && i + 1 < s.size) {
            i++;
            switch (s.str[i]) {
                case '"':  *cur++ = '"';  break;
                case '\\': *cur++ = '\\'; break;
                case '/':  *cur++ = '/';  break;
                case 'n':  *cur++ = '\n'; break;
                case 'r':  *cur++ = '\r'; break;
                case 't':  *cur++ = '\t'; break;
                case 'b':  *cur++ = '\b'; break;
                case 'f':  *cur++ = '\f'; break;
                case 'u': {
                    /* basic BMP only: \uXXXX → UTF-8 */
                    if (i + 4 < s.size) {
                        u32 cp = 0;
                        for (int k = 1; k <= 4; k++) {
                            u8 h = s.str[i+k];
                            u32 d = 0;
                            if      (h >= '0' && h <= '9') d = h - '0';
                            else if (h >= 'a' && h <= 'f') d = 10 + h - 'a';
                            else if (h >= 'A' && h <= 'F') d = 10 + h - 'A';
                            cp = cp * 16 + d;
                        }
                        i += 4;
                        if (cp < 0x80) {
                            *cur++ = (u8)cp;
                        } else if (cp < 0x800) {
                            *cur++ = (u8)(0xC0 | (cp >> 6));
                            *cur++ = (u8)(0x80 | (cp & 0x3F));
                        } else {
                            *cur++ = (u8)(0xE0 | (cp >> 12));
                            *cur++ = (u8)(0x80 | ((cp >> 6) & 0x3F));
                            *cur++ = (u8)(0x80 | (cp & 0x3F));
                        }
                    }
                    break;
                }
                default: *cur++ = s.str[i]; break;
            }
        } else {
            *cur++ = s.str[i];
        }
    }
    return Str8(buf, (usize)(cur - buf));
}
