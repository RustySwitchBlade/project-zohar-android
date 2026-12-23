#include "common.h"
#include "shared.h"
#include "init_class_db.h"
#include "find_native_method.h"
#include "main/init_vm.h"
#include "main/find_native_method.h"
#include "main/data_buffer.h"
#include "main/pdb.h"
#include "main/xheap.h"
#include "x1_script_mem.h"
#include "x1_original_defect.h"

#include <string.h>

typedef struct ClassFileMemberHeader {
    u16 access_flags;
    u16 name_index;
    u16 descriptor_index;
} ClassFileMemberHeader;

/* Longest class name findClass looks up: its file name buffer holds 256 bytes. */
#define CLASS_NAME_MAX 240

const char x1_classFileExtension[];
SceneField *x1_addField(JavaClass *class_info, const ClassFileMemberHeader *field_info);
JavaMethod *x1_addMethod(JavaClass *class_info, ClassFileMemberHeader *method_info);

void x1_setFieldValue(SceneField *field, unsigned int value);

int x1_classDB[VM_CLASS_DB_SLOTS];

/*
 * Guards of the class file reader. The original trusted the file. The port stops reading a
 * class when the cursor passes the end of the file or when a member names a constant that is
 * not a text, reports it, and the class is not loaded.
 */
static int bufferPassed(DataBuffer *buffer) {
    return buffer->position > buffer->limit;
}

static void failClassFile(DataBuffer *buffer, const char *what) {
    /* A negative length marks a buffer whose failure was reported already. */
    if (buffer->length >= 0) {
        x1_script_fault("class file: %s", what);
        buffer->length = -1;
    }
    buffer->position = buffer->limit + 1;
}

/* True when index names a text constant of the class. */
static int isTextConstant(JavaClass *class_info, unsigned int index) {
    return class_info->constants != 0 && index != 0 && index < class_info->constantCount &&
           class_info->constants[0].tags[index] == JVM_CONSTANT_UTF8 && class_info->constants[index].object != 0;
}

void x1_initClassDB(void) {
    int i;

    for (i = VM_CLASS_DB_SLOTS - 1; i >= 0; i--) {
        x1_classDB[i] = 0;
    }
}

/*
 * B16: ST0380.init() (cf0380, a room cut from the game) starts with a loop that shows the stage's
 * parts 0 to 500, written without its increment:
 *
 *       for (i = 0; i < 501; ) Stage.setVisible(i, true);
 *
 * It never ends, so the room never starts, on the console too. The first 17 bytes of the method
 * are rewritten to the same loop with the increment, in the same length, so that no other offset
 * of the method moves: the test moves to the end and the body runs first, as it would for i = 0.
 * The constant of setVisible is kept from the file. Anything else in these bytes leaves the
 * method as it is.
 */
static void fixCutRoomLoop(JavaClass *class_info) {
    static const unsigned char kBroken[17] = {0x03, 0x3C, 0xA7, 0x00, 0x08, 0x1B, 0x04, 0xB8, 0x00,
                                              0x00, 0x1B, 0x11, 0x01, 0xF5, 0xA1, 0xFF, 0xF7};
    static const unsigned char kFixed[17] = {0x03, 0x3C, 0x1B, 0x04, 0xB8, 0x00, 0x00, 0x84, 0x01,
                                             0x01, 0x1B, 0x11, 0x01, 0xF5, 0xA1, 0xFF, 0xF4};
    int i, k;

    if (class_info->name == 0 || class_info->name->bytes == 0 || strcmp(class_info->name->bytes, "ST0380") != 0) {
        return;
    }
    for (i = 0; i < class_info->methodCount; i++) {
        JavaMethod *method = &class_info->methods[i];
        unsigned char *code = method->code;
        int matches = 1;

        if (method->name == 0 || strcmp(method->name->bytes, "init") != 0 || method->descriptor == 0 ||
            strcmp(method->descriptor->bytes, "()V") != 0 || code == 0 || method->codeLength < sizeof(kBroken)) {
            continue;
        }
        for (k = 0; k < (int)sizeof(kBroken); k++) {
            /* Bytes 8 and 9 are the constant of setVisible. */
            if (k != 8 && k != 9 && code[k] != kBroken[k]) {
                matches = 0;
            }
        }
        if (!matches) {
            continue;
        }
        X1_ORIGINAL_DEFECT(B16, "ST0380.init() loops without its increment");
        {
            unsigned char constant[2] = {code[8], code[9]};
            memcpy(code, kFixed, sizeof(kFixed));
            code[5] = constant[0];
            code[6] = constant[1];
        }
    }
}

