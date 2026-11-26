#ifndef RPC_H
#define RPC_H

#include "../base/base_types.h"
#include "../base/base_arena.h"
#include "../base/base_string.h"
#include "../json/json.h"

typedef struct {
    String8    id;      /* may be empty for notifications */
    String8    method;
    JSONValue *params;
    b32        is_notification;
} RPCMessage;

/* enable debug logging to fd (call before first RPC_Read) */
void       RPC_DebugInit(i32 fd);
void       RPC_Log(String8 s);

/* call once per worker thread to give it a write mutex */
void       RPC_ThreadInit(void);

/* read one message from stdin, block until available */
String8    RPC_Read(Arena *arena);

/* write one message to stdout */
void       RPC_Write(String8 body);

/* parse JSON-RPC envelope from raw body */
RPCMessage RPC_Parse(Arena *arena, String8 raw);

/* build response/error bodies */
String8    RPC_Response(Arena *arena, String8 id, String8 result_json);
String8    RPC_Error(Arena *arena, String8 id, i32 code, String8 message);

/* standard error codes */
#define RPC_ERR_PARSE        (-32700)
#define RPC_ERR_INVALID_REQ  (-32600)
#define RPC_ERR_NO_METHOD    (-32601)
#define RPC_ERR_INVALID_PARAM (-32602)
#define RPC_ERR_INTERNAL     (-32603)

#endif /* RPC_H */
