/* The core of the script machine against the converted pack: volume access, the class
 * database, constant strings, the script heap, the interpreter with stand-in natives and the
 * guards on references.
 *
 * The machine is started the way the game starts it (SCRIPT_init of main/script.c, which
 * is not part of this test): the two library volumes are read through the game's file layer,
 * registered in the class database, the machine is initialised, the fixed thread is made, two
 * heap marks are pushed and the library classes that natives need are loaded. Scene volumes
 * are then loaded above the top mark and dropped with it.
 *
 * What is compared:
 *   - the classes, methods, bytecode and constant strings of each loaded volume against the
 *     digest that the offline reader prints (tools/zscript, "info"), a second and
 *     independent reader of the same files. The expected digests below were taken from it.
 *     With the environment variable X1_ZSCRIPT set to the tool's path the test also runs the
 *     tool and compares against its output, for every volume it loads.
 *   - results of methods that run in the interpreter
 *   - the native calls of the opening script, in order, with their arguments
 *   - the text that the question of the U-TIC Card leaves in its window's queue, with and without
 *     game.x1.fix.utic_card_question
 *   - that bad references stop the script thread with a report and nothing else
 *   - that the heap is back at its mark after a volume is dropped
 * Exit code 77 means that the pack is not there and the test was skipped. */
#include "find_native_method.h"
#include "main/data_buffer.h"
#include "main/find_native_method.h"
#include "main/get_method_signature_class.h"
#include "main/init_class_db.h"
#include "main/init_vm.h"
#include "main/jni.h"
#include "main/msg_init.h"
#include "main/pdb.h"
#include "main/string_utf_get_hash.h"
#include "main/twsys_init.h"
#include "main/xgl_cd.h"
#include "main/xgl_thread.h"
#include "main/xheap.h"
#include "x1_files.h"
#include "x1_options.h"
#include "x1_script_mem.h"
#include "zohar/zcfg.h"
#include "zohar/zfs.h"
#include "zohar/zlog.h"
#include "zohar/zmem.h"
#include "zohar/zrt.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "x1_test_data.h"

#undef printf

#define PACK_PATH X1_TEST_MAIN_PACK
#define SYSTEM_PATH "data\\system.evt"
#define BASE_PATH "data\\base.evt"
#define OPENING_PATH "data\\scene\\SCE010OP.evt"
#define SECOND_PATH "data\\scene\\SCE01001.evt"
/* The one volume of the disc with a static initialiser. */
#define CLINIT_PATH "data\\scene\\SCE02001A.evt"
#define SECTOR 2048
#define SCRIPT_HEAP_SIZE 0x40000 /* the size SCRIPT_init gives the heap */
#define TRACE_MAX 256
#define TRACE_SHOWN 30

/* Digests of tools/zscript "info" for the volumes that the test always loads. */
#define SYSTEM_CLASSES 0xb5006505u
#define SYSTEM_STRINGS 0x66ef86dbu
#define BASE_CLASSES 0x750d345bu
#define BASE_STRINGS 0x811c9dc5u
#define OPENING_CLASSES 0xaec59adcu
#define OPENING_STRINGS 0xd96e974cu

void x1_virtualMachine(SceneVm *vm, JavaMethod *method, VMSlot *arguments, VMSlot *result);
extern JavaClass *x1_classByte;

/* ---- Checks ---- */
static int failures;
static int checks;