/*
 * ST2020.init() (cf2020, Gaignun's Private Beach) creates two groups of NPCs behind a single
 * combined guard:
 *
 *       if (Runtime.getFlags(315, 1) == 0 && Runtime.getFlags(7123, 2) == 0) {
 *           // PC 1109..1454: npc6, npc1..npc4 (hidden, used by KickEvent(100, 2) on beach exit)
 *           // PC 1455..1670: npc5, npc7, npc20 + npc20.start(1, "BAYBAY") (sets flag 7123 = 1)
 *       }
 *
 * KickEvent(100, 2) checks only flag 7153 == 1 before referencing npc1..npc6 and calling
 * npc4.setTranslate(...). On the console there is no save point on cf2020 so the player could
 * never reload between BAYBAY() (flag 7123 = 1) and leaving the beach (flag 7153 = 1). With
 * save-anywhere or autosave, reloading on the beach skips creating npc1..npc6 and exiting the
 * beach faults on null npc4 in xeno/Chr.setTranslate.
 *
 * Split the guard so the exit-event NPCs (PC 1109..1454) are created whenever flag 315 == 0 and
 * flag 7153 == 0, while BAYBAY() (PC 1455..1670) remains gated on flag 7123 == 0. No branches
 * exist inside PC 1109..1670, so inserting the 10-byte flag-7123 check before PC 1455 only shifts
 * the trailing return from 1671 to 1681.
 */
static void fixBeachExitNpcs(JavaClass *class_info) {
    enum { kGuardAt = 1089, kBlockBAt = 1455, kReturnAt = 1671, kOrigLen = 1672, kInsertLen = 10 };
    static const unsigned char kGuard[20] = {
        0x11, 0x01, 0x3B, 0x04, 0xB8, 0x00, 0x00, 0x9A, 0x02, 0x3F,
        0x11, 0x1B, 0xD3, 0x05, 0xB8, 0x00, 0x00, 0x9A, 0x02, 0x35,
    };
    int i, k;

    if (class_info->name == 0 || class_info->name->bytes == 0 || strcmp(class_info->name->bytes, "ST2020") != 0) {
        return;
    }
    for (i = 0; i < class_info->methodCount; i++) {
        JavaMethod *method = &class_info->methods[i];
        unsigned char *code = method->code;
        unsigned char *patched;
        int matches = 1;

        if (method->name == 0 || strcmp(method->name->bytes, "init") != 0 || method->descriptor == 0 ||
            strcmp(method->descriptor->bytes, "()V") != 0 || code == 0 || method->codeLength != kOrigLen) {
            continue;
        }
        for (k = 0; k < (int)sizeof(kGuard); k++) {
            /* Bytes 5..6 and 15..16 are the constant-pool index of Runtime.getFlags(II)I. */
            if (k == 5 || k == 6 || k == 15 || k == 16) {
                continue;
            }
            if (code[kGuardAt + k] != kGuard[k]) {
                matches = 0;
            }
        }
        if (!matches || code[kGuardAt + 5] != code[kGuardAt + 15] || code[kGuardAt + 6] != code[kGuardAt + 16] ||
            code[kBlockBAt] != 0x2A || code[kBlockBAt + 1] != 0xBB || code[kBlockBAt + 4] != 0x59 ||
            code[kBlockBAt + 5] != 0x2A || code[kBlockBAt + 6] != 0x11 || code[kBlockBAt + 7] != 0x01 ||
            code[kBlockBAt + 8] != 0x07 || code[kReturnAt] != 0xB1) {
            continue;
        }
        patched = x1_xmalloc((unsigned int)(kOrigLen + kInsertLen), VM_HEAP_METHODS);
        if (patched == 0) {
            return;
        }
        {
            const unsigned char getFlagsHi = code[kGuardAt + 5];
            const unsigned char getFlagsLo = code[kGuardAt + 6];
            const unsigned char check7153[10] = {0x11,       0x1B,       0xF1, 0x04, 0xB8,
                                                 getFlagsHi, getFlagsLo, 0x9A, 0x01, 0x5D};
            const unsigned char check7123[10] = {0x11,       0x1B,       0xD3, 0x05, 0xB8,
                                                 getFlagsHi, getFlagsLo, 0x9A, 0x00, 0xDB};

            /* Copy prefix through `invokestatic getFlags(315, 1)`. */
            memcpy(patched, code, kGuardAt + 7);
            /* Update `ifne` at 1096 to jump to shifted return at 1681 (+585 = 0x0249). */
            patched[kGuardAt + 7] = 0x9A;
            patched[kGuardAt + 8] = 0x02;
            patched[kGuardAt + 9] = 0x49;
            /* Gate Block A (exit-event NPCs) on flag 7153 == 0; ifne jumps to 1455 (+349 = 0x015D). */
            memcpy(patched + kGuardAt + 10, check7153, sizeof(check7153));
            /* Copy Block A verbatim (1109..1454). */
            memcpy(patched + kGuardAt + 20, code + kGuardAt + 20, kBlockBAt - (kGuardAt + 20));
            /* Gate Block B (BAYBAY()) on flag 7123 == 0; ifne jumps to 1681 (+219 = 0x00DB). */
            memcpy(patched + kBlockBAt, check7123, sizeof(check7123));
            /* Copy Block B + trailing return (1455..1671 -> 1465..1681). */
            memcpy(patched + kBlockBAt + kInsertLen, code + kBlockBAt, kOrigLen - kBlockBAt);
            method->code = patched;
            method->codeLength = (u16)(kOrigLen + kInsertLen);
        }
    }
}

