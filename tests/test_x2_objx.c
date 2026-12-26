/*
 * Episode II: the objx natives (main/uwamono_objx.c) with the key of a map record that does not exist. The success
 * script of the colour block puzzle in the Omega System (place 5110) clears a flag of every block, also of the
 * destroyed ones, whose keys no record has any more. Such a call has no effect.
 */
#include "common.h"

#include "main/ytachi_test.h"
#include "ov01/sb_vm.h"
#include "ztest.h"

#include <string.h>

#undef printf

/* The memory before the table may only be looked at without the address checker. */
#if defined(__SANITIZE_ADDRESS__)
#define TEST_ASAN 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
#define TEST_ASAN 1
#endif
#endif
#ifndef TEST_ASAN
#define TEST_ASAN 0
#endif

int x2_objxDisableFlags(SbThread *thread);
int x2_objxEnableFlags(SbThread *thread);
int x2_objxSetPair(SbThread *thread);
int x2_objxSetParent(SbThread *thread);
int x2_uwamonoSetTarget(int index, int target, short flag);
int x2_setStepMove(SbThread *thread);

#define KEY_PRESENT 101
#define KEY_MISSING 102
#define FLAG_TARGET 0x20000
#define FLAG_OTHER 0x40000

/* Calls a native with the given arguments, as the script machine lays them out: two words for each argument (the
 * value and its tag, not 0 for an argument that is given), the argument count and the top. */
static int call(int (*native)(SbThread *), int count, const int *arguments) {
    static int stack[SB_STACK_WORDS];
    SbThread thread;
    int i;

    memset(&thread, 0, sizeof(thread));
    memset(stack, 0, sizeof(stack));
    for (i = 0; i < count; i++) {
        stack[i * 2] = arguments[i];
        stack[i * 2 + 1] = 1;
    }
    stack[count * 2] = count;
    thread.stack = stack;
    thread.sp = count * 2 + 1;
    return native(&thread);
}

int main(void) {
    const int clear_present[] = {KEY_PRESENT, FLAG_TARGET};
    const int clear_missing[] = {KEY_MISSING, FLAG_TARGET};
    const int set_missing[] = {KEY_MISSING, FLAG_OTHER};
    const int pair_missing[] = {KEY_PRESENT, KEY_MISSING};
    const int steps_missing[] = {KEY_MISSING, 10, 100};
    const int set_kind[] = {KEY_MISSING, FLAG_TARGET, MAP_KIND_MODEL};
    const int clear_kind[] = {KEY_MISSING, FLAG_TARGET, MAP_KIND_MODEL};
    const int attach_missing[] = {KEY_PRESENT, KEY_MISSING, 1};
    static UwamonoRecord kept;
    UwamonoRecord *record = &x2_uwamonoRecords[3];

    record->kind = MAP_KIND_MODEL;
    record->id = KEY_PRESENT;
    record->flags = FLAG_TARGET | FLAG_OTHER;
    record->state = 1;

    /* A record that exists loses the flag and its selection. */
    ZTEST_CHECK_EQ(call(x2_objxDisableFlags, 2, clear_present), 1);
    ZTEST_CHECK_EQ(record->flags, FLAG_OTHER);
    ZTEST_CHECK_EQ(record->state, 0);

    /* The table and, where the build allows a look, the memory before it stay as they are. */
    kept = *record;
    {
#if !TEST_ASAN
        volatile unsigned int *before =
            (volatile unsigned int *)((uintptr_t)&x2_uwamonoRecords[0].flags - sizeof(UwamonoRecord));
        unsigned int saved = *before;

        *before = FLAG_TARGET;
#endif
        ZTEST_CHECK_EQ(call(x2_objxDisableFlags, 2, clear_missing), 1);
        ZTEST_CHECK_EQ(call(x2_objxEnableFlags, 2, set_missing), 1);
        ZTEST_CHECK_EQ(call(x2_setStepMove, 3, steps_missing), 1);
#if !TEST_ASAN
        ZTEST_CHECK_EQ(*before, FLAG_TARGET);
        *before = saved;
#endif
    }
    ZTEST_CHECK(memcmp(&kept, record, sizeof(kept)) == 0);

    /* A pair with a record that does not exist leaves the other one without a partner. */
    record->partnerLink = 5;
    ZTEST_CHECK_EQ(call(x2_objxSetPair, 2, pair_missing), 1);
    ZTEST_CHECK_EQ(record->partnerLink, -1);

    /* With a kind as the third argument the key does not matter: the call goes over every record of the kind. */
    record->flags = 0;
    ZTEST_CHECK_EQ(call(x2_objxEnableFlags, 3, set_kind), 1);
    ZTEST_CHECK_EQ(record->flags, FLAG_TARGET);
    record->state = 1;
    ZTEST_CHECK_EQ(call(x2_objxDisableFlags, 3, clear_kind), 1);
    ZTEST_CHECK_EQ(record->flags, 0);
    ZTEST_CHECK_EQ(record->state, 0);

    /* An owner that does not exist takes no effect over. */
    kept = *record;
    ZTEST_CHECK_EQ(call(x2_objxSetParent, 3, attach_missing), 1);
    ZTEST_CHECK(memcmp(&kept, record, sizeof(kept)) == 0);

    /* A record let go by its target takes its place from its matrix, whatever lies before the table. */
    {
#if !TEST_ASAN
        volatile int *kind_before = (volatile int *)((uintptr_t)&x2_uwamonoRecords[0].kind - sizeof(UwamonoRecord));
        int saved_kind = *kind_before;

        *kind_before = MAP_KIND_ACTOR;
#endif
        record->parent = 5;
        record->matrix[0][0] = record->matrix[1][1] = record->matrix[2][2] = 1.0f;
        record->matrix[3][0] = 7.0f;
        ZTEST_CHECK_EQ(x2_uwamonoSetTarget(3, -1, 1), 1);
#if !TEST_ASAN
        *kind_before = saved_kind;
#endif
        ZTEST_CHECK_EQ(record->parent, -1);
        ZTEST_CHECK_EQ(record->attached, 1);
        ZTEST_CHECK(record->positionCoords[0] == 7.0f);
    }

    ZTEST_END();
}
