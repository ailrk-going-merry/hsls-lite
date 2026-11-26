#define _DEFAULT_SOURCE
#include "os.h"

#include <unistd.h>
#include <fcntl.h>
#include <signal.h>
#include <dirent.h>
#include <string.h>
#include <sys/types.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <errno.h>

isize OS_Read(i32 fd, void *buf, usize size) {
    return read(fd, buf, size);
}

isize OS_Write(i32 fd, void const *buf, usize size) {
    return write(fd, buf, size);
}

void OS_WriteAll(i32 fd, String8 s) {
    usize written = 0;
    while (written < s.size) {
        isize n = write(fd, s.str + written, s.size - written);
        if (n <= 0) break;
        written += (usize)n;
    }
}

String8 OS_FileRead(Arena *arena, String8 path) {
    ArenaTemp scratch = ScratchGet(&arena, 1);

    /* make null-terminated path */
    u8   *path_z = (u8*)ArenaPushBytes(scratch.arena, path.size + 1);
    MemCopy(path_z, path.str, path.size);
    path_z[path.size] = '\0';

    String8 result = Str8(null, 0);
    i32 fd = open((char*)path_z, O_RDONLY);
    if (fd < 0) { ScratchRelease(scratch); return result; }

    struct stat st;
    if (fstat(fd, &st) == 0 && st.st_size > 0) {
        usize size = (usize)st.st_size;
        u8   *buf  = (u8*)ArenaPushBytes(arena, size);
        usize got  = 0;
        while (got < size) {
            isize n = read(fd, buf + got, size - got);
            if (n <= 0) break;
            got += (usize)n;
        }
        result = Str8(buf, got);
    }
    close(fd);
    ScratchRelease(scratch);
    return result;
}

i32 OS_FileOpenAppend(String8 path) {
    ArenaTemp scratch = ScratchGet(null, 0);
    u8 *path_z = (u8*)ArenaPushBytes(scratch.arena, path.size + 1);
    MemCopy(path_z, path.str, path.size);
    path_z[path.size] = '\0';
    i32 fd = open((char*)path_z, O_WRONLY|O_CREAT|O_APPEND, 0644);
    ScratchRelease(scratch);
    return fd;
}

b32 OS_FileWrite(String8 path, String8 data) {
    ArenaTemp scratch = ScratchGet(null, 0);

    u8 *path_z = (u8*)ArenaPushBytes(scratch.arena, path.size + 1);
    MemCopy(path_z, path.str, path.size);
    path_z[path.size] = '\0';

    i32 fd = open((char*)path_z, O_WRONLY|O_CREAT|O_TRUNC, 0644);
    b32 ok = b_false;
    if (fd >= 0) {
        OS_WriteAll(fd, data);
        close(fd);
        ok = b_true;
    }
    ScratchRelease(scratch);
    return ok;
}

void OS_FileDelete(String8 path) {
    ArenaTemp scratch = ScratchGet(null, 0);
    u8 *path_z = (u8*)ArenaPushBytes(scratch.arena, path.size + 1);
    MemCopy(path_z, path.str, path.size);
    path_z[path.size] = '\0';
    unlink((char*)path_z);
    ScratchRelease(scratch);
}

void *OS_MemReserve(usize size) {
    void *mem = mmap(null, size,
                     PROT_READ|PROT_WRITE,
                     MAP_PRIVATE|MAP_ANONYMOUS,
                     -1, 0);
    Assert(mem != MAP_FAILED);
    return mem;
}

void OS_MemRelease(void *ptr, usize size) {
    munmap(ptr, size);
}

/* drain fd into arena, returns accumulated String8 */
static String8 drain_fd(Arena *arena, i32 fd) {
    String8List list = {0};
    ArenaTemp scratch = ScratchGet(&arena, 1);
    u8 buf[4096];
    isize n;
    while ((n = read(fd, buf, sizeof(buf))) > 0) {
        u8 *chunk = (u8*)ArenaPushBytes(arena, (usize)n);
        MemCopy(chunk, buf, (usize)n);
        Str8ListPush(arena, &list, Str8(chunk, (usize)n));
    }
    ScratchRelease(scratch);
    return Str8ListJoin(arena, &list, Str8Lit(""));
}