/*
 * Finds the class file named by entry in the class-path volumes and reads it. Returns 0 when no volume has it.
 * A slot of classDB holds the reference of a volume's image, and the file's bytes are reached
 * through the volume's accessors.
 */
JavaClass *x1_findClass(ClassCacheEntry *entry) {
    char filename[256];
    DataBuffer buffer;
    ConstString *name = (ConstString *)entry->name;
    int volume;
    int index;

    if (name == 0 || name->length > CLASS_NAME_MAX) {
        return 0;
    }
    strncpy(filename, name->bytes, name->length);
    filename[name->length] = '\0';
    strcat(filename, x1_classFileExtension);

    for (index = 0; index < VM_CLASS_DB_SLOTS; index++) {
        volume = x1_classDB[index];
        if (volume != 0) {
            const PDBEntryRecord *file = x1_PDB_findFile(volume, filename);
            if (file != 0) {
                unsigned char *bytes = x1_PDB_entryData(volume, file);
                JavaClass *class_info;

                if (bytes == 0) {
                    x1_script_fault("script volume 0x%08x: the data of %s passes its end", (unsigned int)volume,
                                    filename);
                    return 0;
                }
                class_info = x1_newClass();
                x1_DataBuffer_init(&buffer, bytes, file->data_length, 1);
                class_info = x1_readClass(&buffer, class_info, 0);
                if (class_info != 0) {
                    fixCutRoomLoop(class_info);
                    fixBeachExitNpcs(class_info);
                }
                return class_info;
            }
        }
    }
    return 0;
}

/* Parses a class file from buffer into class_info. Returns class_info, or 0 when the magic number is wrong. */
JavaClass *x1_readClass(DataBuffer *buffer, JavaClass *class_info, void *class_loader) {
    u32 access_flags;
    u32 this_class_index;
    u32 super_class_index;

    if (x1_DataBuffer_getUIntAt(buffer) != JVM_CLASS_MAGIC) {
        return 0;
    }
    x1_DataBuffer_getUShortAt(buffer); /* minor_version, unused */
    x1_DataBuffer_getUShortAt(buffer); /* major_version, unused */
    readConstantPool(buffer, class_info);
    if (bufferPassed(buffer)) {
        failClassFile(buffer, "the constant pool passes the end of the file");
        return 0;
    }
    access_flags = x1_DataBuffer_getUShortAt(buffer);
    this_class_index = x1_DataBuffer_getUShortAt(buffer);
    super_class_index = x1_DataBuffer_getUShortAt(buffer);
    x1_setupClass(class_info, this_class_index, super_class_index, access_flags, class_loader);
    readInterfaces(buffer, class_info);
    if (!bufferPassed(buffer)) {
        readFields(buffer, class_info);
    }
    if (!bufferPassed(buffer)) {
        readMethods(buffer, class_info);
    }
    if (!bufferPassed(buffer)) {
        readAttributes(buffer, class_info, 0);
    }
    if (bufferPassed(buffer)) {
        failClassFile(buffer, "the file is cut short");
        return 0;
    }
    return class_info;
}

