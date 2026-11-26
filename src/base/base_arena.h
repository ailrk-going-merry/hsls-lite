#ifndef BASE_ARENA_H
#define BASE_ARENA_H

#include "base_types.h"

typedef struct Arena    Arena;
typedef struct ArenaTemp ArenaTemp;

struct Arena {
    u8    *base;
    usize  pos;
    usize  cap;
};

struct ArenaTemp {
    Arena *arena;
    usize  pos;
};

Arena    *ArenaAlloc(usize cap);
void      ArenaRelease(Arena *arena);
void     *ArenaPush(Arena *arena, usize size);
void     *ArenaPushBytes(Arena *arena, usize size);  /* no alignment */
void     *ArenaPushZero(Arena *arena, usize size);
void      ArenaPopTo(Arena *arena, usize pos);
void      ArenaClear(Arena *arena);
usize     ArenaPos(Arena *arena);

ArenaTemp ArenaTempBegin(Arena *arena);
void      ArenaTempEnd(ArenaTemp temp);

ArenaTemp ScratchGet(Arena **conflict, u32 count);
#define   ScratchRelease(s) ArenaTempEnd(s)

#define PushArray(a,T,n)  ((T*)ArenaPushZero((a), sizeof(T)*(n)))
#define PushStruct(a,T)   ((T*)ArenaPushZero((a), sizeof(T)))

#endif /* BASE_ARENA_H */
