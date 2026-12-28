// zstd's decoder (third_party/zstd/zstddeclib.c) as Filo builds it -- for its
// size: CMakeLists.txt -- against what a full zstd packed: each "<name>.zst"
// given is unpacked through the calls src/appicons.cpp makes and compared with
// "<name>.raw" beside it. One line a file; the exit code counts the wrong ones.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct ZSTD_DCtx_s ZSTD_DCtx;
ZSTD_DCtx* ZSTD_createDCtx(void);
size_t     ZSTD_decompressDCtx(ZSTD_DCtx* ctx, void* dst, size_t dst_capacity, const void* src, size_t src_size);
unsigned   ZSTD_isError(size_t code);

static unsigned char* whole(const char* path, size_t* n)
{
    FILE* f = fopen(path, "rb");
    if (!f)
        return NULL;
    fseek(f, 0, SEEK_END);
    const long size = ftell(f);
    fseek(f, 0, SEEK_SET);
    unsigned char* p = (unsigned char*)malloc(size > 0 ? (size_t)size : 1);
    *n               = fread(p, 1, size > 0 ? (size_t)size : 0, f);
    fclose(f);
    return p;
}

int main(int argc, char** argv)
{
    int        wrong = 0;
    ZSTD_DCtx* ctx   = ZSTD_createDCtx();
    for (int i = 1; i < argc; ++i) {
        char raw_path[1024];
        snprintf(raw_path, sizeof raw_path, "%s", argv[i]);
        char* dot = strrchr(raw_path, '.');
        if (!dot || strcmp(dot, ".zst") != 0)
            continue;
        strcpy(dot, ".raw");
        size_t         np = 0, nr = 0;
        unsigned char* packed = whole(argv[i], &np);
        unsigned char* raw    = whole(raw_path, &nr);
        if (!packed || !raw) {
            printf("%s: not read\n", argv[i]);
            ++wrong;
            continue;
        }
        unsigned char* out = (unsigned char*)malloc(nr + 16);
        const size_t   n   = ZSTD_decompressDCtx(ctx, out, nr + 16, packed, np);
        const int      ok  = !ZSTD_isError(n) && n == nr && memcmp(out, raw, nr) == 0;
        printf("%s: %zu -> %zu bytes, %s\n", argv[i], np, nr, ok ? "the same" : "WRONG");
        wrong += !ok;
        free(out);
        free(packed);
        free(raw);
    }
    return wrong;
}
