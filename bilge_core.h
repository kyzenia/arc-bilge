// bilge_core.h
// https://github.com/kyzenia
//
// The Bilge v3 engine: everything except the window. It works on text in
// memory, never touches files, never prints and never exits, so any user
// interface (the desktop window, the Android app, the tests) can use it.

#ifndef BILGE_CORE_H
#define BILGE_CORE_H

#include <stddef.h>
#include <stdint.h>

#define BILGE_VERSION "3.0.2"   // app version only; the text format stays v3 (see BILGE_KDF_SALT)
#define BILGE_MAX_SEED_DIGITS 4000
#define BILGE_MAX_KEY_PARTS 256
#define BILGE_MAX_PART_DIGITS 18

typedef enum {
    BILGE_OK = 0,
    BILGE_BAD_SEED,      // not a whole number: optional + or -, then 1 to 4000 digits
    BILGE_BAD_KEY,       // not 1 to 256 numbers of 1 to 18 digits, separated by single dots
    BILGE_BAD_UTF8,      // the text isn't valid UTF-8 (err->line says where)
    BILGE_BAD_CHAR,      // encrypting: a character Bilge doesn't support
    BILGE_NOT_PACKED,    // decrypting: a character Bilge never writes in encrypted text
    BILGE_DAMAGED,       // decrypting: a marker without a valid character after it
    BILGE_NO_MEMORY,     // out of memory (Argon2id alone needs 256 MB)
    BILGE_KDF_FAILED,    // Argon2id failed
    BILGE_BROKEN_LISTS   // the built-in character lists were edited and don't match
} BilgeResult;

// Where a problem in the text is. Lines and columns count characters, from 1.
typedef struct {
    uint32_t badChar;                  // BAD_CHAR and NOT_PACKED: the character
    unsigned long long line, column;   // BAD_UTF8 (line only), BAD_CHAR, NOT_PACKED, DAMAGED
    size_t offset;                     // BAD_CHAR, NOT_PACKED, DAMAGED: characters before it
} BilgeError;

// Builds the character tables. Call it once at startup, before any other
// thread uses the engine. Calling it again does nothing.
BilgeResult bilge_init(void);

// Check a seed or key with the same rules bilge_crypt() uses, so a user
// interface can point at a typo before the slow part. Spaces, tabs and
// newlines around them are ignored.
BilgeResult bilge_check_seed(const char *seed);
BilgeResult bilge_check_key(const char *key);

// Encrypts (decrypt = 0) or decrypts (decrypt = 1) len bytes of UTF-8 text.
//   Encrypting: a BOM at the start is skipped, and "\r\n" and "\r" are read
//   as "\n". The result is one line of paste-safe characters.
//   Decrypting: spaces and newlines around the text are ignored; anything
//   else the packer never writes is an error. Newlines come out as "\n".
// On success *out is a new NUL-terminated string of *outLen bytes; give it
// back with bilge_free(). Nothing is returned on errors. None of the errors
// depend on whether the seed or key is right: a wrong one gives garbage.
// Takes about half a second and 256 MB for Argon2id, plus about 12 MB.
// Safe to run on a worker thread once bilge_init() has run.
BilgeResult bilge_crypt(const char *text, size_t len, const char *seed, const char *key,
                        int decrypt, char **out, size_t *outLen, BilgeError *err);

// Wipes and frees a result of bilge_crypt(). NULL is fine.
void bilge_free(char *text);

// Overwrites memory in a way the compiler can't optimize away.
void bilge_wipe(void *p, size_t n);

#endif