OS_ProcResult OS_ProcRun(Arena *arena, String8 path,
                         String8 *argv, u32 argc,
                         String8 stdin_data) {
    OS_ProcResult result = {0};
    ArenaTemp scratch = ScratchGet(&arena, 1);

    /* build null-terminated argv array */
    char **args = (char**)ArenaPushBytes(scratch.arena,
                                         sizeof(char*) * (argc + 2));
    /* argv[0] = program path */
    u8 *path_z = (u8*)ArenaPushBytes(scratch.arena, path.size + 1);
    MemCopy(path_z, path.str, path.size);
    path_z[path.size] = '\0';
    args[0] = (char*)path_z;
    for (u32 i = 0; i < argc; i++) {
        u8 *s = (u8*)ArenaPushBytes(scratch.arena, argv[i].size + 1);
        MemCopy(s, argv[i].str, argv[i].size);
        s[argv[i].size] = '\0';
        args[i+1] = (char*)s;
    }
    args[argc+1] = null;

    /* pipes: [0]=read, [1]=write */
    int stdin_pipe[2], stdout_pipe[2], stderr_pipe[2];
    (void)pipe(stdin_pipe);
    (void)pipe(stdout_pipe);
    (void)pipe(stderr_pipe);

    pid_t pid = fork();
    if (pid == 0) {
        /* child */
        dup2(stdin_pipe[0],  STDIN_FILENO);
        dup2(stdout_pipe[1], STDOUT_FILENO);
        dup2(stderr_pipe[1], STDERR_FILENO);
        close(stdin_pipe[1]);
        close(stdout_pipe[0]);
        close(stderr_pipe[0]);
        execvp((char*)path_z, args);
        _exit(127);
    }

    /* parent */
    close(stdin_pipe[0]);
    close(stdout_pipe[1]);
    close(stderr_pipe[1]);

    /* feed stdin */
    if (stdin_data.size > 0) {
        OS_WriteAll(stdin_pipe[1], stdin_data);
    }
    close(stdin_pipe[1]);

    result.out  = drain_fd(arena, stdout_pipe[0]);
    result.err  = drain_fd(arena, stderr_pipe[0]);
    close(stdout_pipe[0]);
    close(stderr_pipe[0]);

    int status = 0;
    waitpid(pid, &status, 0);
    result.code = WIFEXITED(status) ? WEXITSTATUS(status) : -1;

    ScratchRelease(scratch);
    return result;
}

OS_ProcHandle OS_ProcSpawn(String8 path, String8 *argv, u32 argc) {
    OS_ProcHandle result = { -1, -1, -1 };
    ArenaTemp scratch = ScratchGet(null, 0);

    char **args = (char**)ArenaPushBytes(scratch.arena, sizeof(char*) * (argc + 2));
    u8 *path_z = (u8*)ArenaPushBytes(scratch.arena, path.size + 1);
    MemCopy(path_z, path.str, path.size);
    path_z[path.size] = '\0';
    args[0] = (char*)path_z;
    for (u32 i = 0; i < argc; i++) {
        u8 *s = (u8*)ArenaPushBytes(scratch.arena, argv[i].size + 1);
        MemCopy(s, argv[i].str, argv[i].size);
        s[argv[i].size] = '\0';
        args[i+1] = (char*)s;
    }
    args[argc+1] = null;

    int stdin_pipe[2], stdout_pipe[2];
    if (pipe(stdin_pipe) < 0 || pipe(stdout_pipe) < 0) {
        ScratchRelease(scratch);
        return result;
    }

    pid_t pid = fork();
    if (pid == 0) {
        dup2(stdin_pipe[0],  STDIN_FILENO);
        dup2(stdout_pipe[1], STDOUT_FILENO);
        int devnull = open("/dev/null", O_WRONLY);
        if (devnull >= 0) { dup2(devnull, STDERR_FILENO); close(devnull); }
        close(stdin_pipe[1]);
        close(stdout_pipe[0]);
        execvp((char*)path_z, args);
        _exit(127);
    }

    close(stdin_pipe[0]);
    close(stdout_pipe[1]);
    ScratchRelease(scratch);

    if (pid < 0) {
        close(stdin_pipe[1]);
        close(stdout_pipe[0]);
        return result;
    }

    result.pid      = (i32)pid;
    result.stdin_fd  = stdin_pipe[1];
    result.stdout_fd = stdout_pipe[0];
    return result;
}