/* Reads a Code attribute into method: records the bytecode position and length, skips the exception table, then reads
 * the nested attributes. */
void x1_addCode(DataBuffer *buffer, JavaClass *class_info, JavaMethod *method, u32 attributeLength) {
    u16 max_stack;
    u16 max_locals;
    u16 exception_table_count;
    u32 code_length;

    max_stack = x1_DataBuffer_getUShortAt(buffer);
    max_locals = x1_DataBuffer_getUShortAt(buffer);
    code_length = x1_DataBuffer_getUIntAt(buffer);
    if (bufferPassed(buffer) || code_length > (u32)(buffer->limit - buffer->position)) {
        failClassFile(buffer, "a method's code passes the end of the file");
        return;
    }
    if (code_length != 0) {
        method->code = buffer->position;
        x1_DataBuffer_seek(buffer, code_length);
    } else {
        method->code = 0;
    }
    exception_table_count = x1_DataBuffer_getUShortAt(buffer);
    method->maxStack = max_stack;
    method->maxLocals = max_locals;
    method->codeLength = (u16)code_length;
    x1_DataBuffer_seek(buffer, exception_table_count * 8);
    readAttributes(buffer, class_info, method);
}

/*
 * Adds one field to class_info->fields and resolves its type. Static fields fill
 * the array from the front, instance fields from the back.
 */
SceneField *x1_addField(JavaClass *class_info, const ClassFileMemberHeader *field_info) {
    SceneField *field;
    SceneField *fields;
    ConstantPoolEntry descriptor_value;
    ConstantPoolEntry *constant_pool;
    SceneString *descriptor;
    JavaClass *resolved_type;
    const char *signature;
    u16 field_index;

    constant_pool = class_info->constants;
    if ((field_info->access_flags & 8) != 0) {
        field_index = class_info->staticFieldCount++;
    } else {
        class_info->fieldCount--;
        field_index = class_info->fieldCount;
    }

    fields = class_info->fields;
    field = &fields[field_index];
    field->name = constant_pool[field_info->name_index].object;
    field->flags = field_info->access_flags;
    descriptor_value = constant_pool[field_info->descriptor_index];
    descriptor = descriptor_value.object;
    signature = descriptor->bytes;
    if ((signature[0] == 'L') || (signature[0] == '[')) {
        field->type.descriptor = descriptor;
        field->payload.size = 4;
        field->flags |= VM_FIELD_FLAG_UNRESOLVED_TYPE;
    } else {
        resolved_type = x1_getClassFromSignature(signature, 0);
        /* A descriptor that names no type. The original read the size through null. */
        if (resolved_type == 0) {
            resolved_type = x1_classInt;
        }
        field->type.resolved = resolved_type;
        field->payload.size = resolved_type->elementSize;
    }
    return field;
}

/* Adds one method to class_info->methods, taking its name and descriptor from the constant pool, and computes its
 * parameter and return sizes. */
