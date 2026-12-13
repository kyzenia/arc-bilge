// bilge_jni.c
// Connects the Android app (BilgeNative.kt) to Bilge's engine (bilge_core.h
// at the root of the repo).

#include <jni.h>
#include <pthread.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "bilge_core.h"

// One run at a time: each one takes about 270 MB.
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static BilgeResult initResult = BILGE_NO_MEMORY;

JNIEXPORT jint JNI_OnLoad(JavaVM *vm, void *reserved) {
    (void)vm;
    (void)reserved;
    initResult = bilge_init();      // before any other thread can call in
    return JNI_VERSION_1_6;
}

// Copies a Java byte array into memory that can be wiped afterwards, with a
// NUL after it so the seed and key can be read as C strings.
static char *copyIn(JNIEnv *env, jbyteArray a, size_t *len) {
    *len = (size_t)(*env)->GetArrayLength(env, a);
    char *p = malloc(*len + 1);
    if (p) {
        (*env)->GetByteArrayRegion(env, a, 0, (jsize)*len, (jbyte *)p);
        p[*len] = '\0';
    }
    return p;
}

static void freeWiped(char *p, size_t len) {
    if (!p) return;
    bilge_wipe(p, len + 1);
    free(p);
}

// info gets {code, bad character, line, column, offset}; the codes are
// BilgeResult's. Returns the result text (UTF-8) when info[0] is BILGE_OK,
// otherwise null.
JNIEXPORT jbyteArray JNICALL
Java_io_github_kyzenia_bilge_BilgeNative_crypt(JNIEnv *env, jobject self, jbyteArray text,
                                               jbyteArray seed, jbyteArray key,
                                               jboolean decrypt, jlongArray info) {
    (void)self;
    size_t textLen, seedLen, keyLen;
    char *t = copyIn(env, text, &textLen);
    char *s = copyIn(env, seed, &seedLen);
    char *k = copyIn(env, key, &keyLen);
    char *out = NULL;
    size_t outLen = 0;
    BilgeError err = {0};
    BilgeResult r = initResult;
    jbyteArray result = NULL;

    if (r != BILGE_OK) {
        // bilge_init() failed when the library was loaded
    } else if (!t || !s || !k) {
        r = BILGE_NO_MEMORY;
    } else if (strlen(s) != seedLen || strlen(k) != keyLen) {
        r = (strlen(s) != seedLen) ? BILGE_BAD_SEED : BILGE_BAD_KEY;   // a NUL inside
    } else {
        pthread_mutex_lock(&lock);
        r = bilge_crypt(t, textLen, s, k, decrypt ? 1 : 0, &out, &outLen, &err);
        pthread_mutex_unlock(&lock);
    }

    if (r == BILGE_OK) {
        // A Java array holds at most about 2^31 bytes.
        if (outLen <= INT32_MAX - 64) result = (*env)->NewByteArray(env, (jsize)outLen);
        if (result) {
            if (outLen) (*env)->SetByteArrayRegion(env, result, 0, (jsize)outLen, (const jbyte *)out);
        } else {
            // NewByteArray() leaves an OutOfMemoryError pending, and no other
            // JNI call may be made while one is.
            if ((*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env);
            r = BILGE_NO_MEMORY;
        }
    }
    bilge_free(out);

    jlong values[5] = {(jlong)r, (jlong)err.badChar, (jlong)err.line, (jlong)err.column, (jlong)err.offset};
    (*env)->SetLongArrayRegion(env, info, 0, 5, values);
    bilge_wipe(&err, sizeof(err));

    freeWiped(t, textLen);
    freeWiped(s, seedLen);
    freeWiped(k, keyLen);
    return result;
}
