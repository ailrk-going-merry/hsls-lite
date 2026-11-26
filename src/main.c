#include "base/base_types.h"
#include "base/base_arena.h"
#include "base/base_string.h"
#include "os/os.h"
#include "lsp/rpc.h"
#include "lsp/lsp.h"
#include "ts/ts.h"

#include <signal.h>

int main(int argc, char **argv) {
    signal(SIGPIPE, SIG_IGN);
    Unused(argc); Unused(argv);

    /* per-request arena: reset each loop iteration */
    Arena *req_arena = ArenaAlloc(MB(32));

    /* permanent arena: documents, symbol tables live here */
    Arena *perm_arena = ArenaAlloc(MB(256));

    TSCtx ts = {0};
    TS_Init(&ts);

    /* parse flags: --debug opens /tmp/hsls-lite.log; remaining arg = mhs path */
    String8 mhs_path = Str8Lit("mhs");
    for (int i = 1; i < argc; i++) {
        String8 arg = Str8C(argv[i]);
        if (Str8Match(arg, Str8Lit("--debug"))) {
            i32 fd = OS_FileOpenAppend(Str8Lit("/tmp/hsls-lite.log"));
            if (fd >= 0) RPC_DebugInit(fd);
        } else {
            mhs_path = arg;
        }
    }

    LSP_Init(&ts, perm_arena, mhs_path);

    for (;;) {
        ArenaClear(req_arena);

        String8    raw = RPC_Read(req_arena);
        RPCMessage msg = RPC_Parse(req_arena, raw);

        if (!msg.method.size) continue;

        LSP_Dispatch(req_arena, &msg);
    }

    return 0;
}