JavaMethod *x1_addMethod(JavaClass *class_info, ClassFileMemberHeader *method_info) {
    ConstantPoolEntry *constant_pool;
    JavaMethod *method;
    JavaMethod *methods;
    u16 method_index;
    u16 access_flags;
    u16 name_index;
    u16 descriptor_index;
    void *descriptor_object;
    signed char return_type[16];

    method_index = class_info->methodCount;
    methods = class_info->methods;
    method = &methods[method_index];
    class_info->methodCount = method_index + 1;
    constant_pool = class_info->constants;
    access_flags = method_info->access_flags;
    method->accessFlags = access_flags;
    name_index = method_info->name_index;
    descriptor_index = method_info->descriptor_index;
    method->name = constant_pool[name_index].object;
    descriptor_object = constant_pool[descriptor_index].object;
    method->owner = class_info;
    method->descriptor = descriptor_object;
    method->dispatchIndex = 0xffff;
    method->maxStack = 0;
    method->maxLocals = 0;
    if (method->name == x1_NAME_Constructor) {
        method->accessFlags |= VM_ACC_CONSTRUCTOR;
    }
    x1_methodDescripter((u8 *)method->descriptor->bytes, &method->parameterSize, &method->returnSize, return_type);
    return method;
}

/* Reads the field table and adds each field to class_info. */
static void readFields(DataBuffer *buffer, JavaClass *class_info) {
    u16 field_count;
    u16 field_index;
    ClassFileMemberHeader field_info;

    field_count = x1_DataBuffer_getUShortAt(buffer);
    class_info->staticFieldCount = 0;
    class_info->fieldCount = field_count;
    if (field_count != 0) {
        class_info->fields = x1_xmalloc(field_count * sizeof(SceneField), VM_HEAP_FIELDS);
        field_index = 0;
    } else {
        class_info->fields = 0;
        return;
    }
    while (field_index < field_count) {
        SceneField *field;

        field_info.access_flags = x1_DataBuffer_getUShortAt(buffer);
        field_info.name_index = x1_DataBuffer_getUShortAt(buffer);
        field_info.descriptor_index = x1_DataBuffer_getUShortAt(buffer);
        if (bufferPassed(buffer) || !isTextConstant(class_info, field_info.name_index) ||
            !isTextConstant(class_info, field_info.descriptor_index)) {
            failClassFile(buffer, "a field's name or descriptor is not a text constant");
            break;
        }
        field = x1_addField(class_info, &field_info);
        readAttributes(buffer, class_info, field);
        field_index++;
    }
    class_info->fieldCount = field_count;
}

/* Reads the method table and adds each method to class_info. */
static void readMethods(DataBuffer *buffer, JavaClass *class_info) {
    u16 method_count;
    u16 method_index;
    ClassFileMemberHeader method_info;

    method_count = x1_DataBuffer_getUShortAt(buffer);
    class_info->methodCount = 0;
    if (method_count != 0) {
        class_info->methods = x1_xmalloc(method_count * sizeof(JavaMethod), VM_HEAP_METHODS);
        method_index = 0;
    } else {
        class_info->methods = 0;
        return;
    }
    while (method_index < method_count) {
        JavaMethod *method;

        method_info.access_flags = x1_DataBuffer_getUShortAt(buffer);
        method_info.name_index = x1_DataBuffer_getUShortAt(buffer);
        method_info.descriptor_index = x1_DataBuffer_getUShortAt(buffer);
        if (bufferPassed(buffer) || !isTextConstant(class_info, method_info.name_index) ||
            !isTextConstant(class_info, method_info.descriptor_index)) {
            failClassFile(buffer, "a method's name or descriptor is not a text constant");
            break;
        }
        method = x1_addMethod(class_info, &method_info);
        readAttributes(buffer, class_info, method);
        method_index++;
    }
}

/*
 * Reads the interface table. class_info->interfaces gets one class slot for each interface,
 * which processClass fills, and behind the slots the constant pool index of each interface.
 * The original kept the index in the slot itself until the class was resolved, which a
 * pointer-sized slot does not allow.
 */
static void readInterfaces(DataBuffer *buffer, JavaClass *class_info) {
    u16 interface_count;
    u16 interface_index;
    u16 *class_indices;

    interface_count = x1_DataBuffer_getUShortAt(buffer);
    if (bufferPassed(buffer) || interface_count * 2 > buffer->limit - buffer->position) {
        failClassFile(buffer, "the interface table passes the end of the file");
        interface_count = 0;
    }
    class_info->declaredInterfaceCount = interface_count;
    if (interface_count != 0) {
        class_info->interfaces = x1_xmalloc(interface_count * (sizeof(JavaClass *) + sizeof(u16)), VM_HEAP_INTERFACES);
        interface_index = 0;
    } else {
        class_info->interfaces = 0;
        return;
    }
    class_indices = (u16 *)&class_info->interfaces[interface_count];
    while (interface_index < interface_count) {
        class_indices[interface_index] = x1_DataBuffer_getUShortAt(buffer);
        interface_index++;
    }
}