void OS_ProcKill(OS_ProcHandle h) {
    if (h.stdin_fd  >= 0) close(h.stdin_fd);
    if (h.stdout_fd >= 0) close(h.stdout_fd);
    if (h.pid > 0) {
        kill(h.pid, SIGTERM);
        waitpid((pid_t)h.pid, null, WNOHANG);
    }
}

void OS_Exit(i32 code) {
    _exit(code);
}

void OS_MkDir(String8 path) {
    ArenaTemp scratch = ScratchGet(null, 0);
    u8 *path_z = (u8*)ArenaPushBytes(scratch.arena, path.size + 1);
    MemCopy(path_z, path.str, path.size);
    path_z[path.size] = '\0';
    mkdir((char*)path_z, 0755); /* ignore EEXIST */
    ScratchRelease(scratch);
}

i32 OS_GetPid(void) {
    return (i32)getpid();
}

OS_PathList OS_DirList(Arena *arena, String8 dir) {
    OS_PathList result = {0};
    u32 cap = 32;
    String8 *paths = PushArray(arena, String8, cap);
    u32 count = 0;

    ArenaTemp scratch = ScratchGet(&arena, 1);
    u8 *dir_z = (u8*)ArenaPushBytes(scratch.arena, dir.size + 1);
    MemCopy(dir_z, dir.str, dir.size);
    dir_z[dir.size] = '\0';
    DIR *d = opendir((char*)dir_z);
    ScratchRelease(scratch);
    if (!d) return result;

    struct dirent *ent;
    while ((ent = readdir(d)) != null) {
        if (ent->d_name[0] == '.') continue;
        String8 name = Str8C(ent->d_name);
        String8 path = Str8Cat3(arena, dir, Str8Lit("/"), name);
        if (count >= cap) {
            u32 nc = cap * 2;
            String8 *np = PushArray(arena, String8, nc);
            MemCopy(np, paths, sizeof(String8) * count);
            paths = np; cap = nc;
        }
        paths[count++] = path;
    }
    closedir(d);
    result.paths = paths;
    result.count = count;
    return result;
}

static void dir_walk_rec(Arena *arena, String8 dir, OS_WalkFn fn, void *ctx) {
    ArenaTemp scratch = ScratchGet(&arena, 1);
    u8 *dir_z = (u8*)ArenaPushBytes(scratch.arena, dir.size + 1);
    MemCopy(dir_z, dir.str, dir.size);
    dir_z[dir.size] = '\0';
    DIR *d = opendir((char*)dir_z);
    ScratchRelease(scratch);
    if (!d) return;

    struct dirent *ent;
    while ((ent = readdir(d)) != null) {
        if (ent->d_name[0] == '.') continue;
        String8 name = Str8C(ent->d_name);
        String8 path = Str8Cat3(arena, dir, Str8Lit("/"), name);

        ArenaTemp tmp = ScratchGet(&arena, 1);
        u8 *path_z = (u8*)ArenaPushBytes(tmp.arena, path.size + 1);
        MemCopy(path_z, path.str, path.size);
        path_z[path.size] = '\0';
        struct stat st;
        b32 is_dir = b_false, is_reg = b_false;
        if (stat((char*)path_z, &st) == 0) {
            is_dir = S_ISDIR(st.st_mode) ? b_true : b_false;
            is_reg = S_ISREG(st.st_mode) ? b_true : b_false;
        }
        ScratchRelease(tmp);

        if (is_dir)      dir_walk_rec(arena, path, fn, ctx);
        else if (is_reg) fn(path, ctx);
    }
    closedir(d);
}

void OS_DirWalk(Arena *arena, String8 dir, OS_WalkFn fn, void *ctx) {
    dir_walk_rec(arena, dir, fn, ctx);
}