#define CHECK(condition)                                                                                               \
    do {                                                                                                               \
        checks++;                                                                                                      \
        if (!(condition)) {                                                                                            \
            failures++;                                                                                                \
            printf("FAILED line %d: %s\n", __LINE__, #condition);                                                      \
        }                                                                                                              \
    } while (0)

#define CHECK_INT(actual, expected)                                                                                    \
    do {                                                                                                               \
        long long actual_value = (actual);                                                                             \
        long long expected_value = (expected);                                                                         \
        checks++;                                                                                                      \
        if (actual_value != expected_value) {                                                                          \
            failures++;                                                                                                \
            printf("FAILED line %d: %s is %lld, expected %lld\n", __LINE__, #actual, actual_value, expected_value);    \
        }                                                                                                              \
    } while (0)

/* ---- Stand-ins for game symbols of files that this test does not link ---- */
unsigned char x1_PadData[0x68];

void x1_xglRenderEntry(void *argument) {
    (void)argument;
    for (;;)
        x1_xglSleep();
}

void x1_xglStudioEntry(void *argument) {
    (void)argument;
    for (;;)
        x1_xglSleep();
}

/* The thread functions of main/jni.c. The thread record, its frames and its slots are one
 * heap block, as in the game. The original block is six slots short, because the slots start
 * six slots behind the frames. The stand-in allocates those six slots too.
 *
 * The stand-ins are weak: when the build links main/jni.c, its functions take their place. */
static int thread_exceptions;

__attribute__((weak)) JThread *x1_JNI_createThread(int kind, int frame_count, int slot_count) {
    JThread *thread =
        x1_xmalloc(sizeof(JThread) + frame_count * sizeof(VMFrame) + (slot_count + 6) * sizeof(VMSlot), 8);
    VMFrame *frames = (VMFrame *)(thread + 1);

    thread->flags = 0;
    thread->frame_limit = frame_count;
    thread->stack_limit = slot_count;
    thread->kind = kind;
    thread->frame_depth = 0;
    thread->frames = frames;
    thread->stack_offset = 0;
    thread->stack = (VMSlot *)(frames + frame_count) + 6;
    if (x1_jthreadTop == 0) {
        x1_jthreadTop = thread;
        x1_jthreadCurrent = thread;
        thread->previous = 0;
        return thread;
    }
    x1_jthreadCurrent->next = thread;
    thread->previous = x1_jthreadCurrent;
    thread->next = 0;
    x1_jthreadCurrent = thread;
    return thread;
}

__attribute__((weak)) void x1_JNI_callMethod(SceneVm *vm, JavaMethod *method, VMSlot *arguments, VMSlot *result) {
    JThread *thread = vm;

    if (thread->flags & JTHREAD_FLAG_STALE_CALL) {
        thread->frame_depth = 0;
        thread->stack_offset = 0;
        thread->flags &= ~(JTHREAD_FLAG_STALE_CALL | JTHREAD_FLAG_WOKEN | JTHREAD_FLAG_WAITING);
    }
    if (thread->flags & JTHREAD_FLAGS_BUSY)
        return;
    x1_virtualMachine(vm, method, arguments, result);
}

__attribute__((weak)) void x1_JNI_threadException(void) {
    thread_exceptions++;
}

__attribute__((weak)) void x1_JNI_initThread(SceneVm *vm) {
    JThread *thread = vm;

    thread->resume_frames = 0;
    thread->flags = 0;
    thread->frame_depth = 0;
    thread->stack_offset = 0;
}

/* ---- Reports of the base ---- */
static int reports[3];
static char last_report[256];

static bool on_assert(void *user, int kind, const char *file, int line, const char *text) {
    (void)user;
    (void)file;
    (void)line;
    if (kind >= 0 && kind < 3)
        reports[kind]++;
    snprintf(last_report, sizeof(last_report), "%s", text);
    return true;
}

/* ---- Digest, as tools/zscript computes it ---- */
typedef struct Digest {
    unsigned int value;
} Digest;

static void digest_add(Digest *digest, const void *bytes, size_t count) {
    const unsigned char *p = bytes;

    for (size_t i = 0; i < count; i++) {
        digest->value ^= p[i];
        digest->value *= 16777619u;
    }
}

static void digest_text(Digest *digest, const char *text) {
    digest_add(digest, text, strlen(text));
}

/* ---- Volumes ---- */
static ZfsSystem *files;

typedef struct TestVolume {
    const char *path;
    unsigned char *image;    /* in the game range */
    unsigned char *pristine; /* a copy outside the range, to prove that the image is not written */
    int size;
    int reference; /* the zref of the image, as the class database holds it */
} TestVolume;

static int load_volume(TestVolume *volume, const char *path) {
    int size = x1_xglCdGetFileSize(path);
    int rounded = (size + SECTOR - 1) & -SECTOR;

    memset(volume, 0, sizeof(*volume));
    volume->path = path;
    if (size <= 0)
        return 0;
    volume->image = x1_script_image_alloc((size_t)rounded, path);
    if (!volume->image)
        return 0;
    /* The game reads its volumes with the synchronous whole-file read, which fills whole sectors. */
    if (x1_xglCdReadFile(path, volume->image, 0, CD_NOTIFY_NONE) != rounded)
        return 0;
    volume->size = size;
    volume->pristine = malloc((size_t)size);
    memcpy(volume->pristine, volume->image, (size_t)size);
    volume->reference = (int)zref_from_ptr(volume->image);
    return 1;
}

static void free_volume(TestVolume *volume) {
    x1_script_image_free(volume->image);
    free(volume->pristine);
    memset(volume, 0, sizeof(*volume));
}

/* The text of a java.lang.String instance, through the guards. Null when a reference is bad. */
static const char *string_text(zref string, int *length) {
    void *pointer;
    VMStringObject *object;
    VMStringValue *value;

    if (x1_script_ref_check(string, sizeof(VMStringObject), &pointer) != X1_SCRIPT_REF_OK)
        return 0;
    object = pointer;
    if (x1_script_ref_check(object->value, sizeof(VMStringValue), &pointer) != X1_SCRIPT_REF_OK)
        return 0;
    value = pointer;
    if (value->length < 0 || x1_script_ref_check(value->bytes, (size_t)value->length + 1, &pointer) != X1_SCRIPT_REF_OK)
        return 0;
    *length = value->length;
    return pointer;
}

static JavaClass *load_class(const char *name) {
    /* The name is copied, because the interned entry outlives the caller's buffer. */
    return x1_loadClass(x1_loadConstString2(name, -1), 0);
}

static JavaMethod *find_method(JavaClass *clazz, const char *name, const char *descriptor) {
    return x1_findMethod(clazz, x1_loadConstString2(name, -1), x1_loadConstString2(descriptor, -1));
}

/* Loads every class of a volume through the machine and computes the digests of what the
 * class database then holds. Returns the number of classes. */
static int volume_digest(const TestVolume *volume, unsigned int *class_digest, unsigned int *string_digest,
                         int *method_count, int *string_count) {
    Digest classes = {2166136261u};
    Digest strings = {2166136261u};
    void *groups;
    const PDBGroup *group;
    int group_count;
    int class_count = 0;
    char line[512];

    *method_count = 0;
    *string_count = 0;
    x1_PDB_getEntry(volume->reference, &groups, &group_count);
    group = groups;
    for (int g = 0; g < group_count; g++) {
        const char *group_name = x1_PDB_groupName(volume->reference, group);

        for (int e = 0; e < group->entry_count; e++) {
            const PDBEntryRecord *entry = &group->entries[e];
            const char *entry_name = x1_PDB_entryName(volume->reference, entry);
            const unsigned char *data = x1_PDB_entryData(volume->reference, entry);
            char name[256];
            JavaClass *clazz;
            int length;

            CHECK(group_name != 0 && entry_name != 0 && data != 0);
            if (!group_name || !entry_name || !data)
                continue;
            /* A class file with an empty constant pool is a stub that names no class. */
            if (entry->data_length < 10 || (data[8] == 0 && data[9] == 0))
                continue;
            if (strcmp(group_name, ".") == 0)
                snprintf(name, sizeof(name), "%s", entry_name);
            else
                snprintf(name, sizeof(name), "%s/%s", group_name, entry_name);
            length = (int)strlen(name);
            if (length > 6 && strcmp(name + length - 6, ".class") == 0)
                name[length - 6] = 0;
            clazz = load_class(name);
            CHECK(clazz != 0);
            if (!clazz)
                continue;
            class_count++;
            CHECK_INT(clazz->state, CLASS_STATE_INITIALIZED);
            CHECK(strcmp(clazz->name->bytes, name) == 0);
            CHECK(x1_script_in_range(clazz));

            snprintf(line, sizeof(line), "C %s %s %d %d %d\n", clazz->name->bytes,
                     clazz->superClass ? clazz->superClass->name->bytes : "-", clazz->staticFieldCount,
                     clazz->fieldCount - clazz->staticFieldCount, clazz->methodCount);
            digest_text(&classes, line);
            for (int m = 0; m < clazz->methodCount; m++) {
                JavaMethod *method = &clazz->methods[m];
                Digest code = {2166136261u};
                int native = (method->accessFlags & JVM_ACC_NATIVE) != 0;

                (*method_count)++;
                if (!native && method->code)
                    digest_add(&code, method->code, method->codeLength);
                snprintf(line, sizeof(line), "M %s %s %04x %u %u %u %08x\n", method->name->bytes,
                         method->descriptor->bytes, method->accessFlags & ~VM_ACC_CONSTRUCTOR, method->codeLength,
                         method->maxStack, method->maxLocals, (!native && method->code) ? code.value : 0u);
                digest_text(&classes, line);
                /* The bytecode stays in the volume's image and is not copied. */
                if (!native && method->code)
                    CHECK(method->code >= volume->image && method->code < volume->image + volume->size);
            }
            for (int c = 1; c < clazz->constantCount; c++) {
                const char *text;
                int text_length = 0;

                if (clazz->constants[0].tags[c] != VM_CONSTANT_RESOLVED_STRING)
                    continue;
                (*string_count)++;
                text = string_text(zref_from_ptr(clazz->constants[c].object), &text_length);
                CHECK(text != 0);
                if (!text)
                    continue;
                snprintf(line, sizeof(line), "S %d ", c);
                digest_text(&strings, line);
                digest_add(&strings, text, (size_t)text_length);
                digest_text(&strings, "\n");
            }
        }
        group = x1_PDB_nextGroup(group);
    }
    *class_digest = classes.value;
    *string_digest = strings.value;
    return class_count;
}

/* Runs the offline reader on a volume when X1_ZSCRIPT names it. Returns 1 with its digests. */
static int tool_digest(const char *path, unsigned int *classes, unsigned int *strings) {
    const char *tool = getenv("X1_ZSCRIPT");
    char command[1024];
    char line[1024];
    FILE *pipe;
    int found = 0;

    if (!tool || !*tool)
        return 0;
    snprintf(command, sizeof(command), "'%s' info '%s' '%s'", tool, PACK_PATH, path);
    pipe = popen(command, "r");
    if (!pipe)
        return 0;
    while (fgets(line, sizeof(line), pipe))
        if (sscanf(line, "digest: classes %x strings %x", classes, strings) == 2)
            found = 1;
    pclose(pipe);
    return found;
}

static int tool_compared;

static void check_volume(const TestVolume *volume, int have_expected, unsigned int expected_classes,
                         unsigned int expected_strings) {
    unsigned int classes, strings, tool_classes, tool_strings;
    int methods, string_count;
    int class_count = volume_digest(volume, &classes, &strings, &methods, &string_count);

    printf("%s: %d bytes, %d classes, %d methods, %d constant strings, digest classes %08x strings %08x\n",
           volume->path, volume->size, class_count, methods, string_count, classes, strings);
    if (have_expected) {
        CHECK_INT(classes, expected_classes);
        CHECK_INT(strings, expected_strings);
    }
    if (tool_digest(volume->path, &tool_classes, &tool_strings)) {
        tool_compared++;
        CHECK_INT(classes, tool_classes);
        CHECK_INT(strings, tool_strings);
    }
    /* The accessors add the base at each use: the file bytes are as they were read, and the
     * version field that the original set to 1 after relocating in place is still 0. */
    CHECK(memcmp(volume->image, volume->pristine, (size_t)volume->size) == 0);
    CHECK_INT(((const PDBHeader *)volume->image)->version, 0);
}

/* ---- Natives: a small table and the hook that records every call ---- */
typedef struct TraceEntry {
    char name[160];
    char text[96]; /* the first String argument */
    int arguments[6];
    int argument_count;
    int bound;
} TraceEntry;

static TraceEntry trace[TRACE_MAX];
static int trace_count;
static int trace_stop_after; /* stops the calling thread after this many calls, 0 for never */
static int setcfbg_calls;

static int native_hook(JThread *thread, JavaMethod *method, VMSlot *arguments, VMSlot *result, int bound) {
    (void)result;
    if (trace_count < TRACE_MAX) {
        TraceEntry *entry = &trace[trace_count];
        const char *descriptor = method->descriptor->bytes + 1;
        int slot = 0;

        memset(entry, 0, sizeof(*entry));
        x1_nativeMethodName(method, entry->name, sizeof(entry->name));
        entry->bound = bound;
        entry->argument_count = method->parameterSize + ((method->accessFlags & JVM_ACC_STATIC) ? 0 : 1);
        for (int i = 0; i < entry->argument_count && i < 6; i++)
            entry->arguments[i] = arguments ? arguments[i].i : 0;
        /* Find the first String argument and read its text. */
        if (!(method->accessFlags & JVM_ACC_STATIC))
            slot = 1;
        while (*descriptor && *descriptor != ')' && arguments && !entry->text[0]) {
            if (strncmp(descriptor, "Ljava/lang/String;", 18) == 0) {
                int length = 0;
                const char *text = string_text(x1_slotRef(&arguments[slot]), &length);

                if (text)
                    snprintf(entry->text, sizeof(entry->text), "%.*s", length, text);
            }
            while (*descriptor == '[')
                descriptor++;
            if (*descriptor == 'L')
                while (*descriptor && *descriptor != ';')
                    descriptor++;
            if (*descriptor)
                descriptor++;
            slot++;
        }
    }
    trace_count++;
    if (trace_stop_after && trace_count >= trace_stop_after) {
        /* The way a jump native stops its thread for good. */
        thread->flags |= JTHREAD_FLAG_DONE | JTHREAD_FLAG_WAITING;
    }
    return 0;
}

static void print_trace(int from, int limit) {
    for (int i = from; i < trace_count && i < TRACE_MAX && i < from + limit; i++) {
        const TraceEntry *entry = &trace[i];

        printf("  %2d %s(", i - from + 1, entry->name);
        for (int a = 0; a < entry->argument_count && a < 6; a++)
            printf("%s0x%x", a ? ", " : "", (unsigned int)entry->arguments[a]);
        printf(")%s%s%s%s\n", entry->text[0] ? " \"" : "", entry->text, entry->text[0] ? "\"" : "",
               entry->bound ? "" : " [no function]");
    }
}

/* System.arraycopy(Object, int, Object, int, int) for the test: both arrays through the guards. */
static void native_arraycopy(JThread *thread, VMSlot *arguments, VMSlot *result) {
    VMArrayHeader *source = x1_script_ref(x1_slotRef(&arguments[0]), sizeof(VMArrayHeader));
    VMArrayHeader *target = x1_script_ref(x1_slotRef(&arguments[2]), sizeof(VMArrayHeader));
    int source_at = arguments[1].i, target_at = arguments[3].i, count = arguments[4].i;
    JavaClass *clazz;
    unsigned char *from, *to;
    int size = 4;

    (void)thread;
    (void)result;
    if (!source || !target)
        return;
    clazz = x1_objectClass(target);
    if (clazz && clazz->elementClass && (clazz->elementClass->flags & VM_CLASS_FLAG_PRIMITIVE))
        size = clazz->elementClass->elementSize;
    if (count <= 0 || source_at < 0 || target_at < 0 || source_at + count > source->length ||
        target_at + count > target->length)
        return;
    from = x1_script_ref(source->data + (zref)(source_at * size), (size_t)(count * size));
    to = x1_script_ref(target->data + (zref)(target_at * size), (size_t)(count * size));
    if (from && to)
        memmove(to, from, (size_t)(count * size));
}

static void native_random(JThread *thread, VMSlot *arguments, VMSlot *result) {
    (void)thread;
    (void)arguments;
    result->i = 4242;
}

/* Math.cos(float) for the test. */
static void native_cos(JThread *thread, VMSlot *arguments, VMSlot *result) {
    (void)thread;
    result->f = cosf(arguments[0].f);
}

static void native_setcfbg(JThread *thread, VMSlot *arguments, VMSlot *result) {
    (void)thread;
    (void)arguments;
    (void)result;
    setcfbg_calls++;
}

/* Window.create(int): the window of the test, whose text queue the game's own print fills. */
static TComponent *test_window;

static void native_window_create(JThread *thread, VMSlot *arguments, VMSlot *result) {
    (void)thread;
    (void)arguments;
    x1_slotSetPtr(result, test_window);
}

void x1_Java_xeno_util_Window_print__aLjava_lang_String_I(JThread *thread, VMSlot *arguments, VMSlot *result);

static const VMNativeBinding test_natives[] = {
    {"Java_xeno_vm_System_arraycopy__Ljava_lang_Object_ILjava_lang_Object_II", (void (*)())native_arraycopy},
    {"Java_xeno_vm_Math_random__", (void (*)())native_random},
    {"Java_xeno_vm_Math_cos__F", (void (*)())native_cos},
    /* The one name of the game's table that is found through the second name form. */
    {"Java_xeno_Stage_setCFBG__II_F", (void (*)())native_setcfbg},
    {"Java_xeno_util_Window_create__I", (void (*)())native_window_create},
    {"Java_xeno_util_Window_print__aLjava_lang_String_I",
     (void (*)())x1_Java_xeno_util_Window_print__aLjava_lang_String_I},
    {0, 0},
};

/* ---- The machine ---- */
static JThread *default_vm;
static TestVolume system_volume, base_volume;

static JavaClass *class_system, *class_format, *class_menu, *class_window, *class_input, *class_layout;
static JavaClass *class_runtime, *class_toolkit, *class_tchparams, *class_spline, *class_vector4f, *class_camera;
static JavaClass *class_effect, *class_light, *class_chr, *class_enepc, *class_unit, *class_uwamono, *class_stage;
static JavaClass *class_scene, *class_playcontrol, *class_movie;

/* JNI_loadNativeClass of main/jni.c: the library classes that natives need, in its order. */
static void load_native_classes(void) {
    x1_loadStaticClass(&class_system, "xeno/vm/System");
    x1_loadStaticClass(&class_format, "xeno/util/Format");
    x1_loadStaticClass(&class_menu, "xeno/util/Menu");
    x1_loadStaticClass(&class_window, "xeno/util/Window");
    x1_loadStaticClass(&class_input, "xeno/util/Input");
    x1_loadStaticClass(&class_layout, "xeno/util/Layout");
    x1_loadStaticClass(&class_runtime, "xeno/util/Runtime");
    x1_loadStaticClass(&class_toolkit, "xeno/util/Toolkit");
    x1_loadStaticClass(&class_tchparams, "xeno/util/TCHParams");
    x1_loadStaticClass(&class_spline, "xeno/util/Spline");
    x1_loadStaticClass(&class_vector4f, "xeno/util/Vector4f");
    x1_loadStaticClass(&class_camera, "xeno/Camera");
    x1_loadStaticClass(&class_effect, "xeno/Effect");
    x1_loadStaticClass(&class_light, "xeno/Light");
    x1_loadStaticClass(&class_chr, "xeno/Chr");
    x1_loadStaticClass(&class_enepc, "xeno/Enepc");
    x1_loadStaticClass(&class_unit, "xeno/Unit");
    x1_loadStaticClass(&class_uwamono, "xeno/Uwamono");
    x1_loadStaticClass(&class_stage, "xeno/Stage");
    x1_loadStaticClass(&class_scene, "xeno/Scene");
    x1_loadStaticClass(&class_playcontrol, "xeno/PlayControl");
    x1_loadStaticClass(&class_movie, "xeno/Movie");
}

/* Calls a method on the fixed thread from the start, as C code of the game does. */
static unsigned int call(JavaMethod *method, VMSlot *arguments, VMSlot *result) {
    x1_JNI_initThread(default_vm);
    x1_JNI_callMethod(default_vm, method, arguments, result);
    return default_vm->flags;
}

static void start_machine(void) {
    CHECK(load_volume(&system_volume, SYSTEM_PATH));
    CHECK(load_volume(&base_volume, BASE_PATH));

    /* JNI_initSystem, JNI_loadClassDB for the two libraries, initVM. */
    x1_initClassDB();
    x1_xheap_init(0, 0, SCRIPT_HEAP_SIZE);
    x1_classDB[0] = system_volume.reference;
    x1_classDB[1] = base_volume.reference;
    x1_registerNativeTable(test_natives);
    x1_setNativeHook(native_hook);
    x1_initVM();
    CHECK(x1_classObject != 0 && x1_classString != 0 && x1_classInt != 0);
    CHECK(x1_initVMThread != 0 && x1_script_in_range(x1_initVMThread));
    printf("after initVM: %zu heap bytes\n", x1_xheap_used());

    /* The fixed thread defaultVM: 8 frames and 128 slots. Then the two marks. */
    default_vm = x1_JNI_createThread(JTHREAD_KIND_SYSTEM, 8, 128);
    x1_xheap_push();
    x1_xheap_push();
    load_native_classes();
    CHECK(class_system && class_format && class_menu && class_window && class_input && class_layout);
    CHECK(class_runtime && class_toolkit && class_tchparams && class_spline && class_vector4f && class_camera);
    CHECK(class_effect && class_light && class_chr && class_enepc && class_unit && class_uwamono && class_stage);
    CHECK(class_scene && class_playcontrol && class_movie);
    CHECK(class_enepc && class_enepc->superClass == class_chr);
    printf("after the library classes: %zu heap bytes\n", x1_xheap_used());
}

static void test_volumes(void) {
    const PDBEntryRecord *entry;
    unsigned char *data;

    check_volume(&system_volume, 1, SYSTEM_CLASSES, SYSTEM_STRINGS);
    check_volume(&base_volume, 1, BASE_CLASSES, BASE_STRINGS);

    /* Lookups by path, with the group as the directory. */
    entry = x1_PDB_findFile(system_volume.reference, "xeno/Chr.class");
    CHECK(entry != 0);
    data = entry ? x1_PDB_entryData(system_volume.reference, entry) : 0;
    CHECK(data && data[0] == 0xCA && data[1] == 0xFE && data[2] == 0xBA && data[3] == 0xBE);
    CHECK(x1_PDB_findFile(system_volume.reference, "xeno/NoSuchClass.class") == 0);
    CHECK(x1_PDB_findFile(system_volume.reference, "nowhere/Chr.class") == 0);
    /* A reference that is not a volume gives nothing and no crash. */
    CHECK(x1_PDB_findFile(0, "xeno/Chr.class") == 0);
    CHECK(x1_PDB_findFile((int)zref_from_ptr(system_volume.image + 16), "xeno/Chr.class") == 0);

    /* The layouts that scripts see keep their 32-bit sizes. */
    CHECK_INT(class_vector4f->instanceSize, 4 + 4 * 4);
    CHECK_INT(x1_classString->instanceSize, 8);
    printf("slot size %zu bytes, class record %zu bytes, method record %zu bytes\n", sizeof(VMSlot), sizeof(JavaClass),
           sizeof(JavaMethod));
}

static void test_interpreter(void) {
    JavaClass *math = load_class("xeno/vm/Math");
    JavaClass *buffer_class = load_class("java/lang/StringBuffer");
    JavaMethod *method;
    VMSlot arguments[8];
    VMSlot result;
    unsigned int flags;
    int before;

    trace_count = 0;
    CHECK(math != 0 && buffer_class != 0);
    if (!math || !buffer_class)
        return;

    /* A static method with float arithmetic: toDegrees(x) = x * 180 / PI. */
    method = find_method(math, "toDegrees", "(F)F");
    CHECK(method != 0);
    memset(arguments, 0, sizeof(arguments));
    arguments[0].f = 1.5707964f;
    result.i = 0;
    flags = call(method, arguments, &result);
    CHECK(flags & JTHREAD_FLAG_DONE);
    CHECK(!(flags & JTHREAD_FLAG_FAULTED));
    CHECK(result.f > 89.99f && result.f < 90.01f);
    CHECK_INT(default_vm->stack_offset, 0);
    printf("Math.toDegrees(pi / 2) = %g\n", (double)result.f);

    /* A static final field with a ConstantValue: Math.PI lies in the class's static block. */
    {
        SceneField *pi = (SceneField *)x1_lookupClassField(math, x1_loadConstString2("PI", -1), 1);

        CHECK(pi != 0);
        if (pi) {
            float value = *(float *)pi->location.address;

            CHECK(x1_script_in_range(pi->location.address));
            CHECK(value > 3.14158f && value < 3.1416f);
        }
    }

    /* A native that the table binds, called from the top and bound by index. */
    method = find_method(math, "random", "()I");
    CHECK(method != 0 && (method->accessFlags & JVM_ACC_NATIVE));
    before = trace_count;
    result.i = 0;
    call(method, 0, &result);
    CHECK_INT(result.i, 4242);
    CHECK_INT(trace_count, before + 1);
    CHECK(trace[before].bound);
    CHECK(method->code == 0); /* no function address in the method record */
    CHECK(VM_METHOD_NATIVE_SLOT(method) != 0 && VM_METHOD_NATIVE_SLOT(method) != VM_NATIVE_MISSING);

    /* The second name form: "[" as "_". */
    method = find_method(class_stage, "setCFBG", "(II[F)V");
    CHECK(method != 0);
    memset(arguments, 0, sizeof(arguments));
    call(method, arguments, &result);
    CHECK_INT(setcfbg_calls, 1);

    /* A native without a function: reported by name once, result zero, nothing else. */
    method = find_method(class_chr, "invalidate", "()V");
    CHECK(method != 0 && (method->accessFlags & JVM_ACC_NATIVE));
    before = trace_count;
    result.i = 77;
    memset(arguments, 0, sizeof(arguments));
    flags = call(method, arguments, &result);
    CHECK_INT(result.i, 0);
    CHECK(!trace[before].bound);
    CHECK_INT(VM_METHOD_NATIVE_SLOT(method), VM_NATIVE_MISSING);
    CHECK(!(flags & JTHREAD_FLAG_FAULTED));
    call(method, arguments, &result);
    CHECK_INT(trace_count, before + 2);

    /* Objects, constructors, arrays of references, nested calls and a bound native:
     * new StringBuffer(a).append(b).toString() with two strings of the String class's pool. */
    {
        JavaMethod *constructor = find_method(buffer_class, "<init>", "(Ljava/lang/String;)V");
        JavaMethod *append = find_method(buffer_class, "append", "(Ljava/lang/String;)Ljava/lang/StringBuffer;");
        JavaMethod *to_string = find_method(buffer_class, "toString", "()Ljava/lang/String;");
        JavaMethod *length_method = find_method(x1_classString, "length", "()I");
        JavaMethod *char_at = find_method(x1_classString, "charAt", "(I)C");
        zref first = 0, second = 0;
        void *buffer = x1_newObject(buffer_class);
        const char *text;
        int length = 0;

        CHECK(constructor && append && to_string && length_method && char_at && buffer);
        for (int c = 1; c < x1_classString->constantCount; c++) {
            if (x1_classString->constants[0].tags[c] != VM_CONSTANT_RESOLVED_STRING)
                continue;
            if (!first)
                first = zref_from_ptr(x1_classString->constants[c].object);
            else if (!second)
                second = zref_from_ptr(x1_classString->constants[c].object);
        }
        CHECK(first != 0 && second != 0);
        /* An object starts with the reference of its class's dispatch table. */
        CHECK_INT(((VMObjectHeader *)buffer)->classPointer, zref_from_ptr(buffer_class->classPointer));
        CHECK(x1_objectClass(buffer) == buffer_class);

        memset(arguments, 0, sizeof(arguments));
        x1_slotSetPtr(&arguments[0], buffer);
        x1_slotSetRef(&arguments[1], first);
        flags = call(constructor, arguments, &result);
        CHECK((flags & JTHREAD_FLAG_DONE) && !(flags & JTHREAD_FLAG_FAULTED));
        x1_slotSetRef(&arguments[1], second);
        result.i = 0;
        flags = call(append, arguments, &result);
        CHECK((flags & JTHREAD_FLAG_DONE) && !(flags & JTHREAD_FLAG_FAULTED));
        CHECK_INT(x1_slotRef(&result), zref_from_ptr(buffer));
        result.i = 0;
        flags = call(to_string, arguments, &result);
        CHECK((flags & JTHREAD_FLAG_DONE) && !(flags & JTHREAD_FLAG_FAULTED));
        {
            int first_length = 0, second_length = 0;
            const char *first_text = string_text(first, &first_length);
            const char *second_text = string_text(second, &second_length);
            zref joined = x1_slotRef(&result);

            text = string_text(joined, &length);
            CHECK(text != 0 && first_text != 0 && second_text != 0);
            if (text && first_text && second_text) {
                printf("StringBuffer: \"%.*s\" + \"%.*s\" = \"%.*s\"\n", first_length, first_text, second_length,
                       second_text, length, text);
                CHECK_INT(length, first_length + second_length);
                CHECK(memcmp(text, first_text, (size_t)first_length) == 0);
                CHECK(memcmp(text + first_length, second_text, (size_t)second_length) == 0);

                /* String.length() and String.charAt(int) read the value record as a byte array. */
                x1_slotSetRef(&arguments[0], joined);
                result.i = 0;
                call(length_method, arguments, &result);
                CHECK_INT(result.i, length);
                arguments[1].i = first_length;
                result.i = 0;
                call(char_at, arguments, &result);
                CHECK_INT(result.i, (unsigned char)second_text[0]);
            }
        }
    }
    CHECK_INT(thread_exceptions, 0);
}

static void test_guards(void) {
    JavaMethod *char_at = find_method(x1_classString, "charAt", "(I)C");
    JavaClass *math = load_class("xeno/vm/Math");
    JavaMethod *to_degrees = find_method(math, "toDegrees", "(F)F");
    VMSlot arguments[4];
    VMSlot result;
    unsigned int flags;
    unsigned int faults;
    int before = reports[ZDBG_KIND_ORIGINAL_BUG];
    zref constant = 0;

    for (int c = 1; c < x1_classString->constantCount && !constant; c++)
        if (x1_classString->constants[0].tags[c] == VM_CONSTANT_RESOLVED_STRING)
            constant = zref_from_ptr(x1_classString->constants[c].object);
    CHECK(char_at != 0 && to_degrees != 0 && constant != 0);

    /* A null receiver. */
    memset(arguments, 0, sizeof(arguments));
    faults = x1_script_fault_count();
    flags = call(char_at, arguments, &result);
    CHECK(flags & JTHREAD_FLAG_FAULTED);
    CHECK(flags & JTHREAD_FLAG_DONE);
    CHECK_INT(x1_script_fault_count(), faults + 1);
    CHECK(strstr(x1_script_last_fault(), "is null") != 0);
    CHECK(strstr(x1_script_last_fault(), "java/lang/String.charAt") != 0);
    printf("guard: %s\n", x1_script_last_fault());

    /* A stopped thread stays stopped until a new call is started on it. */
    x1_JNI_callMethod(default_vm, to_degrees, arguments, &result);
    CHECK(default_vm->flags & JTHREAD_FLAG_FAULTED);
    default_vm->flags &= ~JTHREAD_FLAG_WAITING;
    default_vm->flags |= JTHREAD_FLAG_WOKEN;
    x1_JNI_callMethod(default_vm, to_degrees, arguments, &result);
    CHECK(default_vm->flags & JTHREAD_FLAG_FAULTED);
    CHECK(default_vm->flags & JTHREAD_FLAG_WAITING);
    CHECK_INT(x1_script_fault_count(), faults + 1);

    /* A reference outside the game range. */
    x1_slotSetRef(&arguments[0], 0xFFFFFFF0u);
    flags = call(char_at, arguments, &result);
    CHECK(flags & JTHREAD_FLAG_FAULTED);
    CHECK_INT(x1_script_fault_count(), faults + 2);
    CHECK(strstr(x1_script_last_fault(), "outside the game range") != 0);
    printf("guard: %s\n", x1_script_last_fault());

    /* A reference inside the range that names no live memory. */
    x1_slotSetRef(&arguments[0], (zref)(zmem_range_size() - 4096));
    flags = call(char_at, arguments, &result);
    CHECK(flags & JTHREAD_FLAG_FAULTED);
    CHECK_INT(x1_script_fault_count(), faults + 3);
    CHECK(strstr(x1_script_last_fault(), "live memory") != 0);
    printf("guard: %s\n", x1_script_last_fault());

    /* An array index outside the array. */
    x1_slotSetRef(&arguments[0], constant);
    arguments[1].i = 100000;
    flags = call(char_at, arguments, &result);
    CHECK(flags & JTHREAD_FLAG_FAULTED);
    CHECK_INT(x1_script_fault_count(), faults + 4);
    CHECK(strstr(x1_script_last_fault(), "array index") != 0);
    printf("guard: %s\n", x1_script_last_fault());
    arguments[1].i = -1;
    flags = call(char_at, arguments, &result);
    CHECK(flags & JTHREAD_FLAG_FAULTED);
    CHECK_INT(x1_script_fault_count(), faults + 5);

    /* A thread whose stack is too small for the method: 3 slots where toDegrees needs 4. */
    {
        JThread *small = x1_JNI_createThread(JTHREAD_KIND_SYSTEM, 2, 3);

        arguments[0].f = 1.0f;
        x1_JNI_callMethod(small, to_degrees, arguments, &result);
        CHECK(small->flags & JTHREAD_FLAG_FAULTED);
        CHECK_INT(x1_script_fault_count(), faults + 6);
        CHECK(strstr(x1_script_last_fault(), "stack is full") != 0);
        printf("guard: %s\n", x1_script_last_fault());
    }

    /* A method that was not found. */
    flags = call(0, arguments, &result);
    CHECK(flags & JTHREAD_FLAG_FAULTED);
    CHECK_INT(x1_script_fault_count(), faults + 7);

    /* Each of these stopped its thread: a fault of the port's guards, reported as a script that
     * stopped and not as a defect of the original. The thread works again for the next call. */
    CHECK_INT(reports[ZDBG_KIND_ORIGINAL_BUG], before);
    CHECK_INT(reports[ZDBG_KIND_INVARIANT], 0);
    arguments[0].f = 3.14159f;
    result.i = 0;
    flags = call(to_degrees, arguments, &result);
    CHECK((flags & JTHREAD_FLAG_DONE) && !(flags & JTHREAD_FLAG_FAULTED));
    CHECK(result.f > 179.9f && result.f < 180.1f);

    /* The guard of the helpers. */
    CHECK(x1_script_ref(0, 4) == 0);
    CHECK(x1_script_ref(0xFFFFFFF0u, 4) == 0);
    CHECK(x1_script_ref(constant, sizeof(VMStringObject)) != 0);
    CHECK_INT(x1_script_fault_count(), faults + 9);
}

/* Builds the scene object of a volume's main class and runs its constructor, init and play on
 * the fixed thread, and cleanup when play came back. Returns the index of its first trace entry. */
static int run_scene(const char *class_name, int stop_after) {
    JavaClass *clazz = load_class(class_name);
    VMSlot arguments[2];
    VMSlot result;
    void *object;
    unsigned int flags;
    int first = 0;
    static const char *const steps[] = {"<init>", "init", "play", "cleanup"};

    CHECK(clazz != 0);
    if (!clazz)
        return first;
    /* Loading the class may have run static initialisers. The trace starts behind them. */
    trace_count = 0;
    CHECK(x1_instanceOf(clazz, class_scene));
    object = x1_newObject(clazz);
    CHECK(object != 0);
    memset(arguments, 0, sizeof(arguments));
    x1_slotSetPtr(&arguments[0], object);
    trace_stop_after = stop_after ? first + stop_after : 0;
    for (int i = 0; i < 4; i++) {
        JavaMethod *method = find_method(clazz, steps[i], "()V");

        CHECK(method != 0);
        if (!method)
            continue;
        flags = call(method, arguments, &result);
        printf("  %s.%s: %d native calls so far, thread flags 0x%x%s\n", class_name, steps[i], trace_count - first,
               flags, (flags & JTHREAD_FLAG_FAULTED) ? " (stopped by a guard)" : "");
        if ((flags & JTHREAD_FLAG_FAULTED) || (trace_stop_after && trace_count >= trace_stop_after))
            break;
    }
    trace_stop_after = 0;
    return first;
}

static void test_scenes(void) {
    TestVolume opening, second;
    size_t mark;
    unsigned int faults = x1_script_fault_count();
    int first;

    /* The game drops the scripts of the last scene by popping the top mark and pushing it
     * again, and loads the library classes again. */
    x1_xheap_pop();
    x1_xheap_push();
    load_native_classes();
    mark = x1_xheap_used();

    /* The opening volume in class database slot 2. */
    CHECK(load_volume(&opening, OPENING_PATH));
    x1_xheap_pop();
    x1_xheap_push();
    load_native_classes();
    CHECK_INT(x1_xheap_used(), mark);
    x1_classDB[2] = opening.reference;
    check_volume(&opening, 1, OPENING_CLASSES, OPENING_STRINGS);

    printf("native calls of the opening script (constructor, init, play, cleanup):\n");
    first = run_scene("SCEDummy", 0);
    print_trace(first, TRACE_SHOWN);
    CHECK_INT(trace_count - first, 4);
    CHECK(strcmp(trace[first].name, "Java_xeno_util_Input_create__I") == 0);
    CHECK_INT(trace[first].arguments[0], 0);
    CHECK(strcmp(trace[first + 1].name, "Java_xeno_vm_System_println__Ljava_lang_String_") == 0);
    CHECK(strcmp(trace[first + 1].text, "Event Out") == 0);
    CHECK(strcmp(trace[first + 2].text, "XEVEJNAME:SCE01001") == 0);
    CHECK(strcmp(trace[first + 3].name, "Java_xeno_util_Runtime_jumpEvent__I") == 0);
    CHECK_INT(trace[first + 3].arguments[0], 1010);
    CHECK_INT(x1_script_fault_count(), faults);

    /* Dropping the volume: the heap is back at its mark, the scene's class and its names are
     * gone, and the library classes are loaded again from their volume. */
    CHECK(x1_xheap_used() > mark);
    CHECK(x1_findConstString("Xenvmainthreadendflag", 21) != 0);
    x1_xheap_pop();
    x1_classDB[2] = 0;
    CHECK(x1_xheap_used() < mark);
    CHECK(x1_findConstString("Xenvmainthreadendflag", 21) == 0);
    CHECK(x1_findConstString("<clinit>", 8) != 0);
    x1_xheap_push();
    load_native_classes();
    CHECK_INT(x1_xheap_used(), mark);
    CHECK(load_class("SCEDummy") == 0);
    CHECK(class_scene != 0 && class_scene->state == CLASS_STATE_INITIALIZED);
    free_volume(&opening);

    /* The volume that the opening jumps to, the first event scene, as far as stand-in
     * natives carry it: its first native calls. */
    if (load_volume(&second, SECOND_PATH)) {
        x1_xheap_pop();
        x1_xheap_push();
        load_native_classes();
        x1_classDB[2] = second.reference;
        check_volume(&second, 0, 0, 0);
        printf("first native calls of SCE01001 (constructor, init, play):\n");
        first = run_scene("SCE01001", TRACE_SHOWN);
        print_trace(first, TRACE_SHOWN);
        if (x1_script_fault_count() != faults)
            printf("  last guard report: %s\n", x1_script_last_fault());
        x1_xheap_pop();
        x1_classDB[2] = 0;
        x1_xheap_push();
        load_native_classes();
        CHECK_INT(x1_xheap_used(), mark);
        free_volume(&second);
    } else {
        printf("%s is not in the pack\n", SECOND_PATH);
    }
}

/* The static initialiser of SCE02001A runs on the machine's own thread when the class is
 * loaded. It computes static floats with Math.toRadians (bytecode) and Math.cos (a native):
 * yuri_a = -0.12 / cos(toRadians(45)). */
static void test_static_initialiser(void) {
    TestVolume volume;
    JavaClass *clazz;
    size_t mark = x1_xheap_used();
    unsigned int faults = x1_script_fault_count();
    int cos_calls = 0;

    if (!load_volume(&volume, CLINIT_PATH)) {
        printf("%s is not in the pack\n", CLINIT_PATH);
        return;
    }
    x1_classDB[2] = volume.reference;
    trace_count = 0;
    clazz = load_class("SCE02001A");
    CHECK(clazz != 0);
    if (clazz) {
        JavaMethod *initialiser = x1_findMethodLocal(clazz, x1_NAME_Init, x1_TYPE_Void);
        SceneField *field = (SceneField *)x1_lookupClassField(clazz, x1_loadConstString2("yuri_a", -1), 1);
        JThread *init_thread = x1_initVMThread;

        CHECK(initialiser != 0 && (initialiser->accessFlags & JVM_ACC_STATIC));
        CHECK(field != 0);
        CHECK_INT(clazz->state, CLASS_STATE_INITIALIZED);
        CHECK(init_thread->flags & JTHREAD_FLAG_DONE);
        CHECK(!(init_thread->flags & JTHREAD_FLAG_FAULTED));
        CHECK_INT(init_thread->stack_offset, 0);
        for (int i = 0; i < trace_count && i < TRACE_MAX; i++)
            cos_calls += strcmp(trace[i].name, "Java_xeno_vm_Math_cos__F") == 0;
        CHECK(cos_calls > 0);
        if (field) {
            float value = *(float *)field->location.address;
            float expected = -0.12f / cosf(45.0f / 180.0f * 3.14159f);

            printf("static initialiser of SCE02001A: %d native calls (%d of Math.cos), yuri_a = %g\n", trace_count,
                   cos_calls, (double)value);
            CHECK(value > expected - 0.0001f && value < expected + 0.0001f);
        }
    }
    CHECK_INT(x1_script_fault_count(), faults);
    x1_xheap_pop();
    x1_classDB[2] = 0;
    x1_xheap_push();
    load_native_classes();
    CHECK_INT(x1_xheap_used(), mark);
    free_volume(&volume);
}

/* A damaged volume: a class file that is cut short and a size field that passes the image.
 * Both are reported, the class is not loaded, and nothing else happens. */
static void test_damaged_volume(void) {
    TestVolume volume;
    PDBEntryRecord *entry;
    unsigned int faults = x1_script_fault_count();
    size_t mark = x1_xheap_used();

    if (!load_volume(&volume, OPENING_PATH)) {
        CHECK(!"the opening volume loads");
        return;
    }
    x1_classDB[2] = volume.reference;
    entry = (PDBEntryRecord *)x1_PDB_findFile(volume.reference, "SCEDummy.class");
    CHECK(entry != 0);
    if (entry) {
        entry->data_length = 60;
        CHECK(load_class("SCEDummy") == 0);
        CHECK(x1_script_fault_count() > faults);
        printf("guard: %s\n", x1_script_last_fault());
    }
    faults = x1_script_fault_count();
    ((PDBHeader *)volume.image)->size = 0x7fffffff;
    CHECK(x1_PDB_findFile(volume.reference, "SCEDummy.class") == 0);
    CHECK(x1_script_fault_count() > faults);
    printf("guard: %s\n", x1_script_last_fault());
    x1_xheap_pop();
    x1_classDB[2] = 0;
    x1_xheap_push();
    load_native_classes();
    CHECK_INT(x1_xheap_used(), mark);
    free_volume(&volume);
}

/* Loads the smallest scene volume of the pack and the largest one, to see the class database
 * and the heap at both ends. With the environment variable X1_SCRIPT_ALL set, every scene
 * volume is loaded instead, each above the mark and dropped again. */
static void load_and_drop(const char *path, size_t mark, int quiet) {
    TestVolume volume;
    unsigned int faults = x1_script_fault_count();
    int limits = reports[ZDBG_KIND_LIMIT];
    int totals[32];

    if (!load_volume(&volume, path)) {
        CHECK(!"a scene volume loads");
        return;
    }
    x1_classDB[2] = volume.reference;
    trace_stop_after = 0;
    if (quiet) {
        unsigned int classes, strings, tool_classes, tool_strings;
        int methods, string_count;

        volume_digest(&volume, &classes, &strings, &methods, &string_count);
        if (tool_digest(path, &tool_classes, &tool_strings)) {
            tool_compared++;
            CHECK_INT(classes, tool_classes);
            CHECK_INT(strings, tool_strings);
        }
        CHECK(memcmp(volume.image, volume.pristine, (size_t)volume.size) == 0);
    } else {
        check_volume(&volume, 0, 0, 0);
        printf("  heap with %s: %zu bytes above the mark, %d bytes in all by the heap's own count\n", path,
               x1_xheap_used() - mark, x1_xheap_info(totals));
    }
    if (x1_script_fault_count() != faults)
        printf("  %s: %u guard reports while its classes were loaded, the last: %s\n", path,
               x1_script_fault_count() - faults, x1_script_last_fault());
    if (reports[ZDBG_KIND_LIMIT] != limits)
        printf("  %s: a limit was reported: %s\n", path, last_report);
    x1_xheap_pop();
    x1_classDB[2] = 0;
    x1_xheap_push();
    load_native_classes();
    CHECK_INT(x1_xheap_used(), mark);
    free_volume(&volume);
}

static void test_extremes(ZpkPack *pack) {
    static char smallest[256], largest[256];
    unsigned long long smallest_size = ~0ull, largest_size = 0;
    unsigned long long count = zpk_entry_count(pack);
    size_t mark = x1_xheap_used();
    const char *all = getenv("X1_SCRIPT_ALL");
    int loaded = 0;

    for (unsigned long long i = 0; i < count; i++) {
        ZpkEntryInfo info;
        size_t length;

        if (zpk_entry_info(pack, i, &info) != 0 || !info.key)
            continue;
        length = strlen(info.key);
        if (length < 5 || length >= sizeof(smallest) || strcmp(info.key + length - 4, ".evt") != 0 ||
            strncmp(info.key, "data\\scene\\", 11) != 0)
            continue;
        if (info.size < smallest_size) {
            smallest_size = info.size;
            snprintf(smallest, sizeof(smallest), "%s", info.key);
        }
        if (info.size > largest_size) {
            largest_size = info.size;
            snprintf(largest, sizeof(largest), "%s", info.key);
        }
        if (all && *all) {
            char path[256];

            snprintf(path, sizeof(path), "%s", info.key);
            load_and_drop(path, mark, 1);
            loaded++;
        }
    }
    if (all && *all) {
        printf("loaded and dropped all %d scene volumes\n", loaded);
        return;
    }
    CHECK(smallest[0] && largest[0]);
    if (smallest[0])
        load_and_drop(smallest, mark, 0);
    if (largest[0])
        load_and_drop(largest, mark, 0);
}

static void test_beach_exit_patch(void) {
    TestVolume volume;
    size_t mark = x1_xheap_used();
    JavaClass *st2020;
    JavaMethod *init_method = 0;
    int i;

    if (!load_volume(&volume, "data\\scene\\ST2020.evt")) {
        CHECK(!"ST2020.evt loads");
        return;
    }
    x1_classDB[2] = volume.reference;
    st2020 = x1_loadClass(x1_loadConstString("ST2020", -1), 0);
    CHECK(st2020 != 0);
    if (st2020 != 0) {
        for (i = 0; i < st2020->methodCount; i++) {
            JavaMethod *m = &st2020->methods[i];
            if (m->name && strcmp(m->name->bytes, "init") == 0 && m->descriptor &&
                strcmp(m->descriptor->bytes, "()V") == 0) {
                init_method = m;
                break;
            }
        }
    }
    CHECK(init_method != 0);
    if (init_method != 0) {
        const unsigned char *c = init_method->code;
        CHECK_INT(init_method->codeLength, 1682);
        CHECK(c != 0);
        if (c != 0 && init_method->codeLength == 1682) {
            /* 1089: flag 315 != 0 jumps to shifted return at 1681 (+585 = 0x0249). */
            CHECK(c[1089] == 0x11 && c[1090] == 0x01 && c[1091] == 0x3B);
            CHECK(c[1096] == 0x9A && c[1097] == 0x02 && c[1098] == 0x49);
            /* 1099: flag 7153 != 0 jumps past exit-event NPCs to 1455 (+349 = 0x015D). */
            CHECK(c[1099] == 0x11 && c[1100] == 0x1B && c[1101] == 0xF1 && c[1102] == 0x04);
            CHECK(c[1106] == 0x9A && c[1107] == 0x01 && c[1108] == 0x5D);
            /* 1455: flag 7123 != 0 jumps past BAYBAY() to return at 1681 (+219 = 0x00DB). */
            CHECK(c[1455] == 0x11 && c[1456] == 0x1B && c[1457] == 0xD3 && c[1458] == 0x05);
            CHECK(c[1462] == 0x9A && c[1463] == 0x00 && c[1464] == 0xDB);
            CHECK(c[1681] == 0xB1);
        }
    }
    CHECK(memcmp(volume.image, volume.pristine, (size_t)volume.size) == 0);
    x1_xheap_pop();
    x1_classDB[2] = 0;
    x1_xheap_push();
    load_native_classes();
    CHECK_INT(x1_xheap_used(), mark);
    free_volume(&volume);
}

/* ---- game.x1.fix.utic_card_question ---- */

static unsigned char window_text[2048];

/* Runs a method of ST1059 that prints one of the scene's texts, in the interpreter, with an empty window. Returns the
 * number of converted bytes that the print left in the window's queue. */
static int print_scene_text(JavaClass *clazz, void *scene, const char *name, const char *descriptor,
                            const char *field_name) {
    JavaMethod *method = find_method(clazz, name, descriptor);
    SceneField *field = (SceneField *)x1_lookupClassField(clazz, x1_loadConstString2(field_name, -1), 0);
    VMSlot arguments[2];
    VMSlot result;

    memset(test_window, 0, sizeof(*test_window));
    memset(window_text, 0, sizeof(window_text));
    test_window->queue.buffer = window_text;
    test_window->queue.size = sizeof(window_text);
    test_window->queue.limit = 400;
    CHECK(method != 0 && field != 0);
    if (!method || !field)
        return 0;
    memset(arguments, 0, sizeof(arguments));
    x1_slotSetPtr(&arguments[0], scene);
    arguments[1].i = *(int *)((char *)scene + field->location.offset);
    CHECK(arguments[1].i != 0);
    default_vm->method = method; /* the thread's first frame runs its own method (x1_script_debug.h) */
    CHECK(!(call(method, arguments, &result) & JTHREAD_FLAG_FAULTED));
    default_vm->method = 0;
    return test_window->queue.tail;
}

/* How often the converted tags stand in the queue, and whether they are its end. */
static int count_tags(const unsigned char *tags, int size, int length, int *at_end) {
    int count = 0;

    *at_end = 0;
    for (int at = 0; at + size <= length; at++) {
        if (memcmp(window_text + at, tags, (size_t)size) == 0) {
            count++;
            *at_end = at + size == length;
        }
    }
    return count;
}

static void test_utic_question(void) {
    ZcfgRegistry *registry = zcfg_registry_create();
    unsigned char tags[64];
    TestVolume volume;
    JavaClass *clazz;
    VMSlot arguments[1];
    VMSlot result;
    void *scene;
    int tags_size, shown, length, reported, at_end;

    if (!load_volume(&volume, "data\\scene\\ST1059.evt")) {
        CHECK(!"ST1059.evt loads");
        zcfg_registry_destroy(registry);
        return;
    }
    x1_classDB[2] = volume.reference;
    test_window = x1_script_record_alloc(sizeof(*test_window), "test window");
    clazz = load_class("ST1059");
    scene = clazz ? x1_newObject(clazz) : 0;
    CHECK(test_window != 0 && scene != 0);
    if (test_window && scene) {
        memset(arguments, 0, sizeof(arguments));
        x1_slotSetPtr(&arguments[0], scene);
        CHECK(!(call(find_method(clazz, "<init>", "()V"), arguments, &result) & JTHREAD_FLAG_FAULTED));
        memset(tags, 0, sizeof(tags));
        x1_MSG_convert(tags, sizeof(tags), "/[waitkey(64)]/[close()]", -1);
        tags_size = (int)strlen((const char *)tags);
        CHECK(tags_size > 0);

        /* As the original: the question has no end, which is reported. */
        x1_options_register(registry);
        reported = reports[ZDBG_KIND_ORIGINAL_BUG];
        shown = print_scene_text(clazz, scene, "DefaultMenu", "([Ljava/lang/String;)I", "Q_ROOM4_CARDKEY");
        CHECK(shown > tags_size);
        CHECK_INT(count_tags(tags, tags_size, shown, &at_end), 0);
        CHECK_INT(reports[ZDBG_KIND_ORIGINAL_BUG], reported + 1);

        /* With the option the same text gets the wait and the close, once, and nothing is reported. */
        CHECK(zcfg_set_from_text(zcfg_find(registry, "game.x1.fix.utic_card_question"), "true") == Z_OK);
        length = print_scene_text(clazz, scene, "DefaultMenu", "([Ljava/lang/String;)I", "Q_ROOM4_CARDKEY");
        CHECK_INT(length, shown + tags_size);
        CHECK_INT(count_tags(tags, tags_size, length, &at_end), 1);
        CHECK(at_end);
        CHECK_INT(reports[ZDBG_KIND_ORIGINAL_BUG], reported + 1);

        /* A text that closes its window already, as a mod may give the question, gets no second end. */
        length = print_scene_text(clazz, scene, "DefaultMenu", "([Ljava/lang/String;)I", "CardReader2");
        CHECK_INT(count_tags(tags, tags_size, length, &at_end), 1);
        CHECK(at_end);
        /* The question printed by another method of the scene is left alone. */
        length = print_scene_text(clazz, scene, "DefaultTalk", "([Ljava/lang/String;)V", "Q_ROOM4_CARDKEY");
        CHECK_INT(length, shown);
        CHECK_INT(reports[ZDBG_KIND_ORIGINAL_BUG], reported + 1);
        x1_options_register(0);
    }
    zcfg_registry_destroy(registry);
    x1_xheap_pop();
    x1_classDB[2] = 0;
    x1_xheap_push();
    load_native_classes();
    free_volume(&volume);
}

static ZpkPack *pack;

void x1_ControlEntry(void *argument) {
    (void)argument;
    start_machine();
    test_volumes();
    test_interpreter();
    test_guards();
    test_scenes();
    test_static_initialiser();
    test_damaged_volume();
    test_beach_exit_patch();
    test_utic_question();
    test_extremes(pack);
    printf("reports: %d invariant, %d limit, %d original bug. Last: %s\n", reports[0], reports[1], reports[2],
           last_report);
    if (tool_compared)
        printf("compared %d volumes with the output of the offline reader\n", tool_compared);
    zrt_coop_request_exit(0);
}

int main(void) {
    FILE *probe = fopen(PACK_PATH, "rb");

    if (!probe) {
        printf("skipped: %s does not exist\n", PACK_PATH);
        return 77;
    }
    fclose(probe);
    if (zmem_reserve(ZMEM_DEFAULT_RANGE) != 0) {
        printf("cannot reserve the game range\n");
        return 1;
    }
    zdbg_set_assert_handler(on_assert, 0);
    files = zfs_create(2);
    if (!files || zfs_mount_pack(files, PACK_PATH, 0, &pack) != 0) {
        printf("cannot mount %s\n", PACK_PATH);
        return 1;
    }
    x1_files_set_system(files);
    x1_xglCdInitial();
    x1_xglThreadInitial();
    x1_xglThreadRotate();
    x1_script_mem_close();
    printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
