// tests/driver.c
// A small test-only program around the Bilge engine, so the tests can run
// without the window:
//   driver e SEED KEY IN OUT    encrypt file IN into file OUT
//   driver d SEED KEY IN OUT    decrypt file IN into file OUT
//   driver seed SEED            check a seed
//   driver key KEY              check a key
// Prints "ok", or one error line such as "BAD_CHAR line=2 column=5 char=U+0001",
// and exits with 0 or 2. OUT is only written on success.

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bilge_core.h"

static const char *NAMES[] = {
    "OK", "BAD_SEED", "BAD_KEY", "BAD_UTF8", "BAD_CHAR", "NOT_PACKED",
    "DAMAGED", "NO_MEMORY", "KDF_FAILED", "BROKEN_LISTS"
};

static int report(BilgeResult r, const BilgeError *e) {
    if (r == BILGE_OK) {
        printf("ok\n");
        return 0;
    }
    printf("%s", NAMES[r]);
    if (e) {
        if (r == BILGE_BAD_UTF8) printf(" line=%llu", e->line);
        if (r == BILGE_BAD_CHAR || r == BILGE_NOT_PACKED || r == BILGE_DAMAGED)
            printf(" line=%llu column=%llu", e->line, e->column);
        if (r == BILGE_BAD_CHAR || r == BILGE_NOT_PACKED) printf(" char=U+%04X", (unsigned)e->badChar);
    }
    printf("\n");
    return 2;
}

static char *readAll(const char *name, size_t *len) {
    FILE *f = fopen(name, "rb");
    if (!f) return NULL;
    size_t cap = 4096, n = 0;
    char *data = malloc(cap);
    while (data) {
        if (n == cap) {
            char *bigger = realloc(data, cap *= 2);
            if (!bigger) { free(data); data = NULL; break; }
            data = bigger;
        }
        size_t got = fread(data + n, 1, cap - n, f);
        if (got == 0) break;
        n += got;
    }
    fclose(f);
    *len = n;
    return data;
}

int main(int argc, char **argv) {
    BilgeResult r = bilge_init();
    if (r != BILGE_OK) return report(r, NULL);

    if (argc == 3 && strcmp(argv[1], "seed") == 0) return report(bilge_check_seed(argv[2]), NULL);
    if (argc == 3 && strcmp(argv[1], "key") == 0) return report(bilge_check_key(argv[2]), NULL);
    if (argc != 6 || (strcmp(argv[1], "e") != 0 && strcmp(argv[1], "d") != 0)) {
        fprintf(stderr, "usage: driver e|d SEED KEY IN OUT | driver seed SEED | driver key KEY\n");
        return 1;
    }

    size_t len;
    char *text = readAll(argv[4], &len);
    if (!text) {
        fprintf(stderr, "can't read %s\n", argv[4]);
        return 1;
    }
    char *out;
    size_t outLen;
    BilgeError err;
    r = bilge_crypt(text, len, argv[2], argv[3], argv[1][0] == 'd', &out, &outLen, &err);
    free(text);
    if (r != BILGE_OK) return report(r, &err);

    FILE *f = fopen(argv[5], "wb");
    if (!f || fwrite(out, 1, outLen, f) != outLen || fclose(f) != 0) {
        fprintf(stderr, "can't write %s\n", argv[5]);
        return 1;
    }
    bilge_free(out);
    return report(BILGE_OK, NULL);
}