/* Reads an attribute table for attribute_target. Code is parsed, ConstantValue sets the field value, and other
 * attributes are skipped. */
static void readAttributes(DataBuffer *buffer, JavaClass *class_info, void *attribute_target) {
    ConstantPoolEntry tag_vector;
    ConstantPoolEntry constant_pool_value;
    ConstantPoolEntry *constant_pool;
    unsigned short attribute_count;
    unsigned short attribute_index;
    unsigned short name_index;
    unsigned int attribute_length;
    void *attribute_name;

    attribute_count = x1_DataBuffer_getUShortAt(buffer);
    if (attribute_count == 0) {
        return;
    }

    constant_pool = class_info->constants;
    tag_vector = constant_pool[0];
    for (attribute_index = 0; attribute_index < attribute_count; attribute_index++) {
        name_index = x1_DataBuffer_getUShortAt(buffer);
        attribute_length = x1_DataBuffer_getUIntAt(buffer);
        if (bufferPassed(buffer) || attribute_length > (unsigned int)(buffer->limit - buffer->position) ||
            name_index >= class_info->constantCount) {
            failClassFile(buffer, "an attribute passes the end of the file");
            return;
        }
        switch (tag_vector.tags[name_index]) {
        case JVM_CONSTANT_UTF8:
            constant_pool_value = constant_pool[name_index];
            attribute_name = constant_pool_value.object;
            if (attribute_name == x1_ATTR_Code && attribute_target != 0) {
                x1_addCode(buffer, class_info, (JavaMethod *)attribute_target, attribute_length);
            } else if ((attribute_name == x1_ATTR_Exceptions) || (attribute_name == x1_ATTR_LineNumberTable)) {
                x1_DataBuffer_seek(buffer, attribute_length);
            } else if (attribute_name == x1_ATTR_ConstantValue && attribute_target != 0) {
                x1_setFieldValue((SceneField *)attribute_target, x1_DataBuffer_getUShortAt(buffer));
            } else {
                x1_DataBuffer_seek(buffer, attribute_length);
            }
            break;
        default: x1_DataBuffer_seek(buffer, attribute_length); break;
        }
    }
}

