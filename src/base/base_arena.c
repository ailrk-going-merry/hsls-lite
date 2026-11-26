#include "base_arena.h"
#include "../os/os.h"

#define SCRATCH_COUNT 2
static __thread Arena *g_scratch[SCRATCH_COUNT];

Arena *ArenaAlloc(usize cap) {
    usize total = AlignUpPow2(sizeof(Arena), 64) + cap;
    void *mem   = OS_MemReserve(total);
    Arena *arena = (Arena*)mem;
    arena->base  = (u8*)mem + AlignUpPow2(sizeof(Arena), 64);
    arena->pos   = 0;
    arena->cap   = cap;
    return arena;
}

void ArenaRelease(Arena *arena) {
    usize total = AlignUpPow2(sizeof(Arena), 64) + arena->cap;
    OS_MemRelease(arena, total);
}

void *ArenaPush(Arena *arena, usize size) {
    usize aligned = AlignUpPow2(arena->pos, 8);
    Assert(aligned + size <= arena->cap);
    void *result = arena->base + aligned;
    arena->pos = aligned + size;
    return result;
}

void *ArenaPushBytes(Arena *arena, usize size) {
    Assert(arena->pos + size <= arena->cap);
    void *result = arena->base + arena->pos;
    arena->pos += size;
    return result;
}

void *ArenaPushZero(Arena *arena, usize size) {
    void *mem = ArenaPush(arena, size);
    MemZero(mem, size);
    return mem;
}

void ArenaPopTo(Arena *arena, usize pos) {
    Assert(pos <= arena->pos);
    arena->pos = pos;
}

void ArenaClear(Arena *arena) {
    arena->pos = 0;
}

usize ArenaPos(Arena *arena) {
    return arena->pos;
}

ArenaTemp ArenaTempBegin(Arena *arena) {
    ArenaTemp t;
    t.arena = arena;
    t.pos   = arena->pos;
    return t;
}

void ArenaTempEnd(ArenaTemp temp) {
    ArenaPopTo(temp.arena, temp.pos);
}

ArenaTemp ScratchGet(Arena **conflict, u32 count) {
    if (!g_scratch[0]) {
        for (u32 i = 0; i < SCRATCH_COUNT; i++) {
            g_scratch[i] = ArenaAlloc(MB(64));
        }
    }
    Arena *result = null;
    for (u32 i = 0; i < SCRATCH_COUNT; i++) {
        b32 blocked = b_false;
        for (u32 j = 0; j < count; j++) {
            if (conflict[j] == g_scratch[i]) {
                blocked = b_true;
                break;
            }
        }
        if (!blocked) { result = g_scratch[i]; break; }
    }
    Assert(result != null);
    return ArenaTempBegin(result);
}
