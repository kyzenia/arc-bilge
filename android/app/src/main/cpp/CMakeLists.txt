# Builds Bilge's engine into the app as libbilge.so. The engine is the same
# bilge_core.c the desktop version uses, at the root of the repo, so the
# phone and the computer always give the same encrypted text.
cmake_minimum_required(VERSION 3.22.1)
project(bilge C)

set(BILGE_ROOT ${CMAKE_CURRENT_SOURCE_DIR}/../../../../..)
if(NOT EXISTS ${BILGE_ROOT}/bilge_core.c)
    message(FATAL_ERROR "Can't find bilge_core.c. The android folder must sit inside the Bilge repo.")
endif()

add_library(bilge SHARED
    bilge_jni.c
    ${BILGE_ROOT}/bilge_core.c
    ${BILGE_ROOT}/argon2/argon2.c
    ${BILGE_ROOT}/argon2/core.c
    ${BILGE_ROOT}/argon2/ref.c
    ${BILGE_ROOT}/argon2/thread.c
    ${BILGE_ROOT}/argon2/encoding.c
    ${BILGE_ROOT}/argon2/blake2/blake2b.c)

target_include_directories(bilge PRIVATE ${BILGE_ROOT} ${BILGE_ROOT}/argon2)
target_compile_definitions(bilge PRIVATE ARGON2_NO_THREADS)
target_compile_options(bilge PRIVATE -O2 -Wall -fvisibility=hidden)   # only the JNI functions are exported