/* Reads the constant pool into class_info->constants. The tag bytes are stored after the entries. */
static void readConstantPool(DataBuffer *buffer, JavaClass *class_info) {
    unsigned int count;
    unsigned short index;
    ConstantPoolEntry *constant_pool;
    int is_non_member_tag;
    unsigned char *tags;
    int tag;

    count = x1_DataBuffer_getUShortAt(buffer);
    if (count == 0) {
        class_info->constants = 0;
        class_info->constantCount = 0;
        return;
    }

    constant_pool = x1_xmalloc(count * sizeof(*constant_pool) + count, VM_HEAP_OBJECT);
    if (constant_pool == 0) {
        class_info->constants = 0;
        class_info->constantCount = 0;
        failClassFile(buffer, "no memory for the constant pool");
        return;
    }
    class_info->constantCount = count;
    class_info->constants = constant_pool;
    /* The tag bytes follow the entries in the same allocation. An entry had four bytes in the
     * original and has the size of a pointer here, because a resolved entry holds one.
     * Entry zero holds the tag-vector pointer for the later loader stages. */
    tags = (unsigned char *)&constant_pool[count];
    constant_pool[0].tags = tags;
    tags[0] = 0;

    /* Read each entry: its tag byte, then the payload that tag defines. */
    for (index = 1; index < count;) {
        unsigned char *tag_slot;
        unsigned int current_tag;

        if (buffer->position >= buffer->limit) {
            failClassFile(buffer, "the constant pool passes the end of the file");
            break;
        }
        current_tag = x1_DataBuffer_getUByteAt(buffer);

        tag_slot = &tags[index];
        *tag_slot = current_tag;
        switch (current_tag) {
        case JVM_CONSTANT_UTF8: {
            unsigned int length = x1_DataBuffer_getUShortAt(buffer);
            const char *bytes = (const char *)buffer->position;

            if (bufferPassed(buffer) || length > (unsigned int)(buffer->limit - buffer->position)) {
                failClassFile(buffer, "a text constant passes the end of the file");
                break;
            }
            /* The texts of the volumes end with a NUL that their length counts, so the name is
             * a C string inside the class image and is not copied. A length of 0 makes the
             * interning measure the bytes as a C string. */
            constant_pool[index].object = x1_loadConstString(bytes, length - 1);
            x1_DataBuffer_seek(buffer, length);
            break;
        }
        case JVM_CONSTANT_CLASS:
        case JVM_CONSTANT_STRING: constant_pool[index].halfValue = x1_DataBuffer_getUShortAt(buffer); break;
        case JVM_CONSTANT_FIELDREF:
        case JVM_CONSTANT_METHODREF:
        case JVM_CONSTANT_INTERFACE_METHODREF:
        case JVM_CONSTANT_NAME_AND_TYPE: {
            unsigned int first_index = x1_DataBuffer_getUShortAt(buffer);
            unsigned int second_index = x1_DataBuffer_getUShortAt(buffer);

            constant_pool[index].intValue = (second_index << 16) | first_index;
            break;
        }
        case JVM_CONSTANT_INTEGER:
        case JVM_CONSTANT_FLOAT: constant_pool[index].intValue = x1_DataBuffer_getUIntAt(buffer); break;
        case JVM_CONSTANT_LONG: {
            /* Long entries reserve the following pool slot. */
            unsigned int high_word = x1_DataBuffer_getUIntAt(buffer);
            unsigned int low_word = x1_DataBuffer_getUIntAt(buffer);

            constant_pool[index].intValue = high_word;
            index++;
            /* The second slot of the last entry would lie behind the pool. */
            if (index < count) {
                tags[index] = 0;
                constant_pool[index].intValue = low_word;
            }
            break;
        }
        case JVM_CONSTANT_DOUBLE: {
            /* Double entries use the same two-slot representation. */
            unsigned int high_word = x1_DataBuffer_getUIntAt(buffer);
            unsigned int low_word = x1_DataBuffer_getUIntAt(buffer);

            constant_pool[index].intValue = high_word;
            index++;
            if (index < count) {
                tags[index] = 0;
                constant_pool[index].intValue = low_word;
            }
            break;
        }
        default: break;
        }
        index++;
    }

    /* Give class and string entries the object of their UTF8 name. Entries without one lose their tag. */
    for (index = 1; index < count; index++) {
        tag = tags[index];
        is_non_member_tag = tag < JVM_CONSTANT_FIELDREF;
        if (is_non_member_tag && tag >= JVM_CONSTANT_CLASS) {
            unsigned short reference_index = constant_pool[index].halfValue;

            if (reference_index < count && tags[reference_index] == JVM_CONSTANT_UTF8) {
                constant_pool[index].object = constant_pool[reference_index].object;
            } else {
                tags[index] = 0;
            }
        }
    }
}

void x1_setFieldValue(SceneField *field, unsigned int value) {
    field->location.offset = value;
    field->flags |= VM_FIELD_FLAG_HAS_CONSTANT_VALUE;
}

/* Fills in the name, flags, loader and super class index when this_class names a class constant. */
void x1_setupClass(JavaClass *class_info, u32 this_class_index, u32 super_class_index, u32 access_flags,
                   void *class_loader) {
    ConstantPoolEntry *constant_pool = class_info->constants;
    access_flags = (u16)access_flags;

    if (constant_pool != 0 && this_class_index < class_info->constantCount &&
        constant_pool[0].tags[this_class_index] == JVM_CONSTANT_CLASS) {
        SceneString *class_name = constant_pool[this_class_index].object;

        class_info->superClassIndex = super_class_index;
        class_info->name = class_name;
        class_info->accessFlags = (u16)access_flags;
        class_info->classLoader = class_loader;
        class_info->state = 0;
        class_info->instanceSize = 0;
    }
}

/* Defined here, not with the data above: moving it before the functions that use it changes the original code or data
 * order. */
const char x1_classFileExtension[] = ".class";

ConstString **x1_constStringTable = 0;
